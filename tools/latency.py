"""Measure startup and refresh latency on an authorized Slate VNC server.

Shared viewer only. No desktop input, clipboard writes, image decoding or files.
"""
import argparse
import base64
import contextlib
import getpass
import hashlib
import math
import socket
import ssl
import statistics
import time
from struct import pack, unpack

from Crypto.Cipher import DES
from Crypto.PublicKey import ECC

VERSION = b"RFB 003.008\n"
ENCODINGS = {"tight": 7, "zrle": 16, "zlib": 6, "hextile": 5, "raw": 0}
PIXEL_FORMAT = pack(">4B3H3Bxxx", 32, 24, 0, 1, 255, 255, 255, 16, 8, 0)
RGB565 = pack(">4B3H3Bxxx", 16, 16, 0, 1, 31, 63, 31, 11, 5, 0)
COPY_RECT = 1
FENCE = -312
VENCRYPT, X509_VNC = 19, 261
REQUEST = 0x80000000
now = time.perf_counter


def check(ok, reason="Unexpected server message"):
    if not ok:
        raise ValueError(reason)


def stats(samples):
    ordered = sorted(samples)
    return (f"n={len(samples)} median={statistics.median(ordered):.2f} "
            f"p95={ordered[math.ceil(0.95 * len(ordered)) - 1]:.2f} "
            f"max={ordered[-1]:.2f} ms")


def fence(flags):
    return pack(">BxxxIB", 248, flags, 0)


class Probe:
    def __init__(self, sock, stream, rgb565=False, copyrect=False):
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.sock = sock
        self.stream = stream
        self.pin = None
        self.count = 0
        self.copyrect = copyrect
        self.copied_pixels = 0
        self.format = RGB565 if rgb565 else PIXEL_FORMAT
        self.raw_bytes = 2 if rgb565 else 4
        self.tight_bytes = 2 if rgb565 else 3

    def read(self, size):
        data = self.stream.read(size)
        check(len(data) == size, "Server closed the connection")
        self.count += size
        return data

    def skip(self, size):
        while size:
            n = min(size, 65536)
            self.read(n)
            size -= n

    def byte(self):
        return self.read(1)[0]

    def word(self):
        return unpack(">I", self.read(4))[0]

    def close(self):
        self.stream.close()
        self.sock.close()

    def encrypt(self):
        # VeNCrypt 0.2 with X509Vnc. The server waits for every reply, so the
        # stream cannot have buffered any part of the TLS handshake.
        self.sock.sendall(b"\x13")
        check(self.read(2) == b"\0\x02", "Expected VeNCrypt 0.2")
        self.sock.sendall(b"\0\x02")
        check(self.byte() == 0, "VeNCrypt 0.2 refused")
        check(X509_VNC in [self.word() for _ in range(self.byte())], "X509Vnc required")
        self.sock.sendall(pack(">I", X509_VNC))
        check(self.byte() == 1, "X509Vnc refused")
        # The certificate is self-signed. Show its key for the user to compare.
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        context.check_hostname = False
        context.verify_mode = ssl.CERT_NONE
        self.sock = context.wrap_socket(self.sock)
        self.stream = self.sock.makefile("rb", buffering=65536)
        public = ECC.import_key(self.sock.getpeercert(True)).public_key().export_key(format="DER")
        self.pin = base64.b64encode(hashlib.sha256(public).digest()).decode()

    def login(self, key):
        check(self.read(12) == VERSION, "Expected RFB 3.8")
        self.sock.sendall(VERSION)
        offered = self.read(self.byte())
        check(2 in offered or VENCRYPT in offered, "VNC authentication required")
        if VENCRYPT in offered:
            self.encrypt()
        else:
            self.sock.sendall(b"\x02")
        self.sock.sendall(DES.new(key, DES.MODE_ECB).encrypt(self.read(16)))
        check(self.word() == 0, "Authentication failed")
        self.authenticated = now()
        self.sock.sendall(b"\x01")  # Always share with existing viewers.
        self.width, self.height = unpack(">HH", self.read(4))
        # Ignore the three padding bytes. Most servers already use this format.
        offered = self.read(16)
        self.format_request = b"" if offered[:13] == self.format[:13] else bytes(4) + self.format
        check(self.word() == 9 and self.read(9) == b"Slate VNC", "Expected Slate VNC")
        check(0 < self.width * self.height <= 40000000)
        return self.width, self.height

    def message(self):
        # Ignore unsolicited ServerCutText without displaying its contents.
        while True:
            kind = self.byte()
            if kind != 3:
                return kind
            self.skip(3)
            n = self.word()
            check(n <= 1048576)
            self.skip(n)

    def encodings(self, name, *extensions):
        ids = [ENCODINGS[name]]
        if self.copyrect:
            ids.append(COPY_RECT)
        ids.extend(extensions)
        return pack(">BxH" + "i"*len(ids), 2, len(ids), *ids)

    def set_encoding(self, name):
        self.sock.sendall(self.encodings(name, FENCE))

    def enable_fence(self):
        check(self.message() == 248 and self.read(8) == fence(REQUEST | 1)[1:])
        self.sock.sendall(fence(1))

    def echo(self):
        start = now()
        self.sock.sendall(fence(REQUEST | 1))
        check(self.message() == 248 and self.read(8) == fence(1)[1:])
        return 1000 * (now() - start)

    def compact(self):
        length = self.byte()
        if length & 128:
            length = (length & 127) | (self.byte() << 7)
            if length & 16384:
                length = (length & 16383) | (self.byte() << 14)
        return length

    def payload(self, kind, w, h):
        pixels = w * h
        if kind == 0:
            return self.raw_bytes * pixels
        if kind == 5:
            # Hextile has no overall length field.
            # Consume the tile headers and skip their pixels as we go.
            for y in range(0, h, 16):
                for x in range(0, w, 16):
                    flags = self.byte()
                    if flags & 1:
                        self.skip(self.raw_bytes * min(16, w - x) * min(16, h - y))
                        continue
                    check(flags < 32 and not (flags & 4 and flags & 16), "Invalid Hextile flags")
                    if flags & 2:
                        self.skip(self.raw_bytes)
                    if flags & 4:
                        self.skip(self.raw_bytes)
                    if flags & 8:
                        self.skip(self.byte() * (2 + (self.raw_bytes if flags & 16 else 0)))
            return 0
        if kind in (6, 16):
            size = self.word()
            check(size < 200000000)
            return size
        check(kind == 7)
        mode = self.byte() >> 4
        if mode == 8:
            return self.tight_bytes
        check(mode < 8, "Unsupported Tight compression")
        length = pixels * self.tight_bytes
        if mode & 4:
            check(self.byte() == 1, "Unsupported Tight filter")
            colors = self.byte() + 1
            check(colors >= 2, "Invalid Tight palette")
            self.skip(colors * self.tight_bytes)
            length = ((w + 7) // 8) * h if colors == 2 else pixels
        return length if length < 12 else self.compact()

    def update(self, width, height, incremental=False, *, encoding=None):
        x, y = (self.width - width) // 2, (self.height - height) // 2
        request = pack(">BBHHHH", 3, incremental, x, y, width, height)
        if encoding is not None:
            request = self.encodings(encoding) + request
        # Send SetPixelFormat (if needed), SetEncodings and the first request
        # in one write. Fence negotiation stays off the path to the first image.
        request = self.format_request + request
        size = self.count
        self.requested = start = now()
        self.sock.sendall(request)
        self.format_request = b""
        check(self.message() == 0)
        first = now()
        n = unpack(">xH", self.read(3))[0]
        area = copied = 0
        for _ in range(n):
            w, h, kind = unpack(">4xHHi", self.read(12))
            area += w * h
            check(area <= self.width * self.height)
            if kind == COPY_RECT:
                check(self.copyrect and incremental, "Unexpected CopyRect")
                sx, sy = unpack(">HH", self.read(4))
                check(sx + w <= self.width and sy + h <= self.height, "Invalid CopyRect source")
                copied += w * h
            else:
                self.skip(self.payload(kind, w, h))
        self.copied_pixels += copied
        end = now()
        check(incremental or area == width * height, "Incomplete refresh")
        return (first - start) * 1000, (end - start) * 1000, self.count - size

    def observe(self, seconds):
        # The desktop may be completely idle. The wait is NOT input latency.
        before = self.copied_pixels
        stop = now() + seconds
        samples = []
        while now() < stop:
            self.sock.settimeout(max(0.01, stop - now()))
            try:
                samples.append(self.update(self.width, self.height, True))
            except socket.timeout:
                break
        print(f"Passive updates over {seconds:g} s: {len(samples)}")
        if samples:
            print("  Intervals including wait for change:", stats([s[1] for s in samples]))
            print("  First byte to last:", stats([s[1] - s[0] for s in samples]))
            print(f"  Median bytes={statistics.median(s[2] for s in samples):.0f}")
            if self.copyrect:
                print(f"  Pixels reused by CopyRect={self.copied_pixels - before:,}")


def first_frame(probe, key, encoding, started):
    w, h = probe.login(key)
    first, end, size = probe.update(w, h, encoding=encoding)
    auth = (probe.authenticated - started) * 1000
    requested = (probe.requested - started) * 1000
    return auth, requested, first, end, size


def connect(args):
    sock = socket.create_connection((args.host, args.port), timeout=10)
    return contextlib.closing(Probe(sock, sock.makefile("rb", buffering=65536),
                                    args.rgb565, getattr(args, "copyrect", False)))


def startup(args, key):
    auth, first, complete, changes = [], [], [], []
    copied = 0
    for i in range(args.samples):
        if i:
            time.sleep(0.5)
        started = now()
        with connect(args) as probe:
            login, request, begin, end, _ = first_frame(probe, key, args.encoding, started)
            auth.append(login)
            first.append(request + begin)
            complete.append(request + end)
            # Ask immediately, before any fence probes or forced refreshes.
            if args.observe:
                probe.sock.settimeout(args.observe)
                try:
                    changes.append(probe.update(probe.width, probe.height, True)[0])
                    copied += probe.copied_pixels
                except socket.timeout:
                    pass  # A static desktop may never send another update.
    print("From connection start to authentication:", stats(auth))
    print("From connection start to first update byte:", stats(first))
    print("From connection start to complete first frame:", stats(complete))
    if args.observe:
        print(f"Next incremental update received on {len(changes)}/{args.samples} connections")
        if changes:
            print("  Request to first byte including wait for change:", stats(changes))
            if args.copyrect:
                print(f"  Pixels reused by CopyRect={copied:,}")


def measure(probe, key, args, started):
    auth, requested, first, end, size = first_frame(probe, key, args.encoding, started)
    w, h = probe.width, probe.height
    if probe.pin:
        print(f"{probe.sock.version()} {probe.sock.cipher()[0]}  key pin-sha256 {probe.pin}")
    print(f"Shared view {w} x {h}")
    print(f"From connection start   authenticated={auth:.2f} ms  first byte={requested+first:.2f} ms  "
          f"complete={requested+end:.2f} ms")
    print(f"First {args.encoding} refresh   first byte={first:.2f} ms  complete={end:.2f} ms  bytes={size}")
    probe.set_encoding(args.encoding)
    probe.enable_fence()
    print("RFB fence:", stats([probe.echo() for _ in range(32)]))
    for side in (64, 512, max(w, h)):
        width, height = min(w, side), min(h, side)
        samples = []
        for i in range(args.samples + 2):
            sample = probe.update(width, height)
            if i >= 2:
                samples.append(sample)
            time.sleep(0.02)
        print(f"{width} x {height} forced {args.encoding}: {stats([s[1] for s in samples])}")
        print(f"  Median first byte={statistics.median(s[0] for s in samples):.2f} ms "
              f"bytes={statistics.median(s[2] for s in samples):.0f}")
    if args.observe:
        probe.observe(args.observe)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host")
    parser.add_argument("--port", type=int, default=5900)
    parser.add_argument("--encoding", choices=ENCODINGS, default="tight")
    parser.add_argument("--rgb565", action="store_true", help="request 16-bit RGB565 pixels")
    parser.add_argument("--copyrect", action="store_true", help="allow CopyRect during --observe")
    parser.add_argument("--startup", action="store_true", help="measure fresh connections only")
    parser.add_argument("--samples", type=int, default=10, help="requests per region or connections with --startup")
    parser.add_argument("--observe", type=float, default=0,
                        help="passive observation seconds or next update timeout with --startup")
    args = parser.parse_args()
    check(1 <= args.samples <= 100 and 0 <= args.observe <= 60, "Use 1–100 samples and 0–60 seconds")
    password = getpass.getpass("VNC password: ")
    check(len(password) == 8 and password.isascii(), "Expected an eight-character ASCII password")
    key = bytes(int(f"{c:08b}"[::-1], 2) for c in password.encode("ascii"))
    del password
    if args.rgb565:
        print("Requesting 16-bit RGB565 pixels")
    if args.startup:
        return startup(args, key)
    started = now()
    with connect(args) as probe:
        measure(probe, key, args, started)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError) as error:
        raise SystemExit(str(error))
