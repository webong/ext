<?php

declare(strict_types=1);

namespace ExtSourceFrames;

use EXT\IO\Guest;
use EXT\IO\Guest\CallInfo;
use EXT\IO\Guest\FrameError;
use EXT\IO\Guest\Progress;
use EXT\IO\Guest\RemoteError;

// A file of the tree, required from init.php through the tree's own bytes: the handler of
// tests/frames_guest.php.
final class Handler
{
    private const HOST = ['host.svc', 'v1'];

    /** How a reverse call came out, in the shape the suite reads. */
    public static function outcome(callable $call): array
    {
        try {
            return ['result' => $call()];
        } catch (RemoteError $e) {
            $error = ['code' => $e->getCode(), 'message' => $e->getMessage()];
            if ($e->retryAfterMs) {
                $error['retry'] = $e->retryAfterMs;
            }
            return ['error' => $error];
        } catch (FrameError $e) {
            return ['error' => ['other' => \in_array($e->getCode(), ['closed', 'deadline', 'canceled'], true) ? $e->getCode() : 'failed']];
        }
    }

    public static function report(CallInfo $call, Progress $event): ?string
    {
        try {
            return $call->progress($event);
        } catch (FrameError) {
            return null;
        }
    }

    public function __invoke(string $contract, string $operation, mixed $payload): mixed
    {
        $call = Guest\currentCall();
        $payload = $payload instanceof \stdClass ? $payload : new \stdClass();
        switch ($operation) {
            case 'stream':
                self::report($call, Progress::fraction(1, 3));
                self::report($call, Progress::out('hello'));
                self::report($call, Progress::err('oops'));
                return ['done' => true];
            case 'flood':
                $dropped = 0;
                for ($i = 0, $n = $payload->count ?? 300; $i < $n; $i++) {
                    if (self::report($call, Progress::log('x')) === Guest\DROPPED) {
                        $dropped++;
                    }
                }
                return ['dropped' => $dropped];
            case 'limits':
                $limits = $call->progressLimits;
                return [
                    'declared' => $limits !== null,
                    'events' => $limits?->eventsPerSecond ?? 0,
                    'bytes' => $limits?->bytesPerSecond ?? 0,
                ];
            case 'split':
                $pieces = Guest\splitProgressText($payload->text);
                foreach ($pieces as $piece) {
                    self::report($call, Progress::out($piece));
                }
                return ['pieces' => \count($pieces)];
            case 'plain':
                try {
                    $call->progress(Progress::log('never sent'));
                    $unsupported = false;
                } catch (FrameError $e) {
                    $unsupported = $e->getCode() === 'unsupported';
                }
                return ['unsupported' => $unsupported, 'limits' => $call->progressLimits !== null];
            case 'call':
                if ($call->reverse === null) {
                    return ['error' => ['other' => 'unsupported']];
                }
                return self::outcome(static fn () => $call->reverse->call(self::HOST, $payload->op, $payload->payload ?? null));
            case 'twice':
                try {
                    $first = $call->reverse->call(self::HOST, 'sign', 1);
                    $second = $call->reverse->call(self::HOST, 'sign', 2);
                } catch (RemoteError | FrameError $e) {
                    throw new \RuntimeException('a reverse call failed: ' . $e->getMessage());
                }
                return ['first' => $first, 'second' => $second];
            case 'idle':
            case 'collect':
            case 'burst':
                throw new RemoteError('unsupported', 'not supported here');
        }
        throw new \RuntimeException('unknown operation');
    }
}
