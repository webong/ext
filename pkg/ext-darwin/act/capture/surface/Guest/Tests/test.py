"""Attaches to the desktop this runs on and follows a window of its own there.

test.py GUEST WINDOW    ExtSurfaceGuest, and window.swift compiled; scripts/surface-desktop-darwin.sh runs it
"""
import importlib.util
import os
import subprocess
import sys

here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("linux", os.path.join(here, "../../../../../../ext-linux/act/desktop/guest/test.py"))
linux = importlib.util.module_from_spec(spec)
spec.loader.exec_module(linux)
DESKTOP, code = linux.DESKTOP, linux.code
KINDS = ["window-opened", "window-moved", "window-closed"]


def main(binary, program):
    guest = linux.Guest(binary)
    attached = guest.call(DESKTOP, "attach", {})
    desktop = attached["desktop"]
    assert "boundary" not in attached and attached["features"]["keyboard"] == "unsupported", attached
    print("features", attached["features"], flush=True)
    assert guest.call(DESKTOP, "describe", {"desktop": desktop})["state"] == "running"
    app = subprocess.Popen([program], stdin=subprocess.PIPE, text=True)
    seen = {"cursor": guest.call(DESKTOP, "wait", {"desktop": desktop, "after": "", "events": KINDS, "limit": 256, "timeout_ms": 1})["cursor"]}

    def tell(what):
        app.stdin.write(what + "\n")
        app.stdin.flush()

    def record():
        listed = guest.call(DESKTOP, "windows", {"desktop": desktop, "limit": 256})["windows"]
        return [w for w in listed if w["pid"] == app.pid]

    def event(kind, handle=None):
        """The next event of this kind, of this window or of the program's only one. Others' windows change too."""
        for _ in range(20):
            said = guest.call(DESKTOP, "wait", {"desktop": desktop, "after": seen["cursor"], "events": [kind], "limit": 1, "timeout_ms": 5000})
            seen["cursor"] = said["cursor"]
            for one in said["events"]:
                if one["window"] == (handle or (record() or [{"window": None}])[0]["window"]):
                    return one
        raise AssertionError(f"no {kind}")

    try:
        tell("open")
        opened = event("window-opened")
        window, handle = record()[0], opened["window"]
        assert window["bounds"] == opened["bounds"] and window["on_screen"], (window, opened)
        assert window["process_start_id"] and "title" not in window, window
        tell("move")
        moved = event("window-moved", handle)
        assert moved["bounds"]["x"] == opened["bounds"]["x"] + 40, (opened, moved)
        # The record is what ext.system.surface/v1 takes. Whether it may capture is this Mac's to say.
        if attached["features"]["capture"] == "available":
            target = {k: v for k, v in record()[0].items() if k != "window"}
            shot = guest.call("ext.system.surface", "capture", {"target": target, "max_pixels": 1 << 24, "max_bytes": 8 << 20, "timeout_ms": 5000})
            assert shot["format"] == "image/png", shot
            print("captured", shot["width"], shot["height"], flush=True)
        tell("hide")
        linux.until(lambda: not record()[0]["on_screen"], 5)
        tell("open")
        linux.until(lambda: record()[0]["on_screen"], 5)
        assert record()[0]["window"] == handle
        app.stdin.close()
        app.wait(5)
        event("window-closed", handle)
    finally:
        app.kill()
    # What makes or ends a desktop is not even declared, so a host sees that from the package.
    declared = {o["name"] for c in guest.descriptor["contracts"] if c["name"] == DESKTOP for o in c["operations"]}
    assert declared == {"attach", "describe", "windows", "wait", "detach"}, declared
    guest.call(DESKTOP, "detach", {"desktop": desktop})
    assert code(lambda: guest.call(DESKTOP, "windows", {"desktop": desktop, "limit": 1})) == "stale"
    print("user's desktop ok")


main(*sys.argv[1:])
