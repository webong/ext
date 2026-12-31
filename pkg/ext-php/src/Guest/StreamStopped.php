<?php

declare(strict_types=1);

namespace EXT\IO\Guest;

/** The host asked the work to stop, and no input is left. What the work still writes is read. */
final class StreamStopped extends \RuntimeException
{
}
