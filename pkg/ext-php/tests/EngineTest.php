<?php

declare(strict_types=1);

namespace EXT\IO\Tests;

use EXT\IO\Engine\EngineError;
use EXT\IO\Engine\Library;
use EXT\IO\Guest\Json;

/**
 * EXT\IO\Engine on lib/ledger and lib/agenda: the cases every language's binding runs
 * (lib/<library>/testdata/binding/v1/cases.json). scripts/library-cases.sh builds both and runs it.
 */
final class EngineTest extends TestCase
{
    private function library(string $name): ?Library
    {
        $why = !\extension_loaded('ffi') ? 'the FFI extension is not loaded'
            : ((string) getenv(strtoupper($name) . '_LIBRARY') === '' ? "no library for $name" : null);
        if ($why !== null) {
            self::assertTrue((string) getenv('EXT_LIBRARY_REQUIRED') === '', $why);
            fwrite(STDERR, "skip EngineTest: $why\n");
            return null;
        }
        return new Library($name);
    }

    private static function matches(mixed $want, mixed $got): bool
    {
        if ($want instanceof \stdClass) {
            $members = (array) $want;
            if (!$got instanceof \stdClass || ($members === [] && (array) $got !== [])) {
                return false;
            }
            foreach ($members as $name => $value) {
                if (!property_exists($got, (string) $name) || !self::matches($value, $got->{$name})) {
                    return false;
                }
            }
            return true;
        }
        if (\is_array($want)) {
            if (!\is_array($got) || \count($got) !== \count($want)) {
                return false;
            }
            foreach ($want as $i => $value) {
                if (!self::matches($value, $got[$i])) {
                    return false;
                }
            }
            return true;
        }
        return \is_int($want) || \is_float($want) ? (\is_int($got) || \is_float($got)) && $want == $got : $want === $got;
    }

    private function runCases(string $name): void
    {
        $library = $this->library($name);
        if ($library === null) {
            return;
        }
        $file = __DIR__ . '/../../../lib/' . substr($name, 4) . '/testdata/binding/v1/cases.json';
        foreach (Json::decode((string) file_get_contents($file))->cases as $case) {
            $objects = [];
            $directory = sys_get_temp_dir() . '/ext-php-' . bin2hex(random_bytes(8));
            mkdir($directory);
            foreach ($case->steps as $step) {
                $input = (array) ($step->input ?? []);
                foreach ($step->objects ?? [] as $member => $object) {
                    $input[$member] = $objects[$object];
                }
                foreach ($step->paths ?? [] as $member => $path) {
                    $input[$member] = "$directory/$path";
                }
                $got = null;
                $code = null;
                try {
                    if (isset($step->open)) {
                        $objects[$step->as] = $library->open($step->open, $input);
                    } elseif (isset($step->close)) {
                        $objects[$step->close]->close();
                    } else {
                        $got = (isset($step->on) ? $objects[$step->on] : $library)->call($step->call, $input);
                    }
                } catch (EngineError $e) {
                    $code = $e->status;
                }
                $what = "$case->name: " . Json::encode($step) . ' got ' . ($code ?? Json::encode($got));
                self::assertTrue($code === ($step->code ?? null), $what);
                self::assertTrue($code !== null || !property_exists($step, 'expect') || self::matches($step->expect, $got), $what);
            }
            array_map(unlink(...), glob("$directory/*/{,.}[!.]*", GLOB_BRACE) ?: []);
            array_map(rmdir(...), glob("$directory/*") ?: []);
            rmdir($directory);
        }
    }

    public function testWithoutTheFfiExtensionItSaysSo(): void
    {
        if (\extension_loaded('ffi')) {
            return;
        }
        foreach ([static fn () => new Library('ext_ledger'), static fn () => new \EXT\IO\Host\Engine()] as $open) {
            try {
                $open();
                self::assertTrue(false, 'it opened without the FFI extension');
            } catch (\RuntimeException $e) {
                self::assertTrue($e->getMessage() === 'the FFI extension is not loaded', $e->getMessage());
            }
        }
    }

    public function testTheLedgerCases(): void
    {
        $this->runCases('ext_ledger');
    }

    public function testTheAgendaCases(): void
    {
        $this->runCases('ext_agenda');
    }

    public function testAnObjectLeftBehindIsClosedAfterThoseBuiltOnIt(): void
    {
        $ledger = $this->library('ext_ledger');
        if ($ledger === null) {
            return;
        }
        $store = $ledger->open('store', ['backend' => 'memory']);
        $handle = $store->handle();
        $watch = $ledger->open('watch', ['store' => $store, 'buffer' => 8]);
        unset($store);
        self::assertTrue($ledger->run($handle, 'changes', ['limit' => 1]) === [], 'the watch keeps its store');
        unset($watch);
        try {
            $ledger->run($handle, 'changes', ['limit' => 1]);
            self::assertTrue(false, 'the store is still open');
        } catch (EngineError $e) {
            self::assertTrue($e->status === 'not_found', $e->getMessage());
        }
    }
}
