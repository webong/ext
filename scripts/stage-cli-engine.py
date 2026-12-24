#!/usr/bin/env python3
"""Stage/verify the canonical C engine carried by an ext CLI target. Publishes nothing."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

ROOT = Path(__file__).resolve().parent.parent
NAMES = {"darwin": "libext_pledge_host.dylib", "linux": "libext_pledge_host.so", "windows": "ext_pledge_host.dll"}
LEDGER_NAMES = {"darwin": "libext_ledger.dylib", "linux": "libext_ledger.so", "windows": "ext_ledger.dll"}
AGENDA_NAMES = {"darwin": "libext_agenda.dylib", "linux": "libext_agenda.so", "windows": "ext_agenda.dll"}
TARGETS = {f"{os}/{arch}" for os in NAMES for arch in ("amd64", "arm64")}


def digest(path):
    if not path.is_file() or path.stat().st_size > 256 * 1024 * 1024:
        raise ValueError(f"not a bounded regular file: {path}")
    return hashlib.sha256(path.read_bytes()).hexdigest()


def revision():
    return subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("stage", "verify"))
    parser.add_argument("source", type=Path)
    parser.add_argument("target", choices=sorted(TARGETS))
    parser.add_argument("destination", type=Path)
    parser.add_argument("--ledger", type=Path, help="C ledger library (required when staging)")
    parser.add_argument("--agenda", type=Path, help="C Agenda library (required when staging)")
    args = parser.parse_args()
    name = NAMES[args.target.split("/")[0]]
    ledger_name = LEDGER_NAMES[args.target.split("/")[0]]
    agenda_name = AGENDA_NAMES[args.target.split("/")[0]]
    ledger_interface = ROOT / "lib/ledger/interface.json"
    agenda_interface = ROOT / "lib/agenda/interface.json"
    expected_interface = ROOT / "lib/pledge/interface.json"

    def provenance(directory):
        return {"version": 3, "target": args.target, "revision": revision(), "library": name,
                "sha256": digest(directory / name), "interface_sha256": digest(expected_interface), "ledger": ledger_name,
                "ledger_sha256": digest(directory / ledger_name), "ledger_interface_sha256": digest(ledger_interface),
                "agenda": agenda_name, "agenda_sha256": digest(directory / agenda_name),
                "agenda_interface_sha256": digest(agenda_interface)}

    files = ("engine.json", "interface.json", name, ledger_name, "ledger-interface.json", agenda_name,
             "agenda-interface.json")
    if args.operation == "stage":
        if args.ledger is None or args.agenda is None:
            raise ValueError("staging requires --ledger and --agenda from the same commit")
        args.destination.mkdir(parents=True, exist_ok=False)
        shutil.copyfile(args.source, args.destination / name)
        shutil.copyfile(expected_interface, args.destination / "interface.json")
        shutil.copyfile(args.ledger, args.destination / ledger_name)
        shutil.copyfile(ledger_interface, args.destination / "ledger-interface.json")
        shutil.copyfile(args.agenda, args.destination / agenda_name)
        shutil.copyfile(agenda_interface, args.destination / "agenda-interface.json")
        record = provenance(args.destination)
        (args.destination / "engine.json").write_text(json.dumps(record, indent=2) + "\n")
    else:
        source = args.source
        for file in files:
            if (source / file).is_symlink():
                raise ValueError(f"staged engine must not contain links: {source / file}")
        record = json.loads((source / "engine.json").read_text())
        if record != provenance(source):
            raise ValueError(f"engine provenance, target, interface or digest mismatch for {args.target}")
        if (source / "interface.json").read_bytes() != expected_interface.read_bytes():
            raise ValueError(f"stale engine interface for {args.target}")
        if (source / "ledger-interface.json").read_bytes() != ledger_interface.read_bytes():
            raise ValueError("stale ledger interface")
        if (source / "agenda-interface.json").read_bytes() != agenda_interface.read_bytes():
            raise ValueError("stale Agenda interface")
        args.destination.mkdir(parents=True, exist_ok=False)
        for file in files:
            shutil.copyfile(source / file, args.destination / file)


if __name__ == "__main__":
    main()
