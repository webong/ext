<?php

declare(strict_types=1);

namespace EXT\IO\Guest;

/** There is no input, and only the work itself can wait for it. */
final class StreamEmpty extends \RuntimeException
{
}
