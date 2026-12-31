<?php

declare(strict_types=1);

// A guest with event streams, as a php-source tree and, run by tests/stream_guest.php, as a process: a
// stream writes the numbers from 1 to count, then echoes its input until it is stopped, and then
// writes "bye".

use EXT\IO\Guest\Capability\Router;
use EXT\IO\Guest\EventStream;
use EXT\IO\Guest\EventStreams;
use EXT\IO\Guest\Guest;
use EXT\IO\Guest\RemoteError;
use EXT\IO\Guest\StreamStopped;

$streams = new EventStreams(static function (mixed $parameters): Closure {
    $count = $parameters instanceof stdClass ? $parameters->count ?? null : null;
    if (!is_int($count)) {
        throw new RemoteError('invalid', 'count is a number');
    }
    return static function (EventStream $stream) use ($count): void {
        for ($i = 1; $i <= $count; $i++) {
            $stream->write($i);
        }
        try {
            while (true) {
                $stream->write($stream->input());
            }
        } catch (StreamStopped) {
            $stream->write('bye');
        }
    };
}, capacity: 4, maxItems: 50, lifetime: 'process');

return new Guest([
    'apiVersion' => 'ext.io.pc/v1',
    'identity' => ['id' => 'example/streams', 'revision' => 'r1'],
    'contracts' => [['name' => 'ext.stream', 'version' => 'v2',
        'operations' => array_map(static fn (string $name): array => ['name' => $name], EventStreams::OPERATIONS)]],
], (new Router())->eventStreams($streams));
