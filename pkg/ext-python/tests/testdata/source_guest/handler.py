"""A module of the tree, imported relatively by its __init__.py."""
import time

from ext_io import guest


def handler(contract, operation, payload):
    if operation == "wait":
        # A source guest runs in the host's thread: it watches its own deadline.
        time.sleep(max(0.0, guest.current_call().remaining()) + 0.05)
    if operation == "private-error":
        raise RuntimeError("secret diagnostic")
    if operation == "public-error":
        raise guest.RemoteError("busy", "try later", retry_after_ms=10)
    return payload
