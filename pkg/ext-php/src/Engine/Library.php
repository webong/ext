<?php

declare(strict_types=1);

namespace EXT\IO\Engine;

use EXT\IO\Guest\Json;

/**
 * One of the engine's C libraries (ext_ledger, ext_agenda and any that follows) through the one
 * interface they all have: a library opens objects, runs operations with JSON in and out, and
 * describes itself. It needs the FFI extension.
 *
 *     $ledger = new Library('ext_ledger');   // EXT_LEDGER_LIBRARY, or libext_ledger on the loader path
 *     $store = $ledger->open('store', ['backend' => 'file', 'path' => '/var/lib/app/graph']);
 *     $store->call('register', ['schema' => ['namespace' => 'app.jobs', 'version' => '1']]);
 *
 * What a library can do, and what each operation takes and returns, is $description (its
 * interface.json); nothing here knows one library from another. A JSON object is a \stdClass in a
 * result, and an associative array or an object in an input: (object) [] is an empty one. To run
 * addons use EXT\IO\Host, which serves their callbacks as well.
 */
final class Library
{
    private const DECLARATIONS = <<<'C'
        uint32_t %1$s_abi_version(void);
        int32_t %1$s_open(const char *config, size_t len, uint64_t *handle);
        int32_t %1$s_call(uint64_t handle, const char *op, const char *input, size_t len, char **out, size_t *out_len);
        int32_t %1$s_close(uint64_t handle);
        void %1$s_free(void *p);
        const char *%1$s_code_name(int32_t code);
        C;

    /** The library's own description: its objects, their operations, and what each takes. */
    public readonly \stdClass $description;
    private readonly \FFI $ffi;

    /**
     * Loads the library by its prefix from the shared library at $path. \FFI\Exception when it
     * cannot be loaded, \RuntimeException without the FFI extension; EngineError "unsupported" when
     * it is another library or another version of the interface.
     */
    public function __construct(public readonly string $name, ?string $path = null)
    {
        if (preg_match('/\A[a-z][a-z0-9_]*\z/', $name) !== 1) {
            throw new \InvalidArgumentException("\"$name\" is not a library's prefix");
        }
        if (!\extension_loaded('ffi')) {
            throw new \RuntimeException('the FFI extension is not loaded'); // \FFI\Exception comes with the extension
        }
        $path ??= (string) getenv(strtoupper($name) . '_LIBRARY');
        if ($path === '') {
            $path = match (PHP_OS_FAMILY) {
                'Windows' => "$name.dll",
                'Darwin' => "lib$name.dylib",
                default => "lib$name.so",
            };
        }
        $this->ffi = \FFI::cdef(sprintf(self::DECLARATIONS, $name), $path);
        $this->description = $this->run(0, 'describe', []);
        if (Json::get($this->description, 'library') !== $name
            || Json::get($this->description, 'abi_version') !== $this->ffi->{$name . '_abi_version'}()) {
            throw new EngineError('unsupported', $name);
        }
    }

    /**
     * Runs one of the library's own operations and returns its result.
     *
     * @param array<string, mixed> $input
     */
    public function call(string $operation, array $input = []): mixed
    {
        return $this->run(0, $operation, $input);
    }

    /**
     * Opens an object of $kind. A LibraryObject as a value stands for its handle, and is kept open
     * while the new object is.
     *
     * @param array<string, mixed> $config
     */
    public function open(string $kind, array $config = []): LibraryObject
    {
        $keep = array_filter($config, static fn (mixed $value): bool => $value instanceof LibraryObject);
        foreach ($keep as $name => $object) {
            $config[$name] = $object->handle();
        }
        $config['object'] = $kind;
        $data = Json::encode((object) $config);
        $handle = $this->ffi->new('uint64_t');
        $this->check($this->ffi->{$this->name . '_open'}($data, \strlen($data), \FFI::addr($handle)), "open $kind");
        return new LibraryObject($this, $kind, $handle->cdata, array_values($keep));
    }

    /**
     * @internal
     * @param array<string, mixed> $input
     */
    public function run(int $handle, string $operation, array $input): mixed
    {
        $data = Json::encode((object) $input);
        $out = $this->ffi->new('char *');
        $size = $this->ffi->new('size_t');
        $status = $this->ffi->{$this->name . '_call'}($handle, $operation, $data, \strlen($data), \FFI::addr($out), \FFI::addr($size));
        try {
            $this->check($status, $operation);
            return \FFI::isNull($out) ? null : Json::decode(\FFI::string($out, $size->cdata));
        } finally {
            $this->ffi->{$this->name . '_free'}($out);
        }
    }

    /** @internal */
    public function release(int $handle, string $kind): void
    {
        $this->check($this->ffi->{$this->name . '_close'}($handle), "close $kind");
    }

    private function check(int $status, string $action): void
    {
        if ($status !== 0) {
            $name = $this->ffi->{$this->name . '_code_name'}($status);
            throw new EngineError(\is_string($name) && $name !== '' ? $name : 'unknown', "$this->name $action");
        }
    }
}
