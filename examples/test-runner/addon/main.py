"""The addon: runs a project's tests, one stream for each run. The host starts this program under a
grant, and talks to it over stdin and stdout.

    main.py <directory to keep runs in>

Every item is written to a file before the host gets it, so a run outlives this program: when the host
asks for a run that an earlier addon began, this one gives it the items it lacks and goes on."""
import fcntl
import json
import os
import signal
import subprocess
import sys

from ext_io import guest

HERE = os.path.dirname(os.path.abspath(__file__))
KEPT = sys.argv[1]


class Journal:
    """The items of one run, a line of JSON for each. Only one addon at a time may have it."""

    def __init__(self, id_, project=None):
        # An id is the library's, or what the host asks for: never let it name another file.
        if not id_.isalnum():
            raise guest.RemoteError("not_found", "no such run")
        try:
            self.file = open(os.path.join(KEPT, id_), "x+b" if project else "r+b")
        except FileNotFoundError:
            raise guest.RemoteError("not_found", "no such run")
        try:
            fcntl.flock(self.file, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            self.file.close()
            raise guest.RemoteError("busy", "the addon that began this run is still ending")
        if project:
            self.project, self.items = project, []
            self._line({"project": project})
            return
        lines = self.file.read().split(b"\n")
        torn = lines.pop()  # what follows the last newline was cut off as it was written
        self.file.seek(-len(torn), os.SEEK_END)
        self.file.truncate()
        if not lines:
            self.file.close()
            raise guest.RemoteError("not_found", "no such run")
        self.project = json.loads(lines[0])["project"]
        self.items = [json.loads(line) for line in lines[1:]]

    def _line(self, value):
        self.file.write(json.dumps(value).encode() + b"\n")
        self.file.flush()

    def add(self, item):
        self._line(item)
        self.items.append(item)


def run(journal_of, after):
    """The work of a run, whose first item for the host is the one after `after`."""

    def work(stream):
        journal = journal_of(stream)
        with journal.file:
            for item in journal.items[after:]:
                stream.write(item)

            def tell(item):
                journal.add(item)
                stream.write(item)  # waits while the host is behind; raises once it is gone

            child = None

            def stop():
                if child and child.poll() is None:
                    os.killpg(child.pid, signal.SIGKILL)  # the test, and what it started

            stream.on_stop(stop)
            ended = {item["test"] for item in journal.items if "exit" in item}
            tests = os.path.join(journal.project, "tests")
            for test in sorted(os.listdir(tests)):
                if test in ended:
                    continue
                # A test cannot be gone on with in the middle, so one that was cut off runs again.
                tell({"test": test, "begins": True})
                child = subprocess.Popen([os.path.join(tests, test)], cwd=journal.project, stdin=subprocess.DEVNULL,
                                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, start_new_session=True)
                if stream.stopping:
                    stop()  # asked before there was a test to end
                with child:
                    try:
                        for line in child.stdout:
                            tell({"test": test, "line": line.decode("utf-8", "replace").rstrip("\n")})
                    except BaseException:
                        stop()
                        raise
                if stream.stopping:
                    return  # the test was ended, so it has no result
                tell({"test": test, "exit": child.returncode})

    return work


def open_(parameters):
    project = parameters.get("project") if isinstance(parameters, dict) else None
    if not isinstance(project, str) or not os.path.isdir(os.path.join(project, "tests")):
        raise guest.RemoteError("invalid", "project is a directory with tests")
    return run(lambda stream: Journal(stream.id, project), 0)


def restore(id_, after):
    journal = Journal(id_)
    if after > len(journal.items):
        journal.file.close()
        raise guest.RemoteError("invalid", "the run has no such item")
    return run(lambda stream: journal, after)


def forget(id_):
    if id_.isalnum():
        try:
            os.remove(os.path.join(KEPT, id_))
        except FileNotFoundError:
            pass


with guest.EventStreams(open_, lifetime="durable", restore=restore, forget=forget) as streams:
    guest.serve_stdio(os.path.join(HERE, "descriptor.json"), guest.capability.Router().event_streams(streams))
