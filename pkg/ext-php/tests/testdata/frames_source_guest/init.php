<?php

declare(strict_types=1);

// The frames conformance guest (lib/pledge/testdata/v1/frames-descriptor.json) as a php-source
// guest: the tree EXT\IO\Host\Engine::source() includes in the host's process
// (tests/FramesHostTest.php). It reports progress and calls its host as tests/frames_guest.php
// does over standard input and output.

require __DIR__ . '/lib/Handler.php';

use EXT\IO\Guest\Guest;
use ExtSourceFrames\Handler;

$operations = array_map(static fn (string $name): array => ['name' => $name],
    ['stream', 'flood', 'limits', 'split', 'plain', 'call', 'twice', 'idle', 'collect', 'burst']);
for ($i = 0; $i < 4; $i++) {
    $operations[$i]['progress'] = true;
}
$reverse = array_map(static fn (string $name): array => ['name' => $name],
    ['sign', 'secret', 'empty', 'fail', 'errok', 'errretryok', 'big', 'hold']);
$reverse[0]['surface'] = 'signing';

return new Guest([
    'apiVersion' => 'ext.io.pc/v1',
    'identity' => ['id' => 'ext/frames', 'revision' => 'fixture-1'],
    'contracts' => [['name' => 'ext.frames', 'version' => 'v1', 'operations' => $operations]],
    'reverse' => [['name' => 'host.svc', 'version' => 'v1', 'operations' => $reverse]],
], new Handler(), redactErrors: true);
