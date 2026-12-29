<?php

declare(strict_types=1);

namespace EXT\IO\Tests;

use EXT\IO\Host\Engine;
use EXT\IO\Host\HostError;
use EXT\IO\Host\Source;
use EXT\IO\Guest\Json;
use EXT\IO\Guest\RemoteError;

/**
 * php-source guests (docs/adr-source-guests.md): Engine::source() includes a tree of PHP source in
 * this process, held to the tree's digest.
 *
 * It needs the FFI extension and the engine's shared library (EXT_HOST_LIBRARY). It runs every case
 * of lib/pledge/testdata/v1/host-cases.json on tests/testdata/source_guest, then what a source
 * guest adds: the digest, the tree's bounds and links, the stream wrapper, one include per tree, and
 * the refusal of a tree that would redeclare what this process has. Without them the tests pass
 * without running, after saying so, or fail when EXT_HOST_REQUIRED=1.
 */
final class SourceTest extends TestCase
{
    private const FIXTURES = __DIR__ . '/../../../lib/pledge/testdata/v1';
    private const TREE = __DIR__ . '/testdata/source_guest';

    private const PROBE = <<<'PHP'
        <?php
        use EXT\IO\Guest\Guest;
        %s
        return new Guest([
            'apiVersion' => 'ext.io.pc/v1',
            'identity' => ['id' => 'ext/conformance', 'revision' => 'fixture-1'],
            'contracts' => [['name' => 'ext.conformance', 'version' => 'v1', 'operations' => [
                ['name' => 'echo'], ['name' => 'wait'], ['name' => 'private-error'], ['name' => 'public-error']]]],
        ], static fn (string $c, string $o, mixed $payload): mixed => probe_%s($payload));
        PHP;

    private static ?Engine $engine = null;
    private static bool $told = false;
    /** @var list<string> */
    private array $roots = [];

    private static function fixture(string $name): mixed
    {
        return Json::decode((string) file_get_contents(self::FIXTURES . '/' . $name));
    }

    private static function engine(): ?Engine
    {
        $why = !\extension_loaded('ffi') ? 'the FFI extension is not loaded'
            : ((string) getenv('EXT_HOST_LIBRARY') === '' ? 'set EXT_HOST_LIBRARY, or run scripts/host-cases.sh' : null);
        if ($why !== null) {
            if (getenv('EXT_HOST_REQUIRED') === '1') {
                self::fail($why);
            }
            if (!self::$told) {
                fwrite(STDERR, "skip SourceTest: $why\n");
                self::$told = true;
            }
            return null;
        }
        return self::$engine ??= new Engine();
    }

    public function tearDown(): void
    {
        foreach ($this->roots as $root) {
            self::remove($root);
        }
        $this->roots = [];
    }

    private static function remove(string $path): void
    {
        if (is_dir($path) && !is_link($path)) {
            foreach (scandir($path) ?: [] as $name) {
                if ($name !== '.' && $name !== '..') {
                    self::remove($path . '/' . $name);
                }
            }
            rmdir($path);
        } else {
            unlink($path);
        }
    }

    /** @param array<string, string> $files */
    private function tree(array $files): string
    {
        $root = sys_get_temp_dir() . \DIRECTORY_SEPARATOR . 'ext-php-source-' . bin2hex(random_bytes(6));
        mkdir($root);
        $this->roots[] = $root;
        foreach ($files as $path => $text) {
            $full = $root . '/' . $path;
            if (!is_dir(\dirname($full))) {
                mkdir(\dirname($full), 0777, true);
            }
            file_put_contents($full, $text);
        }
        return $root;
    }

    /** A tree whose echo answers probe_<tag>($payload), a function its init.php defines with $body. */
    private function probe(string $body, array $extra = []): array
    {
        $tag = bin2hex(random_bytes(4));
        $code = sprintf(self::PROBE, "function probe_$tag(mixed \$payload): mixed { $body }", $tag);
        return [$this->tree(['init.php' => $code] + $extra), $tag];
    }

    /** @return array{0: ?\EXT\IO\Host\Host, 1: string} */
    private function start(Engine $engine, string $root, ?string $digest = null, int $maxBytes = Source::MAX_SOURCE_BYTES, int $maxFiles = Source::MAX_SOURCE_FILES): array
    {
        $h = $engine->source(self::fixture('descriptor.json'), $root, $digest ?? $engine->directoryDigest($root),
            maxSourceBytes: $maxBytes, maxSourceFiles: $maxFiles);
        try {
            $h->start(5.0);
            return [$h, 'ok'];
        } catch (HostError $e) {
            $h->destroy();
            return [null, $e->status];
        }
    }

    private static function echo(\EXT\IO\Host\Host $h, mixed $payload = null): mixed
    {
        return $h->call(['name' => 'ext.conformance', 'version' => 'v1'], 'echo', $payload ?? new \stdClass());
    }

    public function testHostCases(): void
    {
        $engine = self::engine();
        if ($engine === null) {
            return;
        }
        $spec = self::fixture('host-cases.json');
        $descriptor = self::fixture($spec->descriptor);
        $digest = $engine->directoryDigest(self::TREE);
        foreach ($spec->cases as $case) {
            $d = Json::decode(Json::encode($descriptor));
            if (isset($case->revision)) {
                $d->identity->revision = $case->revision;
            }
            $verify = ($case->verify ?? null) === 'deny' ? static fn () => false : null;
            $authorize = ($case->authorize ?? null) === 'deny' ? static fn () => false : null;
            $h = $engine->source($d, self::TREE, $digest, $verify, $authorize);
            try {
                try {
                    $h->start(5.0);
                    $got = 'ok';
                } catch (HostError $e) {
                    $got = $e->status;
                }
                self::assertSame($case->start ?? 'ok', $got, "{$case->name}: start");
                if ($got !== 'ok') {
                    continue;
                }
                foreach ($case->steps ?? [] as $i => $step) {
                    if (isset($step->close)) {
                        $h->close();
                    } elseif (isset($step->state)) {
                        self::assertSame($step->state, $h->state(), "{$case->name}: step $i");
                    } else {
                        self::runCall($h, $spec->contract, "{$case->name}: step $i ({$step->call})", $step);
                    }
                }
            } finally {
                $h->destroy();
            }
        }
    }

    private static function runCall(\EXT\IO\Host\Host $h, \stdClass $contract, string $where, \stdClass $step): void
    {
        $outcome = 'result';
        $value = null;
        try {
            $value = $h->call($contract, $step->call, $step->payload ?? null, ($step->timeoutMs ?? 3000) / 1000.0);
        } catch (RemoteError $e) {
            [$outcome, $value] = ['error', $e];
        } catch (HostError $e) {
            [$outcome, $value] = ['status', $e->status];
        }
        if (isset($step->fails)) {
            self::assertTrue($outcome !== 'result', "$where succeeded with " . self::show($value));
        } elseif (property_exists($step, 'result')) {
            self::assertSame('result', $outcome, "$where: " . self::show($outcome === 'error' ? $value->getMessage() : $value));
            self::assertJson($step->result, $value, $where);
        } elseif (isset($step->error)) {
            self::assertSame('error', $outcome, "$where: " . self::show($value));
            self::assertSame($step->error->code, $value->getCode(), $where);
            self::assertSame($step->error->message, $value->getMessage(), $where);
            self::assertSame($step->error->retryAfterMilliseconds ?? 0, $value->retryAfterMs ?? 0, $where);
        } else {
            self::assertSame('status', $outcome, "$where: " . self::show($value));
            $allowed = \is_array($step->status) ? $step->status : [$step->status];
            self::assertTrue(\in_array($value, $allowed, true), "$where: status $value, want " . self::show($step->status));
        }
    }

    public function testTheDigestIsTheEngines(): void
    {
        $engine = self::engine();
        if ($engine === null) {
            return;
        }
        $digest = $engine->directoryDigest(self::TREE);
        self::assertSame(1, preg_match('/^[0-9a-f]{64}$/', $digest), $digest);
        self::assertSame($digest, Source::directoryDigest(Source::readTree(self::TREE)));
    }

    public function testATreeThatIsNotItsDigestDoesNotStart(): void
    {
        $engine = self::engine();
        if ($engine === null) {
            return;
        }
        $digest = $engine->directoryDigest(self::TREE);
        $other = ($digest[0] === '0' ? '1' : '0') . substr($digest, 1);
        self::assertSame('mismatch', $this->start($engine, self::TREE, $other)[1]);
    }

    public function testTheTreeIsReadWhenTheHostStarts(): void
    {
        $engine = self::engine();
        if ($engine === null) {
            return;
        }
        [$root] = $this->probe('return 1;');
        $h = $engine->source(self::fixture('descriptor.json'), $root, $engine->directoryDigest($root));
        file_put_contents($root . '/init.php', "\n// changed\n", FILE_APPEND);
        try {
            $e = self::assertThrows(HostError::class, static fn () => $h->start(5.0));
            self::assertSame('mismatch', $e->status);
        } finally {
            $h->destroy();
        }
    }

    public function testTheArgumentsAreChecked(): void
    {
        $engine = self::engine();
        if ($engine === null) {
            return;
        }
        $d = self::fixture('descriptor.json');
        $digest = $engine->directoryDigest(self::TREE);
        self::assertThrows(\InvalidArgumentException::class, static fn () => $engine->source($d, 'relative/tree', $digest));
        self::assertThrows(\InvalidArgumentException::class, static fn () => $engine->source($d, self::TREE, 'abc'));
        self::assertThrows(\InvalidArgumentException::class, static fn () => $engine->source($d, self::TREE, strtoupper($digest)));
    }

    public function testATreeWithoutAGuestDoesNotStart(): void
    {
        $engine = self::engine();
        if ($engine === null) {
            return;
        }
        self::assertSame('invalid', $this->start($engine, $this->tree(['main.php' => '<?php return 1;']))[1]);
        self::assertSame('invalid', $this->start($engine, $this->tree(['init.php' => '<?php return 1;']))[1]);
        self::assertSame('invalid', $this->start($engine, $this->tree(['init.php' => '<?php throw new RuntimeException("broken");']))[1]);
        self::assertSame('invalid', $this->start($engine, $this->tree(['init.php' => '<?php this is not PHP']))[1]);
    }

    public function testTheTreeIsBounded(): void
    {
        $engine = self::engine();
        if ($engine === null) {
            return;
        }
        [$root] = $this->probe('return 1;', ['data.txt' => str_repeat('-', 4096)]);
        self::assertSame('invalid', $this->start($engine, $root, null, 4096)[1]);
        self::assertSame('invalid', $this->start($engine, $root, null, Source::MAX_SOURCE_BYTES, 1)[1]);
        [$h, $status] = $this->start($engine, $root);
        self::assertSame('ok', $status);
        $h->destroy();
    }

    public function testLinksInTheTreeAreRefused(): void
    {
        $engine = self::engine();
        if ($engine === null || \PHP_OS_FAMILY === 'Windows') {
            return;
        }
        [$root] = $this->probe('return 1;');
        $digest = $engine->directoryDigest($root);
        symlink('init.php', $root . '/link.php');
        self::assertSame('invalid', $this->start($engine, $root, $digest)[1]);
    }

    public function testFilesComeFromTheTree(): void
    {
        $engine = self::engine();
        if ($engine === null) {
            return;
        }
        $tag = bin2hex(random_bytes(4));
        [$root, $probe] = $this->probe(
            "return ['value' => \\ExtSourceTest$tag\\Lib::value(), 'dir' => str_starts_with(__DIR__, 'ext-source://')];",
            ['lib/Lib.php' => "<?php namespace ExtSourceTest$tag; final class Lib { public static function value(): string { return require __DIR__ . '/../data/value.php'; } }",
             'data/value.php' => "<?php return 'from the tree';"],
        );
        $init = (string) file_get_contents($root . '/init.php');
        file_put_contents($root . '/init.php', preg_replace('/^<\?php/', "<?php require __DIR__ . '/lib/Lib.php';", $init));
        [$h, $status] = $this->start($engine, $root);
        self::assertSame('ok', $status);
        try {
            self::assertJson(['value' => 'from the tree', 'dir' => true], self::echo($h));
        } finally {
            $h->destroy();
        }
    }

    public function testATreeIsIncludedOncePerProcess(): void
    {
        $engine = self::engine();
        if ($engine === null) {
            return;
        }
        [$root, $tag] = $this->probe('static $n = 0; return ++$n;');
        [$a] = $this->start($engine, $root);
        [$b] = $this->start($engine, $root);
        try {
            self::assertSame(1, self::echo($a));
            self::assertSame(2, self::echo($b));
        } finally {
            $a->destroy();
            $b->destroy();
        }
    }

    public function testATreeThatWouldRedeclareIsRefused(): void
    {
        $engine = self::engine();
        if ($engine === null) {
            return;
        }
        $tag = bin2hex(random_bytes(4));
        $class = "<?php namespace ExtSourceClash$tag; final class Shared { }";
        [$first] = $this->probe('return 1;', ['Shared.php' => $class]);
        [$a, $status] = $this->start($engine, $first);
        self::assertSame('ok', $status);
        [$second] = $this->probe('return 2;', ['Shared.php' => $class . ' // another tree']);
        self::assertSame('invalid', $this->start($engine, $second)[1], 'a class another tree declares');
        self::assertSame('invalid', $this->start($engine, $this->tree(['init.php' => '<?php final class Exception {} return 1;']))[1],
            'a class this process has');
        self::assertSame('invalid', $this->start($engine, $this->tree(['init.php' => '<?php function strlen() {} return 1;']))[1],
            'a function this process has');
        $a->destroy();
    }

    public function testDeclarationsAreFound(): void
    {
        $names = Source::declarations(<<<'PHP'
            <?php
            namespace A\B {
            const ONE = 1;
            interface I {}
            abstract class C implements I { const TWO = 2; public function method() { return function () {}; } }
            function f() { $x = new class {}; return C::class; }
            }
            namespace D { trait T {} function &g() {} }
            PHP);
        sort($names);
        self::assertSame(['class:a\b\c', 'class:a\b\i', 'class:d\t', 'const:A\B\ONE', 'function:a\b\f', 'function:d\g'], $names);
    }

    public function testAGuestWatchesItsOwnDeadline(): void
    {
        $engine = self::engine();
        if ($engine === null) {
            return;
        }
        [$h] = $this->start($engine, self::TREE);
        try {
            self::assertThrows(\Throwable::class,
                static fn () => $h->call(['name' => 'ext.conformance', 'version' => 'v1'], 'wait', null, 0.1));
        } finally {
            $h->destroy();
        }
    }
}
