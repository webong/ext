"""The host: opens a program in a terminal of its own, and connects it to the one you are in.

    python host.py PACKAGE                        your shell
    python host.py PACKAGE /usr/bin/python3       any other program, by its full path
    python host.py --only DIRECTORY PACKAGE       a shell that can change nothing but DIRECTORY

PACKAGE is ext's terminal addon for this system, unpacked. All you type goes to the program, Ctrl-C too;
Ctrl-] hangs up.
"""
import argparse
import base64
import json
import os
import shutil
import signal
import sys
import termios
import threading
import time
import tty

from ext_io import guest, host


def open_package(engine, directory):
    """A host for a resource package: what to start, and what it must be."""
    with open(os.path.join(directory, "ext.json"), encoding="utf-8") as f:
        manifest = json.load(f)
    descriptor = {"apiVersion": "ext.io.pc/v1"}
    descriptor.update((k, manifest[k]) for k in ("identity", "contracts", "reverse"))
    program = os.path.join(os.path.realpath(directory), manifest["artifacts"][0]["path"])
    return engine.process(
        descriptor, program, ["run"],
        verify=lambda d: d["identity"]["id"].startswith("system.terminal."),
        authorize=lambda request: request["contract"]["name"] in ("ext.stream", "ext.system.terminal"),
    )


def size():
    columns, rows = shutil.get_terminal_size()
    return {"columns": columns or 80, "rows": rows or 24}  # a terminal nobody gave a size says 0


def only(directory):
    """A grant for one directory, and the system's programs. No network."""
    return {
        # This program has no fresh workspace: it works in yours.
        "accept": ["lifecycle.fresh"],
        "grant": {
            "filesystem": [{"path": directory, "access": ["read", "write", "execute"]}]
            + [{"path": p, "access": ["read", "execute"]} for p in ("/bin", "/usr")]
            + [{"path": p, "access": ["read"]} for p in ("/etc", "/private/etc", "/private/var/select") if os.path.isdir(p)],
            "process": {"children": True},
        },
    }


def type_into(stream):
    while True:
        keys = os.read(sys.stdin.fileno(), 4096)
        if not keys:
            return
        if keys == b"\x1d":
            stream.stop()
            continue
        while True:
            try:
                stream.send({"write": base64.b64encode(keys).decode()})
                break
            except host.HostError as e:
                if e.status != "capacity":
                    return  # the program has ended
                time.sleep(0.02)  # it has not read what was typed before


def connect(addon, parameters):
    resized = threading.Event()
    signal.signal(signal.SIGWINCH, lambda *_: resized.set())
    with addon.open_stream(parameters) as stream:
        threading.Thread(target=type_into, args=(stream,), daemon=True).start()
        code = 1
        while True:
            batch = stream.read(timeout=0.2)
            for item in batch.items:
                if "output" in item.value:
                    sys.stdout.buffer.write(base64.b64decode(item.value["output"]))
                    sys.stdout.buffer.flush()
                elif "exit" in item.value:
                    code = item.value["exit"].get("code", 1)  # none: it was still running, and was ended
                elif item.value["started"]["boundary"]["boundary"] != "process":
                    print("confined by %s\r" % item.value["started"]["boundary"]["driver"])
                stream.ack(item.seq)
            if batch.error:
                raise batch.error
            if batch.state != "running":
                return code
            if resized.is_set():
                resized.clear()
                stream.send({"resize": size()})


def main():
    parser = argparse.ArgumentParser(usage=__doc__.split("\n\n", 1)[1])
    parser.add_argument("package")
    parser.add_argument("--only", metavar="DIRECTORY")
    parser.add_argument("argv", nargs=argparse.REMAINDER)
    given = parser.parse_args()
    directory = os.path.realpath(given.only or os.getcwd())
    parameters = {
        "argv": given.argv or ["/bin/sh" if given.only else os.environ.get("SHELL", "/bin/sh")],
        "directory": directory,
        "size": size(),
        # Only what is named here. Yours may hold secrets, so a confined program gets none of it.
        "environment": ["PATH=/usr/bin:/bin", "HOME=" + directory] if given.only
        else ["%s=%s" % pair for pair in os.environ.items()],
    }
    if given.only:
        parameters["sandbox"] = only(directory)

    with open_package(host.Engine(), given.package) as addon:
        addon.start(timeout=10)
        if not sys.stdin.isatty():
            return connect(addon, parameters)
        before = termios.tcgetattr(sys.stdin)
        tty.setraw(sys.stdin, termios.TCSADRAIN)  # each key goes to the program, which echoes it
        try:
            return connect(addon, parameters)
        finally:
            termios.tcsetattr(sys.stdin, termios.TCSADRAIN, before)


if __name__ == "__main__":
    try:
        code = main()
    except guest.RemoteError as e:  # what the addon reported
        sys.exit("%s: %s" % (e.code, e))
    except host.HostError as e:  # what the engine reported
        sys.exit(str(e))
    sys.stdout.flush()
    os._exit(code)  # the thread that reads the keys still waits for one
