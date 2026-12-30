"""Boots Linux desktop VMs through the macOS guest and drives them with real programs.

test.py GUEST    a signed ExtDesktopGuest, with EXT_DESKTOP_LINUX_KERNEL and EXT_DESKTOP_LINUX_DISK set to
                 an image that has foot and xterm; scripts/linux-desktop-vm-macos.sh runs it
"""
import base64
import glob
import importlib.util
import os
import sys
import time

here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("linux", os.path.join(here, "../../../../ext-linux/act/desktop/guest/test.py"))
linux = importlib.util.module_from_spec(spec)
spec.loader.exec_module(linux)
DESKTOP, SESSION, MEDIA, code, until = linux.DESKTOP, linux.SESSION, linux.MEDIA, linux.code, linux.until


def main(binary):
    disks = set(glob.glob(os.path.join(os.environ["TMPDIR"], "ext-vm-*")))
    guest = linux.Guest(binary, DESKTOP_TEST="from the host")

    def create():
        began = time.monotonic()
        made = guest.call(DESKTOP, "create", {"width": 1000, "height": 700, "scale": 1, "timeout_ms": 30000})
        print(f"a desktop in {time.monotonic() - began:.1f} s", flush=True)
        assert made["boundary"] == "kernel" and made["features"]["keyboard"] == "available", made
        return made["desktop"]

    def windows(where):
        return guest.call(DESKTOP, "windows", {"desktop": where, "limit": 16})["windows"]

    def capture(window):
        shot = guest.call(SESSION, "capture", {"window": window, "max_pixels": 4000000, "max_bytes": 8 << 20, "timeout_ms": 5000})
        return shot["capture"], linux.png(base64.b64decode(shot["image"]["data"]))

    def send(window, **event):
        guest.call(SESSION, "input", {"window": window, "capture": capture(window)[0], "input": event, "max_text_runes": 100, "timeout_ms": 5000})

    first, second = create(), create()
    for desktop, terminal in ((first, "foot"), (second, "xterm -e")):
        # The terminal opens only if the shell got the variable's value from this machine.
        script = f'test "$DESKTOP_TEST" = "from the host" && test -z "$NOT_SET" && exec {terminal} sh'
        program = guest.call(DESKTOP, "launch", {"desktop": desktop, "argv": ["sh", "-c", script], "environment": ["DESKTOP_TEST", "NOT_SET"],
                                                 "timeout_ms": 10000})
        window = until(lambda: windows(desktop), 15)[0]
        assert window["pid"] == program["pid"], (window, program)
        window = window["window"]
        found = guest.call(SESSION, "discover", {"pid": program["pid"], "limit": 16})["windows"]
        assert window in [w["window"] for w in found], found
        guest.call(SESSION, "bind", {"window": window})
        until(lambda: len(set(capture(window)[1][2])) > 1)  # the prompt is there
        before = capture(window)[1]
        send(window, kind="keyboard-text", text="echo typed")
        until(lambda: capture(window)[1] != before)
        send(window, kind="keyboard-key", key="Enter")
        send(window, kind="pointer-click", point={"x": 20, "y": 20})
        send(window, kind="keyboard-text", text="exit")
        cursor = guest.call(DESKTOP, "wait", {"desktop": desktop, "after": "", "events": ["window-closed"], "limit": 1, "timeout_ms": 1})["cursor"]
        send(window, kind="keyboard-key", key="Enter")
        closed = guest.call(DESKTOP, "wait", {"desktop": desktop, "after": cursor, "events": ["window-closed"], "limit": 1, "timeout_ms": 5000})
        assert [e["window"] for e in closed["events"]] == [window], closed
        print(f"{terminal.split()[0]}: launched, captured, typed to and closed", flush=True)

    assert sorted(e["id"] for e in guest.call(MEDIA, "endpoints", {})["endpoints"]) == sorted([first, second])
    viewer = guest.call(MEDIA, "open", {"endpoint": second, "kinds": ["video"], "durationMs": 10000})["session"]
    sample = until(lambda: guest.call(MEDIA, "read", {"session": viewer}).get("sample"))
    assert base64.b64decode(sample["bytes"])[:2] == b"\xff\xd8"

    # A wait as long as the call's own deadline is answered, and costs no desktop.
    guest.call(DESKTOP, "wait", {"desktop": first, "after": "", "events": ["damage"], "limit": 1, "timeout_ms": 3000}, seconds=3)
    cursor = guest.call(DESKTOP, "wait", {"desktop": first, "after": "", "events": ["window-moved"], "limit": 1, "timeout_ms": 1})["cursor"]
    guest.call(DESKTOP, "wait", {"desktop": first, "after": cursor, "events": ["window-moved"], "limit": 1, "timeout_ms": 3000}, seconds=3)
    assert guest.call(DESKTOP, "describe", {"desktop": first})["state"] == "running"

    began = time.monotonic()
    guest.call(DESKTOP, "destroy", {"desktop": first})
    print(f"destroyed in {time.monotonic() - began:.1f} s", flush=True)
    assert code(lambda: windows(first)) == "stale"
    assert windows(second) == [] and len(guest.call(MEDIA, "endpoints", {})["endpoints"]) == 1

    # The host leaving, or this guest dying, ends every VM and leaves no disk behind.
    assert guest.close() == 0
    guest = linux.Guest(binary)
    create()
    guest.process.kill()
    guest.process.wait()
    assert set(glob.glob(os.path.join(os.environ["TMPDIR"], "ext-vm-*"))) == disks, "a VM's disk was left behind"
    print("live ok")


main(sys.argv[1])
