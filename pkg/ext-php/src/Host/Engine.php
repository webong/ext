<?php

declare(strict_types=1);

namespace EXT\IO\Host;

use EXT\IO\Guest\Json;

/**
 * The C engine (lib/pledge), loaded through PHP FFI from a path, EXT_HOST_LIBRARY, or
 * libext_pledge_host on the loader path.
 *
 *     $engine = new EXT\IO\Host\Engine();
 *     $host = $engine->process($descriptor, '/opt/plugins/echo/1.0.0/echo');
 *     $host->start();
 *     $host->call(['name' => 'ext.echo', 'version' => 'v1'], 'echo', ['value' => 7]);
 *     $host->destroy();
 *
 * The engine does the work a host must get right: admission, the handshake check against the
 * descriptor, request and response validation, deadlines and the session's lifecycle. This class
 * only moves bytes and policy decisions across FFI, so it needs the FFI extension (enabled for
 * the CLI by default; ffi.enable=true elsewhere) and the engine's shared library. Autoloading
 * EXT\IO\Guest (the guest) never loads it. An engine is never unloaded.
 */
final class Engine
{
    public const ABI_VERSION = 2;
    public const STATUS_NAMES = [
        'ok', 'invalid', 'denied', 'mismatch', 'unsupported', 'closed', 'timeout', 'io', 'nomem',
        'draining', 'not_found', 'ambiguous', 'canceled', 'updating', 'capacity', 'sequence',
        'protocol', 'expired', 'exists', 'missing',
    ];
    public const STATES = ['created', 'ready', 'draining', 'closed', 'failed'];

    private const BACKEND_EXTENSION_CONTEXT = 3;
    private const BACKEND_PROCESS_LAUNCH = 5;
    private const BACKEND_FRAMES = 4;

    /**
     * The declarations of ext_pledge_host.h this class uses. FFI parses no preprocessor directives, so
     * they are restated here. Byte inputs are declared const char * (the same ABI as
     * const uint8_t *) so PHP strings pass directly; a policy's JSON stays const uint8_t *, since
     * FFI would turn a const char * callback argument into a string cut at its first NUL. The ABI version check below and the shared
     * host cases hold them to the header.
     */
    private const DECLARATIONS = <<<'C'
        typedef int32_t ext_pledge_status;
        typedef struct ext_pledge_host ext_pledge_host;
        typedef struct { uint8_t *data; size_t len; } ext_pledge_buffer;
        typedef int32_t (*ext_pledge_policy)(void *user, const uint8_t *json, size_t len);
        typedef struct {
          uint32_t abi_version; uint32_t struct_size; const char *descriptor; size_t descriptor_len;
          ext_pledge_policy verify; ext_pledge_policy authorize; void *user;
        } ext_pledge_host_options;
        typedef struct { uint32_t struct_size; uint32_t kind; const void *config; size_t config_size; } ext_pledge_backend_options;
        typedef struct {
          uint32_t struct_size; const char *executable; const char *const *arguments; size_t argument_count;
          const char *const *environment; size_t environment_count; const char *working_directory;
          uint32_t stderr_bytes;
        } ext_pledge_jsonline_process_launch;
        typedef struct { uint32_t struct_size; uint32_t timeout_ms; const void *cancel; void *value; } ext_pledge_call_options;
        typedef struct {
          uint32_t struct_size; uint32_t flags; void *user; void *connect; void *invoke; void *close;
          void (*release)(void *);
        } ext_pledge_backend_extension_context;
        typedef struct { uint32_t struct_size; const char *path; } ext_pledge_shared_library_options;
        typedef ext_pledge_status (*ext_pledge_emit)(void *context, const char *data, size_t len);
        typedef struct {
          uint32_t struct_size; uint32_t flags; void *user;
          ext_pledge_status (*connect)(void *, const ext_pledge_call_options *, ext_pledge_emit, void *);
          ext_pledge_status (*invoke)(void *, const uint8_t *, size_t, const ext_pledge_call_options *, ext_pledge_emit, void *);
          void (*close)(void *);
          void (*release)(void *);
        } ext_pledge_source_backend;
        ext_pledge_status ext_pledge_directory_digest(const char *root, uint8_t *out);
        uint32_t ext_pledge_host_abi_version(void);
        ext_pledge_status ext_pledge_open(const char *, size_t, uint64_t *);
        ext_pledge_status ext_pledge_call(uint64_t, const char *, const char *, size_t, char **, size_t *);
        ext_pledge_status ext_pledge_close(uint64_t);
        void ext_pledge_free(void *);
        ext_pledge_status ext_pledge_host_create(const ext_pledge_host_options *, const ext_pledge_backend_options *, ext_pledge_host **out);
        ext_pledge_status ext_pledge_host_start_with_options(ext_pledge_host *, const ext_pledge_call_options *);
        ext_pledge_status ext_pledge_host_call(ext_pledge_host *, const char *, size_t, const ext_pledge_call_options *, ext_pledge_buffer *);
        ext_pledge_status ext_pledge_host_invoke_with_options(ext_pledge_host *, const char *, size_t, const ext_pledge_call_options *, ext_pledge_buffer *);
        ext_pledge_status ext_pledge_host_drain_with_options(ext_pledge_host *, const ext_pledge_call_options *);
        void ext_pledge_host_close(ext_pledge_host *);
        void ext_pledge_host_destroy(ext_pledge_host *);
        int ext_pledge_host_get_state(ext_pledge_host *);
        ext_pledge_status ext_pledge_host_process_stderr(ext_pledge_host *, uint8_t *buffer, size_t capacity, size_t *length);
        ext_pledge_status ext_pledge_host_set_sandbox(ext_pledge_host *, const char *sandbox, size_t length);
        ext_pledge_status ext_pledge_host_boundary(ext_pledge_host *, ext_pledge_buffer *report);
        void ext_pledge_buffer_free(ext_pledge_buffer *);
        ext_pledge_status ext_pledge_shared_library_backend_create(const ext_pledge_shared_library_options *, ext_pledge_backend_extension_context *);
        typedef int32_t (*ext_pledge_context_policy)(void *user, const ext_pledge_call_options *, const uint8_t *json, size_t len);
        typedef ext_pledge_status (*ext_pledge_reverse_emit)(void *sink, uint32_t kind, const char *data, size_t len);
        typedef ext_pledge_status (*ext_pledge_reverse_handler)(void *user, const ext_pledge_call_options *, const uint8_t *request, size_t len,
                                                  ext_pledge_reverse_emit emit, void *sink);
        typedef struct {
          uint32_t struct_size; void *user; ext_pledge_context_policy authorize; ext_pledge_reverse_handler handle;
          uint32_t timeout_ms; uint32_t max_payload_bytes; uint32_t max_in_flight; void *session_value;
        } ext_pledge_host_services;
        typedef struct ext_pledge_registry ext_pledge_registry;
        typedef struct {
          uint32_t struct_size; const char *from_name; const char *from_version; const char *from_operation;
          const char *to_name; const char *to_version; const char *to_operation;
        } ext_pledge_registry_edge;
        ext_pledge_status ext_pledge_host_set_services(ext_pledge_host *, const ext_pledge_host_services *);
        ext_pledge_status ext_pledge_host_set_reverse_mode(ext_pledge_host *, uint32_t mode);
        ext_pledge_status ext_pledge_host_serve_reverse(ext_pledge_host *, const ext_pledge_call_options *);
        ext_pledge_status ext_pledge_registry_create(ext_pledge_registry **out);
        ext_pledge_status ext_pledge_registry_register(ext_pledge_registry *, const char *name, const char *version, ext_pledge_host *host);
        ext_pledge_status ext_pledge_registry_unregister(ext_pledge_registry *, const char *name, const char *version);
        ext_pledge_status ext_pledge_registry_route(ext_pledge_registry *, const ext_pledge_registry_edge *);
        ext_pledge_status ext_pledge_registry_attach(ext_pledge_registry *, ext_pledge_host *source, const ext_pledge_host_services *);
        void ext_pledge_registry_destroy(ext_pledge_registry *);
        typedef void (*ext_pledge_progress_fn)(void *user, const uint8_t *json, size_t len);
        typedef struct {
          uint32_t struct_size; ext_pledge_progress_fn deliver; void *user; uint32_t events_per_second; uint32_t bytes_per_second;
        } ext_pledge_progress_options;
        ext_pledge_status ext_pledge_host_call_progress(ext_pledge_host *, const char *, size_t, const ext_pledge_call_options *,
                                                        const ext_pledge_progress_options *, ext_pledge_buffer *);
        typedef struct ext_pledge_reverse_ticket ext_pledge_reverse_ticket;
        ext_pledge_status ext_pledge_host_backend_progress(ext_pledge_host *, const char *frame, size_t len, int *delivered);
        ext_pledge_status ext_pledge_host_backend_reverse_admit(ext_pledge_host *, const char *frame, size_t len,
                                                                ext_pledge_reverse_ticket **ticket, ext_pledge_buffer *answer);
        ext_pledge_status ext_pledge_host_backend_reverse_run(ext_pledge_host *, ext_pledge_reverse_ticket *ticket, const void *caller,
                                                              ext_pledge_buffer *answer);
        C;

    /** @internal */
    public readonly \FFI $ffi;
    private string $library = '';
    private ?\FFI $streams = null;

    /**
     * Loads the engine; throws \FFI\Exception when no library loads, or its ABI is not 2, and
     * \RuntimeException without the FFI extension.
     */
    public function __construct(?string $path = null)
    {
        if (!\extension_loaded('ffi')) {
            throw new \RuntimeException('the FFI extension is not loaded'); // \FFI\Exception comes with the extension
        }
        $path ??= (string) getenv('EXT_HOST_LIBRARY');
        $candidates = $path !== '' ? [$path] : match (PHP_OS_FAMILY) {
            'Windows' => ['ext_pledge_host.dll'],
            'Darwin' => ['libext_pledge_host.dylib'],
            default => ['libext_pledge_host.so'],
        };
        $last = null;
        foreach ($candidates as $candidate) {
            try {
                $this->ffi = \FFI::cdef(self::DECLARATIONS, $candidate);
                $this->library = $candidate;
                $last = null;
                break;
            } catch (\FFI\Exception $e) {
                $last = $e;
            }
        }
        if ($last !== null) {
            throw new \FFI\Exception('the ext engine library was not found: set EXT_HOST_LIBRARY to libext_pledge_host, or pass its path (' . $last->getMessage() . ')', 0, $last);
        }
        $abi = $this->ffi->ext_pledge_host_abi_version();
        if ($abi !== self::ABI_VERSION) {
            throw new \FFI\Exception("ext engine ABI $abi, this class needs " . self::ABI_VERSION);
        }
    }

    /**
     * @internal What opens a stream, declared apart from the rest, since cdef refuses a library that
     * lacks one function: an older engine still hosts.
     */
    public function streams(): \FFI
    {
        try {
            return $this->streams ??= \FFI::cdef(
                'int32_t ext_pledge_host_open_stream(void *host, const char *config, size_t len, uint64_t *out);',
                $this->library,
            );
        } catch (\FFI\Exception) {
            throw HostError::of(4, 'stream');
        }
    }

    /** Acquire the native package writer for an Ext home, not its packages directory. */
    public function packageWriter(string $root): PackageWriter
    {
        return new PackageWriter($this, $root);
    }

    /**
     * Open a publishing, consuming, or discovery handle. The directory of live peers is the
     * caller's: answer each peer_directory event ({operation, input}) with the operation's result.
     */
    public function peer(string $mode, array $options = []): Peer
    {
        return new Peer($this, ['mode' => $mode] + $options);
    }

    /** Hold the native writer across a workflow, releasing even when it throws. */
    public function withPackageWriter(string $root, callable $action): mixed
    {
        $writer = $this->packageWriter($root);
        try {
            return $action();
        } finally {
            $writer->close();
        }
    }

    /**
     * A host for a JSON-line guest started as $executable (an absolute path, no shell).
     * $environment entries are NAME=value, added to a scrubbed base of PATH; the child's stderr
     * is kept up to $stderrBytes (Host::stderr()). $verify sees the descriptor before the child
     * starts and $authorize each validated request: each receives the decoded JSON and returns
     * true to allow; null allows, and a throw denies. Neither may block or use this host.
     *
     * $sandbox confines the guest, and everything it starts, to a grant before it runs:
     * ['grant' => [...]] with the fields of a confined launch (lib/pledge/services.md); write an
     * empty object as new \stdClass(). The guest then gets only the environment named here and in the
     * grant, no PATH. Nothing runs unconfined instead: a grant this machine cannot enforce throws
     * HostError "unsupported", one that does not let the guest itself run "denied", a malformed one
     * "invalid". Host::boundary() says what confines it.
     *
     * @param array<mixed>|\stdClass|string $descriptor
     * @param list<string> $arguments
     * @param list<string> $environment
     * @param array<mixed>|\stdClass|null $sandbox
     */
    public function process(
        array|\stdClass|string $descriptor,
        string $executable,
        array $arguments = [],
        array $environment = [],
        ?string $workingDirectory = null,
        int $stderrBytes = 4096,
        ?callable $verify = null,
        ?callable $authorize = null,
        array|\stdClass|null $sandbox = null,
    ): Host {
        if ($stderrBytes < 0 || $stderrBytes > 0xFFFFFFFF) {
            throw new \InvalidArgumentException('stderrBytes is out of range');
        }
        $keep = [];
        $launch = $this->ffi->new('ext_pledge_jsonline_process_launch');
        $launch->struct_size = \FFI::sizeof($launch);
        $launch->executable = $this->cString($executable, $keep);
        [$launch->arguments, $launch->argument_count] = $this->cStrings($arguments, $keep);
        [$launch->environment, $launch->environment_count] = $this->cStrings($environment, $keep);
        $launch->working_directory = $workingDirectory === null ? null : $this->cString($workingDirectory, $keep);
        $launch->stderr_bytes = $stderrBytes;
        $backend = $this->backend(self::BACKEND_PROCESS_LAUNCH, $launch);
        $host = new Host($this, self::encode($descriptor), $backend, $verify, $authorize, null);
        if ($sandbox !== null) {
            try {
                $host->confine(self::encode($sandbox));
            } catch (\Throwable $e) {
                $host->destroy();
                throw $e;
            }
        }
        return $host;
    }

    /**
     * A host for a guest library that exports the C ABI of ext_pledge_guest.h. $path is an absolute
     * path to a verified, revision-specific artifact; it is loaded when the host starts, after
     * $verify, and is never unloaded. Its native code runs in this process with its full access.
     *
     * @param array<mixed>|\stdClass|string $descriptor
     */
    public function sharedLibrary(array|\stdClass|string $descriptor, string $path, ?callable $verify = null, ?callable $authorize = null): Host
    {
        $keep = [];
        $options = $this->ffi->new('ext_pledge_shared_library_options');
        $options->struct_size = \FFI::sizeof($options);
        $options->path = $this->cString($path, $keep);
        $ext = $this->ffi->new('ext_pledge_backend_extension_context');
        $status = $this->ffi->ext_pledge_shared_library_backend_create(\FFI::addr($options), \FFI::addr($ext));
        if ($status !== 0) {
            throw HostError::of($status, 'shared library');
        }
        $backend = $this->backend(self::BACKEND_EXTENSION_CONTEXT, $ext);
        return new Host($this, self::encode($descriptor), $backend, $verify, $authorize, $ext);
    }

    /**
     * A host for a php-source guest (docs/adr-source-guests.md): a tree of PHP source run in this
     * process. $directory is the tree's absolute path and $digest its directory digest (64
     * lowercase hexadecimal digits, a tree artifact's sha256). When the host starts, after
     * $verify, the tree is read once into memory, held to the digest, and its init.php included
     * from those bytes through the ext-source:// stream wrapper; init.php returns the
     * EXT\IO\Guest\Guest this host serves. The guest has this process's access, shares its
     * classes, is never unloaded and must watch its own deadline; a tree that would declare a
     * class, function or constant this process already has is refused. A tree is included once
     * per process, and every host of it shares its Guest.
     *
     * @param array<mixed>|\stdClass|string $descriptor
     */
    public function source(
        array|\stdClass|string $descriptor,
        string $directory,
        string $digest,
        ?callable $verify = null,
        ?callable $authorize = null,
        int $maxSourceBytes = Source::MAX_SOURCE_BYTES,
        int $maxSourceFiles = Source::MAX_SOURCE_FILES,
    ): Host {
        $absolute = str_starts_with($directory, '/') || preg_match('~^([A-Za-z]:[\\\\/]|\\\\\\\\)~', $directory) === 1;
        if (!$absolute) {
            throw new \InvalidArgumentException('the tree must be an absolute path');
        }
        if (preg_match('/^[0-9a-f]{64}$/', $digest) !== 1) {
            throw new \InvalidArgumentException('the digest must be 64 lowercase hexadecimal digits');
        }
        if ($maxSourceBytes <= 0 || $maxSourceBytes > 1 << 30 || $maxSourceFiles <= 0 || $maxSourceFiles > 1000000) {
            throw new \InvalidArgumentException('the bounds are out of range');
        }
        $source = new Source($directory, $digest, $maxSourceBytes, $maxSourceFiles);
        $callbacks = [$source->connect(...), $source->invoke(...), $source->close(...), $source->release(...)];
        $ext = $this->ffi->new('ext_pledge_source_backend');
        $ext->struct_size = \FFI::sizeof($ext);
        $ext->flags = self::BACKEND_FRAMES; // the guest's progress and reverse frames go to the engine
        $ext->user = null;
        [$ext->connect, $ext->invoke, $ext->close, $ext->release] = $callbacks;
        $backend = $this->backend(self::BACKEND_EXTENSION_CONTEXT, $ext);
        $host = new Host($this, self::encode($descriptor), $backend, $verify, $authorize, null, [$source, $ext, $callbacks]);
        $source->bind($this->ffi, $host);
        return $host;
    }

    /**
     * The directory digest of a tree on disk, as the engine computes it: 64 lowercase hexadecimal
     * digits, what a manifest records as a tree artifact's sha256.
     */
    public function directoryDigest(string $directory): string
    {
        $keep = [];
        $out = $this->ffi->new('uint8_t[32]');
        $status = $this->ffi->ext_pledge_directory_digest($this->cString($directory, $keep), $out);
        if ($status !== 0) {
            throw HostError::of($status, 'directory digest');
        }
        return bin2hex(\FFI::string($out, 32));
    }

    private function backend(int $kind, \FFI\CData $config): \FFI\CData
    {
        $backend = $this->ffi->new('ext_pledge_backend_options');
        $backend->struct_size = \FFI::sizeof($backend);
        $backend->kind = $kind;
        $backend->config = \FFI::addr($config);
        $backend->config_size = \FFI::sizeof($config);
        return $backend; // $config stays alive in the caller until the host has copied it
    }

    /** A NUL-terminated copy of $s, kept alive by $keep. */
    private function cString(string $s, array &$keep): \FFI\CData
    {
        if (str_contains($s, "\0")) {
            throw new \InvalidArgumentException('a string passed to the engine may not contain NUL');
        }
        $c = $this->ffi->new('char[' . (\strlen($s) + 1) . ']');
        \FFI::memcpy($c, $s, \strlen($s));
        $keep[] = $c;
        return $this->ffi->cast('char *', $c);
    }

    /**
     * @param list<string> $items
     * @return array{0: ?\FFI\CData, 1: int}
     */
    private function cStrings(array $items, array &$keep): array
    {
        $items = array_values($items);
        if ($items === []) {
            return [null, 0];
        }
        $array = $this->ffi->new('const char *[' . \count($items) . ']');
        foreach ($items as $i => $item) {
            $array[$i] = $this->cString((string) $item, $keep);
        }
        $keep[] = $array;
        return [$this->ffi->cast('const char *const *', $array), \count($items)];
    }

    /** @param array<mixed>|\stdClass|string $value */
    private static function encode(array|\stdClass|string $value): string
    {
        return \is_string($value) ? $value : Json::encode($value);
    }
}
