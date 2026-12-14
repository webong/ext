/** Register this connection in the extension background with a locally reviewed caller and host. */
export function connectSelectedNativePeer(options: {
  runtime?: { connectNative(name: string): unknown };
  hostName: string;
  caller: string;
  methods: readonly string[];
  peer: {
    call(method: string, input: unknown, context: { caller: string; signal: AbortSignal }): unknown;
    revokeCaller(caller: string): unknown;
  };
  onClose?(): void;
}): { close(): void };
