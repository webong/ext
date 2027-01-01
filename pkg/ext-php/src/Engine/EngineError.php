<?php

declare(strict_types=1);

namespace EXT\IO\Engine;

/** A library refused or failed: $status is its code by name ("invalid", "not_found" ...). */
final class EngineError extends \RuntimeException
{
    public function __construct(public readonly string $status, string $action)
    {
        parent::__construct("$action: $status");
    }
}
