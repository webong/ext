# ADR: Ext as the manager of the software on a machine, offered in layers

Status: living record, started 2026-11-26 and last brought up to date on 2026-12-03. This file mirrors the summary at the top of [issue #231](https://github.com/webong/ext/issues/231), which stays open to track the thinking on what ext is becoming. Updates land here as that thinking moves.

## Context

The README opens with "Ext is a toolkit for building extensible software." The code has outgrown that line:

- **The C core is the engine.** `lib/plugin` is the main plugin engine and `lib/ledger` the graph store, recorder and supervisor. New engine and host features land in C first, with their fixtures, and reach the bindings after. Go binds the C libraries like every other language does, through cgo, the ccgo translation or purego ([library opener ADR](adr-library-opener.md), decision 8, 2026-11-23), and production Go sessions run on the C host. The pure-Go engine remains only as a conformance reference. Swift, Java, C#, Rust, Node, Zig, Python, Ruby, PHP and Lua are hosts or guests on the same contract.
- **`ext` is the only public executable, and a dispatcher.** CTX (contexts), CTN (content) and CTO (containment) are products built on Ext and installed as Ext packages. Each ships a private package guest from `src/<product>/plugin/`, and `ext ctx`, `ext ctn`, `ext cto` and `ext sandbox` resolve through the package store like any other command ([one public `ext` command](adr-ext-command.md)). Installing a command package extends the CLI without a rebuild.
- **Products talk only over Ext.** A product never imports another product module. CTN asks CTO to admit its runners through `cto.admission/v1`, and ext answers that reverse call by routing it to the provider the package plan binds to CTN's requirement (`cmd/ext/internal/pkgcmd/route.go`). Nothing is chosen by package name. It is the first product-to-product route, and the model for the rest.
- **Adapters live outside ext.** About 60 adapters moved on 2026-11-27, with their history, into the xallet adapter repositories ([adapter repositories](adapter-repositories.md)): `xallet/tab` (browsers, AI providers, coding agents, model runtimes), `xallet/zip` (package and version managers, language runtimes, toolchains), `xallet/vat` (containers, VMs, clusters, cloud, databases) and `xallet/tip` (audio, display, secrets, `systemd`, `ffmpeg`). Each ships as a sealed Ext package. Ext keeps the contracts, package trust and invocation they build on.
- **Packages are the unit of everything:** the `ext.io/v1` manifest, the `ext.io.pc/v1` runtime protocol, pinned archives, sources kept separate from trust, a registry release path, capability-based install, sealed guests and package authoring.
- **Containers stay out of ext.** CTO defines the sandbox contract in `src/cto/sandbox` ([sandboxing ADR](adr-sandboxing.md)). CTO is one Go module and the contract is a package of it. Container and OCI engine code lives in [`github.com/webong/workload`](https://github.com/webong/workload), whose OCI library ([workload#2](https://github.com/webong/workload/issues/2), first milestones merged in workload#3) reports through `src/cto/sandbox`.
- **The first product modules are published:** `src/ctn/v0.1.0`, `src/cto/v0.1.0` and `pkg/ext-go/cgoengine/v0.6.0`, alongside the `ext-plugin` and `ext-ledger` library releases.

So the project needs a statement of what ext is, both to guide what gets polished first and to explain it to newcomers.

## Current position

**Ext lets software expose, discover and use capabilities across programs and languages.** Embed its libraries in an application, or use the `ext` CLI to install, connect and manage packages.

**Managing the software on a machine is Ext's first complete user experience, not its whole identity** (from the 2026-11-28 comment on #231). Ext brings software managed by different tools into one inventory, with explicit provenance, policy and actions. It does not replace those managers. "Manager of package managers" is the flagship story; applications that embed Ext for their own capabilities, guests and mobile hosts are just as central to the architecture.

Ext delivers this as a stack. Each layer is useful on its own, and the layers are a product map, not a chain every user must climb.

| Layer | What ext offers | Who uses it directly | Where it lives |
|---|---|---|---|
| **5. Experience** | One CLI: `ext commands`, `ext which`, `ext <command>`, and the products it dispatches to (`ext ctx`, `ext ctn`, `ext cto`). Later, agent and IDE integrations | End users, scripts, agents | `cmd/ext`, the only public executable; the products in `src/` ship as Ext packages |
| **4. Machine management** | Inventory, install, update and govern software across package managers, under one trust model | Developers, teams, CI | `ext package` / `source` / `bundle` / `resource`, plus manager adapters |
| **3. Capability catalog** | Adapters that put browsers, containers, AI providers, keychains, audio, display and SDKs behind contracts | Anyone who needs "a browser" or "a container runtime" without caring which one | [Adapter repositories](adapter-repositories.md): `xallet/tab`, `zip`, `vat`, `tip` |
| **2. Distribution** | Package format, pinned archives, sources, registry, sealed guests, authoring, provenance | Package authors, hosts | Package store, registry, authoring tooling |
| **1. Runtime** | Plugin contracts, invocation across languages, routing between packages, dependency resolution, trust and approval, supervision, ledger | App developers embedding ext | C core in `lib/` plus the language bindings |

Rules that hold at every layer:

- A layer depends only on layers below it, never above, and need not use all of them. `lib/plugin` and `lib/ledger` are each usable alone; neither imports the other. The CLI is one host of the runtime, adapters and products are packages, and machine management is adapters plus the ledger.
- Each layer is a separate way in. An embedder can use layer 1 without the CLI. A shell user can stay at layer 5 without ever seeing the C core.
- Packages, products included, reach each other only through Ext: declared requirements, routed by the package plan, never by importing or launching one another by name.
- Trust and the ledger run through every layer. Installing never grants permission to run, and the host keeps policy, selection and lifecycle.
- Anything specific to a product, provider, browser or native tool belongs in its adapter. Shared Ext libraries own contracts and mechanics; hosts own selection and policy.

### Keep identity and authority precise

These distinctions, from the 2026-11-28 comment, shape the open questions below:

1. **An Ext package is distinct from the software it manages.** Trusting a Homebrew adapter does not trust everything it can install.
2. **A capability is distinct from an installation.** PostgreSQL in Docker and PostgreSQL from Homebrew may satisfy the same requirement while remaining separate installations with different scopes, endpoints and constraints.
3. **An observation is distinct from permission.** Graph records and relationships grant no authority to execute or modify software.

"One trust model" means one way to express and enforce scoped decisions. Package integrity, invocation approval and administrative privilege remain separate decisions.

## The four verbs

As the manager of managers, ext should offer the same verbs across every source. These are objectives; each becomes a claim only when a workflow demonstrates it.

1. **Inventory:** what is installed, from which manager, which version, and what owns it.
2. **Resolve and install:** "I need Node 22 and Postgres", with the provider chosen by host policy and by what is already present.
3. **Govern:** trust, pin, audit and approve across managers, with ledger reconciliation as drift detection.
4. **Act:** update, remove and run software consistently, without learning each tool's CLI.

Foundations are not workflows. Graph storage and reconciliation do not by themselves give a continuous inventory ([Ext graph ADR](adr-ext-graph.md) leaves publishing observations to applications), and having manager adapters does not by itself give uniform update, rollback or privilege semantics.

## Positioning

| Tool | Overlap | Where ext differs |
|---|---|---|
| mise / asdf | Multi-runtime version management | Covers far more than runtimes, and adds trust and a ledger |
| topgrade | "Update everything" across managers | Has a model, inventory and policy, not just update commands |
| Nix / devbox | Reproducible environments | Wraps existing managers instead of replacing them |
| winget / Homebrew bundle | Declaring what to install | Works across managers and operating systems, and can be embedded |
| osquery | Machine inventory | Can act, not only observe |
| MCP | Capability exposure for agents | Adds packaging, trust, supervision and native execution |

## Consequences

- **README and docs** open with the capability framing, with managing a machine as the first thing to try. The plugin and runtime story explains how it works. Docs are organised by how people come in: "manage your machine" (layers 4–5), "write an adapter or package" (layers 2–3) and "embed ext" (layer 1).
- **Versioning splits by layer.** The layer-1 ABI carries the strongest stability promise. Products version as their own modules (`src/ctx`, `src/ctn`, `src/cto`) and ship inside the `ext-v*` release. Layer-3 adapters release independently from their own repositories through the package registry.
- **Adapter tiers.** A small set is kept excellent, with conformance tests against the real tools. The rest are marked community or experimental, which caps the maintenance burden.
- **The first visible feature is inventory across managers.** It is read-only, low risk, and immediately useful.

## Open questions

1. **Authoritative or observing?** Is ext the only path for changes, or does it watch and govern what other managers do? The proposal is to start observing: reconcile state from brew, pip, npm and the rest, and become authoritative for each capability only when hosts opt in.
2. **Capability identity across managers.** "Postgres from brew", "postgres in Docker" and "Postgres.app" have to resolve to the same capability with different providers. What is the identity model on top of capability-based install?
3. **The first managers to make excellent.** Proposed: Homebrew, npm/nvm, pip/python, Docker/Podman and one SDK (Xcode or Android).
4. **Privilege.** System managers (apt, systemd, OS installers) need root or admin. How does the trust model cover privilege escalation as well as permission to run?
5. **Lead story for adoption.** Is the flagship demo a shell user ("see everything on my machine") or an agent ("an agent installs a capability, the host approves it, the ledger records it")?
6. **Breadth vs depth.** How many bindings and adapters stay first-class while the core is still moving?

## Alternatives considered

- **Runtime only (embeddable plugin system).** This is accurate for layer 1 but undersells what users see, and it places ext in a crowded field (WASM component model, Extism, COM/XPCOM).
- **Catalog only (one CLI over machine tools).** This is useful, but without layers 1–2 it is a wrapper collection with an open-ended maintenance burden and no trust or distribution story.
- **Registry first.** A registry needs network effects that only the layers above it can bring.
- **Manager of package managers as the whole identity.** Memorable, but too narrow as the umbrella definition: it leaves out the applications that embed Ext, which the architecture serves just as much. It is kept as the flagship experience instead.

Presenting these as layers of one system, rather than picking one, matches the architecture that already exists.

## History

- **2026-11-26:** started.
- **2026-11-28:** comment on #231: machine management as the first complete experience, not the whole identity; foundations versus workflows; identity and authority distinctions; a two-manager inventory milestone.
- **2026-12-03:** brought up to date with products as Ext packages behind the one `ext` executable, adapters in the xallet repositories, the C engine as the main engine with Go binding it, product-to-product calls over Ext (`cto.admission/v1`), CTO as one module, the first product module tags, and container code kept in workload.
