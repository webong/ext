<?php

declare(strict_types=1);

namespace EXT\IO\Host;

use EXT\IO\Guest\Guest;
use EXT\IO\Guest\Json;

use const EXT\IO\Guest\API_VERSION;
use const EXT\IO\Guest\MAX_FRAME_BYTES;

/**
 * The extension backend of a php-source host (docs/adr-source-guests.md): a tree of PHP source run
 * in this process.
 *
 * When the host starts, after verify, connect reads the tree once into memory, holds what it read
 * to the artifact's directory digest, and includes the tree's init.php from those bytes, through
 * the ext-source:// stream wrapper (SourceStream); init.php returns the EXT\IO\Guest\Guest the
 * session serves, and its requires of __DIR__ . '/...' read the tree's own bytes.
 *
 * A call reports progress and calls its host as it would over standard input and output: its link
 * (EngineLink) hands the call's progress frames and reverse requests to the engine, which checks
 * them as it checks a process's, and runs a reverse call's hooks on this thread, inside the call.
 *
 * PHP has no boundary inside a process and cannot declare a class twice. A source guest has this
 * process's access, shares its classes, stays loaded until the process ends, and cannot be stopped
 * at its deadline: its handler must watch Guest::currentCall()->remaining(). Before a tree is
 * included, every file in it is scanned for the classes, interfaces, traits, enums, functions and
 * constants it declares, and a tree that would declare one this process already has (from the host
 * or another tree) is refused, rather than let PHP fail later. A tree is included once per process;
 * every host of it shares its Guest.
 *
 * @internal Engine::source() makes it.
 */
final class Source
{
    public const ENTRY = 'init.php';
    public const MAX_SOURCE_BYTES = 16 << 20;
    public const MAX_SOURCE_FILES = 4096;
    private const MAX_DEPTH = 64;

    private const OK = 0;
    private const INVALID = 1;
    private const MISMATCH = 3;
    private const CLOSED = 5;
    private const IO = 7;
    private const PROTOCOL = 16;

    /** @var array<string, Guest> digest => the Guest its init.php returned */
    private static array $guests = [];
    /** @var array<string, string> declared name => the digest of the tree that declares it */
    private static array $claimed = [];
    /** @var array<string, string> digest => why including it failed: it is not included again */
    private static array $failed = [];

    private ?Guest $guest = null;
    private bool $closing = false;
    private bool $broken = false;
    /** Why connect or invoke failed, for a host to report. */
    public ?string $error = null;
    private ?\FFI $ffi = null;
    /** @var \WeakReference<Host>|null the host this backend serves, for the frames of a call */
    private ?\WeakReference $host = null;

    public function __construct(
        private readonly string $directory,
        private readonly string $digest,
        private readonly int $maxBytes,
        private readonly int $maxFiles,
    ) {
    }

    /**
     * The regular files below $root, as slash path => bytes. Links, special files, names with line
     * breaks and trees past the bounds are refused.
     *
     * @return array<string, string>
     */
    public static function readTree(string $root, int $maxBytes = self::MAX_SOURCE_BYTES, int $maxFiles = self::MAX_SOURCE_FILES): array
    {
        $files = [];
        $total = 0;
        self::walk($root, '', 0, $files, $total, $maxBytes, $maxFiles);
        return $files;
    }

    /** @param array<string, string> $files */
    private static function walk(string $dir, string $prefix, int $depth, array &$files, int &$total, int $maxBytes, int $maxFiles): void
    {
        if ($depth > self::MAX_DEPTH) {
            throw new SourceRefused(self::INVALID, 'the tree is nested too deeply');
        }
        $names = @scandir($dir);
        if ($names === false) {
            throw new SourceRefused(self::IO, "cannot read $dir");
        }
        foreach ($names as $name) {
            if ($name === '.' || $name === '..') {
                continue;
            }
            if (strpbrk($name, "\r\n") !== false) {
                throw new SourceRefused(self::INVALID, 'a name in the tree has a line break');
            }
            $full = $dir . \DIRECTORY_SEPARATOR . $name;
            $path = $prefix . $name;
            $stat = @lstat($full);
            if ($stat === false) {
                throw new SourceRefused(self::IO, "cannot stat $path");
            }
            $type = $stat['mode'] & 0170000;
            if ($type === 0040000 && !is_link($full)) {
                self::walk($full, $path . '/', $depth + 1, $files, $total, $maxBytes, $maxFiles);
            } elseif ($type === 0100000 && !is_link($full)) {
                if (\count($files) >= $maxFiles) {
                    throw new SourceRefused(self::INVALID, 'the tree has too many files');
                }
                $data = @file_get_contents($full, false, null, 0, $maxBytes - $total + 1);
                if ($data === false) {
                    throw new SourceRefused(self::IO, "cannot read $path");
                }
                $total += \strlen($data);
                if ($total > $maxBytes) {
                    throw new SourceRefused(self::INVALID, 'the tree is too large');
                }
                $files[$path] = $data;
            } else {
                throw new SourceRefused(self::INVALID, "the tree holds a link or a special file: $path");
            }
        }
    }

    /**
     * The directory digest of a tree read by readTree(): SHA-256 over one line
     * "./<path> <sha256 of the file>" per file, in path order, as lowercase hex.
     *
     * @param array<string, string> $files
     */
    public static function directoryDigest(array $files): string
    {
        $paths = array_keys($files);
        usort($paths, static fn (int|string $a, int|string $b): int => strcmp((string) $a, (string) $b));
        $outer = hash_init('sha256');
        foreach ($paths as $path) {
            hash_update($outer, './' . $path . ' ' . hash('sha256', $files[$path]) . "\n");
        }
        return hash_final($outer);
    }

    /**
     * What a PHP file declares at the level a later declaration would clash with: classes,
     * interfaces, traits and enums (anywhere), and functions and constants outside a class, each
     * with its namespace. Keys are "class:", "function:" (both lower case, as PHP compares them)
     * and "const:".
     *
     * @return list<string>
     */
    public static function declarations(string $code): array
    {
        $tokens = token_get_all($code);
        $names = [];
        $namespace = '';
        $depth = 0;
        $namespaceDepth = 0; // the depth of the namespace's own top level
        $braced = null;      // the depth at which a braced namespace closes
        $classLike = [\T_CLASS, \T_INTERFACE, \T_TRAIT];
        if (\defined('T_ENUM')) {
            $classLike[] = \constant('T_ENUM');
        }
        $qualified = [\T_STRING];
        if (\defined('T_NAME_QUALIFIED')) {
            $qualified[] = \constant('T_NAME_QUALIFIED');
        }
        $n = \count($tokens);
        $next = static function (int $i) use ($tokens, $n): int {
            for ($j = $i + 1; $j < $n; $j++) {
                $t = $tokens[$j];
                if (\is_array($t) && \in_array($t[0], [\T_WHITESPACE, \T_COMMENT, \T_DOC_COMMENT], true)) {
                    continue;
                }
                return $j;
            }
            return $n;
        };
        $previous = null;
        for ($i = 0; $i < $n; $i++) {
            $t = $tokens[$i];
            if (\is_string($t)) {
                if ($t === '{') {
                    $depth++;
                } elseif ($t === '}') {
                    $depth--;
                    if ($braced !== null && $depth === $braced) {
                        $namespace = '';
                        $namespaceDepth = 0;
                        $braced = null;
                    }
                }
                $previous = $t;
                continue;
            }
            [$id] = $t;
            if (\in_array($id, [\T_WHITESPACE, \T_COMMENT, \T_DOC_COMMENT], true)) {
                continue;
            }
            if ($id === \T_CURLY_OPEN || $id === \T_DOLLAR_OPEN_CURLY_BRACES) {
                $depth++;
            } elseif ($id === \T_NAMESPACE) {
                $j = $next($i);
                $name = '';
                if ($j < $n && \is_array($tokens[$j]) && \in_array($tokens[$j][0], $qualified, true)) {
                    $name = $tokens[$j][1];
                    $j = $next($j);
                }
                if ($j < $n && ($tokens[$j] === '{' || $tokens[$j] === ';')) {
                    $namespace = $name === '' ? '' : $name . '\\';
                    if ($tokens[$j] === '{') {
                        $braced = $depth;
                        $namespaceDepth = $depth + 1;
                    } else {
                        $namespaceDepth = $depth;
                    }
                }
            } elseif (\in_array($id, $classLike, true)) {
                $prev = $previous;
                $j = $next($i);
                $anonymous = \is_array($prev) && \in_array($prev[0], [\T_NEW, \T_DOUBLE_COLON], true);
                if (!$anonymous && $j < $n && \is_array($tokens[$j]) && $tokens[$j][0] === \T_STRING) {
                    $names[] = 'class:' . strtolower($namespace . $tokens[$j][1]);
                }
            } elseif ($id === \T_FUNCTION && $depth === $namespaceDepth) {
                $j = $next($i);
                if ($j < $n && ($tokens[$j] === '&' || (\is_array($tokens[$j]) && $tokens[$j][1] === '&'))) {
                    $j = $next($j);
                }
                if ($j < $n && \is_array($tokens[$j]) && $tokens[$j][0] === \T_STRING) {
                    $names[] = 'function:' . strtolower($namespace . $tokens[$j][1]);
                }
            } elseif ($id === \T_CONST && $depth === $namespaceDepth) {
                $j = $next($i);
                if ($j < $n && \is_array($tokens[$j]) && $tokens[$j][0] === \T_STRING) {
                    $names[] = 'const:' . $namespace . $tokens[$j][1];
                }
            }
            $previous = $t;
        }
        return $names;
    }

    private static function declared(string $key): bool
    {
        [$kind, $name] = explode(':', $key, 2);
        return match ($kind) {
            'class' => class_exists($name, false) || interface_exists($name, false) || trait_exists($name, false)
                || (\function_exists('enum_exists') && enum_exists($name, false)),
            'function' => \function_exists($name),
            default => \defined($name),
        };
    }

    /**
     * The Guest of the tree, including it the first time this process sees it.
     *
     * @param array<string, string> $files
     */
    private static function load(string $digest, array $files): Guest
    {
        if (isset(self::$guests[$digest])) {
            return self::$guests[$digest];
        }
        if (isset(self::$failed[$digest])) {
            throw new SourceRefused(self::INVALID, self::$failed[$digest]);
        }
        if (!isset($files[self::ENTRY])) {
            throw new SourceRefused(self::INVALID, 'the tree has no ' . self::ENTRY . ' at its root');
        }
        $names = [];
        foreach ($files as $path => $code) {
            if (str_ends_with((string) $path, '.php')) {
                foreach (self::declarations($code) as $key) {
                    $names[$key] = true;
                }
            }
        }
        foreach (array_keys($names) as $key) {
            if (isset(self::$claimed[$key]) || self::declared($key)) {
                throw new SourceRefused(self::INVALID, "the tree declares $key, which this process already has");
            }
        }
        foreach (array_keys($names) as $key) {
            self::$claimed[$key] = $digest;
        }
        SourceStream::add($digest, $files);
        try {
            $guest = (static fn (string $path): mixed => include $path)(SourceStream::SCHEME . '://' . $digest . '/' . self::ENTRY);
        } catch (\Throwable $e) {
            $guest = null;
            self::$failed[$digest] = 'including the tree failed: ' . $e::class;
        }
        if (!$guest instanceof Guest) {
            self::$failed[$digest] ??= 'the tree\'s ' . self::ENTRY . ' must return an EXT\\IO\\Guest\\Guest';
            throw new SourceRefused(self::INVALID, self::$failed[$digest]);
        }
        return self::$guests[$digest] = $guest;
    }

    /** connect: reads, checks and includes the tree, then answers with the descriptor. */
    public function connect(mixed $user, mixed $options, \FFI\CData $emit, mixed $context): int
    {
        try {
            if ($this->closing) {
                return self::CLOSED;
            }
            $files = self::readTree($this->directory, $this->maxBytes, $this->maxFiles);
            if (self::directoryDigest($files) !== $this->digest) {
                return self::MISMATCH;
            }
            $this->guest = self::load($this->digest, $files);
            $frame = Json::encode($this->guest->handshake());
            return $emit($context, $frame, \strlen($frame));
        } catch (SourceRefused $e) {
            $this->error = $e->getMessage();
            return $e->status;
        } catch (\Throwable $e) {
            $this->error = $e::class . ': ' . $e->getMessage();
            return self::INVALID; // never unwind into the engine
        }
    }

    /** @internal Engine::source(): the host this backend serves. */
    public function bind(\FFI $ffi, Host $host): void
    {
        $this->ffi = $ffi;
        $this->host = \WeakReference::create($host);
    }

    /**
     * invoke: one request envelope in, the Guest's response envelope out. The call's progress
     * frames and reverse requests go to the engine through an EngineLink.
     */
    public function invoke(mixed $user, mixed $request, int $len, mixed $options, \FFI\CData $emit, mixed $context): int
    {
        try {
            if ($this->closing || $this->broken || $this->guest === null) {
                return self::CLOSED;
            }
            $handle = $this->host?->get()?->engineHandle();
            $link = $handle === null || $this->ffi === null ? null : new EngineLink($this->ffi, $handle);
            $response = $this->guest->invoke(Json::decode(\FFI::string($request, $len)), $link);
            if ($link?->failure !== null) {
                $this->error = 'the engine refused a frame';
                $this->broken = true; // the session ends, as serve would end it
                return self::PROTOCOL;
            }
            $frame = Json::encode($response);
            if (\strlen($frame) > MAX_FRAME_BYTES) {
                $frame = Json::encode([
                    'apiVersion' => API_VERSION,
                    'id' => $response['id'],
                    'error' => ['code' => 'response_too_large', 'message' => 'response exceeds the frame limit'],
                ]);
            }
            return $emit($context, $frame, \strlen($frame));
        } catch (\Throwable $e) {
            // An envelope serve would end the stream on; never unwind into the engine.
            $this->error = $e::class . ': ' . $e->getMessage();
            $this->broken = true;
            return self::PROTOCOL;
        }
    }

    /** close: refuses further calls; the call in flight runs to its end, since PHP cannot stop it. */
    public function close(mixed $user): void
    {
        $this->closing = true;
    }

    public function release(mixed $user): void
    {
        $this->guest = null;
    }
}

