<?php

declare(strict_types=1);

namespace EXT\IO\Guest;

/**
 * The work's side of one stream (EventStreams). The work runs in a fiber, on this process's one
 * thread, while the host reads: write(), input() and pause() let the host in, and nothing else does.
 */
final class EventStream
{
    /** What the work waits for, or 'wrote' when it only gave way after an item. */
    private string $waits = '';
    private ?\Fiber $fiber = null;
    /** @var list<array{mixed, int}> what the host has not acknowledged, with sizes */
    private array $items = [];
    private int $itemBytes = 0;
    private int $last = 0;
    /** @var list<array{mixed, int}> */
    private array $inputs = [];
    private int $inputBytes = 0;
    private int $input = 0;
    private string $state = 'running';
    /** @var array<string, mixed>|null */
    private ?array $error = null;
    private bool $stopping = false;
    private bool $closed = false;
    /** @var list<\Closure> */
    private array $stops = [];

    /** @internal EventStreams makes it. */
    public function __construct(
        public readonly string $id,
        /** @internal */
        public readonly string $scope,
        private readonly \Closure $work,
        private readonly int $maxItems,
        private readonly int $maxInputs,
        private readonly int $maxBytes,
    ) {
    }

    /** True once the host stopped or closed the stream. */
    public function stopping(): bool
    {
        return $this->stopping;
    }

    /**
     * Calls $function() once when the host stops or closes the stream (at once if it has), for work
     * that has something else to end, such as a child process.
     */
    public function onStop(callable $function): void
    {
        if ($this->stopping) {
            $function();
        } else {
            $this->stops[] = $function(...);
        }
    }

    /**
     * Adds one item: any JSON value of at most 1 MiB.
     *
     * While the stream keeps as many items as it may, the work waits here for the host to acknowledge
     * some, so it slows to the host's pace. A stopped stream may still be written to. StreamClosed
     * says that nobody will read it: the work should return. Outside the work, in a handler of
     * another operation for instance, a write never waits and throws StreamFull.
     */
    public function write(mixed $value): void
    {
        $entry = self::encoded($value);
        while (true) {
            if ($this->closed || $this->state !== 'running') {
                throw new StreamClosed('the stream is closed');
            }
            if (self::fits($this->items, $this->itemBytes, $entry[1], $this->maxItems, $this->maxBytes)) {
                break;
            }
            if (!$this->inWork()) {
                throw new StreamFull("the host has not acknowledged the stream's items");
            }
            $this->wait('room');
        }
        $this->items[] = $entry;
        $this->itemBytes += $entry[1];
        $this->last++;
        if ($this->inWork()) {
            $this->wait('wrote');
        }
    }

    /**
     * Takes the next value the host sent, waiting for one. Throws StreamStopped when none is left and
     * the host asked the work to stop, and StreamClosed after a close. Outside the work it never waits
     * and throws StreamEmpty.
     */
    public function input(): mixed
    {
        while (true) {
            if ($this->closed) {
                throw new StreamClosed('the stream is closed');
            }
            if ($this->inputs !== []) {
                [$value, $size] = array_shift($this->inputs);
                $this->inputBytes -= $size;
                return $value;
            }
            if ($this->stopping) {
                throw new StreamStopped('the host stopped the stream');
            }
            if (!$this->inWork()) {
                throw new StreamEmpty('no input');
            }
            $this->wait('input');
        }
    }

    /** Whether input() has a value now. */
    public function hasInput(): bool
    {
        return $this->inputs !== [];
    }

    /**
     * Lets the host in, and returns when it asks again: within about a tenth of a second while it
     * reads. For work that waits for something else, which must check it and pause, never block.
     * Throws StreamClosed after a close.
     */
    public function pause(): void
    {
        if ($this->inWork()) {
            $this->wait('pause');
        }
        if ($this->closed) {
            throw new StreamClosed('the stream is closed');
        }
    }

    private function inWork(): bool
    {
        return $this->fiber !== null && \Fiber::getCurrent() === $this->fiber;
    }

    private function wait(string $for): void
    {
        if (!$this->closed) {
            $this->waits = $for;
            \Fiber::suspend();
        }
    }

    // --- EventStreams' side ---------------------------------------------------------------

    /**
     * @internal
     * @return array<string, mixed>
     */
    public function read(int $after, int $ack, int $limit): array
    {
        if ($after > $this->last) {
            throw EventStreams::invalid();
        }
        if ($after < $this->last - \count($this->items)) {
            throw new RemoteError('stale', 'the position was acknowledged and forgotten');
        }
        while ($ack > $this->last - \count($this->items)) {
            $this->itemBytes -= array_shift($this->items)[1];
        }
        if ($this->last === $after) {
            // Run the work until it has a batch, waits, or has taken long enough for the first items.
            $until = hrtime(true) + 10_000_000;
            do {
                $this->run();
            } while ($this->state === 'running' && $this->waits === 'wrote' && $this->last - $after < $limit && hrtime(true) < $until);
        }
        if ($this->closed) {
            throw new RemoteError('not_found', 'no such stream'); // the work closed it
        }
        $items = [];
        $bytes = 0;
        for ($i = $after - ($this->last - \count($this->items)); $i < \count($this->items) && \count($items) < $limit; $i++) {
            [$value, $size] = $this->items[$i];
            if ($items !== [] && $bytes + $size > EventStreams::MAX_BATCH_BYTES) {
                break;
            }
            $bytes += $size;
            $items[] = ['seq' => $after + \count($items) + 1, 'value' => $value];
        }
        $batch = ['items' => $items, 'state' => 'running'];
        if ($after + \count($items) === $this->last) {
            $batch['state'] = $this->state;
            if ($this->error !== null) {
                $batch['error'] = $this->error;
            }
        }
        return $batch;
    }

    /** @internal */
    public function takeInput(int $number, mixed $value): void
    {
        if ($number <= $this->input) {
            return; // taken already: its answer was lost
        }
        if ($number !== $this->input + 1) {
            throw EventStreams::invalid();
        }
        if ($this->state !== 'running') {
            throw new RemoteError('stale', 'the work has ended');
        }
        try {
            $entry = self::encoded($value);
        } catch (\InvalidArgumentException) {
            throw EventStreams::invalid();
        }
        if (!self::fits($this->inputs, $this->inputBytes, $entry[1], $this->maxInputs, $this->maxBytes)) {
            throw new RemoteError('busy', "the stream's input is full");
        }
        $this->inputs[] = $entry;
        $this->inputBytes += $entry[1];
        $this->input = $number;
    }

    /** @internal Asks the work to stop; with $close it is resumed once more, to end. */
    public function end(bool $close): void
    {
        $this->stopping = true;
        $this->closed = $this->closed || $close;
        $stops = $this->stops;
        $this->stops = [];
        foreach ($stops as $function) {
            try {
                $function();
            } catch (\Throwable) {
                // the work's own; the stop still counts
            }
        }
        if ($close && $this->fiber !== null) {
            $this->run(); // write, input and pause now throw StreamClosed and never wait
        }
    }

    /** @internal Runs the work until it waits or ends. */
    public function run(): void
    {
        if ($this->state !== 'running') {
            return;
        }
        $error = null;
        try {
            if ($this->fiber === null) {
                $this->fiber = new \Fiber($this->work);
                $this->fiber->start($this);
            } elseif ($this->fiber->isSuspended()) {
                $this->fiber->resume();
            } else {
                return; // called from inside the work
            }
            if (!$this->fiber->isTerminated()) {
                return;
            }
            $state = $this->stopping ? 'stopped' : 'done';
        } catch (StreamStopped | StreamClosed) {
            $state = 'stopped';
        } catch (RemoteError $e) {
            [$state, $error] = ['failed', $e->toWire()];
        } catch (\Throwable) {
            [$state, $error] = ['failed', ['code' => 'failed', 'message' => "the stream's work failed"]];
        }
        [$this->state, $this->error, $this->fiber, $this->stops] = [$state, $error, null, []];
    }

    /** @param list<array{mixed, int}> $queue */
    private static function fits(array $queue, int $bytes, int $size, int $count, int $most): bool
    {
        // The first always does, as one is bounded alone.
        return $queue === [] || (\count($queue) < $count && $bytes + $size <= $most);
    }

    /**
     * The value as the host will read it, with its size as compact JSON.
     *
     * @return array{mixed, int}
     */
    private static function encoded(mixed $value): array
    {
        try {
            $size = Json::encodedSize($value);
            if ($size > EventStreams::MAX_BATCH_BYTES) {
                throw new \InvalidArgumentException('a stream value is at most 1 MiB of JSON');
            }
            // Read inside the four levels of a read's answer, which count to the wire's 64.
            return [Json::decode('[[[[' . Json::encode($value) . ']]]]')[0][0][0][0], $size];
        } catch (\JsonException | ProtocolError $e) {
            throw new \InvalidArgumentException('not a value the wire can carry: ' . $e->getMessage(), 0, $e);
        }
    }
}
