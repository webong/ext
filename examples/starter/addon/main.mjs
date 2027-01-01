// The addon: runs one command per stream. It writes what the command prints as items, gives the
// command what the host sends, and ends it when the host asks. The host starts this program and
// talks to it over stdin and stdout, so anything else it prints must go to stderr.
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { readFileSync } from 'node:fs';
import { EventStreams, Registry, RemoteError, serveGuest } from 'ext-io/plugin';
import { nodeIO } from 'ext-io/plugin/node';

// `parameters` is whatever the host opened the stream with: { command: [program, ...arguments] }.
function open(parameters) {
  const command = parameters?.command;
  if (!Array.isArray(command) || !command.length || !command.every(part => typeof part === 'string'))
    throw new RemoteError('invalid', 'command is a list of strings');

  // The work. It may take as long as it likes; the stream ends when it returns.
  return async stream => {
    // In a process group of its own, so that a stop reaches what the command started too.
    const child = spawn(command[0], command.slice(1), { detached: true });
    const exited = once(child, 'close');
    exited.catch(() => {}); // a command that never started is reported here:
    try {
      await once(child, 'spawn');
    } catch (error) {
      // The host sees the code and message of a RemoteError, and of any other error only that it failed.
      throw new RemoteError('not_started', `cannot run ${command[0]}: ${error.code}`);
    }

    const end = signal => {
      try { process.kill(-child.pid, signal); } catch { /* it has ended */ }
    };
    let last;
    const stop = () => {
      end('SIGTERM');
      last = setTimeout(end, 3000, 'SIGKILL');
    };
    if (stream.stopping.aborted) stop();
    else stream.stopping.addEventListener('abort', stop);

    const copy = async (source, name) => {
      source.setEncoding('utf8');
      // `write` waits while the host is behind, so a fast command cannot fill the memory.
      for await (const text of source) await stream.write({ [name]: text });
    };
    const input = async () => {
      for await (const text of stream) { // ends when the stream does
        if (text === null) child.stdin.end();
        else child.stdin.write(text);
      }
    };
    child.stdin.on('error', () => {}); // the command stopped reading
    input();

    try {
      await Promise.all([copy(child.stdout, 'stdout'), copy(child.stderr, 'stderr')]);
      const [code, signal] = await exited;
      await stream.write({ exit: code, signal });
    } finally {
      end('SIGKILL'); // whatever it left running
      clearTimeout(last);
    }
  };
}

const { identity } = JSON.parse(readFileSync(new URL('descriptor.json', import.meta.url)));
const registry = new Registry(identity);
const streams = new EventStreams(open).register(registry);

// Only the program that started this one can reach it, so every request it makes is allowed.
try {
  await serveGuest(nodeIO(process.stdin, process.stdout), registry.guest({ authorize() {} }));
} finally {
  await streams.close(); // the host is gone, cleanly or not: end the commands
}
