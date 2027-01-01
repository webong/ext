// A module of the tree, imported relatively by its index.mjs.
import { once } from 'node:events';
import { RemoteError } from 'ext-io/plugin';

export async function handler({ operation, payload }, signal) {
    if (operation === 'wait') await once(signal, 'abort');
    if (operation === 'private-error') throw new Error('secret diagnostic');
    if (operation === 'public-error') throw new RemoteError('busy', 'try later', 10);
    return payload;
}
