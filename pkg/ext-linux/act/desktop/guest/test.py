"""Drives the desktop guest as a host does, over ext.io.pc/v1 JSON lines, with real programs.

test.py GUEST CLIENT FIXTURES X11        the contract's fixtures and a live desktop
test.py --refused GUEST                  a system without private namespaces: create is unavailable
"""
import base64
import ctypes
import datetime
import json
import os
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zlib

DESKTOP, SESSION, MEDIA = "ext.system.surface.desktop", "ext.system.surface.session", "ext.system.media"


class Failure(Exception):
    pass


def landlock_abi():
    """The kernel's Landlock version. From 6 (Linux 6.12) it can keep a program from signalling others."""
    return ctypes.CDLL(None).syscall(444, None, 0, 1)


class Guest:
    def __init__(self, binary, **env):
        self.process = subprocess.Popen([binary, "run"], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        env={**os.environ, **env}, start_new_session=True)
        self.count = 0
        self.log = open(os.environ["EXT_DESKTOP_TRANSCRIPT"], "a") if "EXT_DESKTOP_TRANSCRIPT" in os.environ else None
        self.descriptor = self.exchange({"id": "hello", "operation": "session.hello"})["payload"]
        self.identity = self.descriptor["identity"]

    def exchange(self, request, seconds=30):
        deadline = datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(seconds=seconds)
        frame = {"apiVersion": "ext.io.pc/v1", "deadline": deadline.isoformat().replace("+00:00", "Z"), **request}
        self.process.stdin.write(json.dumps(frame).encode() + b"\n")
        self.process.stdin.flush()
        line = self.process.stdout.readline()
        assert line, "the guest ended"
        reply = json.loads(line)
        assert reply["id"] == request["id"], reply
        return reply

    def call(self, contract, operation, payload, seconds=30):
        self.count += 1
        reply = self.exchange({"id": f"c{self.count}", "plugin": self.identity, "operation": operation, "payload": payload,
                               "contract": {"name": contract, "version": "v1"},
                               "surface": self.surface(contract, operation)}, seconds)
        if "error" in reply:
            raise Failure(reply["error"]["code"], reply["error"].get("message"))
        if self.log:
            self.log.write(json.dumps([contract, operation, payload, reply["payload"]]) + "\n")
            self.log.flush()
        return reply["payload"]

    def surface(self, contract, operation):
        operations = next(c for c in self.descriptor["contracts"] if c["name"] == contract)["operations"]
        return next(o for o in operations if o["name"] == operation)["surface"]

    def close(self):
        self.process.stdin.close()
        return self.process.wait(10)


def code(run):
    try:
        run()
    except Failure as failure:
        return failure.args[0]
    return None


def until(check, seconds=5):
    limit = time.monotonic() + seconds
    while time.monotonic() < limit:
        value = check()
        if value:
            return value
        time.sleep(0.02)
    raise AssertionError("did not happen in time")


def read(path):
    try:
        with open(path) as file:
            return file.read()
    except FileNotFoundError:
        return ""


def alive(pid):
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    return True


def png(data):
    """Width, height and the rows of an RGBA PNG."""
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    at, body = 8, b""
    while at < len(data):
        size, kind = struct.unpack(">I4s", data[at:at + 8])
        if kind == b"IHDR":
            width, height, depth, color = struct.unpack(">IIBB", data[at + 8:at + 18])
            assert (depth, color) == (8, 6)
        if kind == b"IDAT":
            body += data[at + 8:at + 8 + size]
        at += size + 12
    raw, rows, last = zlib.decompress(body), [], bytes(width * 4)
    for y in range(height):
        line = raw[y * (width * 4 + 1):][:width * 4 + 1]
        filtered, row = line[0], bytearray(line[1:])
        for i in range(len(row)):
            left = row[i - 4] if i > 3 else 0
            up, corner = last[i], last[i - 4] if i > 3 else 0
            if filtered == 1:
                row[i] = row[i] + left & 255
            elif filtered == 2:
                row[i] = row[i] + up & 255
            elif filtered == 3:
                row[i] = row[i] + (left + up) // 2 & 255
            elif filtered == 4:
                estimate = left + up - corner
                row[i] = row[i] + min((left, up, corner), key=lambda v: abs(estimate - v)) & 255
        rows.append(bytes(row))
        last = rows[-1]
    return width, height, rows


def fixtures(guest, folder):
    """Every request case of the contracts. The guest holds no desktop, so a valid one is stale."""
    ran = 0
    for contract, path in ((DESKTOP, "surface/v1/desktop.json"), (SESSION, "surface/v1/session.json")):
        with open(os.path.join(folder, path)) as file:
            cases = json.load(file)["requests"]
        for case in cases:
            operation, want = case["operation"], case["code"]
            if operation in ("attach", "detach", "activate"):
                continue  # of a provider that shows the user's own desktop, which this one does not declare
            if operation.startswith("ax-"):
                want = "unsupported"
            elif want is None and operation == "create":
                if case["name"] != "largest":
                    continue  # test_live creates desktops
                want = "limit"
            elif want is None and operation != "discover":
                want = "stale"
            got = code(lambda: guest.call(contract, operation, case["request"]))
            assert got == want, f"{contract} {case['name']}: {got}, want {want}"
            ran += 1
    # Fields the contracts do not define.
    assert code(lambda: guest.call(DESKTOP, "create", {"width": 9, "height": 9, "scale": 1, "timeout_ms": 9, "x": 1})) == "invalid"
    assert code(lambda: guest.call(MEDIA, "open", {"endpoint": "approved", "kinds": ["video"], "durationMs": 9})) == "invalid"
    print(f"fixtures ok: {ran} cases")


def live(binary, client, x11):
    folder = tempfile.mkdtemp(prefix="ext-guest-test-")
    # The user's session, which no program of a desktop may reach.
    session = os.path.join(folder, "session")
    os.mkdir(session, 0o700)
    with open(os.path.join(session, "wayland-0"), "w") as file:
        file.write("the user's display\n")
    guest = Guest(binary, XDG_RUNTIME_DIR=session, WAYLAND_DISPLAY="wayland-0", DISPLAY=":0", GIVEN="yes", KEPT="secret")
    log = lambda name: os.path.join(folder, name)

    made = guest.call(DESKTOP, "create", {"width": 800, "height": 600, "scale": 2, "timeout_ms": 10000})
    desktop = made["desktop"]
    assert made["boundary"] == "confined" and made["displays"][0]["scale"] == 2, made
    other = guest.call(DESKTOP, "create", {"width": 300, "height": 200, "scale": 1, "timeout_ms": 10000})["desktop"]
    assert guest.call(DESKTOP, "describe", {"desktop": desktop})["state"] == "running"

    def launch(where, *argv, environment=()):
        return guest.call(DESKTOP, "launch", {"desktop": where, "argv": list(argv), "environment": list(environment), "timeout_ms": 5000})

    assert code(lambda: launch(desktop, "/no/such/program")) == "unavailable"
    red = launch(desktop, client, log("red"), "ffff0000", "200", "100", "stubborn", "orphan", environment=["GIVEN", "ABSENT", "DISPLAY"])
    blue = launch(desktop, client, log("blue"), "ff0000ff", "300", "200")

    # wait returns when the windows open, long before its deadline.
    began, cursor, opened = time.monotonic(), "", []
    while len(opened) < 2:
        got = guest.call(DESKTOP, "wait", {"desktop": desktop, "after": cursor, "events": ["window-opened"], "limit": 1, "timeout_ms": 5000})
        opened, cursor = opened + got["events"], got["cursor"]
    assert time.monotonic() - began < 4
    began = time.monotonic()
    quiet = guest.call(DESKTOP, "wait", {"desktop": desktop, "after": cursor, "events": ["window-opened"], "limit": 1, "timeout_ms": 300})
    assert quiet["events"] == [] and 0.25 < time.monotonic() - began < 2
    assert code(lambda: guest.call(DESKTOP, "wait", {"desktop": desktop, "after": "x", "events": ["damage"], "limit": 1, "timeout_ms": 1})) == "invalid"

    windows = guest.call(DESKTOP, "windows", {"desktop": desktop, "limit": 256})["windows"]
    assert {w["pid"] for w in windows} == {red["pid"], blue["pid"]}
    assert {w["window"] for w in windows} == {e["window"] for e in opened}
    assert next(w for w in windows if w["pid"] == red["pid"])["process_start_id"] == red["process_start_id"]
    assert len(guest.call(DESKTOP, "windows", {"desktop": desktop, "limit": 1})["windows"]) == 1
    assert guest.call(DESKTOP, "windows", {"desktop": other, "limit": 1})["windows"] == []

    # The session contract, on a window found by the launched PID.
    found = guest.call(SESSION, "discover", {"pid": red["pid"], "limit": 8})["windows"]
    assert len(found) == 1 and guest.call(SESSION, "discover", {"pid": 1, "limit": 8})["windows"] == []
    assert "title" not in found[0], found
    titled = guest.call(SESSION, "discover", {"pid": red["pid"], "limit": 8, "include_titles": True})["windows"]
    assert titled == [{**found[0], "title": "Ext test é"}], titled
    window = found[0]["window"]
    capture = {"window": window, "max_pixels": 1000000, "max_bytes": 1 << 20, "timeout_ms": 5000}
    assert code(lambda: guest.call(SESSION, "capture", capture)) == "stale"  # not bound
    assert guest.call(SESSION, "bind", {"window": window})["features"]["keyboard"] == "available"
    shot = guest.call(SESSION, "capture", capture)
    width, height, rows = png(base64.b64decode(shot["image"]["data"]))
    assert (width, height) == (400, 200) == (shot["geometry"]["pixel_width"], shot["geometry"]["pixel_height"])
    assert set(rows) == {b"\xff\x00\x00\xff" * 400}  # red, though blue is above it
    assert code(lambda: guest.call(SESSION, "capture", {**capture, "max_pixels": 79999})) == "limit"
    assert code(lambda: guest.call(SESSION, "capture", {**capture, "max_bytes": 40})) == "limit"

    def send(given=None, **what):
        return guest.call(SESSION, "input", {"window": window, "capture": given or shot["capture"], "input": what, "max_text_runes": 100, "timeout_ms": 5000})

    send(kind="pointer-click", point={"x": 100, "y": 60})
    send(kind="keyboard-text", text="ünï")
    send(kind="keyboard-key", key=" Enter ", modifiers=["control"])
    send(kind="pointer-scroll", point={"x": 0, "y": 0}, delta_y=30)
    until(lambda: "axis 0 30" in read(log("red")))
    text = read(log("red"))
    assert "enter 50 30\n" in text and "text ü\ntext" not in read(log("blue")), text  # two pixels to a point
    assert "text ü" in text and "text ï" in text and "key control+Return" in text, text
    assert code(lambda: send(kind="pointer-click", point={"x": 400, "y": 0})) == "invalid"
    assert code(lambda: send(kind="keyboard-key", key="nonsense")) == "invalid"
    newer = guest.call(SESSION, "capture", capture)["capture"]
    assert code(lambda: send(kind="pointer-move", point={"x": 1, "y": 1})) == "stale"
    send(given=newer, kind="pointer-move", point={"x": 1, "y": 1})
    guest.call(SESSION, "close", {"window": window})
    assert code(lambda: guest.call(SESSION, "describe", {"window": window})) == "stale"

    # A viewer sees the whole desktop, and nothing new until something is drawn.
    ends = guest.call(MEDIA, "endpoints", {})
    assert [e["id"] for e in ends["endpoints"]] == [desktop, other]
    viewer = guest.call(MEDIA, "open", {"endpoint": desktop, "kinds": ["video"], "durationMs": 60000})["session"]
    assert code(lambda: guest.call(MEDIA, "open", {"endpoint": desktop, "kinds": ["video"], "durationMs": 60000})) == "limit"
    sample = guest.call(MEDIA, "read", {"session": viewer})["sample"]
    jpeg = base64.b64decode(sample["bytes"])
    assert jpeg[:2] == b"\xff\xd8" and len(jpeg) <= 262144 and sample["width"] * 3 == sample["height"] * 4, sample["width"]
    assert guest.call(MEDIA, "read", {"session": viewer}) == {}
    launch(desktop, client, log("green"), "ff00ff00", "50", "50")
    assert until(lambda: guest.call(MEDIA, "read", {"session": viewer}).get("sample"))["sequence"] == 2
    guest.call(MEDIA, "stop", {"session": viewer})
    assert code(lambda: guest.call(MEDIA, "read", {"session": viewer})) == "stale"

    # What the program got, and what it can reach.
    text = read(log("red"))
    assert "env DISPLAY=:" in text and "env KEEP=(unset)" in text
    outside = subprocess.Popen(["sleep", "60"])  # a process of the user's, outside every desktop
    probe = f"""exec >{log('probe')} 2>&1
echo "given=$GIVEN kept=$KEPT"
cat {session}/wayland-0 && echo reached-session
cat /proc/{outside.pid}/root{session}/wayland-0 && echo reached-through-proc
kill {outside.pid} && echo reached-process
umount {session} && echo reached-umount
grep -c : /proc/net/dev
ls "$XDG_RUNTIME_DIR"
grep CapBnd /proc/self/status
echo done"""
    launch(desktop, "sh", "-c", probe, environment=["GIVEN"])
    text = until(lambda: "done" in read(log("probe")) and read(log("probe")))
    reached = {line for line in text.splitlines() if line.startswith("reached-")}
    assert "given=yes kept=\n" in text and "wayland-0\n" in text and "CapBnd:\t0000000000000000" in text, text
    if landlock_abi() >= 6:
        assert not reached and outside.poll() is None, text
    else:  # the README says so: an older kernel has nothing to keep signals in with
        assert reached == {"reached-process"}, text
    outside.kill()
    outside.wait()

    # X11 programs run too, on an X server of the desktop's own that nothing outside reaches.
    drawn = launch(desktop, x11, log("x11"), "ff8000", "120", "90")
    item = until(lambda: next((w for w in guest.call(DESKTOP, "windows", {"desktop": desktop, "limit": 16})["windows"]
                               if w["pid"] == drawn["pid"]), None))
    titled = guest.call(SESSION, "discover", {"pid": drawn["pid"], "limit": 1, "include_titles": True})["windows"]
    assert titled[0]["title"] == "X11 test", titled
    guest.call(SESSION, "bind", {"window": item["window"]})
    shot = guest.call(SESSION, "capture", {**capture, "window": item["window"]})
    guest.call(SESSION, "input", {"window": item["window"], "capture": shot["capture"], "input": {"kind": "keyboard-text", "text": "x11 ok"},
                                  "max_text_runes": 100, "timeout_ms": 5000})
    until(lambda: "text k" in read(log("x11")))
    display = read(log("x11")).split("env DISPLAY=:")[1].split()[0]
    for address in (f"\0/tmp/.X11-unix/X{display}", f"/tmp/.X11-unix/X{display}"):
        with socket.socket(socket.AF_UNIX) as probe:
            assert probe.connect_ex(address), "the desktop's X server is reachable from outside"
    launch(other, "sh", "-c", f"ls /tmp/.X11-unix >{log('sockets')}; DISPLAY=:{display} {x11} {log('other')} 0 9 9")
    until(lambda: "refused" in read(log("other")))
    assert read(log("sockets")).split() != [f"X{display}"], "two desktops share an X server"

    # A desktop whose process dies has ended, and its programs with it.
    lost = launch(other, client, log("lost"), "ffffffff", "50", "50", "stubborn")
    until(lambda: guest.call(DESKTOP, "windows", {"desktop": other, "limit": 1})["windows"])
    parent = int(read(f"/proc/{lost['pid']}/stat").rsplit(")", 1)[1].split()[1])
    os.kill(parent, signal.SIGKILL)
    assert until(lambda: guest.call(DESKTOP, "describe", {"desktop": other}))["state"] == "ended"
    assert not alive(lost["pid"])
    assert code(lambda: launch(other, "true")) == "unavailable"
    guest.call(DESKTOP, "destroy", {"desktop": other})
    assert code(lambda: guest.call(DESKTOP, "describe", {"desktop": other})) == "stale"

    # Destroy stops what ignores SIGTERM and what left its session.
    orphan = int(read(log("red")).split("orphan ")[1].split()[0])
    assert alive(orphan) and alive(red["pid"])
    guest.call(DESKTOP, "destroy", {"desktop": desktop})
    assert not alive(orphan) and not alive(red["pid"]) and not alive(blue["pid"])
    assert code(lambda: guest.call(SESSION, "bind", {"window": window})) == "stale"

    # The host leaving ends every desktop.
    last = guest.call(DESKTOP, "create", {"width": 300, "height": 200, "scale": 1.5, "timeout_ms": 10000})["desktop"]
    left = launch(last, client, log("left"), "ffffffff", "50", "50", "stubborn")
    until(lambda: "bounds" in read(log("left")))
    assert guest.close() == 0
    assert not alive(left["pid"])
    assert os.listdir(f"/tmp/ext-desktop-{os.getuid()}") == []
    print("live ok")


def killed(binary, client):
    """The host kills the guest outright: its desktops still end."""
    guest = Guest(binary)
    folder = tempfile.mkdtemp(prefix="ext-guest-test-")
    desktop = guest.call(DESKTOP, "create", {"width": 300, "height": 200, "scale": 1, "timeout_ms": 10000})["desktop"]
    program = guest.call(DESKTOP, "launch", {"desktop": desktop, "argv": [client, folder + "/log", "ffffffff", "50", "50", "stubborn"],
                                             "environment": [], "timeout_ms": 5000})
    os.killpg(guest.process.pid, signal.SIGKILL)
    until(lambda: not alive(program["pid"]))
    print("killed ok")


if __name__ == "__main__":
    if sys.argv[1] == "--refused":
        guest = Guest(sys.argv[2])
        assert code(lambda: guest.call(DESKTOP, "create", {"width": 9, "height": 9, "scale": 1, "timeout_ms": 5000})) == "unavailable"
        assert guest.close() == 0
        print("refused ok")
    else:
        guest = Guest(sys.argv[1])
        fixtures(guest, sys.argv[3])
        assert guest.close() == 0
        live(sys.argv[1], sys.argv[2], sys.argv[4])
        killed(sys.argv[1], sys.argv[2])
