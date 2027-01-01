<?php

declare(strict_types=1);

namespace EXT\IO\Engine;

/** An object a library opened (Library::open), closed by close() or when nothing refers to it. */
final class LibraryObject
{
    private bool $open = true;

    /**
     * @internal
     * @param list<LibraryObject> $keep the objects it is built on, which PHP frees after it
     */
    public function __construct(private readonly Library $library, public readonly string $kind, private readonly int $handle, private array $keep)
    {
    }

    /**
     * Runs one operation and returns its result. It blocks until the library answers; where the
     * operation takes timeout_ms, that bounds the wait. EngineError "closed" once the object is closed.
     *
     * @param array<string, mixed> $input
     */
    public function call(string $operation, array $input = []): mixed
    {
        return $this->library->run($this->handle(), $operation, $input);
    }

    /**
     * Closes the object; closing it again does nothing. EngineError "busy" while another open
     * object is built on it, and then it stays open.
     */
    public function close(): void
    {
        if ($this->open) {
            $this->library->release($this->handle, $this->kind);
            $this->open = false;
            $this->keep = [];
        }
    }

    /** @internal */
    public function handle(): int
    {
        return $this->open ? $this->handle : throw new EngineError('closed', "{$this->library->name} $this->kind");
    }

    public function __destruct()
    {
        try {
            $this->close();
        } catch (EngineError) {
            // At exit PHP may come to a store before the objects built on it; the process ends it.
        }
    }
}
