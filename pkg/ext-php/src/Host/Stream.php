<?php

declare(strict_types=1);

namespace EXT\IO\Host;

use EXT\IO\Guest\Json;
use EXT\IO\Guest\RemoteError;

/**
 * The host's side of one event stream (ext.stream/v2, docs/adr-event-streams.md), on the engine's
 * stream object: the engine keeps the position, checks that no item is missing and waits for the
 * guest's signals. Host::openStream() and Host::resumeStream() make one.
 *
 *     foreach ($stream as $seq => $value) {
 *         store($seq, $value);   // acknowledged when the next item is asked for
 *     }
 *
 * Its methods throw HostError, with the status "not_found" when the stream did not survive and
 * "closed" once the session has ended.
 *
 * @implements \IteratorAggregate<int, mixed>
 */
final class Stream implements \IteratorAggregate
{
    private ?int $handle = null;

    /** @internal */
    public function __construct(private readonly \FFI $ffi, \FFI $streams, \FFI\CData $host, private readonly Host $keep, \stdClass $config)
    {
        $data = Json::encode($config);
        $handle = $ffi->new('uint64_t');
        $status = $streams->ext_pledge_host_open_stream($host, $data, \strlen($data), \FFI::addr($handle));
        if ($status !== 0) {
            throw HostError::of($status, 'stream');
        }
        $this->handle = $handle->cdata;
        try {
            $refused = Json::get($this->call('start'), 'error');
            if ($refused !== null) {
                throw self::remote($refused);
            }
        } catch (\Throwable $e) {
            $this->detach();
            throw $e;
        }
    }

    /**
     * The items after the last ones read, at most $limit, once there are any or the stream has ended;
     * a batch with no items and the state "running" after $timeout seconds (null: as long as it
     * takes). After a failure the same read gets the same items.
     */
    public function read(?float $timeout = null, int $limit = 256): StreamBatch
    {
        $until = $timeout === null ? null : hrtime(true) / 1e9 + $timeout;
        while (true) {
            // A second at a time, so that PHP can handle a signal.
            $left = $until === null ? 1.0 : min(1.0, max(0.0, $until - hrtime(true) / 1e9));
            $answer = $this->call('read', ['timeout_ms' => (int) ($left * 1000), 'limit' => $limit]);
            if ($answer->items !== [] || $answer->state !== 'running' || ($until !== null && hrtime(true) / 1e9 >= $until)) {
                break;
            }
        }
        $error = Json::get($answer, 'error');
        return new StreamBatch(array_column($answer->items, 'value', 'seq'), $answer->state, $error === null ? null : self::remote($error));
    }

    private static function remote(\stdClass $error): RemoteError
    {
        return new RemoteError($error->code, $error->message, Json::get($error, 'retryAfterMilliseconds'));
    }

    /**
     * Every item up to $seq is stored, so the guest may forget them; it is told with the next read.
     * The guest stops producing once it keeps as many items as it allows, so a host that never
     * acknowledges stalls the work.
     */
    public function ack(int $seq): void
    {
        $this->call('ack', ['seq' => $seq]);
    }

    /**
     * Each item's number and value, to the end of the stream. One is acknowledged when the next is
     * asked for, so store it in the loop. A failed stream throws its RemoteError after its last item.
     *
     * @return \Generator<int, mixed>
     */
    public function getIterator(): \Generator
    {
        do {
            $batch = $this->read();
            foreach ($batch->items as $seq => $value) {
                yield $seq => $value;
                $this->ack($seq);
            }
        } while ($batch->state === 'running');
        if ($batch->state === 'failed') {
            throw $batch->error;
        }
    }

    /**
     * Gives the work one input, any JSON value. HostError "capacity": the guest's queue is full;
     * "sequence": the work has ended. After any other failure, sending the same value again has no
     * second effect.
     */
    public function send(mixed $value): void
    {
        $this->call('send', ['value' => $value]);
    }

    /** Asks the work to end; what it still produces is read as before. */
    public function stop(): void
    {
        $this->call('stop');
    }

    /**
     * What to keep to read the stream on later (Host::resumeStream()): id, lifetime, after and input.
     * A host that stores items keeps the number of the last one it stored as after, not the last one
     * read.
     */
    public function position(): \stdClass
    {
        return $this->call('position');
    }

    /** Has the guest forget the stream, stopping its work, and releases it here. */
    public function close(): void
    {
        try {
            $this->call('close');
        } finally {
            $this->detach();
        }
    }

    /** Releases the stream here and leaves it in the guest. Again is harmless. */
    public function detach(): void
    {
        if ($this->handle !== null) {
            $handle = $this->handle;
            $this->handle = null;
            $this->ffi->ext_pledge_close($handle);
        }
    }

    /** @param array<string, mixed> $input */
    private function call(string $operation, array $input = []): mixed
    {
        if ($this->handle === null) {
            throw HostError::of(5, 'stream ' . $operation);
        }
        $this->keep->admit('stream ' . $operation);
        $data = Json::encode((object) $input);
        $out = $this->ffi->new('char *');
        $length = $this->ffi->new('size_t');
        $status = $this->ffi->ext_pledge_call($this->handle, $operation, $data, \strlen($data), \FFI::addr($out), \FFI::addr($length));
        try {
            if ($status !== 0) {
                throw HostError::of($status, 'stream ' . $operation);
            }
            return Json::decode(\FFI::string($out, $length->cdata));
        } finally {
            if (!\FFI::isNull($out)) {
                $this->ffi->ext_pledge_free($out);
            }
        }
    }

    private function __clone()
    {
    }

    public function __destruct()
    {
        $this->detach();
    }
}
