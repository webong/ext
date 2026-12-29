# ADR: Ext as the manager of the software on a machine, offered in layers

Status: living record, started 2026-11-26 and last brought up to date on 2026-12-28. This file mirrors the summary at the top of [issue #231](https://github.com/webong/ext/issues/231), which stays open to track the thinking on what ext is becoming. Updates land here as that thinking moves.

## Context

The README opens with "Ext is a toolkit for building extensible software." The code has outgrown that line:

- **The C core is the engine: pledge, ledger and Agenda.** `lib/pledge` lets programs talk to each other (the addon engine), `lib/ledger` lets them find each other (the graph store, recorder and supervisor) and `lib/agenda` lets them work together (versioned workflow graphs that propose ledger transactions; [Agenda ADR](adr-agenda.md)). None of the three depends on or names another; callers compose them. New engine and host features land in C first, with their fixtures, and reach the bindings after. Go binds the C libraries like every other language does, through cgo, the ccgo translation or purego ([library opener ADR](adr-library-opener.md), decision 8, 2026-11-23), and production Go sessions run on the C host. The old Go session survives only as a test harness. Swift, Java, C#, Rust, Node, Zig, Python, Ruby, PHP and Lua are hosts or guests on the same contract.
- **Addon is the word for what is built on the engine** (decided 2026-12-21). An addon is a program that makes its pledge, a contract, over `ext.io.pc/v1`: every product, adapter and guest is one. *Addon* replaces *plugin*; names that still say plugin are renamed as their code is touched, and the wire (`ext.io.pc/v1`, `plugin.json`) keeps its names.
- **`ext` is the engine's command, and it knows no product.** CTX (contexts), CTN (content) and CTO (control) are products built on Ext. Each is a program (`src/<product>` is `package main`) that is its own CLI: a person runs `ctx`, `ctn` or `cto` directly, and `ext` has no command for any of them (decided 2026-12-24, [products as programs](adr-products-as-programs.md)). A product that serves a contract (CTN, CTO) is also an Ext package for it, started on the command socket its entrypoint declares. Every product is a package that ext installs, upgrades, trusts and removes, CTX's carrying only its program and a launcher (#373) (decided 2026-12-28, [ext installs the products](adr-products-as-programs.md#ext-installs-the-products-decided-2026-12-28)). Installing an addon command package still extends ext's CLI without a rebuild ([one public `ext` command](adr-ext-command.md)).
- **Products talk only over Ext.** A product never imports another product module. CTN asks CTO to admit its runners through `ext.sandbox.admission/v1`, and the host (CTN itself, over the engine's execution graph) routes that call to the provider the package plan binds to CTN's requirement (`lib/pledge/src/interface_graph.c`). Nothing is chosen by package name. It is the first product-to-product route, and the model for the rest.
- **Adapters live outside ext.** About 60 adapters moved on 2026-11-27, with their history, into the xallet adapter repositories ([adapter repositories](adapter-repositories.md)): `xallet/tab` (browsers, AI providers, coding agents, model runtimes), `xallet/zip` (package and version managers, language runtimes, toolchains), `xallet/vat` (containers, VMs, clusters, cloud, databases) and `xallet/tip` (audio, display, secrets, `systemd`, `ffmpeg`). Each ships as a sealed Ext package. Ext keeps the contracts, package trust and invocation they build on.
- **Packages are the unit of everything:** the `ext.io/v1` manifest, the `ext.io.pc/v1` runtime protocol, pinned archives, sources kept separate from trust, a registry release path, capability-based install, sealed guests and package authoring.
- **Containers stay out of ext.** CTO defines the sandbox contract in `src/cto/sandbox` ([sandboxing ADR](adr-sandboxing.md)). CTO is one Go module and the contract is a package of it. Container and OCI engines live in runners outside ext, which report through `src/cto/sandbox`; ext names and depends on none of them.
- **Products ship as programs, not libraries.** `ctx`, `ctn` and `cto` are binaries, each also the Ext package it seals and released on its own (`ctx-vX.Y.Z`, `ctn-vX.Y.Z`, `cto-vX.Y.Z`); their Go modules are not published (decided 2026-12-28), and the tags they had (`src/ctn` and `src/cto` v0.1.0 and v0.2.0) stay for the consumers that import their contract packages until those move to generated bindings. The Go modules that are published are the `pkg/ext-go` SDK, alongside the `ext-pledge`, `ext-ledger` and `ext-agenda` library releases.

So the project needs a statement of what ext is, both to guide what gets polished first and to explain it to newcomers.

## Current position

**Ext lets software expose, discover and use capabilities across programs and languages.** Embed its libraries in an application, or use the `ext` CLI to install, connect and manage packages.

**Managing the software on a machine is Ext's first complete user experience, not its whole identity** (from the 2026-11-28 comment on #231). Ext brings software managed by different tools into one inventory, with explicit provenance, policy and actions. It does not replace those managers. "Manager of package managers" is the flagship story; applications that embed Ext for their own capabilities, guests and mobile hosts are just as central to the architecture.

Ext delivers this as a stack. Each layer is useful on its own, and the layers are a product map, not a chain every user must climb.

| Layer | What ext offers | Who uses it directly | Where it lives |
|---|---|---|---|
| **5. Experience** | `ext commands`, `ext which`, `ext <addon command>` for the engine, and each product's own CLI (`ctx`, `ctn`, `cto`), which ext does not dispatch to. Later, agent and IDE integrations | End users, scripts, agents | `ext` (`bin/cmd`, C++) for the engine; the products in `src/` are programs of their own |
| **4. Machine management** | Inventory, resolve, install, update and govern software across package managers, under one trust model | Developers, teams, CI | `ext package` (`inventory`, `claims`, `resolve`) / `source` / `bundle` / `resource`, plus manager adapters |
| **3. Capability catalog** | Adapters that put browsers, containers, AI providers, keychains, audio, display and SDKs behind contracts | Anyone who needs "a browser" or "a container runtime" without caring which one | [Adapter repositories](adapter-repositories.md): `xallet/tab`, `zip`, `vat`, `tip` |
| **2. Distribution** | Package format, pinned archives, sources, registry, sealed guests, authoring, provenance | Package authors, hosts | Package store, registry, authoring tooling |
| **1. Runtime** | Addon contracts, invocation across languages, routing between packages, dependency resolution, trust and approval, supervision, ledger, workflows | App developers embedding ext | C core in `lib/` plus the language bindings |

Rules that hold at every layer:

- A layer depends only on layers below it, never above, and need not use all of them. `lib/pledge`, `lib/ledger` and `lib/agenda` are each usable alone; none imports or names another. The CLI is one host of the runtime, adapters and products are packages, and machine management is adapters plus the ledger.
- Each layer is a separate way in. An embedder can use layer 1 without the CLI. A shell user can stay at layer 5 without ever seeing the C core.
- Packages, products included, reach each other only through Ext: declared requirements, routed by the package plan, never by importing or launching one another by name.
- Trust and the ledger run through every layer. Installing never grants permission to run, and the host keeps policy, selection and lifecycle.
- Anything specific to a product, provider, browser or native tool belongs in its adapter. Shared Ext libraries own contracts and mechanics; hosts own selection and policy.
- A contract never assumes whether its caller is a person or a program. A person reaches Ext through an app or the CLI, and a program (an agent, a test, automation) through the same contracts; both get the same consent, boundary reporting and capability reporting. Who approves a call, and how its results are shown, belongs to the host.

### Keep identity and authority precise

These distinctions, from the 2026-11-28 comment, shape the decisions below:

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

### Where each verb stands (2026-12-28)

| Verb | Demonstrated | Released in | Still to do |
|---|---|---|---|
| **1. Inventory** | Done: the first milestone. `ext package inventory [scan]` across the six managers of decision 3, published to the `ext.inventory.*` ledger namespaces ([inventory ADR](adr-inventory.md)) | `ext-v0.4.2`; adapters `homebrew`, `nvm`, `python`, `xcode`, `android` (xallet/zip) and `docker`, `podman` (xallet/vat) | — |
| **2. Resolve** | Done (#332, #352): adapters claim installations as capabilities (`jdk`, `xcode`, `android-ndk`), recorded in `ext.capability.*`; `ext package resolve` supports extended version ranges (`=`, `>=`, `>`, `<=`, `<`, `^`, `~`), SemVer prereleases, and manifest `capabilityRequirements` (`--package <id>`) ([resolve ADR](adr-resolve.md)) | `ext-v0.4.2` (v1); post-v1 in `ext-v0.6.1` (#352); xallet/zip `android-v0.2.0`, `xcode-v0.2.0`, `jvm-v0.1.0` | None in ext: capability names are opaque and Ext keeps no catalog of them (decided 2026-12-28, [resolve ADR](adr-resolve.md#remaining-open-questions-post-v1)); what an unprefixed name such as `node` promises is agreed by the adapters that claim it |
| **2. Install** | Done in `ext`: `ext.action/v1` (prepare, execute, verify) supports pinned local and pinned HTTPS network sources under Agenda approval, granted elevated plans in `lib/agenda` + `src/ctx/action`, per-action elevation grants (`ext.grants/v1`), `ext.privilege` audit ledger, POSIX/macOS/Windows elevators, and read-only `install_fallback` reporting in `ext package resolve` ([adapter actions](adr-adapter-actions.md), [privilege ADR](adr-privilege.md)) | xallet/zip `python-v0.2.0`; `ext` core in `ext-v0.6.1` | External adapter coverage: `action` in the other five managers (`xallet/zip#7`, `xallet/vat#4`) and first elevated adapter operation (`xallet/zip#8`) |
| **3. Govern** | Done in `ext`: `ext.govern` records consumer capability bindings, pinned (frozen at the bound version) or unpinned (following updates within the binding's constraint), and rules that require a pin or a version range for a consumer and capability, either of which may be `*` (`govern_rule_set`, `govern_rule_unset`, `govern_rules`); `govern_bind` refuses a binding a rule forbids, and `govern_drift` reports each binding as ok, updated, drifted, missing or unscanned, checking versions, rules and the installation's live paths through resolve. `ext package govern <bind\|unbind\|bindings\|rule\|rules\|drift\|audit>` unifies package trust, elevation grants, `ext.privilege` audit records, rules and binding drift ([govern](govern.md)) | `ext-v0.6.1` (v1); rules and live paths in `ext-v0.7.0` (#367) | Applying the rules when an action installs or updates software (today they hold at `govern bind` and in `drift`) |
| **4. Act** | Done in `ext`: `ext.action/v1` intents name `install`, `update`, `remove` or `run`, with per-action inputs (a pinned source for install and update, `args` for run) and verified effects (presence, or absence for remove) decided in `lib/agenda` and the CTX coordinator (`src/ctx/action`), through the same approval, elevation and claim-guarded execution. CTX and adapters exchange `ext.io/v1` envelopes for every phase ([adapter actions](adr-adapter-actions.md#operations)) | `ext-v0.6.1` | Adapter implementations on `ext.io/v1` (`xallet/zip#7`, `xallet/vat#4`), including the `python` adapter's move from the former wire |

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
- **Versioning splits by layer.** The layer-1 ABI carries the strongest stability promise. Products are programs, not published Go modules: they are not in the `ext-v*` release, which carries `ext` and the engine's libraries only. Each product has a release of its own (`ctx-vX.Y.Z`, `ctn-vX.Y.Z`, `cto-vX.Y.Z`, decided 2026-12-28): per target, its sealed package and an archive of the program alone, with `index.json`, the package source that pins every package by digest, as its citation until `ext bundle fetch` reads packages; the tag is the version and the Go module is never tagged ([ext installs the products](adr-products-as-programs.md#ext-installs-the-products-decided-2026-12-28)). From a checkout, `scripts/install-product.sh` seals and installs the same packages. Layer-3 adapters release independently from their own repositories through the package registry.
- **Adapter tiers.** The managers in decision 3 are kept excellent, with conformance tests against the real tools. The rest are marked experimental, which caps the maintenance burden.
- **The first visible feature is inventory across managers** (see [First milestone](#first-milestone)). It is read-only, low risk, and immediately useful.

## Decisions

The six questions left open on 2026-11-26 were decided on 2026-12-03.

1. **Observe first; authoritative only by opt-in** (decided 2026-12-03). Ext reads and reconciles the state of brew, npm, pip and the other managers, and does not become the only path for changes. A host can opt in to make ext authoritative for a capability. A failed or partial scan is incomplete evidence, never a removal.
2. **Capabilities and installations are separate records, linked, never merged** (decided 2026-12-03). A capability is a contract requirement. An installation is identified by its manager, its scope, the manager's own package id and its version. The ledger links each installation to the capabilities it provides. "Postgres from brew", "postgres in Docker" and "Postgres.app" are three installations that may satisfy the same requirement.
3. **Six managers made excellent together** (decided 2026-12-03): Homebrew, npm/nvm, pip/python, Docker/Podman, Xcode and the Android SDK. Each is held to conformance tests against the real tool. The Android SDK adapter was written for this in `xallet/zip` (xallet/zip#1).
4. **Privilege is its own per-action grant** (decided 2026-12-03). An adapter declares which operations need elevation. Elevation is approved separately from package trust and from permission to invoke. The OS does the escalating (sudo, polkit, UAC), ext never holds root, inventory runs unprivileged, and the ledger records every elevated action. The contract is [the privilege ADR](adr-privilege.md).
5. **One flagship workflow, shown two ways** (decided 2026-12-03). The same read-only inventory across managers is demonstrated by a shell user through `ext` ("see everything on my machine") and by an embedded host or agent. Installing under host approval, recorded in the ledger, follows on that workflow.
6. **Freeze the language tiers; few first-class adapters** (decided 2026-12-03). The language tiers in the [architecture ADR](adr-architecture.md#language-tiers) stay as they are, and no language is promoted while the core is still moving. Only the managers in decision 3 are first-class adapters. The rest of the xallet adapters are marked experimental. The marker is the adapter metadata key `stability` (`stable` or `experimental`, the default; see [the adapter API](adapter-api.md)).

## First milestone

Inventory across the managers in decision 3, read-only:

1. Query the manager adapters through a shared, versioned inventory contract.
2. Keep each installation's manager, scope, version and provenance (decision 2).
3. Publish observations into the ledger.
4. Reconcile a complete, successful scan. Treat a failed or partial scan as incomplete evidence (decision 1).
5. Explain the source and coverage of every result.
6. Run the same workflow through an embedded host and through the `ext` CLI (decision 5).

Fixtures pin identity, scan completeness, duplicate observations and deletion semantics before more adapters are covered. The contract is [the inventory ADR](adr-inventory.md), accepted on 2026-12-05. The milestone is done and released: the adapters on 2026-12-06 and the `ext` binary with `ext package inventory` in `ext-v0.4.2` (2026-12-21).

## Alternatives considered

- **Runtime only (embeddable plugin system).** This is accurate for layer 1 but undersells what users see, and it places ext in a crowded field (WASM component model, Extism, COM/XPCOM).
- **Catalog only (one CLI over machine tools).** This is useful, but without layers 1–2 it is a wrapper collection with an open-ended maintenance burden and no trust or distribution story.
- **Registry first.** A registry needs network effects that only the layers above it can bring.
- **Manager of package managers as the whole identity.** Memorable, but too narrow as the umbrella definition: it leaves out the applications that embed Ext, which the architecture serves just as much. It is kept as the flagship experience instead.

Presenting these as layers of one system, rather than picking one, matches the architecture that already exists.

## History

- **2026-11-26:** started.
- **2026-11-28:** comment on #231: machine management as the first complete experience, not the whole identity; foundations versus workflows; identity and authority distinctions; a two-manager inventory milestone.
- **2026-12-03:** brought up to date with products as Ext packages behind the one `ext` executable, adapters in the xallet repositories, the C engine as the main engine with Go binding it, product-to-product calls over Ext (`ext.sandbox.admission/v1`), CTO as one module, the first product module tags, and container code kept outside ext. The six open questions were decided.
- **2026-12-05:** the inventory ADR accepted, with `all_scopes` for scopes that disappear and the adapter view of the graph renamed from inventory to contexts. Decision 6 got its marker, the adapter metadata key `stability`. The first milestone's code is done in ext (#256) and in the adapters (xallet/zip#1, xallet/vat#1); releasing the adapter packages and an `ext` binary remains.
- **2026-12-15:** the inventory moved from CTX to `ext`: `ext package inventory` shows it and `ext package inventory scan` records it, in the `ext.inventory.*` ledger namespaces, run by the C++ `ext` over the ledger's C functions. The first milestone passes against the real Homebrew and Python adapters (175 and 12 installations) with `scripts/inventory-acceptance.sh`.
- **2026-12-21:** brought up to date. The engine is pledge, ledger and Agenda, and *addon* replaces *plugin*. Verb 2's resolve is done for v1 (#332): the ledger records capability claims, `ext package claims` and `ext package resolve` landed in #329, and the `android`, `xcode` and `jvm` adapters claim NDKs, Xcodes and JDKs (xallet/zip#6). `ext-v0.4.2` is the first `ext` release with `ext package inventory`, `claims` and `resolve`, released with the claiming adapters, which completes the first milestone's release. Installing has its first profile, an approved offline install through `ext.action/v1` (xallet/zip#5). The new section [Where each verb stands](#where-each-verb-stands-2026-12-28) records what is done and what remains.
- **2026-12-23:** `adr-privilege` Steps 2–5 (`privilege: elevated` in `ext.io/v1`, `ext.grants/v1` store + `ext package grant|revoke`, `ext.privilege` audit ledger, and POSIX/macOS/Windows elevators) and `adr-resolve` post-v1 (version ranges, SemVer prereleases, manifest `capabilityRequirements`) landed in #352; product-agnostic contract normalization and `ext.io/v1` landed in #353; Verb 3 (Govern) v1 (`ext.govern` consumer bindings, drift detection, and `ext package govern <bind|unbind|bindings|drift|audit>`) implemented. CTX and Agenda accept `update`, `remove` and `run` alongside `install`, each with its own inputs and verified effect. The adapter exchanges moved onto `ext.io/v1` envelopes; the approved plan record and its digest are unchanged.
- **2026-12-24:** products are not ext commands ([products as programs](adr-products-as-programs.md#products-are-not-ext-commands-decided-2026-12-24), #360). `ext` lists no product and dispatches `ext.command/v1` only for other addons. CTN and CTO serve their contracts (`ext.content.verify/v1`, `ext.sandbox.admission/v1`) from an entrypoint that declares `"transport": "socket"`, a field of the package manifest that hosts honour by starting it on the command socket; CTX is no package. Agenda ships in the `ext` archive beside pledge and the ledger (#359).
- **2026-12-28:** released. `ext-pledge-v0.8.0`, `ext-ledger-v0.5.0` and `ext-agenda-v0.3.0`, then `ext-v0.6.1`, the first `ext` release with Govern v1, all four Act verbs, the privilege work and products outside `ext`. `ext-v0.6.0` was tagged but never published: its Windows engine record failed verification because Agenda's interface description was checked out with CRLF (#362). The adapter repositories were asked to reach `ctx` directly (xallet/tab#1, xallet/vat#5, xallet/zip#9). The Go modules caught up in the engine v0.9.0 round (#363: `engine` v0.9.0, `cengine` v0.6.0, `yaegi` v0.4.0, umbrella v0.14.1). The products stop being published as Go modules: they ship as binaries, and the `src/ctn` and `src/cto` tags they had stay for the consumers of their contract packages.
- **2026-12-28:** Govern's pinning rules and live path checks (#367). A binding is pinned or follows updates within its constraint; rules require a pin or a version range for a consumer and capability; drift checks rules and whether the installation's paths are still there and still claimed ([govern](govern.md)). The `ext.govern` schema moves to version 2.
- **2026-12-28:** two open questions decided (#366). ext installs the products: each gets a release of its own and is a package, CTX's included, installed through ext or as a program on `PATH`, and only the engine is a library ([ext installs the products](adr-products-as-programs.md#ext-installs-the-products-decided-2026-12-28)). Shared capability names enter `capabilities.json` by a pull request ext's maintainers approve; a reverse-domain prefix is its owner's ([resolve ADR](adr-resolve.md#remaining-open-questions-post-v1)). Revised the same day: nothing read the catalog, so it was removed; Ext keeps no list of names, and the adapters that claim an unprefixed name agree what it promises.
- **2026-12-29:** released. `ext-pledge-v0.9.0` (with the mobile peer directory service, #382), `ext-ledger-v0.6.0` (Govern's rules and live path checks, #367, and the recorder's handling of Windows paths and shells, #376), then `ext-v0.7.0` on them and `ext-agenda` 0.3.0. The release's macOS engine and CLI builds now run on the self-hosted Mac (#384), because hosted macOS runners kept missing them, and the `ext` CLI is built for macOS 11.0 like its libraries: `ext-v0.6.1`'s binary required macOS 26. `scripts/release-tag.sh` finds a package's dry run by its build cells' names (#389).
