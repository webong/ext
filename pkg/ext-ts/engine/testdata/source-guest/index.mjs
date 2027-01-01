// The reference conformance guest as a js-source guest: the tree engine/source.test.mjs runs in the
// host's process. It answers the shared host cases (lib/pledge/testdata/v1/host-cases.json) as the Go
// reference guest does.
import { Guest } from 'ext-io/plugin';
import { handler } from './lib/handler.mjs';

export default new Guest({
    apiVersion: 'ext.io.pc/v1',
    identity: { id: 'ext/conformance', revision: 'fixture-1' },
    contracts: [{ name: 'ext.conformance', version: 'v1', operations: ['echo', 'wait', 'private-error', 'public-error'].map(name => ({ name })) }],
}, { handler });
