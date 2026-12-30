<?php

declare(strict_types=1);

namespace EXT\IO\Tests;

use EXT\IO\Guest\Json;
use EXT\IO\Guest\RemoteError;
use EXT\IO\Host\Engine;
use EXT\IO\Host\Host;
use EXT\IO\Host\ReverseCall;

/**
 * Progress events and reverse calls through EXT\IO\Host, on the frames conformance guest
 * (lib/pledge/testdata/v1/frames-descriptor.json) twice: as a process (tests/frames_guest.php) and
 * as a php-source guest (tests/testdata/frames_source_guest). The cases are those of the Go frames
 * suite (pkg/ext-go/engine/plugin/plugintest/frames.go) that a guest which reads inline answers;
 * each runs on both.
 *
 * It needs the FFI extension and the engine's shared library (EXT_HOST_LIBRARY). Without them the
 * tests pass without running, after saying so, or fail when EXT_HOST_REQUIRED=1.
 * scripts/host-cases.sh runs it.
 */
final class FramesHostTest extends TestCase
{
    private const FIXTURES = __DIR__ . '/../../../lib/pledge/testdata/v1';
    private const TREE = __DIR__ . '/testdata/frames_source_guest';
    private const CONTRACT = ['name' => 'ext.frames', 'version' => 'v1'];

    private static ?Engine $engine = null;
    private static bool $told = false;

    /** @var list<Host> */
    private array $hosts = [];
    /** @var list<mixed> the reverse requests authorize saw, and those handle served */
    private array $authorized = [];
    private array $handled = [];

    private static function engine(): ?Engine
    {
        $why = !\extension_loaded('ffi') ? 'the FFI extension is not loaded'
            : ((string) getenv('EXT_HOST_LIBRARY') === '' ? 'set EXT_HOST_LIBRARY, or run scripts/host-cases.sh' : null);
        if ($why !== null) {
            if (getenv('EXT_HOST_REQUIRED') === '1') {
                self::fail($why);
            }
            if (!self::$told) {
                fwrite(STDERR, "skip FramesHostTest: $why\n");
                self::$told = true;
            }
            return null;
        }
        return self::$engine ??= new Engine();
    }

    public function tearDown(): void
    {
        foreach ($this->hosts as $h) {
            $h->destroy();
        }
        $this->hosts = [];
    }

    /**
     * Runs $case on each guest: the process and the source tree.
     *
     * @param callable(Host, string): void $case
     */
    private function each(callable $case, bool $services = true): void
    {
        $engine = self::engine();
        if ($engine === null) {
            return;
        }
        $descriptor = Json::decode((string) file_get_contents(self::FIXTURES . '/frames-descriptor.json'));
        $tree = (string) realpath(self::TREE);
        $make = [
            'process' => static fn (): Host => $engine->process($descriptor, PHP_BINARY, [__DIR__ . '/frames_guest.php']),
            'source' => static fn (): Host => $engine->source($descriptor, $tree, $engine->directoryDigest($tree)),
        ];
        foreach ($make as $kind => $open) {
            $this->authorized = $this->handled = [];
            $h = $this->hosts[] = $open();
            if ($services) {
                $h->serve($this->authorize(...), $this->handle(...), timeout: 5.0, maxPayloadBytes: 64);
            }
            $h->start(5.0);
            $case($h, $kind);
        }
    }

    /** The host side of host.svc v1, as the Go suite serves it. */
    private function authorize(ReverseCall $call): bool
    {
        $this->authorized[] = $call->request;
        return Json::get($call->request, 'operation') !== 'secret';
    }

    private function handle(ReverseCall $call): mixed
    {
        $this->handled[] = $call->request;
        return match (Json::get($call->request, 'operation')) {
            'sign' => 'signed',
            'empty' => null,
            'errok' => throw new RemoteError('policy', 'refused for you', 5),
            'errretryok' => throw new RemoteError('policy', 'x', 31536000000),
            'big' => str_repeat('0123456789', 7),
            default => throw new \RuntimeException('boom'),
        };
    }

    /** @param list<mixed>|null $events */
    private static function run(Host $h, string $op, mixed $payload = null, ?array &$events = null, int $eventsPerSecond = 0, int $bytesPerSecond = 0): mixed
    {
        if (\func_num_args() < 4) {
            return $h->call(self::CONTRACT, $op, $payload, 5.0);
        }
        $events ??= [];
        return $h->call(self::CONTRACT, $op, $payload, 5.0, static function (mixed $event) use (&$events): void {
            $events[] = $event;
        }, $eventsPerSecond, $bytesPerSecond);
    }

    public function testProgressEventsInOrder(): void
    {
        $this->each(static function (Host $h, string $kind): void {
            $events = [];
            self::assertJson(['done' => true], self::run($h, 'stream', null, $events), $kind);
            self::assertJson([
                ['kind' => 'progress', 'completed' => 1, 'total' => 3],
                ['kind' => 'log', 'stream' => 'out', 'text' => 'hello'],
                ['kind' => 'log', 'stream' => 'err', 'text' => 'oops'],
            ], $events, $kind);
            // A call that asks for no events gets the same result.
            self::assertJson(['done' => true], self::run($h, 'stream'), $kind);
            self::assertSame('ready', $h->state(), $kind);
        });
    }

    public function testProgressFloodIsLimitedAndCounted(): void
    {
        $this->each(static function (Host $h, string $kind): void {
            $events = [];
            $out = self::run($h, 'flood', ['count' => 300], $events, 5);
            $delivered = \count(array_filter($events, static fn ($e): bool => Json::get($e, 'text') !== null));
            $reported = array_sum(array_map(static fn ($e): int => (int) (Json::get($e, 'dropped') ?? 0), $events));
            self::assertTrue($delivered >= 10 && $delivered <= 60, "$kind: delivered $delivered");
            self::assertSame(300, $delivered + Json::get($out, 'dropped'), $kind);
            self::assertSame(Json::get($out, 'dropped'), $reported, $kind);
        });
    }

    public function testProgressLimitsReachTheGuest(): void
    {
        $this->each(static function (Host $h, string $kind): void {
            foreach ([
                [0, 0, ['declared' => true, 'events' => 50, 'bytes' => 65536]],
                [7, 900, ['declared' => true, 'events' => 7, 'bytes' => 900]],
                [7, 0, ['declared' => true, 'events' => 7, 'bytes' => 65536]],
            ] as [$events, $bytes, $want]) {
                $seen = [];
                self::assertJson($want, self::run($h, 'limits', null, $seen, $events, $bytes), "$kind $events/$bytes");
            }
        });
    }

    public function testProgressUndeclaredOperation(): void
    {
        $this->each(static function (Host $h, string $kind): void {
            $events = [];
            self::assertJson(['unsupported' => true, 'limits' => false], self::run($h, 'plain', null, $events), $kind);
            self::assertSame([], $events, $kind);
        });
    }

    public function testProgressTextIsSplitOnCharacters(): void
    {
        $this->each(static function (Host $h, string $kind): void {
            $long = str_repeat('a', 2047) . "\u{20ac}" . str_repeat('b', 10) . str_repeat("\u{e9}", 2000);
            $events = [];
            $out = self::run($h, 'split', ['text' => $long], $events);
            self::assertTrue(\count($events) >= 3, $kind);
            self::assertSame($long, implode('', array_map(static fn ($e): string => Json::get($e, 'text'), $events)), $kind);
            foreach ($events as $e) {
                self::assertTrue(\strlen(Json::get($e, 'text')) <= 2048 && Json::get($e, 'stream') === 'out', $kind);
            }
            self::assertSame(\count($events), Json::get($out, 'pieces'), $kind);
        });
    }

    public function testAProgressCallbackThatThrowsIsThrownAfterTheCall(): void
    {
        $this->each(static function (Host $h, string $kind): void {
            self::assertThrows(\LogicException::class, static fn () => $h->call(self::CONTRACT, 'stream', null, 5.0, static function (): void {
                throw new \LogicException('no thanks');
            }), $kind);
            self::assertSame('ready', $h->state(), $kind);
            self::assertJson(['done' => true], self::run($h, 'stream'), $kind);
        });
    }

    public function testReverseAnswers(): void
    {
        $this->each(static function (Host $h, string $kind): void {
            foreach ([
                ['sign', ['n' => 1], ['result' => 'signed']],
                ['empty', null, ['result' => null]],
                ['secret', null, ['error' => ['code' => 'denied', 'message' => 'reverse call refused']]],
                ['fail', null, ['error' => ['code' => 'operation_failed', 'message' => 'host service failed']]],
                ['errok', null, ['error' => ['code' => 'policy', 'message' => 'refused for you', 'retry' => 5]]],
                ['errretryok', null, ['error' => ['code' => 'policy', 'message' => 'x', 'retry' => 31536000000]]],
                ['big', null, ['error' => ['code' => 'too_large', 'message' => 'reverse call refused']]],
            ] as [$op, $payload, $want]) {
                self::assertJson($want, self::run($h, 'call', ['op' => $op, 'payload' => $payload]), "$kind $op");
            }
            self::assertSame('ready', $h->state(), $kind);
        });
    }

    public function testReverseRequestAsTheHostSawIt(): void
    {
        $this->each(function (Host $h, string $kind): void {
            self::run($h, 'call', ['op' => 'sign', 'payload' => ['n' => 1]]);
            $r = $this->handled[\count($this->handled) - 1];
            self::assertJson([['name' => 'host.svc', 'version' => 'v1'], 'sign', 'signing', ['n' => 1]],
                [Json::get($r, 'contract'), Json::get($r, 'operation'), Json::get($r, 'surface'), Json::get($r, 'payload')], $kind);
            self::assertTrue((string) Json::get($r, 'parent') !== '', $kind);
            self::assertTrue((string) Json::get($r, 'deadline') !== '', $kind);
        });
    }

    public function testReverseUndeclaredIsRefusedByTheGuest(): void
    {
        $this->each(function (Host $h, string $kind): void {
            self::assertSame('reverse_undeclared', Json::get(Json::get(self::run($h, 'call', ['op' => 'nothere']), 'error'), 'code'), $kind);
            self::assertSame([], $this->authorized, $kind);
        });
    }

    public function testReverseCallsInSequence(): void
    {
        $this->each(static function (Host $h, string $kind): void {
            self::assertJson(['first' => 'signed', 'second' => 'signed'], self::run($h, 'twice'), $kind);
        });
    }

    public function testReverseWithoutServicesIsUnavailable(): void
    {
        $this->each(static function (Host $h, string $kind): void {
            self::assertSame('reverse_unavailable', Json::get(Json::get(self::run($h, 'call', ['op' => 'sign']), 'error'), 'code'), $kind);
        }, services: false);
    }

    public function testProgressAndReverseInOneSession(): void
    {
        $this->each(static function (Host $h, string $kind): void {
            $events = [];
            self::assertJson(['done' => true], self::run($h, 'stream', null, $events), $kind);
            self::assertJson(['result' => 'signed'], self::run($h, 'call', ['op' => 'sign']), $kind);
            self::assertSame(3, \count($events), $kind);
        });
    }
}
