<?php

declare(strict_types=1);

namespace EXT\IO\Guest;

/**
 * Event streams (ext.stream/v2, docs/adr-event-streams.md): streams of numbered items that are kept
 * until the host acknowledges them, so neither a slow host nor a lost answer loses one, and that take
 * input and a stop from the host.
 *
 *     $streams = new EXT\IO\Guest\EventStreams(function (stdClass $parameters): Closure {
 *         return function (EXT\IO\Guest\EventStream $stream) use ($parameters): void {
 *             foreach (lines($parameters->path) as $line) {
 *                 $stream->write($line);
 *             }
 *         };
 *     });
 *     EXT\IO\Guest\serveStdio('plugin.json', (new EXT\IO\Guest\Capability\Router())->eventStreams($streams));
 *
 * $open($parameters) checks what the host asked for and returns the work; what it throws as
 * RemoteError reaches the host. PHP has one thread, so the work runs in a fiber while the host reads,
 * and must not block (EventStream::pause()). A stream ends when its work returns: "done", or
 * "stopped" if the host asked. When the work throws RemoteError it is "failed" with that code and
 * message; any other exception is reported only as "failed", since its text may be private.
 *
 * The descriptor lists the contract's five operations (open, read, send, stop, close). It does not
 * declare ext.stream.signal/v2: a host that waited for a signal would not ask, and the work would
 * stand still.
 */
final class EventStreams
{
    public const CONTRACT = ['ext.stream', 'v2'];
    public const OPERATIONS = ['open', 'read', 'send', 'stop', 'close'];
    public const MAX_ITEMS = 256;
    public const MAX_BATCH_BYTES = 1 << 20;
    public const MAX_WAIT_MS = 1000;
    private const FIELDS = [
        'open' => ['parameters'], 'read' => ['id', 'after', 'ack', 'limit', 'wait_ms'], 'send' => ['id', 'input', 'value'],
        'stop' => ['id'], 'close' => ['id'],
    ];

    private readonly \Closure $open;
    private readonly ?\Closure $scope;
    /** @var array<string, EventStream> */
    private array $streams = [];
    private bool $closed = false;

    /**
     * $capacity is the streams open at once (a finished one counts until the host closes it),
     * $maxItems and $maxInputs what one keeps, $maxBytes the bytes of each, and $lifetime what the
     * streams outlive: "session", "process" (the guest can be reached again) or "durable".
     * $scope($call) gives the subject a call acts for, from what the host vouches for; only the scope
     * that opened a stream reaches it. Without one, every call is the one host's.
     */
    public function __construct(
        callable $open,
        private readonly int $capacity = 16,
        private readonly int $maxItems = 1024,
        private readonly int $maxInputs = 64,
        private readonly int $maxBytes = 4 << 20,
        private readonly string $lifetime = 'session',
        ?callable $scope = null,
    ) {
        if ($capacity < 1 || $capacity > 1024 || $maxItems < 1 || $maxInputs < 1 || $maxBytes < self::MAX_BATCH_BYTES) {
            throw new \InvalidArgumentException('the bounds are out of range');
        }
        if (!\in_array($lifetime, ['session', 'process', 'durable'], true)) {
            throw new \InvalidArgumentException('lifetime is session, process or durable');
        }
        $this->open = $open(...);
        $this->scope = $scope === null ? null : $scope(...);
    }

    /** Answers one operation of the contract for the call being handled. */
    public function __invoke(string $operation, mixed $payload): mixed
    {
        $scope = $this->scope === null ? 'host' : ($this->scope)(Guest::currentCall());
        if (!\is_string($scope) || $scope === '') {
            throw new RemoteError('denied', 'stream access denied');
        }
        return $this->answer($operation, $payload, $scope);
    }

    /** @internal */
    public function answer(string $operation, mixed $payload, string $scope): mixed
    {
        if (!isset(self::FIELDS[$operation])) {
            throw new RemoteError('unsupported', 'operation is not implemented');
        }
        if (!Json::strict($payload, self::FIELDS[$operation])) {
            throw self::invalid();
        }
        switch ($operation) {
            case 'open':
                return $this->start($payload, $scope);
            case 'read':
                [$after, $ack, $limit] = [self::number($payload, 'after'), self::number($payload, 'ack'), self::number($payload, 'limit')];
                // The wait is an upper bound, and waiting here would hold up everything else.
                if ($ack > $after || $limit < 1 || $limit > self::MAX_ITEMS || self::number($payload, 'wait_ms') > self::MAX_WAIT_MS) {
                    throw self::invalid();
                }
                return $this->find($payload, $scope)->read($after, $ack, $limit);
            case 'send':
                $number = self::number($payload, 'input');
                if ($number < 1 || !Json::has($payload, 'value')) {
                    throw self::invalid();
                }
                $this->find($payload, $scope)->takeInput($number, $payload->value);
                return new \stdClass();
            default:
                try {
                    $stream = $this->find($payload, $scope);
                } catch (RemoteError $e) {
                    if ($operation === 'close' && $e->getCode() === 'not_found') {
                        return new \stdClass(); // closing twice is not an error
                    }
                    throw $e;
                }
                if ($operation === 'close') {
                    unset($this->streams[$stream->id]);
                }
                $stream->end($operation === 'close');
                return new \stdClass();
        }
    }

    /** Closes every stream, ending its work, and refuses new ones. */
    public function close(): void
    {
        $this->closed = true;
        $streams = $this->streams;
        $this->streams = [];
        foreach ($streams as $stream) {
            $stream->end(true);
        }
    }

    /** @internal */
    public static function invalid(): RemoteError
    {
        return new RemoteError('invalid', 'invalid stream request');
    }

    /** @return array<string, string> */
    private function start(\stdClass $payload, string $scope): array
    {
        if (!Json::has($payload, 'parameters')) {
            throw self::invalid();
        }
        if ($this->closed) {
            throw new RemoteError('closed', 'the guest is closing');
        }
        if (\count($this->streams) >= $this->capacity) {
            throw new RemoteError('busy', 'too many streams are open');
        }
        $work = ($this->open)($payload->parameters);
        if (!\is_callable($work)) {
            throw new \TypeError("the stream's work must be callable");
        }
        $stream = new EventStream(bin2hex(random_bytes(24)), $scope, $work(...), $this->maxItems, $this->maxInputs, $this->maxBytes);
        $this->streams[$stream->id] = $stream;
        return ['id' => $stream->id, 'lifetime' => $this->lifetime];
    }

    private function find(\stdClass $payload, string $scope): EventStream
    {
        $id = Json::get($payload, 'id');
        if (!\is_string($id) || $id === '' || \strlen($id) > 64) {
            throw self::invalid();
        }
        $stream = $this->streams[$id] ?? throw new RemoteError('not_found', 'no such stream');
        if ($stream->scope !== $scope) {
            throw new RemoteError('denied', 'stream access denied');
        }
        return $stream;
    }

    private static function number(\stdClass $payload, string $name): int
    {
        $value = Json::get($payload, $name, 0);
        if (!\is_int($value) || $value < 0) {
            throw self::invalid();
        }
        return $value;
    }
}
