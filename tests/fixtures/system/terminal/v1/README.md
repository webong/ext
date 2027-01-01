# ext.system.terminal/v1

A program in a terminal: what an app that shows a shell, runs a tool that asks questions, or drives
anything that wants a terminal needs from the operating system. It is a pseudo-terminal on Linux and macOS
and a pseudo console on Windows. Nothing here draws: the output is what the program sent, and the app feeds
it to whatever shows it.

- [contract.json](contract.json) and [schema.json](schema.json) are the contract.
- [cases.json](cases.json) is what every guest is held to. `scripts/terminal-cases.py` runs them.

| Guest | Package |
| --- | --- |
| [Linux](../../../../../pkg/ext-linux/act/terminal/guest/README.md) | `system.terminal.linux` |
| [macOS](../../../../../pkg/ext-darwin/act/terminal/README.md) | `system.terminal.darwin` |
| [Windows](../../../../../pkg/ext-windows/act/terminal/README.md) | `system.terminal.windows` |

## A session

`describe` says what the guest has. Everything else is `ext.stream/v2`
([event streams](../../../../../docs/adr-event-streams.md)), which the same guest serves: each stream is one
terminal with one program in it. `open`'s parameters are `Open`:

```json
{
  "argv": ["/bin/bash", "-l"],
  "environment": ["HOME=/home/me", "PATH=/usr/bin:/bin"],
  "directory": "/home/me/project",
  "size": {"columns": 120, "rows": 40}
}
```

The program gets that environment and nothing of the guest's, but for `SystemRoot` on Windows and, elsewhere,
`TERM=xterm-256color` unless an entry says otherwise. Nothing is looked up on a `PATH`: the program is named
by its absolute path.

The stream's items:

| Item | When |
| --- | --- |
| `{"started": {"pid", "boundary"}}` | First, once. `boundary` is the engine's report of what confines the program |
| `{"output": "<base64>"}` | Whenever the program writes. An item may end in the middle of a character |
| `{"exit": {"code"}}` | Last. Without a `code` the program was still running and was ended |

and what the host sends:

| Input | Effect |
| --- | --- |
| `{"write": "<base64>"}` | Types. Keys are what a terminal sends: return is `\r`, the interrupt key `\u0003` |
| `{"resize": {"columns", "rows"}}` | The program is told of the new size |

Input that is neither fails the stream with `invalid`.

## How it ends

| | What happens | The stream |
| --- | --- | --- |
| The program exits | What it left running in the terminal is ended too | `done` |
| `stop` | The program hears that its terminal is going (`SIGHUP`, or `CTRL_CLOSE_EVENT`), and is ended if it is still there two seconds later. What it still writes is read | `stopped` |
| `close`, or the host goes away | Everything is ended at once | gone |

A host that reads slowly slows the program down; no output is dropped.

## Confinement

With `sandbox` the engine confines the program to a grant
([sandboxing](../../../../../docs/adr-sandboxing.md)), and the program still has its terminal. A grant that
cannot be held to runs nothing: `unsupported` when this machine does not enforce what it asks, `denied` when
it does not let the program itself run. Without `sandbox` the program has the user's whole authority, and
`boundary` says so: `{"boundary": "process"}`. `describe`'s `confines` tells a host whether to offer it at all.

Who may open a terminal, and with what, is the host's to decide. The guest runs what it is asked to.

## Errors

`open` answers `invalid`, `not_found` (no such program), `denied`, `unsupported`, `busy` (64 terminals are
open) or `io` (there is no terminal to be had, or the program did not start).
