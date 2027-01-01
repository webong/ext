export interface CallOptions {
 timeout?: number; signal?: AbortSignal;
 /** Receives each progress event of an operation that declares progress, in order,
  * before the call settles. Only `Host.call` reports progress. */
 onProgress?(event: ProgressEvent): void | Promise<void>;
 /** The rate the plugin may report at (zero or absent uses 50 events and 65536 bytes of text per second). */
 progress?: { eventsPerSecond?: number; bytesPerSecond?: number };
}
/** `dropped` counts events lost to the rate limit since the previous one; the last event of a call that lost any is a marker with only `kind: "log"` and `dropped`. */
export interface ProgressEvent { kind: 'progress' | 'log'; stream?: 'out' | 'err'; text?: string; completed?: number; total?: number; dropped?: number }
/** The services a host offers its plugin: the operations its descriptor lists under `reverse`. */
export interface ReverseOptions {
 /** Runs for every request the engine admitted; return false or throw to deny. */
 authorize(request: unknown, context: CallbackContext): void | boolean | Promise<void | boolean>;
 /** Serves an authorized request: a payload, or an error the plugin may see. Not given
  * for a registry source, whose calls the registry serves. */
 handle?(request: unknown, context: CallbackContext): GuestReply | Promise<GuestReply>;
 /** Milliseconds; zero or absent uses 30000. */
 timeout?: number; maxPayloadBytes?: number; maxInFlight?: number;
}
export const status: Readonly<{ INVALID: 1; DENIED: 2; MISMATCH: 3; UNSUPPORTED: 4; CLOSED: 5; TIMEOUT: 6; IO: 7; NOT_FOUND: 10; CANCELED: 12; PROTOCOL: 16; EXPIRED: 17; EXISTS: 18; MISSING: 19 }>;
export interface CallbackContext { timeout: number; signal: AbortSignal }
export interface GuestReply { payload?: unknown; error?: { code: string; message: string; retryAfterMilliseconds?: number } }
/** A `js-source` guest: a tree of JavaScript modules run in this process. Its root `index.mjs` has the
 * SDK's `Guest` as its default export. */
export interface SourceOptions {
 /** The tree's absolute path. It is read once, when the host starts. */
 directory: string;
 /** The tree's directory digest, as its manifest records it and `directoryDigest` computes it. */
 digest: string;
 /** The most bytes (16 MiB when absent) and files (4096 when absent) the tree may have. */
 maxBytes?: number; maxFiles?: number;
}
export interface HostOptions {
 /** The guest's program; not given with `source`. */
 executable?: string;
 /** Runs a source guest in this process, in place of `executable`. */
 source?: SourceOptions;
 descriptor: unknown; arguments?: string[]; environment?: string[];
 verify(descriptor: unknown, context: CallbackContext): void | boolean | Promise<void | boolean>;
 authorize(request: unknown, context: CallbackContext): void | boolean | Promise<void | boolean>;
 /** Asynchronous metadata only. Best effort, sharing the host's queue of 1024 events. */
 observe?(event: EngineEvent): void;
 /** Offer reverse-call services to the plugin. */
 reverse?: ReverseOptions;
 /** Make the host a source of this registry: its reverse calls are served by forward
  * calls along the registry's edges. `reverse.authorize` is required, `reverse.handle` is not given. */
 registry?: Registry;
}
export interface ContractRef { name: string; version: string }
export interface RegistryEnd { name: string; version: string; operation: string }
/** A guest registry: routes a guest's reverse calls to other guests' forward calls along
 * declared edges. Methods throw with the engine's `status` (INVALID, UNSUPPORTED, EXISTS, NOT_FOUND). */
export interface Registry {
 /** Names a started host whose descriptor lists `contract` as the one serving it. */
 register(contract: ContractRef, host: Host): void;
 /** Removes the contract; waits for the calls routed to its host. */
 unregister(contract: ContractRef): void;
 /** A reverse call of `from` is served by a call of `to`. */
 route(from: RegistryEnd, to: RegistryEnd): void;
}
export interface EngineEvent { stage: string; code: string; durationMilliseconds: number; identity: {id: string; revision: string}; contract?: {name: string; version: string}; operation?: string; requestID?: string }
/** A plugin served from JS. `handle` runs on the JS thread for each validated request; its signal aborts
 * when the call's time (`maxCallDuration`, milliseconds, default 30000, and the invoke's timeout) runs out.
 * A handler that throws or does not answer in time answers operation_failed. */
export interface GuestOptions { descriptor: unknown; maxCallDuration?: number; handle(request: unknown, context: CallbackContext): GuestReply | Promise<GuestReply> }
/** A host's calls run on the engine's own threads and settle from Node's loop; one rejects with an
 * Error whose `status` and `code` are the engine's (`canceled` when its signal aborted, `closed` when
 * the host was closed first). A call abandoned in flight ends the plugin's session. */
export interface Host {
 start(options?: CallOptions): Promise<null>; invoke(envelope: unknown, options?: CallOptions): Promise<unknown>;
 call(contract: {name: string; version: string}, operation: string, payload?: unknown, options?: CallOptions): Promise<unknown>;
 /** Starts an event stream of the guest (`ext.stream/v2`); `parameters` is what the guest opens it
  * with. The engine takes the guest's signals itself, so this needs no `HostOptions.reverse`. */
 openStream(parameters?: unknown, options?: EventStreamOptions): Promise<EventStream>;
 /** Reads a stream on, on this session or a new one, from its `position()`. When it did not
  * survive, the first read rejects as `not_found`. */
 resumeStream(position: { id: string; after?: number; input?: number }, options?: EventStreamOptions): Promise<EventStream>;
 /** Ends the session; its event streams reject as `closed`. */
 drain(options?: CallOptions): Promise<void>; close(): void;
}
export interface EventStreamOptions {
 /** Milliseconds each call to the guest has, at least 2000 (default 30000). One that runs past it ends the session, as any call does. */
 callTimeout?: number;
 /** Milliseconds a read waits for the guest's signal before it asks again (default 5000). */
 poll?: number;
 signal?: AbortSignal;
}
export interface EventStreamItem { seq: number; value: unknown }
/** `state` is `running`, `done`, `stopped` or `failed` (with `error`); the last three come with or after the last item. */
export interface EventStreamBatch { items: EventStreamItem[]; state: 'running' | 'done' | 'stopped' | 'failed'; error?: { code: string; message: string; retryAfterMilliseconds?: number } }
/** One event stream of a guest. The engine keeps the position, checks that no item is missing and
 * waits for the guest's signals. One read runs at a time; the other calls may run beside it.
 * Iterating it gives every item to the end, each acknowledged when the next is asked for, and throws
 * an Error with the `code` of the work's failure after the last. */
export interface EventStream extends AsyncIterable<EventStreamItem> {
 /** The items after the last ones read, at most `limit` (256), once there are any or the stream has
  * ended; none after `timeout` milliseconds (absent: as long as it takes). After a failure or an
  * aborted signal the same read gets the same items. */
 read(options?: { timeout?: number; limit?: number; signal?: AbortSignal }): Promise<EventStreamBatch>;
 /** Every item up to `seq` is stored, so the guest may forget them; it is told with the next read.
  * The guest stops producing once it keeps as many items as it allows. */
 ack(seq: number): void;
 /** Gives the work one input. `capacity`: the guest's queue is full; `sequence`: the work has ended.
  * After any other failure, sending the same value again has no second effect. */
 send(value: unknown, options?: { signal?: AbortSignal }): Promise<void>;
 /** Asks the work to end; what it still produces is read as before. */
 stop(): Promise<void>;
 /** What to keep to read the stream on later. A host that stores items keeps the number of the last
  * one it stored as `after`, not the last one read. */
 position(): { id: string; lifetime: 'session' | 'process' | 'durable' | null; after: number; input: number };
 /** Has the guest forget the stream, stopping its work, and releases it here. */
 close(): Promise<void>;
 /** Releases the stream here and leaves it in the guest. */
 detach(): void;
}
export interface Guest { descriptor(): Promise<unknown>; invoke(envelope: unknown, options?: CallOptions): Promise<unknown>; close(): void }
export interface ManagerContext { timeout: number; signal: AbortSignal }
export interface InstanceOptions<T> {
 /** 1..4096, including pending factories and retired values. Default 64. */
 capacity?: number;
 /** Reject to refuse a configuration before it is accepted. */
 validate?(config: unknown, context: ManagerContext): void | Promise<void>;
 create(request: { key: string; config: unknown }, context: ManagerContext): T | Promise<T>;
 dispose?(value: T): void | Promise<void>;
}
export interface Lease<T> { readonly value: T; readonly revision: string; release(options?: CallOptions): Promise<void> }
/** Keys and revisions are text without NUL; configuration is any JSON value. */
export interface Instances<T> {
 configure(key: string, revision: string, config?: unknown, options?: CallOptions): Promise<void>;
 acquire(key: string): Promise<Lease<T>>;
 remove(key: string): Promise<void>;
 /** Stops admission, then waits for leases to be released. Rejects with status 6 on timeout; release leases and call again. */
 close(options?: CallOptions): Promise<void>;
}
export interface StreamHandle { read(limit: number, context: ManagerContext): { items: unknown[]; done: boolean } | Promise<{ items: unknown[]; done: boolean }>; close?(): void | Promise<void> }
export interface StreamOptions { capacity?: number; maxAge?: number; open(parameters: unknown, context: ManagerContext): StreamHandle | Promise<StreamHandle> }
export interface Streams {
 open(scope: string, parameters?: unknown, options?: CallOptions): Promise<string>;
 /** Sequences start at 1 and each read must use the previous one plus one. Limit is 1..256. */
 read(scope: string, id: string, sequence: number, limit: number, options?: CallOptions): Promise<{ items: unknown[]; done: boolean }>;
 remove(scope: string, id: string): Promise<void>;
 close(options?: CallOptions): Promise<void>;
}
/** Bounds on a package store; zero or absent takes the default (4 GiB, 250000 files, 16 GiB). */
export interface PackageStoreLimits {
 /** Host-selected relative manifest path; defaults to plugin.json. No filename probing. */
 manifestPath?: string;
 maxArtifactBytes?: number; maxTreeFiles?: number; maxTreeBytes?: number;
 /** The bound on an archive file for installArchive and installArchiveFrom; 512 MiB when 0 or absent. */
 maxArchiveBytes?: number;
}
export interface ArchiveInstallOptions extends PackageStoreCopyOptions {
 /** The package the archive must hold; MISMATCH when it holds another. */
 id?: string;
}
/** What installArchive leaves for an installed package. Compare `revision` with the installed package before relying on it. */
export interface ArchiveReceipt { id: string; revision: string; artifact_sha256: string }
export interface DownloadOptions {
 /** The size limit of the body; DEFAULT_MAX_BYTES when 0 or absent. */
 maxBytes?: number;
 /** Sent with the first request only: Authorization, Cookie and Referer are dropped at a redirect. */
 headers?: Record<string, string>;
 /** Certificates to trust instead of Node's bundled roots, as for https.request. */
 ca?: string | Uint8Array | Array<string | Uint8Array>;
 /** An https.Agent, passed to https.request as it is. */
 agent?: unknown;
 signal?: AbortSignal;
 /** Socket inactivity timeout in milliseconds. */
 timeout?: number;
}
export interface ArchiveDownloadOptions extends ArchiveInstallOptions, Omit<DownloadOptions, 'maxBytes'> {
 /** Where the private download directory is made; os.tmpdir() when absent. */
 temporaryDirectory?: string;
}
/** How many redirects a download follows. */
export const MAX_REDIRECTS: 5;
/** The download size limit when none is given: 512 MiB, the store's archive limit. */
export const DEFAULT_MAX_BYTES: number;
/**
 * Downloads an https URL into the new file `destination` under the shared rules: a host and no user information
 * or fragment for the URL and every redirect, at most MAX_REDIRECTS redirects, credentials dropped at a redirect,
 * the body within `maxBytes` and no file left on failure. A refusal by the rules rejects with `status` INVALID;
 * an HTTP status other than 200 (as `httpStatus`), the network and the file reject without one.
 */
export function download(url: string, destination: string, options?: DownloadOptions): Promise<void>;
export interface PackageStoreCopyOptions {
 /** Keep the execute bit of a file artifact that has one in the source. Entrypoints and executable files in trees always keep it. */
 preserveExecutable?: boolean;
}
/**
 * The engine's package store. Every call rejects with an Error whose `status` is INVALID (a package, id or
 * directory that is not valid, or an artifact over a limit), MISMATCH (a digest that differs, or an upgrade
 * that changes the id or contracts), EXISTS (an install over an installed id) or NOT_FOUND. A missing root is
 * an empty store, made by the first install. Calls on one store are serialized; several processes mutating one
 * root coordinate through withWriter or an explicitly owned PackageWriter.
 */
export interface PackageWriter {
 /** Releases once, reporting ownership mismatch without removing a replacement lock. */
 close(): void;
}
export interface PackageStore {
 /** Hold the native EXT_HOME writer across the callback; await every operation within it. */
 withWriter<T>(home: string, operation: (store: PackageStore) => T | PromiseLike<T>): Promise<T>;
 /** Copies the package in the directory `source`, never over an installed id; resolves with the installed plugin.json, as the source had it. */
 install(source: string, options?: PackageStoreCopyOptions): Promise<string>;
 /** Replaces an installed package with a new revision of the same id and contracts. */
 upgrade(source: string, options?: PackageStoreCopyOptions): Promise<string>;
 /** Installs or replaces the package of the source's id, whatever its contracts. */
 replace(source: string, options?: PackageStoreCopyOptions): Promise<string>;
 /**
  * Installs, or upgrades to, the package in the zip, tar.gz or plain tar file `archive`, which must have the SHA-256
  * `sha256` (64 hexadecimal characters); resolves with the installed plugin.json. Rejects with INVALID (a bad digest,
  * archive or package, or a limit), MISMATCH (another digest, id or content at the installed revision), UNSUPPORTED
  * (zstd, xz, bzip2 or anything not an archive) or MISSING (no such file). A receipt lets a repeat skip the archive.
  */
 installArchive(archive: string, sha256: string, options?: ArchiveInstallOptions): Promise<string>;
 /** Downloads `url` with `download` under the store's maxArchiveBytes into a private directory, then installArchive. */
 installArchiveFrom(url: string, sha256: string, options?: ArchiveDownloadOptions): Promise<string>;
 /** The receipt of an archive install; rejects with NOT_FOUND when there is none. */
 receipt(id: string): Promise<ArchiveReceipt>;
 remove(id: string): Promise<void>;
 /** Reads and verifies one installed package; resolves with its plugin.json. */
 load(id: string): Promise<string>;
 /** The installed ids in byte order, without reading any package. */
 ids(): Promise<string[]>;
 /** Reads and verifies every package. Rejects with the status of the first entry that is not a package directory and of the first package that does not verify. */
 list(): Promise<PackageRecord[]>;
 /** Checks every entry and does not stop at a bad one; each `status` is the engine status verifying it gave (0 verified). Runs nothing and changes nothing. */
 verify(): Promise<PackageCheck[]>;
 /** Reads only the manifests and checks them against their directory names. No artifact is read or hashed, so THE RESULT IS UNVERIFIED and must not be launched or trusted as it stands. */
 listUnverified(): Promise<UnverifiedListing>;
 /**
  * Chooses the entrypoint the installed package `id` offers for `protocol` on a platform, for a package the
  * caller has reviewed. The package is read and verified whole and must serve the exact `contract` and
  * `version`; it is chosen only when its directory digest equals `reviewedDigest` (lowercase hex, as recorded
  * at review), so an empty or changed digest rejects with DENIED and an installed package is never trusted for
  * being installed. Nothing is run. UNSUPPORTED means the package does not serve the contract or has no
  * entrypoint that fits. `os` and `arch` are Go's GOOS and GOARCH names and default to the platform the
  * engine was built for.
  */
 resolveEntrypoint(request: EntrypointRequest): Promise<ResolvedEntrypoint>;
 close(): void;
}
/** What `resolveEntrypoint` is asked: the package, the contract and protocol it must serve, and the digest the caller reviewed. */
export interface EntrypointRequest { id: string; contract: string; version: string; protocol: string; reviewedDigest: string; os?: string; arch?: string }
/** The entrypoint chosen: its name, its artifact's name, the artifact's path under the store and the package digest. */
export interface ResolvedEntrypoint { name: string; artifact: string; path: string; digest: string }
/** One installed package in a report: the entry's id, its directory (the root joined with the entry's name, cleaned), the position of the root that serves it (0 for a store) and its plugin.json as a value. */
export interface PackageRecord { id: string; directory: string; layer: number; manifest: unknown }
/** One entry checked by `verify`, or a problem found by `listUnverified`. */
export interface PackageCheck { id: string; directory: string; layer: number; status: number }
export interface UnverifiedListing { packages: PackageRecord[]; problems: PackageCheck[] }
/**
 * A read-only view over several roots in priority order, highest first, such as a user root before a system
 * root. An id is served from the first root that holds it; a copy in a lower root is shadowed and never read.
 * If the winning copy does not verify, `load` and `list` reject instead of falling back to a lower one. The
 * view never writes, so a system root is never created or modified through it. Roots are compared as cleaned
 * paths: a repeated root throws an Error whose `status` is INVALID from the constructor.
 */
export interface LayeredPackageStore {
 /** Reads and verifies the package from the first root that holds `id`; resolves with its plugin.json and the position of that root. Rejects with NOT_FOUND when no root holds it. */
 load(id: string): Promise<{ manifest: string; layer: number }>;
 list(): Promise<PackageRecord[]>;
 verify(): Promise<PackageCheck[]>;
 listUnverified(): Promise<UnverifiedListing>;
 close(): void;
}
export interface PeerSessionRef { namespace: string; id: string }
export interface PeerAdvertisement { session: PeerSessionRef; socket: string; descriptor: unknown }
export interface PeerRegistration extends PeerAdvertisement { binding_digest: string }
/** The directory of live peers is the caller's: a peer asks it through `peer_directory` events,
 * `{operation, input}` for `peer_list`, `peer_publish` or `peer_withdraw`, which the caller answers
 * with the operation's result (from a ledger store it opens, say) or an error. */
export type PeerConfig =
 {mode: 'directory'} |
 {mode: 'server'; namespace: string; session_id?: string; descriptor: unknown} |
 {mode: 'client'; advertisement: PeerAdvertisement; binding_digest: string};
export interface PeerSelection {
 identity: {id: string; revision: string; version?: string};
 contract: ContractRef;
 operation?: string;
 session?: PeerSessionRef;
}
export interface PeerStatus {
 state: 'idle' | 'starting' | 'ready' | 'running' | 'done' | 'stopping' | 'closed' | 'failed';
 advertisement?: PeerAdvertisement;
 code: string;
 result?: unknown;
}
export interface PeerEvent { seq: number; ticket: number; kind: string; tag?: string; data: unknown }
/** Approve a review or renewal with a null payload. A public error denies it. */
export type PeerAnswer = {ticket: number} & ({payload: unknown} | {error: NonNullable<GuestReply['error']>});
export type PeerStartOptions =
 {operation: 'descriptor'; timeout_ms?: number} |
 {operation: 'call'; request: unknown; timeout_ms?: number} |
 {operation: 'list'; timeout_ms?: number} |
 {operation: 'select'; selection: PeerSelection; timeout_ms?: number};
/** An owned native live-peer object. Event polling runs off the JS thread. */
export interface Peer {
 /** Start one client or directory operation and poll status for its result.
  * A server starts with the default empty options. */
 start(options?: PeerStartOptions): Promise<void>;
 status(): Promise<PeerStatus>;
 events(options?: {timeout_ms?: number; max?: number}): Promise<PeerEvent[]>;
 answer(reply: PeerAnswer): Promise<void>;
 /** Request graceful stop, answering pending events until closed. */
 stop(): Promise<void>;
 /** Releases the handle and joins native workers. Await before dropping a peer. */
 close(): Promise<void>;
}
export function loadEngine(addonPath: string): {
 Host: { new(options: HostOptions): Host; open(options: HostOptions, callOptions?: CallOptions): Promise<Host> };
 Guest: { new(options: GuestOptions): Guest };
 Registry: { new(): Registry };
 Instances: { new<T>(options: InstanceOptions<T>): Instances<T> };
 Streams: { new(options: StreamOptions): Streams };
 Peer: { new(config: PeerConfig): Peer };
 PackageWriter: { new(home: string): PackageWriter };
 withPackageWriter<T>(home: string, operation: () => T | PromiseLike<T>): Promise<T>;
 PackageStore: { new(root: string, limits?: PackageStoreLimits): PackageStore };
 LayeredPackageStore: { new(roots: string[], limits?: PackageStoreLimits): LayeredPackageStore };
 service(operation: string, input: unknown): unknown;
 /** Each throws an Error whose `status` is INVALID, DENIED or EXPIRED when the endpoint is not admitted. */
 endpoint: { check(endpoint: unknown): void; validate(endpoint: unknown, policy?: { schemes?: string[]; maxLifetimeMilliseconds?: number; now?: string }): void };
 directoryDigest(root: string): Promise<string>;
 verifyArtifacts(manifest: unknown, root: string): Promise<void>;
};
