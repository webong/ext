<?php

declare(strict_types=1);

// The reference conformance guest as a php-source guest: the tree EXT\IO\Host\Engine::source()
// includes in the host's process (tests/SourceTest.php). It answers the shared host cases
// (lib/pledge/testdata/v1/host-cases.json) as the Go reference guest does.

require __DIR__ . '/lib/Handler.php';

use EXT\IO\Guest\Guest;
use ExtSourceConformance\Handler;

return new Guest([
    'apiVersion' => 'ext.io.pc/v1',
    'identity' => ['id' => 'ext/conformance', 'revision' => 'fixture-1'],
    'contracts' => [[
        'name' => 'ext.conformance',
        'version' => 'v1',
        'operations' => [['name' => 'echo'], ['name' => 'wait'], ['name' => 'private-error'], ['name' => 'public-error']],
    ]],
], new Handler(), redactErrors: true);
