<?php

declare(strict_types=1);

// JSON-line bridge for the shared native peer cases. The controller owns policy.
require_once dirname(__DIR__) . '/autoload.php';

use EXT\IO\Host\Engine;
use EXT\IO\Host\HostError;
use EXT\IO\Guest\Json;

$engine = new Engine(getenv('EXT_PLEDGE_LIBRARY'));
$handles = [];
try {
    while (($line = fgets(STDIN)) !== false) {
        $command = Json::decode($line);
        $name = $command->name;
        $input = (array) ($command->input ?? []);
        try {
            if ($command->method === 'open') {
                if (isset($handles[$name])) {
                    throw HostError::of(18, 'peer open');
                }
                $handles[$name] = $engine->peer($input['mode'], $input['ledger_library'], $input['ledger_path'], $input);
                $result = null;
            } else {
                $peer = $handles[$name] ?? throw HostError::of(10, 'peer lookup');
                $result = match ($command->method) {
                    'start' => $peer->start($input),
                    'status' => $peer->status(),
                    'events' => $peer->events($input['timeout_ms'] ?? 0, $input['max'] ?? 64),
                    'answer' => $peer->answer($input),
                    'stop' => $peer->stop(),
                    'close' => $peer->close(),
                    default => throw HostError::of(1, 'peer driver method'),
                };
                if ($command->method === 'close') {
                    unset($handles[$name]);
                }
            }
            echo Json::encode(['status' => 'ok', 'result' => $result]) . "\n";
        } catch (HostError $error) {
            echo Json::encode(['status' => $error->status, 'diagnostic' => $error->getMessage()]) . "\n";
        }
    }
} finally {
    foreach ($handles as $peer) {
        $peer->close();
    }
}
