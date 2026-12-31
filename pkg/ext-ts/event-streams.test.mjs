// The guest's event streams: the shared cases every implementation runs
// (lib/pledge/testdata/v1/stream-cases.json), then what the cases leave to the binding.
import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { PassThrough } from 'node:stream';
import { createInterface } from 'node:readline';
import { EventStreams, Registry, RemoteError, StreamError, serveGuest } from './index.mjs';
import { nodeIO } from './node.mjs';

const { cases } = JSON.parse(readFileSync(new URL('../../lib/pledge/testdata/v1/stream-cases.json', import.meta.url)));
const now = { signal: AbortSignal.abort('later') };
const refused = promise => promise.then(() => '', e => e === 'later' ? 'later' : e instanceof StreamError ? e.code : assert.fail(e));

/** One set of streams and the signals it sent. */
function session(open, options) {
    let scope = 'host';
    const signals = [];
    const streams = new EventStreams(open, { ...options, scope: () => scope });
    const frames = { sessionReverse: { call: async (...call) => { signals.push(call); throw new RemoteError('denied', 'a lost signal'); } } };
    const call = (operation, payload, as = 'host') => {
        scope = as;
        return streams.handle(operation, payload, {}, frames);
    };
    return {
        streams, signals, call,
        open: async (parameters = null) => (await call('open', { parameters })).id,
        read: (id, after = 0, ack = 0, limit = 256, wait_ms = 1000) => call('read', { id, after, ack, limit, wait_ms })
    };
}

test('event streams: the shared cases', async t => {
    assert.ok(cases.length > 0);
    for (const c of cases) await t.test(c.name, async () => {
        const { capacity = 8, max_items: maxItems, max_inputs: maxInputs, max_bytes: maxBytes, lifetime } = c.options ?? {};
        let opened;
        const s = session(() => {
            const work = opened = {};
            const end = new Promise(resolve => { work.end = resolve; });
            return async stream => {
                work.stream = stream;
                const error = await end;
                if (error) throw new RemoteError(error.code, error.message);
            };
        }, { capacity, maxItems, maxInputs, maxBytes, lifetime });
        const ids = {}, driven = {};
        for (const [i, step] of c.steps.entries()) {
            const where = `step ${i}: ${JSON.stringify(step)}`;
            const to = driven[step.stream ?? ''];
            if (step.call) {
                const payload = structuredClone(step.payload);
                if (payload && Object.hasOwn(ids, payload.id)) payload.id = ids[payload.id];
                let answer;
                try {
                    answer = await s.call(step.call, payload, step.scope);
                } catch (e) {
                    assert.ok(e instanceof RemoteError, where);
                    assert.equal(e.code, step.error, where);
                    continue;
                }
                assert.equal(step.error, undefined, where);
                if (step.call === 'open') {
                    ids[`$${step.as ?? 'id'}`] = answer.id;
                    driven[step.as ?? ''] = opened;
                    delete answer.id;
                    await new Promise(setImmediate); // the work has started
                }
                assert.deepEqual(answer, step.response, where);
            } else if ('write' in step) {
                assert.equal(await refused(to.stream.write(step.write, now)), step.full ? 'later' : step.closed ? 'closed' : '', where);
            } else if ('finish' in step) {
                to.end(step.finish);
                await new Promise(setImmediate);
            } else if ('input' in step) {
                assert.deepEqual(await to.stream.input(now), step.input, where);
            } else if ('input_empty' in step) {
                assert.equal(await refused(to.stream.input(now)), 'later', where);
            } else if ('stopping' in step) {
                assert.equal(to.stream.stopping.aborted, step.stopping, where);
            } else if ('ready' in step) {
                assert.equal(s.signals.length, step.ready, where);
                for (const [ref, operation] of s.signals.splice(0)) assert.deepEqual([ref.name, ref.version, operation], ['ext.stream.signal', 'v2', 'ready']);
            } else assert.fail('an unknown ' + where);
        }
        for (const work of Object.values(driven)) work.end();
        await s.streams.close();
    });
});

test('event streams: a writer waits for the host, and items keep their order', async () => {
    let at = 0;
    const s = session(count => async stream => {
        for (let i = 1; i <= count; i += 3) // some writes are not awaited
            await Promise.all([i, i + 1, i + 2].map(n => stream.write(n).then(() => { at = n; })));
    }, { maxItems: 10 });
    const id = await s.open(1998);
    let seen = 0, state;
    do {
        const batch = await s.read(id, seen, seen, 7);
        for (const item of batch.items) assert.deepEqual(item, { seq: ++seen, value: seen });
        assert.ok(at - seen <= 10, 'the work ran ahead');
        ({ state } = batch);
    } while (state === 'running');
    assert.deepEqual([seen, state], [1998, 'done']);
    await s.streams.close();
});

test('event streams: a stop and a close', async () => {
    const log = [];
    const s = session(() => async stream => {
        stream.stopping.addEventListener('abort', () => log.push('stopping'));
        for await (const value of stream) await stream.write(value);
        log.push(await refused(stream.write('bye')) || 'written');
        await stream.input();
    });
    let id = await s.open();
    await s.call('send', { id, input: 1, value: 'x' });
    assert.deepEqual(await s.read(id), { items: [{ seq: 1, value: 'x' }], state: 'running' });
    const reading = s.read(id, 1);
    await s.call('stop', { id });
    assert.deepEqual((await reading).items, [{ seq: 2, value: 'bye' }]);
    assert.deepEqual(await s.read(id, 2), { items: [], state: 'stopped' });
    assert.deepEqual(log.splice(0), ['stopping', 'written']);
    id = await s.open();
    const waiting = assert.rejects(s.read(id), { code: 'not_found' });
    await new Promise(setImmediate);
    await s.call('close', { id });
    await waiting;
    await s.open();
    await s.streams.close();
    assert.deepEqual(log, ['stopping', 'closed', 'stopping', 'closed']);
    await assert.rejects(s.open(), { code: 'closed' });
});

test('event streams: what the host sees of a failure', async () => {
    for (const [code, error] of [['failed', new Error('password is hunter2')], ['exit_1', new RemoteError('exit_1', 'it broke')]]) {
        const s = session(() => () => { throw error; });
        const batch = await s.read(await s.open());
        assert.deepEqual([batch.state, batch.error.code], ['failed', code]);
        assert.ok(!JSON.stringify(batch).includes('hunter2'));
    }
});

test('event streams: values', async () => {
    let deep = 0;
    for (let i = 0; i < 60; i++) deep = [deep]; // as deep as an answer can carry
    const bad = ['\ud800', 'x'.repeat(1 << 20), [deep], () => { }, 1n, 2 ** 60];
    let refusals = 0;
    const s = session(() => async stream => {
        for (const value of bad) await stream.write(value).catch(() => refusals++);
        const value = { text: 'h\u00e9llo' };
        const written = stream.write(value);
        value.text = 'changed';
        await written;
        await stream.write(deep);
        await stream.write(undefined);
        await stream.input();
    });
    const id = await s.open();
    await new Promise(setImmediate);
    assert.deepEqual((await s.read(id)).items.map(item => item.value), [{ text: 'h\u00e9llo' }, deep, null]);
    assert.equal(refusals, bad.length);
    await s.streams.close();
});

test('event streams: signals share the connection with calls', async () => {
    const streams = new EventStreams(() => async stream => { for await (const value of stream) await stream.write(value); });
    const registry = new Registry({ id: 'p', revision: '1' });
    streams.register(registry);
    const [to, from] = [new PassThrough(), new PassThrough()];
    const served = serveGuest(nodeIO(to, from), registry.guest({ authorize() { } }));
    const lines = createInterface({ input: from })[Symbol.asyncIterator]();
    const receive = async () => JSON.parse((await lines.next()).value);
    const send = value => to.write(JSON.stringify({ apiVersion: 'ext.io.pc/v1', ...value }) + '\n');
    const signals = [];
    const call = async (operation, payload) => {
        send({ id: '1', plugin: { id: 'p', revision: '1' }, contract: { name: 'ext.stream', version: 'v2' }, operation, payload, deadline: '2099-01-01T00:00:00Z' });
        while (true) {
            const frame = await receive();
            if (!frame.frame) return frame.payload ?? assert.fail(JSON.stringify(frame));
            signals.push(frame);
        }
    };
    send({ id: 'hello', operation: 'session.hello', deadline: '2099-01-01T00:00:00Z' });
    assert.deepEqual((await receive()).payload.reverse, [{ name: 'ext.stream.signal', version: 'v2', operations: [{ name: 'ready' }] }]);
    const { id } = await call('open', { parameters: null });
    for (let n = 1; n <= 20; n++) {
        await call('read', { id, after: n - 1, limit: 1 });
        await call('send', { id, input: n, value: n });
        if (!signals.length) signals.push(await receive());
        assert.equal(signals.length, 1);
        assert.deepEqual([signals[0].operation, signals[0].payload, signals[0].parent], ['ready', { id }, undefined]);
        send({ frame: 'reverse_response', id: signals.pop().id, payload: {} });
        assert.deepEqual((await call('read', { id, after: n - 1, limit: 1 })).items, [{ seq: n, value: n }]);
    }
    to.end();
    await served;
    await streams.close();
});
