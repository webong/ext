"""The host: runs a command through the addon and shows its output as it comes.

    .ext/venv/bin/python host.py ping localhost

What you type goes to the command. Ctrl-D ends its input and Ctrl-C stops it.
"""
import json
import os
import shutil
import signal
import sys
import threading

from ext_io import guest, host

HERE = os.path.dirname(os.path.abspath(__file__))
ADDON = os.path.join(HERE, "addon", "main.mjs")


def send_input(stream):
    try:
        for line in sys.stdin:
            stream.send(line)
        stream.send(None)  # this addon reads null as the end of the input
    except host.HostError:
        pass  # the command has ended


def show(value):
    """Prints one item, and returns the exit status if it is the last."""
    if "stdout" in value:
        print(value["stdout"], end="", flush=True)
    elif "stderr" in value:
        print(value["stderr"], end="", file=sys.stderr, flush=True)
    elif value["signal"]:
        print("ended by", value["signal"], file=sys.stderr)
        return 1
    else:
        return value["exit"]


def run(command):
    engine = host.Engine(os.environ.get("EXT_HOST_LIBRARY") or os.path.join(HERE, ".ext", "libext_pledge_host"))

    # What the addon is expected to be. The engine refuses one that answers anything else.
    with open(os.path.join(HERE, "addon", "descriptor.json"), encoding="utf-8") as f:
        descriptor = json.load(f)

    node = shutil.which("node")
    if not node:
        sys.exit("node is not on PATH")
    addon = engine.process(
        descriptor, node, [ADDON],
        # Your policy: whether this addon may start, and whether each request may be sent.
        verify=lambda d: d["identity"]["id"] == "example/run",
        authorize=lambda request: request["contract"]["name"] == "ext.stream",
    )
    with addon:
        addon.start(timeout=10)
        stop = threading.Event()
        signal.signal(signal.SIGINT, lambda *_: stop.set())
        with addon.open_stream({"command": command}) as stream:
            threading.Thread(target=send_input, args=(stream,), daemon=True).start()
            status, asked = 1, False
            while True:
                batch = stream.read(timeout=0.5)
                for item in batch.items:
                    ended = show(item.value)
                    status = status if ended is None else ended
                    stream.ack(item.seq)  # shown, so the addon may forget it
                if batch.error:
                    raise batch.error
                if batch.state != "running":
                    return status
                if stop.is_set() and not asked:
                    stream.stop()  # the rest of the output still comes
                    asked = True


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("usage: host.py command [argument ...]")
    try:
        code = run(sys.argv[1:])
    except guest.RemoteError as e:  # what the addon reported
        sys.exit("%s: %s" % (e.code, e))
    except host.HostError as e:  # what the engine reported
        sys.exit(str(e))
    sys.stdout.flush()
    os._exit(code)  # the thread that reads the input may still wait for a line
