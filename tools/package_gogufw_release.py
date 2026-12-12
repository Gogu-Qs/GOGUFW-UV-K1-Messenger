#!/usr/bin/env python3
"""Package a built GOGUFW version for the GitHub release page."""

import argparse
import hashlib
import struct
import zipfile
import zlib
from pathlib import Path

CORE_APPS = ("FMMemory.app", "FMVFO.app", "Search.app")
EXTRA_APPS = (
    "APRSEdit.app", "APRSRX.app", "APRSTX.app",
    "ACARSRXGOGU.app", "SystemInfo.app", "FlashMapGOGU.app",
    "KISSTNC.app", "SondeFind.app", "SondeMTS01.app",
)
EXPERIMENTAL_APPS = (
    "APRSEdit.app", "APRSRX.app", "APRSTX.app", "APRSMSGTX.app", "APRSMSGRX.app",
)


def write_zip(path, files):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
        for name, contents in files.items():
            archive.writestr(name, contents)


def checksums(files):
    return "".join(
        f"{hashlib.sha256(contents).hexdigest()}  {name}\n"
        for name, contents in files.items()
    ).encode()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("version")
    parser.add_argument("firmware", type=Path, help="combined firmware + assets binary")
    parser.add_argument("apps", type=Path, help="directory of compiled .app files")
    parser.add_argument("output", type=Path)
    args = parser.parse_args()

    prefix = f"GOGUFW-{args.version}"
    chirp_name = f"GOGUFW_{args.version}_chirp_module.py"
    chirp = Path(__file__).resolve().parents[1] / chirp_name

    firmware = args.firmware.read_bytes()
    if len(firmware) < 16:
        parser.error("firmware is missing its asset trailer")
    magic, image_size, pack_size, crc = struct.unpack("<4sIII", firmware[-16:])
    if (magic != b"FWAT" or not image_size or not pack_size
            or len(firmware) != image_size + pack_size + 16
            or zlib.crc32(firmware[:-16]) != crc):
        parser.error("expected a combined firmware binary with matching assets")

    files = {f"{prefix}.bin": firmware, chirp_name: chirp.read_bytes()}
    apps = {name: (args.apps / name).read_bytes() for name in CORE_APPS + EXTRA_APPS}
    experimental = {name: (args.apps / name).read_bytes() for name in EXPERIMENTAL_APPS}
    args.output.mkdir(parents=True, exist_ok=True)
    for name, contents in files.items():
        (args.output / name).write_bytes(contents)

    app_zip = f"{prefix}-Apps.zip"
    write_zip(args.output / app_zip, {name: apps[name] for name in CORE_APPS})

    experimental_zip = f"{prefix}-APRS-MSG-Experimental.zip"
    write_zip(args.output / experimental_zip, experimental)

    full_zip = f"{prefix}.zip"
    full_contents = files | apps
    write_zip(args.output / full_zip, full_contents | {
        "SHA256SUMS-archive.txt": checksums(full_contents),
    })

    public_files = files | {
        name: (args.output / name).read_bytes() for name in (app_zip, experimental_zip, full_zip)
    }
    (args.output / "SHA256SUMS.txt").write_bytes(checksums(public_files))


if __name__ == "__main__":
    main()
