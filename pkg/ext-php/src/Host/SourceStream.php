<?php

declare(strict_types=1);

namespace EXT\IO\Host;

/**
 * The ext-source:// stream wrapper: serves the files of the source trees this process has read,
 * from memory, to include and require. A path is ext-source://<digest>/<path below the tree>, so
 * a guest's __DIR__ . '/lib/handler.php' names the tree's own file and never one on disk.
 *
 * @internal Engine::source() registers it.
 */
final class SourceStream
{
    public const SCHEME = 'ext-source';

    /** @var array<string, array<string, string>> digest => slash path => bytes */
    private static array $trees = [];

    /** @var resource|null set by PHP */
    public $context;

    private string $data = '';
    private int $position = 0;

    /** @param array<string, string> $files */
    public static function add(string $digest, array $files): void
    {
        if (!\in_array(self::SCHEME, stream_get_wrappers(), true)) {
            stream_wrapper_register(self::SCHEME, self::class);
        }
        self::$trees[$digest] ??= $files;
    }

    /** The bytes a URL names, or null. */
    private static function lookup(string $url): ?string
    {
        $prefix = self::SCHEME . '://';
        if (!str_starts_with($url, $prefix)) {
            return null;
        }
        $rest = substr($url, \strlen($prefix));
        $slash = strpos($rest, '/');
        if ($slash === false) {
            return null;
        }
        $files = self::$trees[substr($rest, 0, $slash)] ?? null;
        if ($files === null) {
            return null;
        }
        $parts = [];
        foreach (explode('/', str_replace('\\', '/', substr($rest, $slash + 1))) as $part) {
            if ($part === '' || $part === '.') {
                continue;
            }
            if ($part === '..') {
                if ($parts === []) {
                    return null; // never above the tree
                }
                array_pop($parts);
                continue;
            }
            $parts[] = $part;
        }
        return $files[implode('/', $parts)] ?? null;
    }

    public function stream_open(string $path, string $mode, int $options, ?string &$opened): bool
    {
        if (strpbrk($mode, 'waxc+') !== false) {
            return false; // read-only
        }
        $data = self::lookup($path);
        if ($data === null) {
            return false;
        }
        $this->data = $data;
        $this->position = 0;
        $opened = $path;
        return true;
    }

    public function stream_read(int $count): string
    {
        $chunk = substr($this->data, $this->position, $count);
        $this->position += \strlen($chunk);
        return $chunk;
    }

    public function stream_eof(): bool
    {
        return $this->position >= \strlen($this->data);
    }

    /** @return array<string, int> */
    public function stream_stat(): array
    {
        return self::stat(\strlen($this->data));
    }

    /** @return array<string, int>|false */
    public function url_stat(string $path, int $flags): array|false
    {
        $data = self::lookup($path);
        return $data === null ? false : self::stat(\strlen($data));
    }

    public function stream_set_option(int $option, int $arg1, ?int $arg2): bool
    {
        return false;
    }

    public function stream_close(): void
    {
        $this->data = '';
    }

    /** @return array<string, int> */
    private static function stat(int $size): array
    {
        return ['mode' => 0100444, 'size' => $size, 'nlink' => 1, 'uid' => 0, 'gid' => 0, 'atime' => 0, 'mtime' => 0, 'ctime' => 0];
    }
}
