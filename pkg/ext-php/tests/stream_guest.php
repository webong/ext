<?php

declare(strict_types=1);

// tests/testdata/stream_source_guest as a process.

require __DIR__ . '/../autoload.php';

(require __DIR__ . '/testdata/stream_source_guest/init.php')->serve(STDIN, STDOUT);
