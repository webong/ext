#!/usr/bin/env python3
"""Write the ext.json of one first-party command package.

usage: package-product.py PRODUCT VERSION OS ARCH EXECUTABLE

The product's declaration (identity, contracts, the commands it serves) is
src/PRODUCT/package.json. This adds what only the build knows: the version, the
target and the executable's digest, and writes ext.json beside the executable.
`ext package verify` and `ext package install` check the result.
"""
import hashlib
import json
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def main(argv):
    if len(argv) != 6:
        print("usage: package-product.py PRODUCT VERSION OS ARCH EXECUTABLE", file=sys.stderr)
        return 2
    product, version, goos, arch, executable = argv[1:]
    declaration_path = os.path.join(ROOT, "src", product, "package.json")
    if not os.path.isfile(declaration_path):
        print(f"unknown first-party product {product!r}", file=sys.stderr)
        return 1
    with open(declaration_path) as f:
        declaration = json.load(f)
    digest = hashlib.sha256()
    with open(executable, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            digest.update(chunk)
    manifest = {
        "apiVersion": "ext.io/v1",
        "kind": "package",
        "identity": {"id": declaration["id"], "revision": declaration["revision"], "version": version},
        "artifacts": [{"name": "executable", "path": os.path.basename(executable), "sha256": digest.hexdigest(), "os": goos, "arch": arch}],
        "entrypoints": [{"name": "main", "runtime": "process", "artifact": "executable", "protocols": ["ext.io.pc/v1"]}],
        "contracts": declaration["contracts"],
        "metadata": {"ext.command/v1": {"commands": declaration["commands"]}},
    }
    for key in ("reverse", "requires"):
        if key in declaration:
            manifest[key] = declaration[key]
    out = os.path.join(os.path.dirname(os.path.abspath(executable)), "ext.json")
    with open(out, "w") as f:
        json.dump(manifest, f, indent=2)
        f.write("\n")
    os.chmod(out, 0o600)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
