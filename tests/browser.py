"""Loopback HTTP(S) and binary WebSocket client independent of the bundled viewer."""
from contextlib import contextmanager, ExitStack
import http.client
import os
import socket
from struct import pack, unpack
import time

from Crypto.Cipher import DES

import wire


@contextmanager
def server(*args):
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    with wire.fixture(*args, f"web={port}") as (native, signal, events):
        def counts(total, browsers):
            for _ in range(100):
                signal("counts", wait=False)
                observed = events.readline().strip()
                assert events.readline().strip() == "ok", observed
                if observed == f"{total} {browsers}":
                    return
                time.sleep(.01)
            raise AssertionError((total, browsers, observed))

        yield native, port, signal, events, counts


def fetch(port, path, status=200, method="GET"):
    if wire.ENCRYPTED:
        client = http.client.HTTPSConnection("127.0.0.1", port, context=wire.trusting(), timeout=4)
    else:
        client = http.client.HTTPConnection("127.0.0.1", port, timeout=4)
    try:
        client.request(method, path)
        response = client.getresponse()
        assert response.status == status
        assert response.getheader("Cache-Control") == "no-store"
        assert "frame-ancestors 'none'" in response.getheader("Content-Security-Policy")
        return response.read()
    finally:
        client.close()


def upgrade(port, status=101, origin=None, extra=""):
    host = f"127.0.0.1:{port}"
    sock = socket.create_connection(("127.0.0.1", port), timeout=4)
    if wire.ENCRYPTED:
        sock = wire.trusting().wrap_socket(sock)
    if origin is None:
        origin = ("https://" if wire.ENCRYPTED else "http://") + host
    request = (f"GET /socket HTTP/1.1\r\nHost: {host}\r\nOrigin: {origin}\r\n"
               "Connection: keep-alive, Upgrade\r\nUpGrade: websocket\r\n"
               "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
               f"{extra}\r\n").encode()
    sock.sendall(request[:7])
    sock.sendall(request[7:])
    reply = b""
    while not reply.endswith(b"\r\n\r\n"):
        reply += wire.read(sock, 1)
    assert reply.startswith(f"HTTP/1.1 {status} ".encode()), reply
    if status == 101:
        assert b"Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=" in reply
    return sock


def frame(body, flags=0x82):
    n = len(body)
    mask = os.urandom(4)
    length = bytes([n | 128]) if n < 126 else pack(">BH", 254, n) if n < 65536 else pack(">BQ", 255, n)
    return bytes([flags]) + length + mask + bytes(b ^ mask[i % 4] for i, b in enumerate(body))


def receive(sock, opcode=2):
    flags, n = wire.read(sock, 2)
    assert flags == 128 + opcode and n < 128
    if n == 126:
        n = unpack(">H", wire.read(sock, 2))[0]
    elif n == 127:
        n = unpack(">Q", wire.read(sock, 8))[0]
    return wire.read(sock, n)


class Viewer(wire.Channel):
    def __init__(self, port, wrong=False, view_only=False):
        super().__init__(upgrade(port))
        self.buffer = b""
        assert wire.read(self, 12) == wire.VERSION
        # The ping lies between two fragments of one binary message.
        self.sock.sendall(frame(wire.VERSION[:4], 2) + frame(b"test", 0x89) + frame(wire.VERSION[4:], 128))
        assert receive(self.sock, 10) == b"test"
        assert wire.read(self, 2) == b"\x01\x02"  # VNC authentication even inside WSS.
        self.sendall(b"\x02")
        reply = DES.new(wire.KEY, DES.MODE_ECB).encrypt(wire.read(self, 16))
        self.sendall(bytes(16) if wrong else reply)
        assert wire.number(self) == int(wrong)
        if wrong:
            assert wire.read(self, wire.number(self)) == b"Authentication failed"
            return
        self.sendall(b"\x01")
        assert wire.read(self, 20)[:4] == pack(">HH", 131, 75)
        name = wire.read(self, wire.number(self))
        assert name == b"Slate VNC" + (b"" if view_only else b" / control") + b" / clipboard"

    def sendall(self, data):
        self.sock.sendall(frame(data))

    def recv(self, n):
        if not self.buffer:
            self.buffer = receive(self.sock)
        out, self.buffer = self.buffer[:n], self.buffer[n:]
        return out

    def pixels(self):
        self.sendall(wire.enc(0, -223) + wire.request())
        assert wire.header(self) == (0, 0, 131, 75, 0)
        expected = b"".join(wire.pixel(x, y) + b"\0" for y in range(75) for x in range(131))
        assert wire.read(self, len(expected)) == expected


def closed(sock):
    # With OpenSSL 3, a TLS client answers the end of the connection with an
    # alert. Sending it can fail as reset, aborted or a broken pipe. A server
    # that keeps the connection open still fails here, with a timeout.
    try:
        assert not sock.recv(1)
    except ConnectionError:
        pass


def test_monitors():
    desktop = (0, 0, 131, 75)
    left, right = (0, 0, 50, 75), (81, 15, 50, 60)

    def layout(client, bounds, *screens):
        assert wire.header(client) == (*bounds, -308)
        assert wire.read(client, 4) == pack(">Bxxx", len(screens))
        for i, rect in enumerate(screens):
            assert wire.read(client, 16) == pack(">IHHHHI", i, *rect, 0)

    def pixels(client, bounds=desktop):
        assert wire.header(client) == (*bounds, 0)
        return wire.read(client, bounds[2] * bounds[3] * 4)

    with server() as (native, port, signal, events, counts):
        with Viewer(port) as first, wire.connect(native) as vnc:
            for client in (first, vnc):
                client.sendall(wire.enc(0, -308) + wire.request())
                layout(client, desktop, desktop)
                pixels(client)
                client.sendall(wire.request(1))

            # A new layout with identical outer dimensions and a private middle
            # display. The native incremental response still begins with pixels.
            signal("split")
            layout(first, desktop, left, right)
            image = pixels(first)
            assert pixels(vnc) == image
            stride = desktop[2] * 4
            for y in range(desktop[3]):
                expected = b"\xab\x67\x42\0" * 50 + bytes(31 * 4)
                expected += (b"\x38\x50\xb0\0" if y >= 15 else bytes(4)) * 50
                assert image[y*stride:(y+1)*stride] == expected

            with Viewer(port) as second:
                counts(3, 2)
                second.sendall(wire.enc(0, -308) + wire.request())
                layout(second, desktop, left, right)
                assert pixels(second) == image
                vnc.sendall(wire.request())
                layout(vnc, desktop, desktop)
                assert pixels(vnc) == image
                # Input still addresses the full desktop. Neither viewer can
                # target the gap, and the second screen has a vertical offset.
                for client in (first, second):
                    client.sendall(pack(">BBHH", 5, 0, 60, 32) + pack(">BBHH", 5, 0, 81, 15))
                    assert events.readline().strip() == "mouse 0 31 35"
                signal("resize")
                smaller = (0, 0, 90, 65)
                for client in (first, second, vnc):
                    client.sendall(wire.request(1))
                    layout(client, smaller, smaller)
                    pixels(client, smaller)


def test_browser():
    with server() as (native, port, signal, events, counts):
        # A non-responsive browser must not prevent a restart. Keep its socket
        # open until the fixture has released both listeners and rebound them.
        with Viewer(port) as held:
            signal("restart")
            closed(held.sock)
        counts(0, 0)
        if wire.ENCRYPTED:
            with wire.dial(port) as sock:
                sock.sendall(b"GET / HTTP/1.1\r\nHost: localhost\r\n\r\n")
                # A TLS alert or a closed socket, never a clear HTTP response.
                try:
                    assert sock.recv(1) in (b"", b"\x15")
                except ConnectionError:
                    pass
        for _ in range(6):
            assert b"viewer.js" in fetch(port, "/")
        assert b"WebSocket" in fetch(port, "/viewer.js")
        assert b".card" in fetch(port, "/viewer.css")
        assert b"Mozilla Public License" in fetch(port, "/notices.txt")
        assert not fetch(port, "/", method="HEAD")
        assert not fetch(port, "/other", 404)
        assert not fetch(port, "/socket", 400)
        upgrade(port, 403, origin="https://example.invalid").close()
        upgrade(port, 400, extra="Host: localhost\r\n").close()
        with Viewer(port, wrong=True) as bad:
            closed(bad.sock)
        counts(0, 0)
        with Viewer(port) as viewer:
            viewer.pixels()
            counts(1, 1)
            with ExitStack() as peers:
                peers.enter_context(wire.connect(native))
                counts(2, 1)
                for _ in range(4):
                    peers.enter_context(Viewer(port))
                counts(6, 5)
                with wire.dial(native) as blocked:
                    closed(blocked)
            counts(1, 1)
            viewer.sendall(pack(">BBxxI", 4, 1, 97) + pack(">BBHH", 5, 0, 12, 4))
            assert events.readline().strip() == "key 1 97"
            assert events.readline().strip() == "mouse 0 -38 24"
            for length in (256, 65536):
                viewer.sendall(pack(">BxxxI", 6, length) + b"x" * length)
                assert events.readline().strip() == "paste " + "x" * length
            signal("copy")
            assert wire.read(viewer, 16) == pack(">BxxxI", 3, 8) + b"outbound"
            signal("resize")
            viewer.sendall(wire.request())
            assert wire.header(viewer) == (0, 0, 90, 65, -223)
            signal("suspend")
            # A resize can have its own pending repaint.
            try:
                while viewer.sock.recv(65536):
                    pass
            except ConnectionError:
                pass
            counts(0, 0)

    with server() as (native, port, signal, events, counts):
        with Viewer(port) as viewer:
            viewer.sock.sendall(frame(b"", 0x88))
            assert receive(viewer.sock, 8) == b""
            closed(viewer.sock)
        counts(0, 0)
        for invalid in (b"\x82\x01x", frame(b"invalid", 0x81), frame(b"x", 0x80)):
            with upgrade(port) as sock:
                assert receive(sock) == wire.VERSION
                sock.sendall(invalid)
                closed(sock)
        # Native and web failures share the same five-attempt allowance.
        for _ in range(2):
            with wire.connect(native, wrong=True):
                pass
        assert fetch(port, "/")
        upgrade(port, 429).close()
        counts(0, 0)

    with server("view-only") as (_, port, signal, events, counts):
        with Viewer(port, view_only=True) as viewer:
            viewer.pixels()
            viewer.sendall(pack(">BBxxI", 4, 1, 97) + pack(">BBHH", 5, 0, 12, 4) +
                           pack(">BxxxI", 6, 3) + b"abc" + wire.request(0, 0, 0, 1, 1))
            assert wire.header(viewer) == (0, 0, 1, 1, 0)
            wire.read(viewer, 4)
            counts(1, 1)  # No input or clipboard markers may precede the counts.
            signal("disconnect")
            closed(viewer.sock)
            counts(0, 0)


def refuses(port):
    try:
        with wire.dial(port):
            return False
    except ConnectionError:
        return True


def test_settings():
    """Changes the settings of a running server, which keeps its listeners where it can."""
    with server() as (native, port, signal, events, counts), socket.socket() as other:
        other.bind(("127.0.0.1", 0))
        other.listen()
        taken = other.getsockname()[1]
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            free = probe.getsockname()[1]

        def change(settings):
            signal("set " + settings, wait=False)
            answer = events.readline().strip()
            assert events.readline().strip() == "ok"
            return answer

        def serves(native, web):
            with wire.connect(native) as vnc, Viewer(web) as viewer:
                viewer.pixels()
                vnc.sendall(wire.enc(0) + wire.request(0, 0, 0, 1, 1))
                assert wire.header(vnc) == (0, 0, 1, 1, 0)
                assert wire.read(vnc, 4) == wire.pixel(0, 0) + b"\0"
            counts(0, 0)

        # Nothing changes for a viewer, whichever way it is connected.
        for connect, web in ((lambda: Viewer(port), 1), (lambda: wire.connect(native), 0)):
            with connect() as viewer:
                counts(1, web)
                assert change(f"port={free} password=Changed1") == "busy"
                if web:
                    viewer.pixels()
            counts(0, 0)
        assert refuses(free)
        serves(native, port)

        # Someone who has not entered the password yet does not hold it up.
        with wire.dial(native) as early:
            assert wire.read(early, 12) == wire.VERSION
            assert change("view=1") == "changed"
            closed(early)
        with Viewer(port, view_only=True):
            counts(1, 1)
        counts(0, 0)
        # The browser port was in use a moment ago. It stays open, so it cannot be lost.
        assert change("view=0 password=Changed1") == "changed"
        with wire.connect(native, wrong=True):
            pass
        assert change("password=Test123!") == "changed"
        serves(native, port)

        # A port that something else uses leaves the server as it was.
        for settings, message in ((f"port={taken}", "Address or port"), (f"web={taken}", "Browser port"),
                                  (f"port={free} web={taken}", "Browser port"), ("address=203.0.113.1", "Address"),
                                  (f"web={native}", "Choose a separate"), ("password=short\x01\x02\x03", "Set an")):
            assert change(settings).startswith("kept " + message), settings
            assert refuses(free)
        serves(native, port)

        # Move, trade places, use another loopback address and go back.
        assert change(f"port={free}") == "changed"
        assert refuses(native)
        serves(free, port)
        assert change(f"port={port} web={free}") == "changed"
        serves(port, free)
        assert change("address=127.0.0.2") == "changed"
        assert refuses(port) and refuses(free)
        with wire.dial(port, host="127.0.0.2") as vnc:
            assert wire.read(vnc, 12) == wire.VERSION
        assert change(f"address=127.0.0.1 web={native}") == "changed"
        assert refuses(free)
        serves(port, native)
        # Losing one port of a trade brings both old ones back.
        assert change(f"port={native} web={taken}").startswith("kept Browser port")
        serves(port, native)
        assert change("web=0") == "changed"
        assert refuses(native)
        with wire.connect(port):
            counts(1, 0)
        counts(0, 0)
        assert change(f"web={native}") == "changed"
        serves(port, native)

        if wire.ENCRYPTED:
            assert change("tls=0") == "changed"
            with wire.dial(port) as vnc:
                wire.greet(vnc)
                assert wire.read(vnc, 2) == b"\x01\x02"
            assert change("tls=1") == "changed"
            serves(port, native)

        # New connections during a change wait for it instead of failing.
        for i in range(12):
            signal(f"set view={i % 2}", wait=False)
            with wire.dial(port) as vnc:
                try:
                    assert wire.read(vnc, 12) == wire.VERSION
                except (AssertionError, ConnectionError):
                    pass  # It came first, and had to make way.
            assert [events.readline().strip() for _ in range(2)] == ["changed", "ok"]
            wire.connect(port).close()  # This also clears the failed attempt.
            counts(0, 0)


if __name__ == "__main__":
    test_browser()
    test_settings()
    test_monitors()
    print("Browser loopback checks passed")
