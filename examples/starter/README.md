# Starter: a host and an addon in two languages

A small program that works with ext from end to end. The **host** is Python and the **addon** is
JavaScript. You give the host a command; the addon runs it, sends its output as it comes, passes on what
you type, and stops it when you press Ctrl-C.

It installs ext from its releases, so you need none of the rest of this repository: copy this directory
anywhere.

## Run it

You need macOS or Linux, Python 3.8 or later, Node.js 22 or later with npm, and curl. On Debian and
Ubuntu, Python's `venv` is a package of its own: `apt install python3-venv`.

```sh
./setup.sh                                      # installs into .ext/ and addon/node_modules only
.ext/venv/bin/python host.py ping localhost     # Ctrl-C stops it
.ext/venv/bin/python host.py sort               # type some lines, then Ctrl-D
.ext/venv/bin/python check.py                   # tests all of it
```

The last test ends with `OK`.

## What is in it

| File | What it does |
| --- | --- |
| [`host.py`](host.py) | Starts the addon through ext's engine, decides what it may do, and reads its stream |
| [`addon/main.mjs`](addon/main.mjs) | Serves one stream per command |
| [`addon/descriptor.json`](addon/descriptor.json) | What the addon says it is and offers. The host reads it before starting the addon, and the engine refuses an addon that then answers anything else |
| [`setup.sh`](setup.sh) | Downloads the engine and the two packages, and checks them against the release's checksums |

## How it works

1. `engine.process(...)` describes the addon: what to run, what it must be, and two decisions that are
   yours. `verify` says whether it may start, and `authorize` whether each request may be sent.
2. `open_stream(...)` calls the addon's `open` with your parameters. The work it returns runs until it is
   finished, while the host goes on to do other things.
3. The addon calls `stream.write(...)` for each piece of output. Every item has a number, and the addon keeps it
   until the host calls `stream.ack(...)`, so a slow host loses nothing. When too many are waiting, `write` waits.
4. `stream.send(...)` in the host arrives in the addon's `for await (... of stream)` loop. What the values mean
   is up to you: here a string is input, and null is the end of it.
5. `stream.stop()` aborts `stream.stopping` in the addon. What it writes after that still arrives.

The addon runs any command the host names, with your user's rights. That suits an example whose commands
you type yourself. An addon for other people should offer the few things it is for.

## Make it yours

- **Change the addon:** what it does with the parameters, and what its items look like. The host has only to
  agree with it on those.
- **Change a language.** Either side can be replaced on its own; the [SDKs](../../pkg/README.md) list the
  others. The addon needs only standard input and output.
- **Several operations:** an addon may serve contracts of its own beside streams. See the
  [plugin contract](../../docs/adr-plugin-contract.md).
- **Reconnect:** `stream.position` and `resume_stream` carry on after a lost connection, if the addon
  outlives it. See [event streams](../../docs/adr-event-streams.md).
- **Ship it:** [package authoring](../../docs/package-authoring.md) covers packing and sealing the addon so that
  `ext package` can install it and its user can approve it.
