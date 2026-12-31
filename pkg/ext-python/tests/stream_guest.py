"""tests/testdata/stream_source_guest as a process."""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, ".."), os.path.join(HERE, "testdata")]
sys.dont_write_bytecode = True  # the tree is digested as it is
import stream_source_guest as tree  # noqa: E402
from ext_io import guest  # noqa: E402

with tree.STREAMS:
    guest.serve_stdio(tree.DESCRIPTOR, guest.capability.Router().event_streams(tree.STREAMS))
