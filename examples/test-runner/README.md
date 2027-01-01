# Test runner: confined work that survives a restart

The **host** shows the tests of your projects as they run. The **addon** runs them, under a grant: it
and every test it starts can read the projects and write nowhere but where the addon keeps its runs. They
have no network, and none of your environment.

Kill either of them in the middle, with `SIGKILL` if you like. Start the host again, and it takes up the run
where it left off.

## Run it

You need macOS, or Linux 5.13 or later with Landlock, and Python 3.8 or later with
[`ext-io`](../../pkg/ext-python/README.md) and ext's engine.
The grant needs an engine and an `ext-io` newer than the last releases (`ext-pledge` 0.10.0 and `ext-python`
0.3.0). Until the next ones, this builds both from the checkout and checks the example:

```sh
scripts/python-examples.sh
```

With both installed and `EXT_HOST_LIBRARY` naming the engine:

```sh
python host.py projects/blog projects/shop    # one of the tests fails on purpose
python check.py                               # tests all of it
```

Try these on `projects/shop`, whose second test takes ten seconds:

- **Ctrl-C** stops the project being tested, and the host goes on to the next with the same addon.
- **`kill -9`** the host, and run it again. It begins with the item after the last one it showed.

## What is in it

| File | What it does |
| --- | --- |
| [`host.py`](host.py) | Starts the addon under a grant, shows its items, and saves how far it got |
| [`addon/main.py`](addon/main.py) | Serves one stream per run, and keeps its items on disk |
| [`addon/descriptor.json`](addon/descriptor.json) | What the addon says it is and offers |
| [`projects/`](projects) | Two projects to test. A test is any program in `tests/` |

## How it works

1. **The grant.** `engine.process(..., sandbox=...)` says what the addon may touch. The operating system holds
   the addon and everything it starts to that, from before its first instruction. If this machine cannot
   enforce part of it, nothing starts. `addon.boundary()` says what is enforced and by what.
2. **Order.** The addon calls `stream.write` for each line. Items are numbered, and the addon keeps each
   until the host acknowledges it, so none is lost or overtaken, however slow the host is.
3. **Stop.** `stream.stop()` ends one run. The session and the addon stay.
4. **Restart.** The addon writes an item to its file before it gives it to the host, and the host saves an
   item's number before it acknowledges it. When a new host asks a new addon for the run, `restore`
   returns the work from that number on. It first gives the items that were on disk, and then goes on.
   A test that was cut off runs again from its start; those that had ended do not.

If the host is killed after it showed an item and before it saved that, it shows that one item again.

The addon serves whatever tests the project holds, and trusts none of them. What it is given is the grant:
on macOS and Linux a program can still see that files outside it exist, and it can use as much of the processor
as it likes unless the grant says otherwise. See
[confined launches](../../lib/pledge/services.md#confined-launches).
