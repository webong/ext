# Terminal: a program in a terminal of its own

The **host** opens a program in a new terminal and connects it to the one you are in, as `ssh` does to another
machine. The **addon** is ext's own, `ext.system.terminal/v1`: a host in any language uses it the same way, and
none has to deal with pseudo-terminals.

## Run it

You need macOS or Linux, Python 3.8 or later with [`ext-io`](../../pkg/ext-python/README.md), ext's engine
(`EXT_HOST_LIBRARY` names it), and the terminal addon for your system, unpacked: `system.terminal.linux-<arch>.zip`
from an `ext` release, or `system.terminal.macos.zip` from an `ext-macos` release. No release has the addon yet.
Until one does, these build it from the checkout and check this example with it:

```sh
scripts/linux-terminal.sh     # Linux, in Docker
scripts/terminal-darwin.sh    # macOS, after scripts/ext-darwin-xcframework.sh
```

Then, with `PACKAGE` the unpacked directory:

```sh
python host.py PACKAGE                           # your shell
python host.py PACKAGE /usr/bin/python3          # any other program, by its full path
python host.py --only ~/project PACKAGE          # a shell that can change nothing but ~/project
python check.py PACKAGE                          # tests all of it
```

Leave as you leave the program, with `exit` for a shell. Ctrl-] on its own hangs up.

## How it works

1. **Open.** `open_stream({"argv", "environment", "directory", "size"})` starts the program. The stream's first
   item says it started and what confines it, and its last how it ended. Between them is what it wrote.
2. **Type.** `stream.send({"write": ...})`. Your terminal is set to pass on each key as it is, so Ctrl-C reaches
   the program inside and not the host.
3. **Resize.** `stream.send({"resize": ...})` when your window changes.
4. **Hang up.** `stream.stop()`. The program hears it as it would a closed window, and what it still writes
   arrives.
5. **Confine.** With `sandbox` in the parameters the operating system holds the program to a grant. It keeps its
   terminal. Here it may change one directory, run and read what the system has installed, and has no
   network. See [confined launches](../../lib/pledge/services.md#confined-launches).

Nothing here draws. An app that shows a terminal gives the output to whatever draws it, and otherwise
does the same. [The contract](../../tests/fixtures/system/terminal/v1/README.md) has every field.
