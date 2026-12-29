<?php

declare(strict_types=1);

namespace EXT\IO\Guest;

/** The peer violated the framing or envelope rules; the stream is unusable. */
class ProtocolError extends \RuntimeException
{
}
