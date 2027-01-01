<?php

declare(strict_types=1);

namespace EXT\IO\Host;

use EXT\IO\Guest\Json;
use EXT\IO\Guest\RemoteError;

/**
 * One session with one plugin. Use Engine::process() or Engine::sharedLibrary().
 *
 * The engine runs the policies on the thread making the call, which is PHP's, inside the FFI call
 * to start() or call(); a policy that uses the host it decides for is refused with HostError
 * "invalid". close() aborts; destroy() (or the object going away) frees the host.
 */
final class Host
{
    private const STDERR_CAPACITY = 65536;

    private readonly \FFI $ffi;
    private ?\FFI\CData $handle = null;
    private bool $inPolicy = false;
    /** @var list<\Closure> the FFI callbacks, alive as long as the host */
    private array $callbacks = [];
    /** The registry this host is a source of, kept alive with the host. */
    private ?Registry $sourceOf = null;
    /** @var list<array{0: Registry, 1: string, 2: string}> the contracts this host serves in registries */
    private array $registered = [];
    /** @var \WeakMap<Stream, true> released before the engine's host is */
    private \WeakMap $streams;

    /** @internal Use Engine::process() or Engine::sharedLibrary(). */
    public function __construct(
        private readonly Engine $engine,
        string $descriptor,
        \FFI\CData $backend,
        ?callable $verify,
        ?callable $authorize,
        ?\FFI\CData $extension,
        /** What the backend needs alive as long as the host (a source backend and its callbacks). */
        private readonly mixed $keep = null,
    ) {
        $this->ffi = $engine->ffi;
        $this->streams = new \WeakMap();
        $this->callbacks = [$this->policy($verify), $this->policy($authorize)];
        $options = $this->ffi->new('ext_pledge_host_options');
        $options->abi_version = Engine::ABI_VERSION;
        $options->struct_size = \FFI::sizeof($options);
        $copy = $this->ffi->new('char[' . max(\strlen($descriptor), 1) . ']');
        \FFI::memcpy($copy, $descriptor, \strlen($descriptor));
        $options->descriptor = $this->ffi->cast('char *', $copy);
        $options->descriptor_len = \strlen($descriptor);
        $options->verify = $this->callbacks[0];
        $options->authorize = $this->callbacks[1];
        $options->user = null;
        $handle = $this->ffi->new('ext_pledge_host *');
        $status = $this->ffi->ext_pledge_host_create(\FFI::addr($options), \FFI::addr($backend), \FFI::addr($handle));
        if ($status !== 0) {
            if ($extension !== null) {
                ($extension->release)($extension->user); // ownership stays with the caller on a failed create
            }
            throw HostError::of($status, 'create');
        }
        $this->handle = $handle;
        // The engine runs the hooks and delivers progress events on the thread making the call, PHP's,
        // never on a thread of its own: FFI cannot call PHP there. Before start this cannot fail.
        $this->ffi->ext_pledge_host_set_reverse_mode($handle, 1);
    }

    /** @internal Source: the engine's handle, or null once destroyed. */
    public function engineHandle(): ?\FFI\CData
    {
        return $this->handle;
    }

    /** A C policy around $decide(decoded JSON): a truthy result allows; a throw or anything else denies. */
    private function policy(?callable $decide): \Closure
    {
        if ($decide === null) {
            return static fn($user, $json, $len): int => 0;
        }
        return function ($user, $json, $len) use ($decide): int {
            $this->inPolicy = true;
            try {
                return $decide(Json::decode(\FFI::string($json, $len))) ? 0 : 1;
            } catch (\Throwable) {
                return 1; // never unwind into the engine
            } finally {
                $this->inPolicy = false;
            }
        };
    }

    private function live(string $action): \FFI\CData
    {
        if ($this->handle === null) {
            throw HostError::of(5, 'destroyed');
        }
        if ($this->inPolicy) {
            throw HostError::of(1, $action); // a policy may not reenter its host
        }
        return $this->handle;
    }

    private function options(float $timeout): \FFI\CData
    {
        $ms = $timeout * 1000.0;
        if (!($ms >= 1.0)) {
            throw new \InvalidArgumentException('timeout must be at least 1 ms');
        }
        $o = $this->ffi->new('ext_pledge_call_options');
        $o->struct_size = \FFI::sizeof($o);
        $o->timeout_ms = $ms >= 4294967295.0 ? 4294967295 : (int) $ms;
        return $o;
    }

    /** Starts the guest and checks its handshake against the descriptor. Timeouts are seconds. */
    public function start(float $timeout = 3.0): void
    {
        $handle = $this->live('start');
        $o = $this->options($timeout);
        $status = $this->ffi->ext_pledge_host_start_with_options($handle, \FFI::addr($o));
        if ($status !== 0) {
            throw HostError::of($status, 'start');
        }
    }

    /** The progress callable of the call in flight, and what it threw. */
    private ?\Closure $progress = null;
    private ?\Throwable $progressError = null;
    private ?\FFI\CData $progressOptions = null;

    private function exchange(string $function, string $data, float $timeout, string $action, ?\FFI\CData $rate = null): string
    {
        $handle = $this->live($action);
        $o = $this->options($timeout);
        $out = $this->ffi->new('ext_pledge_buffer');
        $status = $rate === null
            ? $this->ffi->{$function}($handle, $data, \strlen($data), \FFI::addr($o), \FFI::addr($out))
            : $this->ffi->ext_pledge_host_call_progress($handle, $data, \strlen($data), \FFI::addr($o), \FFI::addr($rate), \FFI::addr($out));
        try {
            if ($status !== 0) {
                throw HostError::of($status, $action);
            }
            return $out->data === null ? '' : \FFI::string($out->data, $out->len);
        } finally {
            if ($out->data !== null) {
                $this->ffi->ext_pledge_buffer_free(\FFI::addr($out));
            }
        }
    }

    /**
     * Calls an operation and returns its payload as the guest SDK decodes JSON (objects are
     * \stdClass; null when it has none). A domain error throws RemoteError; a host failure throws
     * HostError.
     *
     * With $progress, an operation that declares progress reports its events to it as they come,
     * each decoded as a \stdClass (kind, and stream, text, completed, total or dropped), inside the
     * call and before it returns; the last one counts the events the limits dropped.
     * $eventsPerSecond and $bytesPerSecond bound them (zero is the engine's defaults, 50 and
     * 65536). What $progress throws stops its events and is thrown once the call has returned.
     *
     * @param array{name: string, version: string}|\stdClass $contract
     */
    public function call(
        array|\stdClass $contract,
        string $operation,
        mixed $payload = null,
        float $timeout = 3.0,
        ?callable $progress = null,
        int $eventsPerSecond = 0,
        int $bytesPerSecond = 0,
    ): mixed {
        $contract = (array) $contract;
        $request = ['contract' => ['name' => $contract['name'], 'version' => $contract['version']], 'operation' => $operation];
        if ($payload !== null) {
            $request['payload'] = $payload;
        }
        $rate = null;
        if ($progress !== null) {
            if ($eventsPerSecond < 0 || $eventsPerSecond > 1 << 20 || $bytesPerSecond < 0 || $bytesPerSecond > 1 << 30) {
                throw new \InvalidArgumentException('the progress rate is out of range');
            }
            $rate = $this->progressOptions($eventsPerSecond, $bytesPerSecond);
        }
        $outer = [$this->progress, $this->progressError];
        $this->progress = $progress === null ? null : $progress(...);
        $this->progressError = null;
        try {
            $raw = $this->exchange('ext_pledge_host_call', Json::encode($request), $timeout, $operation, $rate);
            if ($this->progressError !== null) {
                throw $this->progressError;
            }
        } finally {
            [$this->progress, $this->progressError] = $outer;
        }
        $response = Json::decode($raw);
        $error = Json::get($response, 'error');
        if ($error !== null) {
            $retry = Json::get($error, 'retryAfterMilliseconds');
            throw new RemoteError(Json::get($error, 'code'), Json::get($error, 'message'), $retry === null ? null : (int) $retry);
        }
        return Json::get($response, 'payload');
    }

    /** The progress options of a call, with the one FFI callback of this host. */
    private function progressOptions(int $events, int $bytes): \FFI\CData
    {
        if ($this->progressOptions === null) {
            $deliver = function ($user, $json, $len): void {
                if ($this->progress === null || $this->progressError !== null) {
                    return;
                }
                try {
                    ($this->progress)(Json::decode(\FFI::string($json, $len)));
                } catch (\Throwable $e) {
                    $this->progressError = $e; // never unwind into the engine
                }
            };
            $this->callbacks[] = $deliver;
            $this->progressOptions = $this->ffi->new('ext_pledge_progress_options');
            $this->progressOptions->struct_size = \FFI::sizeof($this->progressOptions);
            $this->progressOptions->deliver = $deliver;
            $this->progressOptions->user = null;
        }
        $this->progressOptions->events_per_second = $events;
        $this->progressOptions->bytes_per_second = $bytes;
        return $this->progressOptions;
    }

    /**
     * Starts an event stream of the guest (ext.stream/v2). $parameters is what the guest opens it with,
     * any JSON value. $callTimeout seconds (at least 2) bound each call to the guest; one that runs
     * past them ends the session, as any call does. $poll is how long a read waits for the guest's
     * signal before it asks again. The guest's signals need no serve().
     */
    public function openStream(mixed $parameters = null, float $callTimeout = 30.0, float $poll = 5.0): Stream
    {
        return $this->stream(['parameters' => $parameters], $callTimeout, $poll);
    }

    /**
     * Reads a stream on after item $after, on this session or a new one, with the id and input of its
     * position. When it did not survive, the first read is "not_found".
     */
    public function resumeStream(string $id, int $after = 0, int $input = 0, float $callTimeout = 30.0, float $poll = 5.0): Stream
    {
        return $this->stream(['id' => $id, 'after' => $after, 'input' => $input], $callTimeout, $poll);
    }

    /** @param array<string, mixed> $config */
    private function stream(array $config, float $callTimeout, float $poll): Stream
    {
        $config += ['call_timeout_ms' => (int) ($callTimeout * 1000), 'poll_ms' => (int) ($poll * 1000)];
        $stream = new Stream($this->ffi, $this->engine->streams(), $this->live('stream'), $this, (object) $config);
        $this->streams[$stream] = true;
        return $stream;
    }

    /** @internal Refuses a stream's call from inside a policy, as one of this host's own. */
    public function admit(string $action): void
    {
        $this->live($action);
    }

    /** Sends a complete request envelope (JSON) and returns the response envelope (JSON). */
    public function invoke(string $request, float $timeout = 3.0): string
    {
        return $this->exchange('ext_pledge_host_invoke_with_options', $request, $timeout, 'invoke');
    }

    /** Stops admission and waits for the calls in flight; a timeout reopens admission. */
    public function drain(float $timeout = 3.0): void
    {
        $handle = $this->live('drain');
        $o = $this->options($timeout);
        $status = $this->ffi->ext_pledge_host_drain_with_options($handle, \FFI::addr($o));
        if ($status !== 0) {
            throw HostError::of($status, 'drain');
        }
    }

    /** Aborts the session; calls in flight end with "closed". Harmless after destroy(). */
    public function close(): void
    {
        if ($this->inPolicy) {
            throw HostError::of(1, 'close');
        }
        if ($this->handle !== null) {
            $this->ffi->ext_pledge_host_close($this->handle);
        }
    }

    /** "created", "ready", "draining", "closed" or "failed". */
    public function state(): string
    {
        return Engine::STATES[$this->ffi->ext_pledge_host_get_state($this->live('state'))] ?? 'unknown';
    }

    /** What a process guest wrote to stderr, bounded and untrusted. */
    public function stderr(): string
    {
        $handle = $this->live('stderr');
        $buffer = $this->ffi->new('uint8_t[' . self::STDERR_CAPACITY . ']');
        $length = $this->ffi->new('size_t');
        $status = $this->ffi->ext_pledge_host_process_stderr($handle, $buffer, self::STDERR_CAPACITY, \FFI::addr($length));
        if ($status !== 0) {
            throw HostError::of($status, 'stderr');
        }
        return \FFI::string($buffer, min($length->cdata, self::STDERR_CAPACITY));
    }

    /**
     * Engine::process() confines its guest with this, before the host starts.
     *
     * @internal
     */
    public function confine(string $sandbox): void
    {
        $status = $this->ffi->ext_pledge_host_set_sandbox($this->live('sandbox'), $sandbox, \strlen($sandbox));
        if ($status !== 0) {
            throw HostError::of($status, 'sandbox');
        }
    }

    /**
     * What confines the guest of a started host: the report of its sandbox, or
     * {"boundary":"process"} for a guest with the user's whole authority and
     * {"boundary":"in-process"} for a library in this process.
     */
    public function boundary(): \stdClass
    {
        $out = $this->ffi->new('ext_pledge_buffer');
        $status = $this->ffi->ext_pledge_host_boundary($this->live('boundary'), \FFI::addr($out));
        if ($status !== 0) {
            throw HostError::of($status, 'boundary');
        }
        try {
            return Json::decode(\FFI::string($out->data, $out->len));
        } finally {
            $this->ffi->ext_pledge_buffer_free(\FFI::addr($out));
        }
    }

    /** Frees the host. Once is enough; again is harmless. */
    public function destroy(): void
    {
        if ($this->inPolicy) {
            throw HostError::of(1, 'destroy');
        }
        if ($this->handle !== null) {
            $this->ffi->ext_pledge_host_close($this->handle);
            foreach ($this->streams as $stream => $_) {
                $stream->detach();
            }
            // Calls routed here end once the host is closed; unregistering waits for them.
            foreach ($this->registered as [$registry, $name, $version]) {
                if ($registry->handle !== null) {
                    $this->ffi->ext_pledge_registry_unregister($registry->handle, $name, $version);
                }
                $registry->forgetTarget($name, $version);
                $registry->release();
            }
            $this->registered = [];
            $this->ffi->ext_pledge_host_destroy($this->handle);
            $this->handle = null;
            $this->sourceOf?->release();
            $this->sourceOf = null;
        }
    }

    /**
     * Offers the plugin the operations its descriptor lists under "reverse", before start().
     * $authorize(ReverseCall) returns truthy to allow; $handle(ReverseCall) returns a value (null
     * is null), or throws RemoteError for an error the plugin receives as it is; anything else it
     * throws reaches the plugin as operation_failed. They run inside the FFI call of an engine call
     * that waits on this host (the engine's caller-thread mode), one at a time, and must not use
     * this host. A request made between calls waits for the next call or serveReverse(). Zero
     * bounds use the defaults (30 s, 1 MiB, 4).
     */
    public function serve(callable $authorize, callable $handle, float $timeout = 0.0, int $maxPayloadBytes = 0, int $maxInFlight = 0): void
    {
        $this->install($authorize, $handle, $timeout, $maxPayloadBytes, $maxInFlight, null);
    }

    /**
     * Makes this host a source of $registry, in place of serve() and before start(): its plugin's
     * reverse calls are served by forward calls to the hosts registered there, along the declared
     * edges, after $authorize(ReverseCall) allowed them.
     */
    public function attach(Registry $registry, callable $authorize, float $timeout = 0.0, int $maxPayloadBytes = 0, int $maxInFlight = 0): void
    {
        $this->install($authorize, null, $timeout, $maxPayloadBytes, $maxInFlight, $registry);
    }

    /** Serves the reverse requests made between calls: true once it served one, false when none came within $timeout seconds. */
    public function serveReverse(float $timeout = 3.0): bool
    {
        $handle = $this->live('serve_reverse');
        $o = $this->options($timeout);
        $status = $this->ffi->ext_pledge_host_serve_reverse($handle, \FFI::addr($o));
        if ($status === 6) {
            return false;
        }
        if ($status !== 0) {
            throw HostError::of($status, 'serve_reverse');
        }
        return true;
    }

    private function install(callable $authorize, ?callable $handle, float $timeout, int $maxPayloadBytes, int $maxInFlight, ?Registry $registry): void
    {
        $host = $this->live($registry === null ? 'serve' : 'attach');
        $policy = function ($user, $options, $json, $len) use ($authorize): int {
            $this->inPolicy = true;
            try {
                return $authorize(new ReverseCall(Json::decode(\FFI::string($json, $len)), $options->timeout_ms / 1000.0)) ? 0 : 1;
            } catch (\Throwable) {
                return 1; // a policy that fails denies; never unwind into the engine
            } finally {
                $this->inPolicy = false;
            }
        };
        $serve = $handle === null ? null : function ($user, $options, $json, $len, $emit, $sink) use ($handle): int {
            $this->inPolicy = true;
            try {
                try {
                    $value = $handle(new ReverseCall(Json::decode(\FFI::string($json, $len)), $options->timeout_ms / 1000.0));
                    $reply = Json::encode($value);
                    $kind = 0;
                } catch (RemoteError $e) {
                    $reply = Json::encode($e->toWire());
                    $kind = 1;
                }
                return $emit($sink, $kind, $reply, \strlen($reply));
            } catch (\Throwable) {
                return 7; // the plugin sees operation_failed
            } finally {
                $this->inPolicy = false;
            }
        };
        $services = $this->ffi->new('ext_pledge_host_services');
        $services->struct_size = \FFI::sizeof($services);
        $services->user = null;
        $services->authorize = $policy;
        if ($serve !== null) {
            $services->handle = $serve;
        }
        $ms = $timeout * 1000.0;
        $services->timeout_ms = $ms <= 0 ? 0 : ($ms >= 4294967295.0 ? 4294967295 : max(1, (int) $ms));
        $services->max_payload_bytes = $maxPayloadBytes;
        $services->max_in_flight = $maxInFlight;
        $status = $this->ffi->ext_pledge_host_set_reverse_mode($host, 1);
        if ($status === 0) {
            $status = $registry === null
                ? $this->ffi->ext_pledge_host_set_services($host, \FFI::addr($services))
                : $this->ffi->ext_pledge_registry_attach($registry->handle, $host, \FFI::addr($services));
        }
        if ($status !== 0) {
            throw HostError::of($status, $registry === null ? 'serve' : 'attach');
        }
        $this->callbacks[] = $policy;
        if ($serve !== null) {
            $this->callbacks[] = $serve;
        }
        if ($registry !== null) {
            $registry->users++;
            $this->sourceOf?->release();
            $this->sourceOf = $registry;
        }
    }

    /** @internal Registry::register() */
    public function registerIn(Registry $registry, string $name, string $version): void
    {
        $status = $this->ffi->ext_pledge_registry_register($registry->handle, $name, $version, $this->live('register'));
        if ($status !== 0) {
            throw HostError::of($status, 'register');
        }
        $registry->users++;
        $this->registered[] = [$registry, $name, $version];
    }

    /** @internal Registry::unregister() removed the contract */
    public function forget(Registry $registry, string $name, string $version): void
    {
        foreach ($this->registered as $i => [$r, $n, $v]) {
            if ($r === $registry && $n === $name && $v === $version) {
                unset($this->registered[$i]);
                $this->registered = array_values($this->registered);
                $registry->release();
                return;
            }
        }
    }

    public function destroyed(): bool
    {
        return $this->handle === null;
    }

    public function __destruct()
    {
        if (!$this->inPolicy) {
            $this->destroy();
        }
    }
}
