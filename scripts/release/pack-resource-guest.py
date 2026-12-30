#!/usr/bin/env python3
"""Seal one published single-file resource guest as an Ext package and zip.

The template's first artifact is the executable. Libraries it names after that lie beside the executable.
"""

import hashlib
import json
from pathlib import Path
import shutil
import sys
import zipfile


def pack(template: Path, executable: Path, output: Path, target_os: str, arch: str) -> None:
    manifest = json.loads(template.read_text(encoding="utf-8"))
    artifacts = manifest["artifacts"]
    names = [artifact["path"] for artifact in artifacts]
    if not names or names[0] != executable.name or any(Path(name).name != name for name in names):
        raise ValueError("template must name the published executable first, and only files beside it")
    missing = [name for name in names if not (executable.parent / name).is_file()]
    if missing or output.exists():
        raise ValueError(f"published files are missing ({', '.join(missing)}) or output already exists")
    output.mkdir(parents=True)
    for artifact in artifacts:
        target = output / artifact["path"]
        shutil.copy2(executable.parent / artifact["path"], target)
        digest = hashlib.sha256(target.read_bytes()).hexdigest()
        artifact.update({"sha256": digest, "os": target_os, "arch": arch})
    manifest["identity"]["revision"] = artifacts[0]["sha256"]
    (output / "ext.json").write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )
    with zipfile.ZipFile(str(output) + ".zip", "x", zipfile.ZIP_DEFLATED) as archive:
        for name in ("ext.json", *names):
            archive.write(output / name, name)


if __name__ == "__main__":
    if len(sys.argv) != 6:
        raise SystemExit(
            "usage: pack-resource-guest.py TEMPLATE PUBLISHED_EXE NEW_PACKAGE_DIR OS ARCH"
        )
    pack(Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3]), sys.argv[4], sys.argv[5])
