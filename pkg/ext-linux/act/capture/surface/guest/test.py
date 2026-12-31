"""Follows, captures and controls windows of its own on an X server of its own.

test.py openbox|compositor|none GUEST WINDOW FIXTURES    a window manager, one with a compositor, or neither
"""
import base64
import contextlib
import importlib.util
import json
import os
import subprocess
import sys
import threading
import time

here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("desktop", os.path.join(here, "../../../desktop/guest/test.py"))
shared = importlib.util.module_from_spec(spec)
spec.loader.exec_module(shared)
DESKTOP, CONTROL, Guest, code, until = shared.DESKTOP, "ext.system.surface", shared.Guest, shared.code, shared.until
KINDS = ["window-opened", "window-moved", "window-focused", "window-closed"]


class Program:
    def __init__(self, binary, *arguments):
        self.process = subprocess.Popen([binary, *map(str, arguments)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.pid, self.said = self.process.pid, []
        threading.Thread(target=lambda: self.said.extend(self.process.stdout), daemon=True).start()

    def tell(self, what):
        before = len(self.said)
        self.process.stdin.write(what + "\n")
        self.process.stdin.flush()
        until(lambda: f"did {what}\n" in self.said[before:], 20)

    def clear(self):
        time.sleep(0.05)
        self.said.clear()

    def text(self):
        return "".join(chr(int(line.split()[1], 16)) for line in list(self.said) if line.startswith("text "))

    def lines(self, kind):
        return [line.strip() for line in list(self.said) if line.startswith(kind + " ")]

    def close(self):
        self.process.stdin.close()
        self.process.wait(5)


@contextlib.contextmanager
def server(manager):
    read, write = os.pipe()
    children = [subprocess.Popen(["Xvfb", "-displayfd", str(write), "-screen", "0", "800x600x24", "-nolisten", "tcp", "-noreset"],
                                 pass_fds=[write], stderr=subprocess.DEVNULL)]
    os.close(write)
    os.environ["DISPLAY"] = ":" + os.read(read, 16).decode().strip()
    try:
        if manager != "none":
            children.append(subprocess.Popen(["openbox", "--sm-disable"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL))
        if manager == "compositor":
            children.append(subprocess.Popen(["xcompmgr", "-a"], stderr=subprocess.DEVNULL))
        time.sleep(1)
        assert all(child.poll() is None for child in children)
        yield
    finally:
        for child in reversed(children):
            child.kill()
            child.wait()


def fixtures(guest, folder):
    ran = 0
    with open(os.path.join(folder, "surface/v1/control.json")) as file:
        control = json.load(file)
    with open(os.path.join(folder, "surface/v1/desktop.json")) as file:
        cases = [(DESKTOP, case) for case in json.load(file)["requests"]]
    declared = {o["name"] for c in guest.descriptor["contracts"] if c["name"] == DESKTOP for o in c["operations"]}
    assert declared == {"attach", "describe", "windows", "wait", "detach"}, declared
    cases += [(CONTROL, case) for case in control["requests"]]
    cases += [(CONTROL, {"name": f"missing {name}", "operation": name, "request": control[name], "code": None}) for name in ("capture", "input")]
    for contract, case in cases:
        if contract == DESKTOP and (case["operation"] not in declared or case["operation"] == "attach"):
            continue
        want = case["code"] or "stale"  # nothing is attached, and no window is the one a case names
        got = code(lambda: guest.call(contract, case["operation"], case["request"]))
        assert got == want, f"{contract} {case['name']}: {got}, want {want}"
        ran += 1
    print(f"fixtures ok: {ran} cases", flush=True)


def live(manager, binary, window):
    guest = Guest(binary)
    attached = guest.call(DESKTOP, "attach", {})
    desktop, features = attached["desktop"], attached["features"]
    assert "boundary" not in attached and features["capture"] == features["pointer"] == features["keyboard"] == "available", attached
    cursor = guest.call(DESKTOP, "wait", {"desktop": desktop, "after": "", "events": KINDS, "limit": 256, "timeout_ms": 1})["cursor"]

    def record(program):
        listed = guest.call(DESKTOP, "windows", {"desktop": desktop, "limit": 256})["windows"]
        return next((w for w in listed if w["pid"] == program.pid), None)

    def event(kind, handle):
        nonlocal cursor
        for _ in range(20):
            said = guest.call(DESKTOP, "wait", {"desktop": desktop, "after": cursor, "events": [kind], "limit": 1, "timeout_ms": 5000})
            cursor = said["cursor"]
            for one in said["events"]:
                if one["window"] == handle:
                    return one
        raise AssertionError(f"no {kind}")

    def target(program, **changes):
        return {**{k: v for k, v in record(program).items() if k != "window"}, **changes}

    def capture(where, **limits):
        return guest.call(CONTROL, "capture", {"target": where, "max_pixels": 1 << 24, "max_bytes": 8 << 20, "timeout_ms": 5000, **limits})

    def send(where, seconds=5, **what):
        return guest.call(CONTROL, "input", {"target": where, "input": what, "max_text_runes": 1000, "timeout_ms": seconds * 1000}, seconds + 5)

    red = Program(window, "ff0000", 300, 200, 100, 100)
    until(lambda: record(red))
    handle = record(red)["window"]
    event("window-opened", handle)
    red.tell("focus")
    event("window-focused", handle) if manager != "none" else None
    before = record(red)
    red.tell("move 140 120")
    assert event("window-moved", handle)["bounds"] != before["bounds"]
    assert code(lambda: capture({k: v for k, v in before.items() if k != "window"})) == "stale"

    # The whole window, with another over its corner.
    def whole(where):
        shot = capture(where)
        width, height, rows = shared.png(base64.b64decode(shot["data"]))
        assert (width, height) == (300, 200) == (shot["width"], shot["height"]) and shot["format"] == "image/png"
        assert rows[0][:4] == rows[-1][-4:] == b"\xff" * 4, (rows[0][:4], rows[-1][-4:])
        assert rows[100] == b"\xff\0\0\xff" * 300 and rows[-1][:4] == b"\xff\0\0\xff"

    where = target(red)
    whole(where)
    assert code(lambda: capture(where, max_pixels=59999)) == "limit"
    assert code(lambda: capture(where, max_bytes=40)) == "limit"
    blue = Program(window, "0000ff", 200, 150, where["bounds"]["x"] + 150, where["bounds"]["y"] + 100)
    until(lambda: record(blue))
    blue.tell("raise")
    red.tell("focus") if manager == "none" else blue.tell("focus")
    blue.tell("raise")
    whole(where)
    if manager == "none":  # red has the focus, under blue
        red.clear()
        assert code(lambda: send(where, kind="pointer-click", point={"x": 290, "y": 190})) == "not_focused"
        send(where, kind="keyboard-text", text="a")
        until(lambda: red.text() == "a")
        assert not red.lines("focus") and not red.lines("button"), red.said
    else:
        for what in ({"kind": "pointer-click", "point": {"x": 5, "y": 5}}, {"kind": "keyboard-text", "text": "a"}):
            assert code(lambda: send(where, **what)) == "not_focused"
    red.tell("focus")
    red.tell("move 600 450")  # partly beyond the edge
    time.sleep(0.2)
    red.clear()
    whole(target(red))
    assert not red.lines("focus"), red.said
    red.tell("move 100 100")
    time.sleep(0.2)

    # Input.
    where = target(red)
    red.clear()
    send(where, kind="pointer-move", point={"x": 20, "y": 30})
    send(where, kind="pointer-click", point={"x": 40, "y": 50})
    send(where, kind="pointer-click", point={"x": 41, "y": 51}, button="right")
    send(where, kind="pointer-scroll", point={"x": 42, "y": 52}, delta_x=1, delta_y=-2)
    until(lambda: len(red.lines("button")) == 10)
    assert red.lines("button") == ["button 1 1 40 50", "button 1 0 40 50", "button 3 1 41 51", "button 3 0 41 51"] + \
        ["button 5 1 42 52", "button 5 0 42 52"] * 2 + ["button 7 1 42 52", "button 7 0 42 52"], red.said
    assert red.lines("motion")[0] == "motion 20 30", red.said
    red.clear()
    send(where, kind="pointer-drag", point={"x": 10, "y": 10}, end={"x": 210, "y": 110})
    until(lambda: len(red.lines("button")) == 2)
    assert red.lines("button") == ["button 1 1 10 10", "button 1 0 210 110"] and len(red.lines("motion")) > 10, red.said
    assert code(lambda: send(where, kind="pointer-move", point={"x": 300, "y": 0})) == "invalid"
    assert code(lambda: send(where, kind="pointer-scroll", point={"x": 1, "y": 1}, delta_y=1001)) == "limit"
    red.tell("left-handed")
    red.clear()
    send(where, kind="pointer-click", point={"x": 1, "y": 1})
    until(lambda: len(red.lines("button")) == 2)
    assert red.lines("button")[0] == "button 1 1 1 1", red.said
    red.tell("right-handed")
    if manager == "none":  # a window manager has the presses for itself, and does this for an instant
        red.tell("freeze")
        red.clear()
        for x in 5, 6, 7:
            send(where, kind="pointer-click", point={"x": x, "y": 5})
        until(lambda: len(red.lines("button")) == 6)
        assert red.lines("button") == [f"button 1 {down} {x} 5" for x in (5, 6, 7) for down in (1, 0)], red.said
        red.tell("thaw")

    def types(text):
        red.clear()
        send(where, 20, kind="keyboard-text", text=text)
        until(lambda: len(red.text()) >= len(text.replace("\n", "").replace("\t", "")), 5)
        assert red.text() == text.replace("\n", "").replace("\t", ""), (text, red.text())

    types("Hello, World! ~{}|\\\"' 0123456789 " * 10)
    types("Grüße, Привет ЖЖжж, 日本語 €5 🙂 é É")
    types("".join(chr(c) for c in range(0x4e00, 0x4e00 + 100)))  # more characters than there are free keys
    types("a\nb\tc")
    assert red.lines("key") == ["key 0 Return", "key 0 Tab"], red.said
    red.tell("caps")
    types("aBc é")
    red.tell("caps?")
    assert "caps 1\n" in red.said, red.said
    for layout in ("de", "ru", "us"):
        subprocess.run(["setxkbmap", layout], check=True)
        time.sleep(0.2)
        types("zyZY äß@[ эЭ")
    red.clear()
    send(where, kind="keyboard-key", key="Enter")
    send(where, kind="keyboard-key", key="a", modifiers=["control", "shift"])
    send(where, kind="keyboard-key", key="f5", modifiers=["alt"])
    send(where, kind="keyboard-key", key="ESCAPE")
    send(where, kind="keyboard-key", key="?")
    until(lambda: red.text() == "?")
    assert red.lines("key") == ["key 0 Return", "key 5 A", "key 8 F5", "key 0 Escape"], red.said
    assert code(lambda: send(where, kind="keyboard-key", key="nonsense")) == "invalid"
    assert code(lambda: send(where, kind="keyboard-key", key="é")) == "unsupported"

    # Somebody else is using the keyboard.
    red.tell("hold")
    assert code(lambda: send(where, kind="keyboard-text", text="a")) == "busy"
    assert code(lambda: send(where, kind="pointer-click", point={"x": 1, "y": 1})) == "busy"
    red.tell("let go")
    blue.tell("grab")
    assert code(lambda: send(where, kind="keyboard-text", text="a")) == "busy"
    blue.tell("ungrab")
    types("free")

    # Minimized, it keeps its handle, and there is nothing to capture.
    if manager != "none":
        red.tell("hide")
        until(lambda: not record(red)["on_screen"], 60)  # openbox is still reading the keymaps of the texts above
        assert record(red)["window"] == handle
        until(lambda: code(lambda: capture(target(red))) == "unavailable")  # "stale" while openbox still slides it away
        red.tell("show")
        until(lambda: record(red)["on_screen"])

    # Windows that go away during a look must not end the guest.
    storm = threading.Thread(target=blue.tell, args=("churn 800",))
    storm.start()
    looks = 0
    while storm.is_alive():
        record(red)
        if manager == "none":
            code(lambda: capture(target(red)))
        looks += 1
    print(f"{looks} looks in a storm", flush=True)

    while True:  # without a window manager the storm's windows are listed too
        said = guest.call(DESKTOP, "wait", {"desktop": desktop, "after": cursor, "events": KINDS, "limit": 256, "timeout_ms": 1})
        cursor = said["cursor"]
        if not said["events"]:
            break
    gone = target(red)
    red.close()
    event("window-closed", handle)
    assert code(lambda: capture(gone)) == "stale" and code(lambda: send(gone, kind="keyboard-text", text="a")) == "stale"
    guest.call(DESKTOP, "detach", {"desktop": desktop})
    assert code(lambda: guest.call(DESKTOP, "windows", {"desktop": desktop, "limit": 1})) == "stale"
    blue.close()
    assert guest.close() == 0
    print("live ok", flush=True)


def absent(binary):
    """No X11 desktop: every way in says so, and the guest stays."""
    window = {"id": "window:a", "pid": 1, "process_start_id": "a", "bounds": {"x": 0, "y": 0, "width": 1, "height": 1}}
    for display, wayland, want in (("", "wayland-0", "unsupported"), (":99", "", "unavailable")):
        guest = Guest(binary, DISPLAY=display, WAYLAND_DISPLAY=wayland)
        assert code(lambda: guest.call(DESKTOP, "attach", {})) == want
        assert code(lambda: guest.call(CONTROL, "capture", {"target": window, "max_pixels": 1, "max_bytes": 1, "timeout_ms": 1000})) == want
        assert guest.close() == 0
    print("absent ok", flush=True)


def main(manager, binary, window, folder):
    absent(binary)
    with server(manager):
        guest = Guest(binary)
        fixtures(guest, folder)
        assert guest.close() == 0
        live(manager, binary, window)


main(*sys.argv[1:])
