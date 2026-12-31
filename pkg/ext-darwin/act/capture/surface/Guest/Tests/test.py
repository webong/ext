"""Attaches to the desktop this runs on and follows a window of its own there.

test.py GUEST WINDOW [--input]    ExtSurfaceGuest, and window.swift compiled; scripts/surface-desktop-darwin.sh runs it

With --input it also takes the focus and uses the mouse, which needs the Accessibility permission.
"""
import importlib.util
import os
import subprocess
import sys
import threading

here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("linux", os.path.join(here, "../../../../../../ext-linux/act/desktop/guest/test.py"))
linux = importlib.util.module_from_spec(spec)
spec.loader.exec_module(linux)
DESKTOP, code = linux.DESKTOP, linux.code
KINDS = ["window-opened", "window-moved", "window-closed"]


def pointer(guest, tell, said, target):
    """Clicks, drags and scrolls the window, which has to see exactly that."""
    def focused():
        tell("focus?")
        return linux.until(lambda: said and said[-1].startswith("focus") and said[-1]) == "focus true"

    def send(**what):
        guest.call("ext.system.surface", "input", {"target": target, "input": what, "max_text_runes": 100, "timeout_ms": 5000})

    def saw(*lines):
        linux.until(lambda: len(said) >= len(lines))
        assert said == list(lines), said
        said.clear()

    point = {"x": 60, "y": 60}
    assert code(lambda: send(kind="pointer-click", point=point)) == "not_focused"
    tell("focus")
    linux.until(focused)
    said.clear()
    send(kind="pointer-click", point=point)
    saw("down 60 60", "up 60 60")
    send(kind="pointer-click", point={"x": 70, "y": 65}, button="right")
    saw("right-down 70 65", "right-up 70 65")
    send(kind="pointer-drag", point=point, end={"x": 100, "y": 80})
    linux.until(lambda: said and said[-1] == "up 100 80")
    assert said[0] == "down 60 60" and "drag 100 80" in said, said
    said.clear()
    send(kind="pointer-scroll", point=point, delta_y=-5)
    saw("scroll 60 60")
    assert code(lambda: send(kind="pointer-click", point={"x": 160, "y": 0})) == "invalid"
    for what in ({"kind": "pointer-move", "point": point}, {"kind": "keyboard-text", "text": "a"}, {"kind": "keyboard-key", "key": "enter"}):
        assert code(lambda: send(**what)) == "unsupported", what  # macOS can't aim these at one window
    assert not said, said
    print("mouse ok", flush=True)


def main(binary, program, *options):
    guest = linux.Guest(binary)
    attached = guest.call(DESKTOP, "attach", {})
    desktop = attached["desktop"]
    assert "boundary" not in attached and attached["features"]["keyboard"] == "unsupported", attached
    print("features", attached["features"], flush=True)
    assert guest.call(DESKTOP, "describe", {"desktop": desktop})["state"] == "running"
    if options == ("--input",) and attached["features"]["pointer"] != "available":
        sys.exit("the program that runs this has no Accessibility permission")
    app = subprocess.Popen([program], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
    said = []
    threading.Thread(target=lambda: [said.append(line.strip()) for line in app.stdout], daemon=True).start()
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
        if options == ("--input",):
            pointer(guest, tell, said, {k: v for k, v in record()[0].items() if k != "window"})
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
