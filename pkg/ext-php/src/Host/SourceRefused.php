<?php

declare(strict_types=1);

namespace EXT\IO\Host;

/** @internal A source tree refused, with the engine status connect returns for it. */
final class SourceRefused extends \RuntimeException
{
    public function __construct(public readonly int $status, string $message)
    {
        parent::__construct($message);
    }
}
