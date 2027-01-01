"""The host: runs the tests of one project after another, and shows their output as it comes.

    python host.py projects/shop projects/blog

Ctrl-C stops the project being tested and goes on to the next. If this program is ended in another way,
even by SIGKILL, run it again: it takes up each run where it left off.
"""
import json
import os
import signal
import sys
import threading
import time

from ext_io import guest, host

HERE = os.path.dirname(os.path.realpath(__file__))
ADDON = os.path.join(HERE, "addon")
RUNS = os.environ.get("TEST_RUNNER_RUNS") or os.path.join(HERE, ".runs")


def grant(projects, kept):
    """All the addon may touch: nothing else of the disk, no network, no environment of yours."""
    def reads(*paths):
        return [{"path": p, "access": ["read", "execute"]} for p in sorted({os.path.realpath(p) for p in paths})]

    python = os.path.realpath(sys.base_prefix).split("/Cellar/")[0]  # Homebrew's uses libraries beside it
    return {
        "filesystem": reads(ADDON, sys.prefix, python, "/bin", "/usr", *projects)
        + [{"path": kept, "access": ["read", "write"]}],
        "process": {"children": True},  # a test is a program
        "environment": {"entries": ["PATH=/usr/bin:/bin"]},
    }


class Place:
    """Where this host is in a project's run, on disk."""

    def __init__(self, project):
        self.path = os.path.join(RUNS, project.strip("/").replace("/", "%") + ".json")
        try:
            with open(self.path, encoding="utf-8") as f:
                self.at = json.load(f)
        except FileNotFoundError:
            self.at = None

    def save(self, at):
        with open(self.path + ".new", "w", encoding="utf-8") as f:
            json.dump(at, f)
        os.replace(self.path + ".new", self.path)
        self.at = at

    def done(self):
        os.remove(self.path)


def show(item):
    value = item.value
    if "--json" in sys.argv:
        text = json.dumps({"seq": item.seq, **value})
    elif "line" in value:
        text = "    " + value["line"]
    elif "begins" in value:
        text = "  " + value["test"]
    else:
        text = "  " + ("passed" if value["exit"] == 0 else "FAILED (%d)" % value["exit"])
    print(text, flush=True)


def first_read(addon, place):
    """The run's stream and its first batch."""
    if not place.at:
        return None, None
    until = time.monotonic() + 10
    while True:
        stream = addon.resume_stream(place.at["id"], after=place.at["after"])
        try:
            return stream, stream.read(timeout=0.2)
        except host.HostError as e:
            stream.detach()
            if e.status == "not_found":
                return None, None  # begin again
            if time.monotonic() > until:
                raise
            time.sleep(0.2)  # the addon of the host that was killed is still ending


def test(addon, project, stop):
    """Runs a project's tests, or goes on with them, and returns how many failed."""
    place = Place(project)
    stream, batch = first_read(addon, place)
    if stream:
        print("%s, from item %d" % (project, place.at["after"] + 1), flush=True)
        failed = place.at["failed"]
    else:
        print(project, flush=True)
        stream, batch, failed = addon.open_stream({"project": project}), None, 0
        place.save({"id": stream.position.id, "after": 0, "failed": 0})
    with stream:
        asked = False
        while True:
            batch = batch or stream.read(timeout=0.2)
            for item in batch.items:
                show(item)
                failed += item.value.get("exit", 0) != 0
                # Saved before the addon may forget it.
                place.save({"id": stream.position.id, "after": item.seq, "failed": failed})
                stream.ack(item.seq)
            if batch.error:
                print("  the run failed: %s" % batch.error, flush=True)
                failed += 1
            if batch.state != "running":
                break
            batch = None
            if stop.is_set() and not asked:
                stream.stop()  # only this run: the addon and its session go on
                asked = True
        if batch.state == "stopped":
            print("  stopped", flush=True)
            failed += 1
        stream.close()  # the addon deletes what it kept
    place.done()
    return failed


def main():
    projects = [os.path.realpath(p) for p in sys.argv[1:] if p != "--json"]
    if not projects:
        sys.exit("usage: host.py project ...")
    kept = os.path.realpath(os.path.join(RUNS, "addon"))
    os.makedirs(kept, exist_ok=True)
    with open(os.path.join(ADDON, "descriptor.json"), encoding="utf-8") as f:
        descriptor = json.load(f)

    stop = threading.Event()
    signal.signal(signal.SIGINT, lambda *_: stop.set())
    addon = host.Engine().process(
        descriptor, sys.executable, [os.path.join(ADDON, "main.py"), kept],
        environment=["PYTHONDONTWRITEBYTECODE=1"],
        # It keeps its runs on purpose, so it does not need the fresh workspace a grant asks for.
        sandbox={"grant": grant(projects, kept), "accept": ["lifecycle.fresh"]},
        verify=lambda d: d["identity"]["id"] == "example/test-runner",
        authorize=lambda request: request["contract"]["name"] == "ext.stream",
    )
    failed = 0
    with addon:
        try:
            addon.start(timeout=10)
        except host.HostError:
            sys.stderr.write(addon.stderr.decode("utf-8", "replace"))  # why it did not start
            raise
        print("the addon is %s by %s" % (addon.boundary()["boundary"], addon.boundary()["driver"]), file=sys.stderr)
        for project in projects:
            stop.clear()
            failed += test(addon, project, stop)
    return 1 if failed else 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except guest.RemoteError as e:  # what the addon reported
        sys.exit("%s: %s" % (e.code, e))
    except host.HostError as e:  # what the engine reported
        sys.exit(str(e))
