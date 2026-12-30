# Native libraries

`lib/` holds libext, the portable C libraries every binding in `pkg/` is built on.
Nothing lives at this level: no source, no build file, no repository-wide policy.
Agenda, Pledge and Surface share portable C sources in the repository's `util/`
directory and compile each utility into their own binaries.

| Library | Built with | Contents |
| --- | --- | --- |
| [`pledge`](pledge/README.md) | CMake | Portable addon/plugin engine: contract validation, host sessions, guests, streams, instances, package services and runtime backends, as static and shared libraries with public C headers |
| [`ledger`](ledger/README.md) | CMake | Portable graph store, recorder and supervisor, with host-resource collection and private volumes |
| [`agenda`](agenda/README.md) | CMake | Workflow definitions, run transitions and claims expressed as Ext graph transactions |
| [`surface`](surface/README.md) | CMake | The rules of the desktop contracts and the desktops of a provider. Not part of the engine |

The language bindings and platform packages live under `pkg/`. A platform package
also carries that platform's native mechanisms (web, intelligence, actions and
networking) in the platform's own language: `pkg/ext-darwin` in Swift,
`pkg/ext-android` in Java, `pkg/ext-windows` in C# and `pkg/ext-linux` in C. Ext
resource guests, which sit beside the platform library they serve, adapt both to
versioned capabilities, and an application can use either directly.
