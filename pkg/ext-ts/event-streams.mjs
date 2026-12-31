// Event streams (ext.stream/v2, docs/adr-event-streams.md): streams of numbered items that are kept
// until the host acknowledges them, so neither a slow host nor a lost answer loses one, and that take
// input and a stop from the host. The pure-JS guest side; hosts read them through the C engine
// (./engine).
import { decodeJSON, RemoteError } from './index.mjs';

const CONTRACT = Object.freeze({ name: 'ext.stream', version: 'v2' });
const SIGNAL = Object.freeze({ name: 'ext.stream.signal', version: 'v2' });
const MAX_ITEMS = 256;
const MAX_BATCH_BYTES = 1 << 20;
const MAX_WAIT_MS = 1000;
const FIELDS = { open: ['parameters'], read: ['id', 'after', 'ack', 'limit', 'wait_ms'], send: ['id', 'input', 'value'], stop: ['id'], close: ['id'] };
const encoder = new TextEncoder();
const any = { parse: value => value };

/** Why a stream took no item or gave no input. `code` is `closed` (the host closed the stream or its
 * work has ended) or `stopped` (the host asked the work to stop and no input is left). Either may be
 * left to end the work. */
export class StreamError extends Error {
    constructor(code, message) {
        super(message);
        this.name = 'StreamError';
        this.code = code;
    }
}
const closedError = () => new StreamError('closed', 'the stream is closed');
const invalid = () => new RemoteError('invalid', 'invalid stream request');
const notFound = () => new RemoteError('not_found', 'no such stream');

/** The value as the host will read it, with its size as compact JSON. It is read inside the four
 * levels of a read's answer (payload, items, item, value), which count to the wire's 64. */
function encoded(value) {
    const text = JSON.stringify(value === undefined ? null : value);
    if (text === undefined)
        throw new TypeError('not a value JSON can carry');
    const size = encoder.encode(text).length;
    if (size > MAX_BATCH_BYTES)
        throw new RangeError('a stream value is at most 1 MiB of JSON');
    return { value: decodeJSON(`[[[[${text}]]]]`)[0][0][0][0], size };
}
function number(payload, name) {
    const value = name in payload ? payload[name] : 0;
    if (!Number.isSafeInteger(value) || value < 0)
        throw invalid();
    return value;
}
// Values with their total size, first in first out.
class Queue {
    values = [];
    size = 0;
    add(entry) {
        this.values.push(entry);
        this.size += entry.size;
    }
    take(count = 1) {
        const [first] = this.values;
        for (const entry of this.values.splice(0, count))
            this.size -= entry.size;
        return first.value;
    }
    fits(size, count, most) {
        // The first always does, as one is bounded alone.
        return this.values.length === 0 || (this.values.length < count && this.size + size <= most);
    }
}
// Who waits, first come first served. A signal ends a wait with its reason.
class Waiting {
    #list = [];
    get length() {
        return this.#list.length;
    }
    get first() {
        return this.#list[0].what;
    }
    add(what, signal) {
        return new Promise((resolve, reject) => {
            signal?.throwIfAborted();
            const entry = { what, resolve, reject, done: () => signal?.removeEventListener('abort', abort) };
            const abort = () => {
                this.#list.splice(this.#list.indexOf(entry), 1);
                reject(signal.reason);
            };
            signal?.addEventListener('abort', abort, { once: true });
            this.#list.push(entry);
        });
    }
    settle(value) {
        const entry = this.#list.shift();
        entry.done();
        entry.resolve(value);
    }
    fail(error) {
        for (const entry of this.#list.splice(0)) {
            entry.done();
            entry.reject(error);
        }
    }
}

/** The work's side of one stream. */
class EventStream {
    #owner;
    #items = new Queue(); // what the host has not acknowledged
    #inputs = new Queue();
    #writers = new Waiting();
    #takers = new Waiting();
    #readers = new Set();
    #last = 0; // the number of the newest item
    #input = 0; // the number of the newest input taken from the host
    #state = 'running';
    #error;
    #closed = false;
    #hungry = false; // the host read to the end: the next change is worth a signal
    #stop = new AbortController();
    constructor(owner, scope, caller) {
        this.#owner = owner;
        this.scope = scope;
        this.caller = caller; // the session to signal
        this.id = [...crypto.getRandomValues(new Uint8Array(24))].map(b => b.toString(16).padStart(2, '0')).join('');
    }
    /** What the work gets: none of the owner's side. */
    get handle() {
        const stream = this;
        return Object.freeze({
            id: this.id,
            stopping: this.#stop.signal,
            write: (value, options) => stream.#write(value, options?.signal),
            input: options => stream.#take(options?.signal),
            async *[Symbol.asyncIterator]() {
                try {
                    while (true)
                        yield await stream.#take();
                }
                catch (e) {
                    if (!(e instanceof StreamError))
                        throw e;
                }
            }
        });
    }
    async #write(value, signal) {
        const entry = encoded(value);
        if (this.#closed || this.#state !== 'running')
            throw closedError();
        if (this.#writers.length || !this.#items.fits(entry.size, this.#owner.maxItems, this.#owner.maxBytes))
            return this.#writers.add(entry, signal);
        this.#add(entry);
    }
    #add(entry) {
        this.#items.add(entry);
        this.#last++;
        this.#news();
    }
    async #take(signal) {
        if (this.#closed)
            throw closedError();
        if (this.#inputs.values.length)
            return this.#inputs.take();
        if (this.#stop.signal.aborted)
            throw new StreamError('stopped', 'the host stopped the stream');
        if (this.#state !== 'running')
            throw closedError();
        return this.#takers.add(undefined, signal);
    }
    #news() {
        for (const wake of [...this.#readers])
            wake();
        if (!this.#hungry || this.#closed)
            return;
        this.#hungry = false;
        // A hint: when it is lost, the host asks on its timer.
        this.caller?.call(SIGNAL, 'ready', { id: this.id }).catch(() => { });
    }
    finish(state, error) {
        this.#state = state ?? (this.#stop.signal.aborted ? 'stopped' : 'done');
        this.#error = error;
        this.#writers.fail(closedError());
        this.#takers.fail(closedError());
        this.#news();
    }
    end(close) {
        this.#closed ||= close;
        if (this.#closed) {
            this.#writers.fail(closedError());
            this.#takers.fail(closedError());
            for (const wake of [...this.#readers])
                wake();
        }
        else
            this.#takers.fail(new StreamError('stopped', 'the host stopped the stream'));
        if (this.#state === 'running')
            this.#stop.abort(new StreamError(close ? 'closed' : 'stopped', 'the host stopped the stream'));
    }
    async read(after, ack, limit, ms) {
        const forgotten = () => this.#last - this.#items.values.length;
        const stale = () => new RemoteError('stale', 'the position was acknowledged and forgotten');
        if (after > this.#last)
            throw invalid();
        if (after < forgotten())
            throw stale();
        if (ack > forgotten()) {
            this.#items.take(ack - forgotten());
            while (this.#writers.length && this.#items.fits(this.#writers.first.size, this.#owner.maxItems, this.#owner.maxBytes)) {
                this.#add(this.#writers.first);
                this.#writers.settle();
            }
        }
        if (this.#last === after && this.#state === 'running' && ms > 0) {
            await new Promise(resolve => {
                const wake = () => {
                    clearTimeout(timer);
                    this.#readers.delete(wake);
                    resolve();
                };
                const timer = setTimeout(wake, ms);
                this.#readers.add(wake);
            });
        }
        if (this.#closed)
            throw notFound();
        if (after < forgotten())
            throw stale();
        const items = [];
        let size = 0;
        for (const entry of this.#items.values.slice(after - forgotten(), after - forgotten() + limit)) {
            if (items.length && size + entry.size > MAX_BATCH_BYTES)
                break;
            size += entry.size;
            items.push({ seq: after + items.length + 1, value: entry.value });
        }
        if (after + items.length < this.#last)
            return { items, state: 'running' };
        this.#hungry = this.#state === 'running';
        return { items, state: this.#state, ...(this.#error ? { error: this.#error } : {}) };
    }
    send(number, value) {
        if (number <= this.#input)
            return; // taken already: its answer was lost
        if (number !== this.#input + 1)
            throw invalid();
        if (this.#state !== 'running')
            throw new RemoteError('stale', 'the work has ended');
        let entry;
        try {
            entry = encoded(value);
        }
        catch {
            throw invalid();
        }
        if (this.#takers.length)
            this.#takers.settle(entry.value);
        else if (this.#inputs.fits(entry.size, this.#owner.maxInputs, this.#owner.maxBytes))
            this.#inputs.add(entry);
        else
            throw new RemoteError('busy', 'the stream\'s input is full');
        this.#input = number;
    }
}

export class EventStreams {
    #open;
    #options;
    #streams = new Map();
    #opening = 0;
    #closed = false;
    #working = new Set();
    constructor(open, { capacity = 16, maxItems = 1024, maxInputs = 64, maxBytes = 4 << 20, lifetime = 'session', scope } = {}) {
        if (typeof open !== 'function' || (scope !== undefined && typeof scope !== 'function'))
            throw new TypeError('open and scope are functions');
        for (const [value, least, most] of [[capacity, 1, 1024], [maxItems, 1], [maxInputs, 1], [maxBytes, MAX_BATCH_BYTES]])
            if (!Number.isSafeInteger(value) || value < least || value > (most ?? value))
                throw new RangeError('the bounds are out of range');
        if (!['session', 'process', 'durable'].includes(lifetime))
            throw new TypeError('lifetime is session, process or durable');
        this.#open = open;
        this.#options = { capacity, maxItems, maxInputs, maxBytes, lifetime, scope };
    }
    /** Serves the streams from a registry, and declares the signal. */
    register(registry) {
        for (const name of Object.keys(FIELDS))
            registry.register({ contract: CONTRACT, operation: { name }, input: any, output: any }, (payload, _signal, request, frames) => this.handle(name, payload, request, frames));
        registry.declareReverse(SIGNAL, [{ name: 'ready' }]);
        return this;
    }
    /** Answers one operation of the contract. */
    async handle(operation, payload, request, frames) {
        const scope = this.#options.scope ? await this.#options.scope(request) : 'host';
        if (typeof scope !== 'string' || !scope)
            throw new RemoteError('denied', 'stream access denied');
        const fields = Object.hasOwn(FIELDS, operation) ? FIELDS[operation] : undefined;
        if (!fields)
            throw new RemoteError('unsupported', 'operation is not implemented');
        if (!payload || typeof payload !== 'object' || Array.isArray(payload) || Object.keys(payload).some(key => !fields.includes(key)))
            throw invalid();
        const caller = frames?.sessionReverse ?? null;
        if (operation === 'open')
            return this.#start(payload, scope, caller);
        if (operation === 'read') {
            const [after, ack, limit, ms] = ['after', 'ack', 'limit', 'wait_ms'].map(name => number(payload, name));
            if (ack > after || limit < 1 || limit > MAX_ITEMS || ms > MAX_WAIT_MS)
                throw invalid();
            return this.#find(payload, scope, caller).read(after, ack, limit, ms);
        }
        if (operation === 'send') {
            const input = number(payload, 'input');
            if (input < 1 || !('value' in payload))
                throw invalid();
            this.#find(payload, scope, caller).send(input, payload.value);
            return {};
        }
        let stream;
        try {
            stream = this.#find(payload, scope, caller);
        }
        catch (e) {
            if (operation === 'close' && e.code === 'not_found')
                return {}; // closing twice is not an error
            throw e;
        }
        if (operation === 'close')
            this.#streams.delete(stream.id);
        stream.end(operation === 'close');
        return {};
    }
    #find(payload, scope, caller) {
        const { id } = payload;
        if (typeof id !== 'string' || id.length < 1 || id.length > 64)
            throw invalid();
        const stream = this.#streams.get(id);
        if (!stream)
            throw notFound();
        if (stream.scope !== scope)
            throw new RemoteError('denied', 'stream access denied');
        if (caller)
            stream.caller = caller; // the session that asks is the one to signal
        return stream;
    }
    async #start(payload, scope, caller) {
        if (!('parameters' in payload))
            throw invalid();
        const closing = () => new RemoteError('closed', 'the guest is closing');
        if (this.#closed)
            throw closing();
        if (this.#streams.size + this.#opening >= this.#options.capacity)
            throw new RemoteError('busy', 'too many streams are open');
        this.#opening++;
        let work;
        try {
            work = await this.#open(payload.parameters);
        }
        finally {
            this.#opening--;
        }
        if (typeof work !== 'function')
            throw new TypeError('open must return the stream\'s work');
        if (this.#closed)
            throw closing();
        const stream = new EventStream(this.#options, scope, caller);
        this.#streams.set(stream.id, stream);
        const working = this.#run(stream, work).finally(() => this.#working.delete(working));
        this.#working.add(working);
        return { id: stream.id, lifetime: this.#options.lifetime };
    }
    async #run(stream, work) {
        await null; // the open is answered first
        const { handle } = stream;
        try {
            await work(handle);
        }
        catch (e) {
            if (e instanceof StreamError || (handle.stopping.aborted && e?.name === 'AbortError'))
                return stream.finish('stopped');
            return stream.finish('failed', e instanceof RemoteError
                ? { code: e.code, message: e.message, ...(e.retryAfterMilliseconds ? { retryAfterMilliseconds: e.retryAfterMilliseconds } : {}) }
                : { code: 'failed', message: 'the stream\'s work failed' });
        }
        stream.finish();
    }
    /** Closes every stream, refuses new ones, and resolves once the work has ended. */
    async close() {
        this.#closed = true;
        const streams = [...this.#streams.values()];
        this.#streams.clear();
        for (const stream of streams)
            stream.end(true);
        await Promise.all(this.#working);
    }
}
