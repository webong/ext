<?php

declare(strict_types=1);

namespace EXT\IO\Guest;

/** The host closed the stream, or its work has ended: return from the work. */
final class StreamClosed extends \RuntimeException
{
}
