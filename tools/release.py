"""Sign or verify the exact Windows executable published by Slate VNC."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import struct
import tempfile

import pefile
from Crypto.Hash import SHA256
from Crypto.PublicKey import RSA
from Crypto.Signature import pkcs1_15

ROOT = Path(__file__).resolve().parents[1]
UPDATER = ROOT / "updater"
TICKET = UPDATER / "slate.ticket"
KEY = Path.home() / ".config" / "slatevnc" / "release-signing.pem"


def release_record():
    version = (ROOT / "VERSION").read_text().strip()
    if not re.fullmatch(r"(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}", version):
        raise ValueError("Invalid version")
    major, minor, patch = map(int, version.split("."))
    dist = ROOT / "dist"
    if (dist / "VERSION").read_text().strip() != version:
        raise ValueError("Build the current version before signing")
    image = (dist / "SlateVNC.exe").read_bytes()
    if not 64 <= len(image) <= 100 * 1024 * 1024:
        raise ValueError("Invalid image length")
    digest = hashlib.sha256(image).digest()
    if (dist / "SHA256SUMS").read_text().splitlines()[0] != digest.hex() + "  SlateVNC.exe":
        raise ValueError("Image and checksums disagree")
    with pefile.PE(data=image) as pe:
        v = pe.VS_FIXEDFILEINFO[0]
        if (pe.FILE_HEADER.Machine != 0x8664 or pe.OPTIONAL_HEADER.Subsystem != 2 or
                v.FileType != 1 or v.FileVersionMS != (major << 16 | minor) or
                v.FileVersionLS != patch << 16 or
                pe.FileInfo[0][0].StringTable[0].entries[b"OriginalFilename"] != b"SlateVNC.exe"):
            raise ValueError("Expected the matching SlateVNC.exe Windows x64 application")
    return struct.pack("<8s3H2xI12x32s", b"SLATE01", major, minor, patch, len(image), digest)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sign", action="store_true", help="Sign the release with the private publisher key")
    args = parser.parse_args()
    record = release_record()
    header = (UPDATER / "public_key.hpp").read_text()
    modulus = bytes.fromhex("".join(re.findall(r"0x([0-9a-f]{2})", header)))
    public = RSA.construct((int.from_bytes(modulus, "big"), 65537))
    if args.sign:
        if not KEY.is_file() or KEY.is_symlink() or KEY.stat().st_mode & 0o077:
            raise ValueError("Release signing requires a private key with owner-only permissions")
        private = RSA.import_key(KEY.read_bytes())
        if private.public_key() != public:
            raise ValueError("Incorrect release signing key")
        ticket = record + pkcs1_15.new(private).sign(SHA256.new(record))
    else:
        ticket = TICKET.read_bytes()
    if len(ticket) != 320 or ticket[:64] != record:
        raise ValueError("Release ticket does not match the published executable")
    pkcs1_15.new(public).verify(SHA256.new(record), ticket[64:])
    if args.sign:
        with tempfile.NamedTemporaryFile(dir=UPDATER, delete=False) as out:
            out.write(ticket)
        os.replace(out.name, TICKET)
    print("Verified signed Slate VNC release", (ROOT / "VERSION").read_text().strip())


if __name__ == "__main__":
    main()
