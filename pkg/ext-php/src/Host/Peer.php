<?php

declare(strict_types=1);

namespace EXT\IO\Host;

use EXT\IO\Guest\Json;

/** A live peer handle. Drain events and answer their tickets on the PHP thread. */
final class Peer
{
    private readonly \FFI $ffi;
    private ?\FFI\CData $handle = null;

    /** @internal Use Engine::peer(). */
    public function __construct(Engine $engine, array $config)
    {
        $this->ffi = $engine->ffi;
        $encoded = Json::encode(['object' => 'peer'] + $config);
        $handle = $this->ffi->new('uint64_t');
        $status = $this->ffi->ext_pledge_open($encoded, strlen($encoded), \FFI::addr($handle));
        if ($status !== 0) {
            throw HostError::of($status, 'peer open');
        }
        $this->handle = $handle;
    }

    public function start(array $options = []): mixed
    {
        return $this->call('start', $options);
    }

    public function status(): \stdClass
    {
        return $this->call('status');
    }

    public function events(int $timeoutMs = 0, int $max = 64): array
    {
        return $this->call('events', ['timeout_ms' => $timeoutMs, 'max' => $max]);
    }

    /** Supply a ticket and a payload or structured error. A null payload approves a review or renewal. */
    public function answer(array $reply): mixed
    {
        return $this->call('answer', $reply);
    }

    /** Begin graceful shutdown. Wait for the closed state before releasing the handle. */
    public function stop(): mixed
    {
        return $this->call('stop');
    }

    private function call(string $operation, array $input = []): mixed
    {
        if ($this->handle === null) {
            throw HostError::of(5, 'peer ' . $operation);
        }
        $data = Json::encode((object) $input);
        $out = $this->ffi->new('char *');
        $length = $this->ffi->new('size_t');
        $status = $this->ffi->ext_pledge_call(
            $this->handle->cdata, $operation, $data, strlen($data), \FFI::addr($out), \FFI::addr($length),
        );
        try {
            if ($status !== 0) {
                throw HostError::of($status, 'peer ' . $operation);
            }
            return \FFI::isNull($out) ? null : Json::decode(\FFI::string($out, $length->cdata));
        } finally {
            if (!\FFI::isNull($out)) {
                $this->ffi->ext_pledge_free($out);
            }
        }
    }

    public function close(): void
    {
        if ($this->handle === null) {
            return;
        }
        $handle = $this->handle;
        $this->handle = null;
        $status = $this->ffi->ext_pledge_close($handle->cdata);
        if ($status !== 0) {
            throw HostError::of($status, 'peer close');
        }
    }

    private function __clone()
    {
    }

    public function __destruct()
    {
        try {
            $this->close();
        } catch (\Throwable) {
            // Explicit close reports native failures.
        }
    }
}
