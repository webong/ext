"""The reference conformance guest as a python-source guest: the tree ext_io.host's
Engine.source imports in the host's process (tests/test_source.py). It answers the shared host
cases (lib/pledge/testdata/v1/host-cases.json) as the Go reference guest does."""
from ext_io import guest

from .handler import handler

DESCRIPTOR = {
    "apiVersion": "ext.io.pc/v1",
    "identity": {"id": "ext/conformance", "revision": "fixture-1"},
    "contracts": [{
        "name": "ext.conformance",
        "version": "v1",
        "operations": [{"name": "echo"}, {"name": "wait"}, {"name": "private-error"}, {"name": "public-error"}],
    }],
}

GUEST = guest.Guest(DESCRIPTOR, handler, redact_errors=True)
