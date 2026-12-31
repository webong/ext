// A guest with event streams: one writes the numbers from 1 to count, then echoes its input until it
// is stopped, and then writes "bye".
import { EventStreams, Registry, RemoteError, serveGuest } from '../../index.mjs';
import { nodeIO } from '../../node.mjs';

export const registry = new Registry({ id: 'example/streams', revision: 'r1' });
const streams = new EventStreams(({ count }) => {
    if (typeof count !== 'number') throw new RemoteError('invalid', 'count is a number');
    return async stream => {
        if (count < 0) throw new RemoteError('negative', 'count is negative');
        for (let i = 1; i <= count; i++) await stream.write(i);
        for await (const value of stream) await stream.write(value);
        await stream.write('bye');
    };
}, { capacity: 4, maxItems: 50, lifetime: 'process' }).register(registry);

if (process.argv[2] === '--serve') {
    await serveGuest(nodeIO(process.stdin, process.stdout), registry.guest({ authorize() { } }));
    await streams.close();
}
