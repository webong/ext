<?php

declare(strict_types=1);

namespace EXT\IO\Host;

use EXT\IO\Guest\FrameError;
use EXT\IO\Guest\Link;

/**
 * The link of one call of a php-source guest: its progress frames and reverse requests go to the
 * engine (ext_pledge_host_backend_progress and ext_pledge_host_backend_reverse_*), which checks
 * them as it checks a process's, not to a stream. The engine delivers the events and runs a
 * reverse call's hooks on this thread, inside the call.
 *
 * @internal Source::invoke() makes it.
 */
final class EngineLink extends Link
{
    private const PROTOCOL = 16;

    public function __construct(private readonly \FFI $ffi, private readonly \FFI\CData $host)
    {
        parent::__construct(null, null);
    }

    public function write(string $frame): void
    {
        $status = $this->ffi->ext_pledge_host_backend_progress($this->host, $frame, \strlen($frame), null);
        if ($status === self::PROTOCOL) {
            throw $this->violated();
        }
        if ($status !== 0) {
            throw new FrameError('closed', 'the engine refused the frame');
        }
    }

    public function roundTrip(string $data): ?string
    {
        $ticket = $this->ffi->new('ext_pledge_reverse_ticket *');
        $answer = $this->ffi->new('ext_pledge_buffer');
        $status = $this->ffi->ext_pledge_host_backend_reverse_admit($this->host, $data, \strlen($data), \FFI::addr($ticket), \FFI::addr($answer));
        if ($status === 0 && !\FFI::isNull($ticket)) {
            $status = $this->ffi->ext_pledge_host_backend_reverse_run($this->host, $ticket, null, \FFI::addr($answer));
        }
        try {
            if ($status === self::PROTOCOL) {
                throw $this->violated();
            }
            if ($status !== 0 || $answer->data === null) {
                return null;
            }
            return \FFI::string($answer->data, $answer->len);
        } finally {
            if ($answer->data !== null) {
                $this->ffi->ext_pledge_buffer_free(\FFI::addr($answer));
            }
        }
    }
}
