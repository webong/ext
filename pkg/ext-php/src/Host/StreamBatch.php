<?php

declare(strict_types=1);

namespace EXT\IO\Host;

use EXT\IO\Guest\RemoteError;

/** What Stream::read() returns. */
final class StreamBatch
{
    /** @internal */
    public function __construct(
        /** @var array<int, mixed> each item's value, by its number */
        public readonly array $items,
        /** "running", "done", "stopped" or "failed"; the last three come with or after the last item. */
        public readonly string $state,
        public readonly ?RemoteError $error,
    ) {
    }
}
