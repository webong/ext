"""The frames conformance guest (lib/pledge/testdata/v1/frames-descriptor.json) as a
python-source guest: the tree ext_io.host's Engine.source imports in the host's process
(tests/test_frames_host.py). It reports progress and calls its host as tests/frames_guest.py
does over standard input and output."""
from ext_io import guest

from .handler import handler

DESCRIPTOR = {
    "apiVersion": "ext.io.pc/v1",
    "identity": {
        "id": "ext/frames",
        "revision": "fixture-1"
    },
    "contracts": [
        {
            "name": "ext.frames",
            "version": "v1",
            "operations": [
                {
                    "name": "stream",
                    "progress": True
                },
                {
                    "name": "flood",
                    "progress": True
                },
                {
                    "name": "limits",
                    "progress": True
                },
                {
                    "name": "split",
                    "progress": True
                },
                {
                    "name": "plain"
                },
                {
                    "name": "call"
                },
                {
                    "name": "twice"
                },
                {
                    "name": "idle"
                },
                {
                    "name": "collect"
                },
                {
                    "name": "burst"
                }
            ]
        }
    ],
    "reverse": [
        {
            "name": "host.svc",
            "version": "v1",
            "operations": [
                {
                    "name": "sign",
                    "surface": "signing"
                },
                {
                    "name": "secret"
                },
                {
                    "name": "empty"
                },
                {
                    "name": "fail"
                },
                {
                    "name": "errok"
                },
                {
                    "name": "errretryok"
                },
                {
                    "name": "big"
                },
                {
                    "name": "hold"
                }
            ]
        }
    ]
}

GUEST = guest.Guest(DESCRIPTOR, handler, redact_errors=True)
