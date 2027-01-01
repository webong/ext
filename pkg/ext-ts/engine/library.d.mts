/// <reference lib="esnext.disposable" />
/** One of the engine's C libraries (`ext_ledger`, `ext_agenda` and any that follows), for Node.js,
 * Bun and Deno. What a library can do, and what each operation takes and returns, is its
 * `description`. To run addons use `ext-io/plugin/engine`, which serves their callbacks as well. */
export type Input = Record<string, unknown>;
/** A library refused or failed: `code` is its code by name ("invalid", "not_found", ...), and
 * "closed" for an object that `close` has ended. */
export class EngineError extends Error { code: string }
export interface LibraryOptions {
 /** The shared library. By default the environment's `<PREFIX>_LIBRARY` (`EXT_LEDGER_LIBRARY`), or
  * `lib<prefix>` where the system's loader looks. */
 path?: string;
 /** The Node-API addon built from `library.c`, for a Node.js without `node:ffi`; by default the
  * environment's `EXT_LIBRARY_ADDON`. Bun and Deno need none. */
 addon?: string;
}
export class Library {
 constructor(name: string, options?: LibraryOptions);
 readonly name: string;
 /** The library's own description (its interface.json). */
 readonly description: any;
 /** Runs one of the library's own operations and returns its result. */
 call(operation: string, input?: Input): any;
 /** As `call`, on a worker thread: the event loop goes on while the library works or waits. */
 callAsync(operation: string, input?: Input): Promise<any>;
 /** Opens an object of `kind`. A `LibraryObject` as a value stands for its handle, and is kept open
  * while the new one is. */
 open(kind: string, config?: Input): LibraryObject;
}
/** An object a library opened, closed by `close`, by `using`, or some time after nothing refers to it. */
export class LibraryObject {
 private constructor();
 readonly library: Library;
 readonly kind: string;
 /** Runs one operation and returns its result. It blocks the thread until the library answers. */
 call(operation: string, input?: Input): any;
 /** As `call`, on a worker thread: for an operation that waits. Where the operation takes
  * `timeout_ms`, that bounds the wait. Each pending call takes a thread of its own. */
 callAsync(operation: string, input?: Input): Promise<any>;
 /** Closes the object; closing it again does nothing. Throws `busy` while another open object is
  * built on it, and then it stays open. */
 close(): void;
 [Symbol.dispose](): void;
}
