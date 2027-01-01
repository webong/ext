# src/cto/sandbox

The sandbox contract that ext and any runner a consumer chooses implement, from
[the sandboxing ADR](../../../docs/adr-sandboxing.md). A sandbox is three decisions: the
**boundary** (where isolation is enforced), the **policy** (what code can touch) and the
**lifecycle** (what survives between runs).

The rules are also `lib/pledge`'s, in C, and that is where they are changed. This package stays until
CTO runs on the library, and is then deleted (decision 1 of the ADR). Do not build on it.

This package of the `src/cto` module is data and rules only. It confines nothing and starts
nothing, and it uses only the standard library and nothing else in ext. It also defines
`ext.sandbox.admission/v1` (`AdmissionRequest`, `AdmissionResult`, `Admit`; the language-neutral contract is
`tests/fixtures/sandbox/admission/v1`), which the CTO package
serves so that products that must not import CTO (CTN) can have a runner admitted over Ext. Mechanisms live elsewhere:
- `src/cto/internal/confine` confines one local process, through `cto exec`;
- runners outside ext run containers, and VMs on third-party hypervisors; ext names and depends on none.
  A VM on the OS's own hypervisor is a platform mechanism in `pkg/ext-darwin` or `pkg/ext-windows`.

```go
import "github.com/webong/ext/src/cto/sandbox"
```

| Piece | What it is |
| --- | --- |
| `Boundary` | `in-process`, `process`, `confined`, `runtime`, `container` or `kernel`. Not a ranking: a consumer states the set it accepts (`Accept`) |
| `Policy` | Filesystem paths and their access, network (`none`, `ports`, `proxy` with a host allowlist, or `open`), child processes, devices, resource bounds, environment, lifecycle (`fresh`, `workspace` or `snapshot`), desktop (`none`, `own` or `user`, from [the desktop ADR](../../../docs/adr-agent-desktop.md)). The same shape is a request, a policy and a grant |
| `Grant` | The overlap of what a package requests and what the consumer's policy allows, plus what was refused. A request never grants anything |
| `Capabilities` | What one runner can enforce, class by class, with a fixed reason for anything missing: `unsupported`, `permission` or `tool_missing` |
| `Enforce` | Fails closed: a class the grant needs that the runner cannot enforce stops the launch with `unsupported`, unless the caller accepted it unenforced |
| `Report` | What every launch returns: boundary, driver, grant, refusals, and the classes enforced and unenforced. `Sandboxed` tells whether it meets the evaluator isolation `sandboxed`, which a grant of the user's desktop never does |
| `Plan` | All of the above in one call, before a launch |

Errors carry a stable code (`Code`): `invalid`, `denied` or `unsupported`.

## Fixtures

`lib/pledge/testdata/v1/sandbox-cases.json` is the contract, with the codes it uses. Every
implementation runs every section, and where an implementation and a fixture disagree, the
fixture decides. The Go runner is `fixtures_test.go`.
