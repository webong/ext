<?php

declare(strict_types=1);

namespace ExtSourceConformance;

use EXT\IO\Guest\Guest;
use EXT\IO\Guest\RemoteError;

// A file of the tree, required from init.php through the tree's own bytes.
final class Handler
{
    public function __invoke(string $contract, string $operation, mixed $payload): mixed
    {
        if ($operation === 'wait') {
            // A source guest runs on the host's thread: it watches its own deadline.
            usleep((int) ((max(0.0, Guest::currentCall()->remaining()) + 0.05) * 1e6));
        }
        if ($operation === 'private-error') {
            throw new \RuntimeException('secret diagnostic');
        }
        if ($operation === 'public-error') {
            throw new RemoteError('busy', 'try later', 10);
        }
        return $payload;
    }
}
