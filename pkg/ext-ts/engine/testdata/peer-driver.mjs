// Binding adapter for the shared peer conformance controller.
import { createInterface } from 'node:readline';
import { loadEngine } from '../index.mjs';

const engine = loadEngine(process.env.EXT_ENGINE_ADDON);
const peers = new Map();
const failure = code => Object.assign(new Error(code), {code});

async function dispatch({method, name, input = {}}) {
  if (typeof name !== 'string') throw failure('invalid');
  if (method === 'open') {
    if (peers.has(name)) throw failure('exists');
    peers.set(name, new engine.Peer(input));
    return;
  }
  const peer = peers.get(name);
  if (!peer) throw failure('not_found');
  switch (method) {
    case 'start': return peer.start(input);
    case 'status': return peer.status();
    case 'events': return peer.events(input);
    case 'answer': return peer.answer(input);
    case 'stop': return peer.stop();
    case 'close':
      peers.delete(name);
      return peer.close();
    default: throw failure('invalid');
  }
}

try {
  for await (const line of createInterface({input: process.stdin, crlfDelay: Infinity})) {
    let reply;
    try {
      const result = await dispatch(JSON.parse(line));
      reply = {status: 'ok', result: result ?? null};
    } catch (err) {
      reply = {status: err.code ?? 'invalid', diagnostic: err.message};
    }
    if (!process.stdout.write(JSON.stringify(reply) + '\n')) {
      await new Promise(resolve => process.stdout.once('drain', resolve));
    }
  }
} finally {
  await Promise.allSettled(Array.from(peers.values(), peer => peer.close()));
}
