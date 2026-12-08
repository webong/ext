# An action with explicit approval and recovery

This application runs **inspect → propose → approve → execute → verify** using
Agenda, the C Ledger, and reviewed Plugin snapshots. It has two execution profiles:

- A JSON-line guest, demonstrated by `../artifact-guest`, stages one reviewed file.
- An installed Ext adapter performs caller-supplied operations. The adapter owner
  supplies its package-manager-specific recipe and disposable test environment.

The application does not select an installer by name. Both profiles use the same
workflow, approval check, claims, file ledger and recovery rules. They require no
new Agenda semantics. This is an example host, not another public Ext executable.

## Run the acceptance checks

From the repository root:

```sh
scripts/approved-action-acceptance.sh
```

The script builds the libraries and example executables, then tests file staging,
missing/wrong approval, approval replay, changed source content, changed package,
changed destination, and host interruption before and after the effect. Every
required test must run and pass. It executes the host from a temporary directory
with `GOWORK=off`. Set `EXT_APPROVED_BUILD_DIR` to retain the build, or supply
`EXT_PLUGIN_LIBRARY`, `EXT_LEDGER_LIBRARY` and `EXT_AGENDA_LIBRARY` to reuse explicit
shared libraries. The artifact case also runs in `scripts/package-acceptance.sh`.

A real installer run requires a fresh request prepared by an adapter repository:

```sh
EXT_ADAPTERS=/path/to/adapters \
EXT_ACTION_REQUEST=/absolute/path/to/request.json \
EXT_ACTION_EFFECT_PATH=/absolute/path/to/installation/receipt \
  scripts/approved-action-acceptance.sh
```

The adapter case requires an explicit opt-in. It never downloads adapters or
creates native fixtures itself. It rejects execution before approval, approves
the exact proposal, interrupts the host after the effect, and resumes twice.
The receipt must retain its identity and modification time across recovery.
The Python adapter in `xallet/zip` supplies `python/agenda_acceptance.py`: it prepares
a local wheel and isolated virtual environment, packages and installs the real
adapter, and emits these two paths. All manager-specific setup stays there.

## Use the host interactively

Build `./examples/agenda/go/approved-action` and supply the three shared-library
paths through the environment. Given a reviewed request:

```sh
host -state /absolute/new-state -request /absolute/request.json plan
# Read the complete proposal and its approval_digest.
host -state /absolute/new-state -approve EXACT_DIGEST approve
host -state /absolute/new-state execute
host -state /absolute/new-state status
```

`plan` requires a new state directory and performs only the request's inspection
operation. The proposal persists the complete request and observed precondition.
The caller reviews the package digest and inspection recipe before planning;
package approval does not imply approval of the later mutation. `approve` records
a decision for the exact proposal hash. This local application treats invocation
of its approval command by the state directory's owner as authorization. An agent
or service must authenticate its approver before delivering that signal.

The request contains:

| Field | Meaning |
| --- | --- |
| `package`, `manifest`, `package_digest` | Absolute package directory, host-selected manifest filename, reviewed directory digest |
| `transport` | `process` for a JSON-line guest, or `adapter` for an argv adapter |
| `contract` | Selected plugin contract (name and version) |
| `inspect`, `execute`, `verify` | Operation and payload for a process guest; operation, arguments and optional absolute `real_command` for an adapter |
| `before`, `after` | Exact expected observation strings |
| `inputs` | Absolute file paths and SHA-256 values for files used by execution |

Inspection and verification must be read-only operations chosen by host policy.
The engine cannot infer that arbitrary adapter `run` arguments are read-only.
Native runtime trust is separate from package integrity: a pinned adapter does
not pin every native executable or library it may use. The example denies implicit
nested dependency dispatch and accepts one reviewed package at a time.

Execution rechecks the observed precondition and input hashes, commits a fresh
Agenda claim, and invokes the reviewed package. Pinned input files are bounded to
1 MiB and copied into a private directory; exact argument/JSON string references
are redirected to those copies. Embedded path expressions are rejected. The file
guest independently checks the content hash and refuses to overwrite an existing
destination. The approved action is bounded to 30 seconds.

## Recovery

To exercise a real abrupt process exit after dispatch:

```sh
host -state /absolute/new-state -interrupt after-effect execute
# Exit 77 deliberately loses the completion event.
host -state /absolute/new-state resume
```

The claim is already durable. `resume` marks its outcome unknown, invokes the
read-only verifier, and completes the **original claim** only if it observes the
expected result. It then runs the workflow's verification step and confirms the
run is completed. Repeated recovery re-verifies without invoking execution again.
A successful process exit alone is not treated as proof of the intended effect.

`-interrupt before-effect` tests the other side of the uncertainty window. If
verification finds no effect, the run stays blocked and the host refuses to
redispatch. An operator can investigate and create a new inspected proposal;
this example never assumes that a retry is safe. Existing content with the wrong
hash also remains unknown and is never overwritten as part of recovery.

This example expects one controlling host per state directory; Ledger revision
conflicts fail rather than silently replaying a claim as new authority. It does
not implement a multi-host dispatcher, distributed approval service, automatic
rollback, or recovery of a partially constructed plan. State and temporary
snapshots may remain after abrupt exit; retain the ledger for investigation and
remove the disposable example directory after use. The tests demonstrate process
interruption, not power-loss durability or every OS/native-manager combination.
