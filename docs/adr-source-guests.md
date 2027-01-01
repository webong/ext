# Source guests in the host's interpreter

Status: accepted (2026-12-28) and implemented. Go's runtime is `pkg/ext-go/yaegi` (`go-source`); Lua's,
PHP's, Ruby's and Python's are each host's `source` (2026-12-29): `engine:source` in `pkg/ext-lua`'s
`ext_io.host` (`lua-source`), `Engine::source()` in `pkg/ext-php`'s `EXT\IO\Host` (`php-source`),
`Engine#source` in `pkg/ext-ruby`'s `EXT::IO::Host` (`ruby-source`) and `Engine.source` in
`pkg/ext-python`'s `ext_io.host` (`python-source`). JavaScript's is `new engine.Host({source})` in
`pkg/ext-ts`'s `ext-io/plugin/engine` (`js-source`, 2027-01-01).

## Context

An addon written in an interpreted language reaches a host today in one of two ways: as a JSON-line
guest started as a child process, or compiled to a C ABI library or a Wasm ABI guest
([hosts and guests in every language](adr-hosts-in-every-language.md), decision 1). Go has a third:
a package of Go source that the host interprets in its own process, with yaegi, behind the engine's
session ([pkg/ext-go/yaegi](../pkg/ext-go/yaegi/README.md)).

Nothing in that route is particular to Go. The PHP, Ruby, Python and Lua hosts already run inside
their language's interpreter, and each SDK's guest already separates what it does from how frames
reach it: `handshake()` answers `session.hello` with the descriptor and `invoke(request)` returns
the response envelope, and `serve` only carries frames between stdio and those two methods. A host
in the same language can call them directly.

Gateway's Planner built this first for PHP, as product code (its PHP companion lifecycle guide,
in the webong/gateway repository). It ended with two modes: `static`, a handler that came in
through the application's own Composer install and runs in Planner's process, and `dynamic`, a
reviewed `ext.package/v1` whose PHP runs as a `php-jsonline` process, either a fresh process per
call or one warm process per package revision. Planner kept package-delivered PHP out of its own
process for reasons that hold for every interpreter: no boundary, one copy of each class per
process, no unloading, and no way to stop a call at its deadline.

Nothing in it is particular to Gateway either: any host in these languages can use one runtime
rather than keep its own, so this belongs to Ext.

## Decisions

1. **Ext owns the source runtimes.** A source guest is a package entrypoint whose runtime is
   `<language>-source` and whose artifact is a tree: `go-source`, then `lua-source`, `php-source`,
   `ruby-source`, `python-source` and `js-source`. The runtime, its loader and its limits live in that language's
   SDK beside its host (`pkg/ext-lua`, `pkg/ext-php`, `pkg/ext-ruby`, `pkg/ext-python`), as yaegi's
   live in `pkg/ext-go/yaegi`. Products and any other host use these runtimes and do not define
   their own; what each decides is which packages may run in its process.

2. **The guest is the SDK guest.** A source guest is written against the same SDK as the language's
   JSON-line guest, with the same descriptor and handler. The tree holds one entry file at its root,
   and evaluating it gives the host the guest; each SDK's guide fixes the file's name and how it
   gives the guest, as yaegi fixes the `ExtPlugin` factory. One source tree can be shipped under
   both a process entrypoint and a source entrypoint.

3. **The engine still runs the session.** The host opens an ordinary engine host session whose
   backend is an extension (`EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT` in `ext_pledge_host.h`): connect
   evaluates the entry file and answers with `handshake()`, invoke calls `invoke(request)`, and
   close stops admitting calls. The engine keeps doing what it does for every backend: the verify
   and authorize policies, the handshake check against the descriptor, request and response
   validation, deadlines and the session's lifecycle. The engine calls an extension's invoke on
   the thread that called `ext_pledge_host_invoke`, so the callbacks are of the same kind as the
   policies each host already takes: FFI callbacks in PHP, `ctypes` callbacks in Python (which take
   the GIL), callbacks into the host's state from Lua's C module, and, in Ruby, callbacks that take
   the VM lock back after the host's native extension released it. No engine change is needed: an
   entrypoint may name a tree under any runtime but `process`, and the runtime is free text that
   the host's environment profile selects.

4. **Loaded only after verification, from what was verified.** As yaegi does, the host re-verifies
   the installed package, runs its verify policy, reads the tree once into memory, holds what it
   read to the artifact's digest, and evaluates that, never the files on disk afterwards. Lua loads
   text only (`load` with mode `"t"`, or a refusal of the bytecode signature where `load` takes no
   mode), so a package cannot hand the VM bytecode.

5. **The host chooses; the package only offers.** A host lists `<language>-source` in the runtimes
   it passes to entrypoint selection only when it is willing to run that package in its own
   process, so a package with both entrypoints runs as a source guest on one host and as a process
   on another. The default for a package is a process session. An open session keeps its process
   warm across calls, which covers most of what in-process execution saves. A host that keeps
   Gateway's rule runs in-process only the code its own application installed, and starts
   everything that arrives as a package as a process.

6. **The trust is the host's, said plainly.** A source guest has the host process's access, as a C
   ABI guest does. Where the language can enforce a limit, the runtime enforces it and the host
   chooses it: yaegi limits imports to an allow-list, and the Lua runtime evaluates the guest in an
   environment table holding only what the host grants, with `io`, `os`, `debug`, `package`,
   `load`, `loadfile` and `dofile` left out unless granted, and a `require` that loads only the
   guest SDK and the tree's own modules unless the standard one is granted. PHP, Ruby and Python have no
   such mechanism, and their runtimes do not claim one: Python subinterpreters separate module
   state but are not a security boundary, and Ruby's `load(path, true)` keeps only the file's own
   top-level constants out of `Object`.

7. **The limits are part of each runtime's guide.**
   - *One copy per process.* PHP cannot declare a class twice, and Ruby constants and Python's
     `sys.modules` are shared, so two guests that bundle different versions of one library cannot
     both be loaded, and neither can a guest whose library conflicts with the host's. The PHP and
     Ruby runtimes scan a tree before evaluating it (PHP's tokens; Ruby's parse, through Ripper)
     and refuse one that would declare a class, function, constant or top-level method the
     process already has, from the host or a loaded tree, rather than let the language fail
     later. Python imports each tree as a package of its own, so the modules a tree ships never
     collide with another tree's; what it imports from outside the tree is the process's.
   - *No unloading.* Loaded code stays until the process ends, as for a C ABI guest; replacing a
     package's revision means a new process (Gateway reloads Planner after a static companion
     changes). A tree is evaluated once per process, and every host of it shares its guest.
   - *Deadlines.* The engine stops waiting at the deadline and closes the session, but cannot stop
     interpreted code that does not return. Lua can: a count hook (`lua_sethook`) raises an error in
     the guest at its deadline, and at every instruction after, so the guest cannot catch it. LuaJIT
     runs no hooks inside compiled traces, so the guest's state runs with its compiler off. Neither
     stops a call inside a C function (`string.rep`, a pattern match). PHP, Ruby and Python
     guests must cooperate, as a C ABI guest must.
   - *Frames (2026-12-30).* The first source backends declared no frames, so the engine refused a
     descriptor that lists progress or reverse operations. Each now creates its extension with
     `EXT_PLEDGE_BACKEND_FRAMES`: a call's link hands the guest's progress frames to
     `ext_pledge_host_backend_progress` and its reverse requests to
     `ext_pledge_host_backend_reverse_admit` and `_run`, which check them as they check a
     process's, and a source guest reports progress and calls its host as it does over stdio. The
     engine delivers the events and runs the hooks on the thread making the call. In caller-thread
     mode it now holds events to that rule too: one another thread hands over (the reader of a
     process, a backend's own thread) is queued for the calling thread, which delivers it while it
     waits. Ruby's engine calls run on a helper thread, so a Ruby source guest hands its frames
     back to that thread and serves the hooks they run meanwhile. Every host's call takes a
     progress callback for any guest.

8. **Held to the same cases.** Each source runtime runs its language's conformance guest as a
   source guest and as a process guest, and both must answer the same: every case of the shared
   host cases (`lib/pledge/testdata/v1/host-cases.json`) runs on the conformance guest as a source
   tree (`test_source` in each SDK's tests, from `scripts/host-cases.sh`), beside the cases the
   reference guests answer as a process and a C ABI library. The frames conformance guest
   (`lib/pledge/testdata/v1/frames-descriptor.json`) runs the same way, as a process and as a
   source tree, through each host (`test_frames_host` in Python, Lua and Ruby, `FramesHostTest` in
   PHP).

## Order

1. Lua first, because it can enforce both an allow-list and a deadline, and so is the one runtime
   that matches yaegi's limits.
2. PHP next, for a host that already runs handlers in its own PHP process, so that it can select
   them as source guests rather than keep a registry of its own.
3. Ruby and Python after, each as its host needs it.

All four were built together (2026-12-29).

JavaScript followed (`js-source`, 2027-01-01), for a host that is a Node.js program. It differs in two
ways. Its backend is the described interface's `events` kind rather than a C callback: the engine asks
`backend_connect` and `backend_invoke` as events on Node's own loop, since a callback on an engine thread
could not run JavaScript, and the guest is served by the SDK's `serveGuest` over memory, so its frames take
the path a process's take. And its modules come from memory through `module.registerHooks`, under URLs of
the tree's own, so as in Python two trees never collide, and each has its own copy of what it ships.

.NET is not on this list: its guests are compiled, and a collectible `AssemblyLoadContext` would be
a separate decision, since it is the one route here that could unload.

## What would change this

An interpreter that gains a real boundary inside one process (an isolate with its own heap and a
way to end it, such as a PHP or Python one) would let that runtime enforce limits as Lua does, and
its guide would say so. A host that needs many versions of one package side by side should use
process sessions, which this does not replace.
