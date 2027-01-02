<?php

declare(strict_types=1);

namespace EXT\IO\Tests;

use EXT\IO\Guest\EventStream;
use EXT\IO\Guest\EventStreams;
use EXT\IO\Guest\Json;
use EXT\IO\Guest\RemoteError;
use EXT\IO\Guest\StreamClosed;
use EXT\IO\Guest\StreamEmpty;
use EXT\IO\Guest\StreamFull;
use EXT\IO\Guest\StreamStopped;

/**
 * The guest's event streams: the shared cases every implementation runs
 * (lib/pledge/testdata/v1/stream-cases.json), and work that waits in its fiber. This guest sends no
 * signals, so the cases' "ready" steps, which count them, are passed over.
 */
final class EventStreamsTest extends TestCase
{
    private const CASES = __DIR__ . '/../../../lib/pledge/testdata/v1/stream-cases.json';

    public function testSharedCases(): void
    {
        $cases = Json::decode((string) file_get_contents(self::CASES))->cases;
        self::assertTrue($cases !== []);
        foreach ($cases as $case) {
            $this->runCase($case);
        }
    }

    private function runCase(\stdClass $case): void
    {
        $opened = null;
        $options = ['capacity' => 8];
        foreach ((array) ($case->options ?? []) as $name => $value) {
            $options[lcfirst(str_replace('_', '', ucwords($name, '_')))] = $value;
        }
        $streams = new EventStreams(static function () use (&$opened): \Closure {
            $end = (object) ['now' => false, 'error' => null];
            $opened = $end;
            return static function (EventStream $stream) use ($end): void {
                $end->stream = $stream;
                while (!$end->now) {
                    $stream->pause();
                }
                if ($end->error !== null) {
                    throw new RemoteError($end->error->code, $end->error->message);
                }
            };
        }, ...$options);
        $ids = $driven = [];
        foreach ($case->steps as $i => $step) {
            $where = "$case->name, step $i: " . Json::encode($step);
            $to = $driven[$step->stream ?? ''] ?? null;
            if (isset($step->call)) {
                $payload = clone $step->payload;
                if (isset($payload->id, $ids[$payload->id])) {
                    $payload->id = $ids[$payload->id];
                }
                try {
                    $answer = $streams->answer($step->call, $payload, $step->scope ?? 'host');
                } catch (RemoteError $e) {
                    self::assertSame($step->error ?? null, $e->getCode(), $where);
                    continue;
                }
                self::assertFalse(isset($step->error), $where);
                if ($step->call === 'open') {
                    $ids['$' . ($step->as ?? 'id')] = $answer['id'];
                    unset($answer['id']);
                    $list = (new \ReflectionProperty($streams, 'streams'))->getValue($streams);
                    end($list)->run(); // to its first pause
                    $driven[$step->as ?? ''] = $opened;
                }
                self::assertJson($step->response, $answer, $where);
            } elseif (property_exists($step, 'write')) {
                $class = isset($step->full) ? StreamFull::class : (isset($step->closed) ? StreamClosed::class : null);
                if ($class === null) {
                    $to->stream->write($step->write);
                } else {
                    self::assertThrows($class, static fn () => $to->stream->write($step->write), $where);
                }
            } elseif (property_exists($step, 'finish')) {
                [$to->now, $to->error] = [true, $step->finish];
                $to->stream->run();
            } elseif (property_exists($step, 'input')) {
                self::assertJson($step->input, $to->stream->input(), $where);
            } elseif (isset($step->input_empty)) {
                try {
                    $to->stream->input();
                    self::fail("$where: an input");
                } catch (StreamEmpty | StreamStopped | StreamClosed) {
                }
            } elseif (isset($step->stopping)) {
                self::assertSame($step->stopping, $to->stream->stopping(), $where);
            } elseif (!isset($step->ready)) {
                self::fail("an unknown $where");
            }
        }
        $streams->close();
    }

    private static function open(EventStreams $streams, mixed $parameters = null): string
    {
        return $streams->answer('open', (object) ['parameters' => $parameters], 'host')['id'];
    }

    private static function read(EventStreams $streams, string $id, int $after = 0, int $ack = 0, int $limit = 256): array
    {
        return $streams->answer('read', (object) ['id' => $id, 'after' => $after, 'ack' => $ack, 'limit' => $limit, 'wait_ms' => 1000], 'host');
    }

    /** How many items come after $ack, acknowledging only that: a read ends early when the work takes long. */
    private static function readAll(EventStreams $streams, string $id, int $ack): int
    {
        for ($n = 0; ($items = self::read($streams, $id, $ack + $n, $ack)['items']) !== []; $n += \count($items));
        return $n;
    }

    public function testAWriterWaitsForTheHost(): void
    {
        $kept = 0;
        $streams = new EventStreams(static function (int $count) use (&$kept): \Closure {
            return static function (EventStream $stream) use ($count, &$kept): void {
                for ($kept = 1; $kept <= $count; $kept++) {
                    $stream->write($kept);
                }
            };
        }, maxItems: 10);
        $id = self::open($streams, 2000);
        self::assertSame(0, $kept); // nothing runs until the host reads
        $seen = [];
        do {
            $n = \count($seen);
            $batch = self::read($streams, $id, $n, $n, 7);
            array_push($seen, ...array_column($batch['items'], 'value'));
            self::assertTrue(\count($batch['items']) <= 7 && $kept - $n <= 11);
        } while ($batch['state'] === 'running');
        self::assertSame(range(1, 2000), $seen);
        self::assertSame('done', $batch['state']);
        // Without an acknowledgement it stops at what it may keep.
        $id = self::open($streams, 100);
        self::assertSame(10, self::readAll($streams, $id, 0));
        self::assertSame(10, self::readAll($streams, $id, 10));
        $streams->close();
    }

    public function testAStopAndAClose(): void
    {
        $log = [];
        $work = static function (EventStream $stream) use (&$log): void {
            $stream->onStop(static function () use (&$log): void {
                $log[] = 'on stop';
            });
            try {
                $stream->write($stream->input());
                $stream->input();
            } catch (StreamStopped) {
                $stream->write('bye');
                $stream->input();
            } finally {
                $log[] = 'left';
            }
        };
        $streams = new EventStreams(static fn () => $work);
        $id = self::open($streams);
        self::assertSame(['items' => [], 'state' => 'running'], self::read($streams, $id));
        $streams->answer('send', (object) ['id' => $id, 'input' => 1, 'value' => 'x'], 'host');
        self::assertSame([['seq' => 1, 'value' => 'x']], self::read($streams, $id)['items']);
        $streams->answer('stop', (object) ['id' => $id], 'host');
        self::assertSame(['on stop'], $log);
        self::assertSame([['seq' => 2, 'value' => 'bye']], self::read($streams, $id, 1)['items']);
        self::assertSame(['items' => [], 'state' => 'stopped'], self::read($streams, $id, 2));
        self::assertSame(['on stop', 'left'], $log);
        $log = [];
        $id = self::open($streams);
        self::read($streams, $id);
        $streams->answer('close', (object) ['id' => $id], 'host'); // ends work that waits
        self::assertSame(['on stop', 'left'], $log);
        $streams->close();
        self::assertSame('closed', self::assertThrows(RemoteError::class, static fn () => self::open($streams))->getCode());
    }

    public function testWhatTheHostSeesOfAFailure(): void
    {
        foreach (['failed' => new \RuntimeException('password is hunter2'), 'exit_1' => new RemoteError('exit_1', 'it broke')] as $code => $error) {
            $streams = new EventStreams(static fn () => static fn () => throw $error);
            $batch = self::read($streams, self::open($streams));
            self::assertSame(['failed', $code], [$batch['state'], $batch['error']['code']]);
            self::assertFalse(str_contains(Json::encode($batch), 'hunter2'));
        }
    }

    public function testValues(): void
    {
        $bad = 0;
        $deep = 0;
        for ($i = 0; $i < 60; $i++) { // as deep as an answer can carry
            $deep = [$deep];
        }
        $work = static function (EventStream $stream) use (&$bad, $deep): void {
            foreach ([NAN, "\xff", str_repeat('x', 1 << 20), [$deep]] as $value) {
                try {
                    $stream->write($value);
                } catch (\InvalidArgumentException) {
                    $bad++;
                }
            }
            $value = (object) ['text' => "h\u{e9}llo"];
            $stream->write($value);
            $value->text = 'changed';
            $stream->write($deep);
            $stream->pause();
        };
        $streams = new EventStreams(static fn () => $work);
        $items = self::read($streams, self::open($streams))['items'];
        self::assertSame(4, $bad);
        self::assertJson([['seq' => 1, 'value' => ['text' => "h\u{e9}llo"]], ['seq' => 2, 'value' => $deep]], $items);
    }
}
