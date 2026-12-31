<?php

declare(strict_types=1);

namespace EXT\IO\Tests;

use EXT\IO\Guest\Json;
use EXT\IO\Guest\RemoteError;
use EXT\IO\Host\Engine;
use EXT\IO\Host\Host;
use EXT\IO\Host\HostError;
use EXT\IO\Host\Stream;

/**
 * Event streams through EXT\IO\Host, from a PHP guest as a process and as a source tree in this
 * process. It has the needs of FramesHostTest; scripts/host-cases.sh runs it.
 */
final class StreamHostTest extends TestCase
{
    private const TREE = __DIR__ . '/testdata/stream_source_guest';

    private static ?Engine $engine = null;
    /** @var list<Host> */
    private array $hosts = [];

    public function tearDown(): void
    {
        foreach ($this->hosts as $h) {
            $h->destroy();
        }
        $this->hosts = [];
    }

    /** @param callable(Host): void $case */
    private function each(callable $case): void
    {
        $why = !\extension_loaded('ffi') ? 'the FFI extension is not loaded'
            : ((string) getenv('EXT_HOST_LIBRARY') === '' ? 'set EXT_HOST_LIBRARY, or run scripts/host-cases.sh' : null);
        if ($why !== null) {
            if (getenv('EXT_HOST_REQUIRED') === '1') {
                self::fail($why);
            }
            fwrite(STDERR, "skip StreamHostTest: $why\n");
            return;
        }
        $engine = self::$engine ??= new Engine();
        $descriptor = [
            'apiVersion' => 'ext.io.pc/v1', 'identity' => ['id' => 'example/streams', 'revision' => 'r1'],
            'contracts' => [['name' => 'ext.stream', 'version' => 'v2',
                'operations' => array_map(static fn (string $n): array => ['name' => $n], ['open', 'read', 'send', 'stop', 'close'])]],
        ];
        $tree = (string) realpath(self::TREE);
        $allow = static fn (): bool => true;
        foreach ([
            $engine->process($descriptor, PHP_BINARY, [__DIR__ . '/stream_guest.php'], verify: $allow, authorize: $allow),
            $engine->source($descriptor, $tree, $engine->directoryDigest($tree), $allow, $allow),
        ] as $h) {
            $this->hosts[] = $h;
            $h->start(10.0);
            $case($h);
            $h->destroy();
        }
    }

    private static function open(Host $h, int $count): Stream
    {
        return $h->openStream(['count' => $count]);
    }

    private static function refused(string $status, callable $f): void
    {
        self::assertSame($status, self::assertThrows(HostError::class, $f)->status);
    }

    public function testAStream(): void
    {
        $this->each(function (Host $h): void {
            $stream = self::open($h, 500);
            $seen = [];
            while (\count($seen) < 500) {
                $batch = $stream->read(10.0);
                self::assertTrue($batch->items !== []);
                $seen += $batch->items;
                $stream->ack(array_key_last($batch->items));
            }
            self::assertSame(array_combine(range(1, 500), range(1, 500)), $seen);
            $began = hrtime(true);
            $batch = $stream->read(0.3);
            self::assertSame([[], 'running', null], [$batch->items, $batch->state, $batch->error]);
            self::assertTrue(hrtime(true) - $began >= 250_000_000, 'the read did not wait');
            $stream->send(['hello' => 1]);
            self::assertJson([501 => ['hello' => 1]], $stream->read(10.0)->items);
            // Leave it, and read on from the item before.
            $at = $stream->position();
            self::assertSame(['process', 501, 1], [$at->lifetime, $at->after, $at->input]);
            $stream->detach();
            self::refused('closed', static fn () => $stream->read());
            $again = $h->resumeStream($at->id, 500, $at->input);
            self::assertJson([501 => ['hello' => 1]], $again->read(10.0)->items);
            $again->send('more');
            self::assertSame([502 => 'more'], $again->read(10.0)->items);
            $again->stop();
            self::assertSame([503 => 'bye'], iterator_to_array($again));
            self::assertSame('stopped', $again->read()->state);
            self::refused('sequence', static fn () => $again->send('late'));
            $again->close();
            self::refused('not_found', static fn () => $h->resumeStream($at->id, 500, $at->input)->read(10.0));
            self::assertSame('ready', $h->state());
        });
    }

    public function testRefusals(): void
    {
        $this->each(function (Host $h): void {
            self::assertSame('invalid', self::assertThrows(RemoteError::class, static fn () => $h->openStream(['count' => 'many']))->getCode());
            $streams = [];
            for ($i = 0; $i < 4; $i++) {
                $streams[] = self::open($h, 0);
            }
            self::assertSame('busy', self::assertThrows(RemoteError::class, static fn () => self::open($h, 0))->getCode());
            foreach ($streams as $stream) {
                $stream->close();
            }
            $left = self::open($h, 0);
            $left->close();
            $id = self::open($h, 1)->position()->id; // released here with its object
            self::assertSame([1 => 1], ($last = $h->resumeStream($id))->read(10.0)->items);
            $last->close();
            $open = self::open($h, 0);
            $h->close();
            self::refused('closed', static fn () => $open->read());
            $h->destroy();
            self::refused('closed', static fn () => $open->stop());
        });
    }
}
