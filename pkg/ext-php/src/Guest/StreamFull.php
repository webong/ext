<?php

declare(strict_types=1);

namespace EXT\IO\Guest;

/** The stream keeps as many items as it may, and only the work itself can wait for room. */
final class StreamFull extends \RuntimeException
{
}
