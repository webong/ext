"""Writes the plain kernel Image that Virtualization.framework boots from a distribution's vmlinuz,
which on arm64 may be wrapped in EFI programs, in gzip or in zstd. An x86 bzImage stays as it is."""
import gzip
import struct
import subprocess
import sys


def unwrap(data):
    while True:
        if data[:2] == b"\x1f\x8b":
            data = gzip.decompress(data)
        elif data[:4] == b"\x28\xb5\x2f\xfd":
            data = subprocess.run(["zstd", "-dc"], input=data, stdout=subprocess.PIPE, check=True).stdout
        elif data[0x38:0x3C] == b"ARM\x64" or data[0x202:0x206] == b"HdrS":
            return data
        elif data[4:8] == b"zimg":
            start, size = struct.unpack_from("<II", data, 8)
            data = data[start : start + size]
        elif data[:2] == b"MZ":
            header = struct.unpack_from("<I", data, 0x3C)[0]
            count, optional = struct.unpack_from("<H", data, header + 6)[0], struct.unpack_from("<H", data, header + 20)[0]
            sections = [struct.unpack_from("<8sIIII", data, header + 24 + optional + 40 * i) for i in range(count)]
            name, size, _, raw, start = next(s for s in sections if s[0].rstrip(b"\0") == b".linux")
            data = data[start : start + min(size, raw)]
        else:
            raise SystemExit("the kernel has an unknown format")


with open(sys.argv[1], "rb") as source, open(sys.argv[2], "wb") as target:
    target.write(unwrap(source.read()))
