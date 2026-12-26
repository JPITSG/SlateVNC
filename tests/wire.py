"""RFB loopback tests. The only password in use belongs to the synthetic fixture.

Pass "encrypted" after the fixture to run them over TLS, along with its own tests.
Pass "split" to put the link between processes between the desktop and the server.
"""
import contextlib
import io
import queue
import select
import socket
import ssl
import subprocess
import sys
import threading
import time
import zlib
from pathlib import Path
from struct import pack, unpack
from types import SimpleNamespace
from unittest.mock import Mock
from Crypto.Cipher import DES

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from latency import ENCODINGS, Probe, connect as probe_connection, startup

VERSION = b"RFB 003.008\n"
KEY = bytes(int(f"{c:08b}"[::-1], 2) for c in b"Test123!")
ENCRYPTED, SPLIT = (mode in sys.argv[2:] for mode in ("encrypted", "split"))
SECURITY = b"\x01\x13" if ENCRYPTED else b"\x01\x02"  # The only type on offer.


class Channel:
    """A viewer's connection, which authenticate() can move to TLS in place."""

    def __init__(self, sock):
        self.sock = sock

    def __getattr__(self, name):
        return getattr(self.sock, name)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.sock.close()


def dial(port, timeout=4, host="127.0.0.1"):
    return Channel(socket.create_connection((host, port), timeout=timeout))


def trusting():
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    context.check_hostname = False
    context.verify_mode = ssl.CERT_NONE
    return context


def read(sock, n):
    result = bytearray()
    while len(result) < n:
        part = sock.recv(n - len(result))
        assert part, ("unexpected EOF", n, len(result))
        result.extend(part)
    return bytes(result)


def number(sock):
    return unpack(">I", read(sock, 4))[0]


@contextlib.contextmanager
def fixture(*args):
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    args += ("split",) * SPLIT + ("tls",) * ENCRYPTED
    proc = subprocess.Popen([sys.argv[1], str(port), *args], stdin=-1, stdout=-1, text=True)

    def signal(cmd, wait=True):
        proc.stdin.write(cmd + "\n")
        proc.stdin.flush()
        assert not wait or proc.stdout.readline().strip() == "ok"

    try:
        assert proc.stdout.readline().strip() == "ready"
        signal.pin = proc.stdout.readline().strip() if ENCRYPTED else None
        yield port, signal, proc.stdout
    finally:
        proc.stdin.close()
        if proc.wait(timeout=5):
            raise RuntimeError("fixture failed")


def greet(s, minor=8):
    assert read(s, 12) == VERSION
    s.sendall(b"RFB 003.00%d\n" % minor)


def negotiate(s, version=b"\0\x02", kind=261):
    # VeNCrypt, up to the point where TLS starts.
    assert read(s, 2) == SECURITY
    s.sendall(b"\x13")
    assert read(s, 2) == b"\0\x02"
    s.sendall(version)
    if version != b"\0\x02":
        return read(s, 1) == b"\0"
    assert read(s, 6) == pack(">BBI", 0, 1, 261)
    s.sendall(pack(">I", kind))
    return read(s, 1) == b"\x01"


def authenticate(s, minor=8, wrong=False):
    greet(s, minor)
    if ENCRYPTED:
        assert negotiate(s)
        s.sock = trusting().wrap_socket(s.sock)
    elif minor >= 7:
        assert read(s, 2) == b"\x01\x02"
        s.sendall(b"\x02")
    else:
        assert number(s) == 2
    nonce = read(s, 16)
    answer = DES.new(KEY, DES.MODE_ECB).encrypt(nonce)
    s.sendall(bytes(16) if wrong else answer)
    assert number(s) == int(wrong)
    if wrong and minor == 8:
        assert read(s, number(s)) == b"Authentication failed"
    return nonce


def server_init(s, width=131, height=75):
    assert read(s, 4) == pack(">HH", width, height)
    assert read(s, 16) == pack(">BBBBHHHBBBxxx", 32, 24, 0, 1, 255, 255, 255, 16, 8, 0)
    assert read(s, number(s)) == b"Slate VNC"


def connect(port, minor=8, wrong=False, shared=True):
    s = dial(port)
    authenticate(s, minor, wrong)
    if not wrong:
        s.sendall(bytes([shared]))
        server_init(s)
    return s


def enc(*ids):
    return pack(">BxH", 2, len(ids)) + b"".join(pack(">i", e) for e in ids)


def request(incremental=0, x=0, y=0, w=131, h=75):
    return pack(">BBHHHH", 3, incremental, x, y, w, h)


def header(s, count=1):
    assert read(s, 4) == pack(">BxH", 0, count)
    return unpack(">HHHHi", read(s, 12))


def fence(flags, data=b""):
    return pack(">BxxxIB", 248, flags, len(data)) + data


def pixel(x, y):
    return b"\x56\x34\x12" if x < 64 and y < 64 else bytes([(x+y) & 255, y & 255, x & 255])


def compact(s):
    n = read(s, 1)[0]
    if n & 128:
        n = (n & 127) | (read(s, 1)[0] << 7)
    if n & 16384:
        n = (n & 16383) | (read(s, 1)[0] << 14)
    return n


def indices(data, w, h, bits):
    stride = (w*bits + 7) // 8
    for y in range(h):
        for x in range(w):
            byte = data[y*stride + x*bits//8]
            yield (byte >> (8 - bits - x*bits % 8)) & ((1 << bits) - 1)


def tight_rgb(s, streams, w, h, pixel_bytes=3):
    control = read(s, 1)[0]
    if control == 0x80:
        return read(s, pixel_bytes) * (w*h)
    assert not control & 0x8f
    palette = None
    size = w*h*pixel_bytes
    if control & 0x40:
        assert read(s, 1) == bytes([1])
        colors = read(s, 1)[0] + 1
        assert colors >= 2
        palette = [read(s, pixel_bytes) for _ in range(colors)]
        assert len(set(palette)) == colors
        size = ((w + 7)//8)*h if colors == 2 else w*h
    if size < 12:
        data = read(s, size)
    else:
        data = streams[(control >> 4) & 3].decompress(read(s, compact(s)))
    assert len(data) == size
    if palette:
        codes = indices(data, w, h, 1) if len(palette) == 2 else data
        return b"".join(palette[i] for i in codes)
    return data


def hextile(s, w, h, stride):
    result = bytearray(w*h*stride)
    background = foreground = None

    def fill(x, y, width, height, color):
        row = color * width
        for line in range(y, y+height):
            pos = (line*w + x)*stride
            result[pos:pos+len(row)] = row

    for y in range(0, h, 16):
        for x in range(0, w, 16):
            tw, th = min(16, w-x), min(16, h-y)
            flags = read(s, 1)[0]
            if flags == 1:
                background = foreground = None
                for line in range(y, y+th):
                    pos = (line*w + x)*stride
                    result[pos:pos+tw*stride] = read(s, tw*stride)
                continue
            assert flags in (0, 2, 8, 10, 12, 14, 24, 26)
            if flags & 2:
                background = read(s, stride)
            assert background is not None
            fill(x, y, tw, th, background)
            if flags & 8:
                if flags & 4:
                    foreground = read(s, stride)
                if flags & 16:
                    foreground = None
                else:
                    assert foreground is not None
                count = read(s, 1)[0]
                assert count > 0
                for _ in range(count):
                    color = foreground or read(s, stride)
                    xy, size = read(s, 2)
                    left, top = xy >> 4, xy & 15
                    width, height = (size >> 4) + 1, (size & 15) + 1
                    assert left+width <= tw and top+height <= th
                    fill(x+left, y+top, width, height, color)
    return result


def decode(s, encoding, stream, w, h, rgb565=False):
    stride = 2 if rgb565 else 4
    compact_bytes = 2 if rgb565 else 3
    if encoding == 0:
        return read(s, w*h*stride)
    if encoding == 6:
        return stream.decompress(read(s, number(s)))
    if encoding == 7:
        rgb = tight_rgb(s, stream, w, h, compact_bytes)
        if rgb565:
            return rgb
        return b"".join(rgb[i:i+3][::-1]+b"\0" for i in range(0, len(rgb), 3))
    if encoding == 5:
        return hextile(s, w, h, stride)
    assert encoding == 16
    take = io.BytesIO(stream.decompress(read(s, number(s)))).read
    result = bytearray(w*h*stride)
    for y in range(0, h, 64):
        for x in range(0, w, 64):
            tw, th = min(64, w-x), min(64, h-y)
            mode = take(1)[0]
            if mode == 0:
                colors = (take(compact_bytes) for _ in range(tw*th))
            else:
                assert 1 <= mode <= 16
                palette = [take(compact_bytes) for _ in range(mode)]
                assert len(set(palette)) == mode
                if mode == 1:
                    colors = (palette[0] for _ in range(tw*th))
                else:
                    bits = 1 if mode == 2 else 2 if mode <= 4 else 4
                    data = take(((tw*bits + 7)//8)*th)
                    colors = (palette[i] for i in indices(data, tw, th, bits))
            for row in range(y, y+th):
                for col in range(x, x+tw):
                    i = (row*w+col)*stride
                    result[i:i+compact_bytes] = next(colors)
    assert not take(1)
    return result


def decoder(encoding):
    return [zlib.decompressobj() for _ in range(4)] if encoding == 7 else zlib.decompressobj()


def test_probe():
    with fixture("view-only") as (port, signal, _):
        # A static desktop times out only the optional second request. The
        # probe must still measure the first frame and reconnect cleanly.
        args = SimpleNamespace(host="127.0.0.1", port=port, encoding="tight",
                               samples=2, observe=0.05, rgb565=False, copyrect=False)
        with contextlib.redirect_stdout(io.StringIO()) as output:
            startup(args, KEY)
        assert "complete first frame: n=2" in output.getvalue()
        assert "0/2 connections" in output.getvalue()
        with probe_connection(args) as probe:
            assert probe.login(KEY) == (131, 75)
            assert probe.pin == signal.pin
            first, total, size = probe.update(131, 75, encoding="tight")
            assert probe.authenticated <= probe.requested and 0 <= first <= total and size > 16
            probe.set_encoding("tight")
            probe.enable_fence()
            for name in ENCODINGS:
                probe.set_encoding(name)
                assert probe.echo() >= 0
                first, total, size = probe.update(131, 75)
                assert 0 <= first <= total and size > 16
            # Check a single pixel independently of the order of the encodings.
            probe.set_encoding("raw")
            signal("change")
            assert probe.update(131, 75, True)[2] == 20
        args.rgb565 = True
        with probe_connection(args) as probe:
            assert probe.login(KEY) == (131, 75)
            for name in ENCODINGS:
                _, _, size = probe.update(131, 75, encoding=name)
                if name == "raw":
                    assert size == 16 + 131 * 75 * 2
            # A small area uses Tight's two-byte fill or an uncompressed copy.
            assert probe.update(1, 1, encoding="tight")[2] == 19
            assert probe.update(2, 1)[2] == 21


def format565(big):
    return pack(">I4B3H3Bxxx", 0, 16, 16, big, 1, 31, 63, 31, 11, 5, 0)


def rgb565(b, g, r):
    return ((r*31 + 127)//255) << 11 | ((g*63 + 127)//255) << 5 | (b*31 + 127)//255


def test_palettes():
    def expected(x, y, big):
        colors = 2 if y < 48 else 4 if y < 60 else 16
        index = x+y if y < 48 else x//4 + y//4
        p = pack("<I", 0x100000 + index % colors * 0x050703)
        if big is None:
            return p
        return pack(">H" if big else "<H", rgb565(*p[:3]))

    with fixture("view-only") as (port, signal, _):
        signal("colors")
        with connect(port) as s:
            streams = {kind: decoder(kind) for kind in (5, 7, 16)}
            for big in (None, 0, 1):
                if big is not None:
                    s.sendall(format565(big))
                for top, height in ((0, 47), (48, 12), (60, 15), (0, 75)):
                    pixels = b"".join(expected(x, y, big)
                                      for y in range(top, top+height) for x in range(131))
                    for kind, stream in streams.items():
                        s.sendall(enc(kind) + request(0, 0, top, 131, height))
                        assert header(s) == (0, top, 131, height, kind)
                        assert decode(s, kind, stream, 131, height, big is not None) == pixels
        with probe_connection(SimpleNamespace(host="127.0.0.1", port=port, rgb565=False)) as probe:
            assert probe.login(KEY) == (131, 75)
            for name in ("tight", "hextile"):
                for height in (15, 75, 15):
                    probe.update(131, height, encoding=name)
            probe.set_encoding("tight")
            probe.enable_fence()
            assert probe.echo() >= 0
        with connect(port) as s:
            # All 256 shades fit one Tight palette. Check the fallback
            # with a 257th color, then the merged entries in both RGB565
            # byte orders. Keep the same streams across format changes.
            stream = decoder(7)
            for big in (None, 0, 1):
                if big is not None:
                    s.sendall(format565(big))
                for cmd in ("shades", "accent", "shades"):
                    signal(cmd)
                    s.sendall(enc(7) + request(0, 0, 0, 131, 75))
                    assert header(s) == (0, 0, 131, 75, 7)
                    actual = decode(s, 7, stream, 131, 75, big is not None)
                    target = [pack("<I", (i % 256) * 0x010101) for i in range(131*75)]
                    if cmd == "accent":
                        target[-1] = pack("<I", 0xabcdef)
                    if big is not None:
                        target = [pack(">H" if big else "<H", rgb565(*p[:3])) for p in target]
                    assert actual == b"".join(target)


def test_probe_copies():
    with fixture("view-only") as (port, signal, _):
        signal("page")
        for enabled in (False, True):
            args = SimpleNamespace(host="127.0.0.1", port=port, rgb565=False, copyrect=enabled)
            with probe_connection(args) as probe:
                assert probe.login(KEY) == (1024, 768)
                probe.update(1024, 768, encoding="tight")
                signal("pan")
                probe.update(1024, 768, True)
                assert (probe.copied_pixels > 500000) == enabled
                probe.set_encoding("zrle")
                probe.enable_fence()
                start = probe.copied_pixels
                signal("down")
                probe.update(1024, 768, True)
                assert (probe.copied_pixels - start > 500000) == enabled


def test_probe_writes():
    # Check application writes directly. TCP is free to split or merge them.
    rgb32 = pack(">4B3H3Bxxx", 32, 24, 0, 1, 255, 255, 255, 16, 8, 0)
    rgb16 = pack(">4B3H3Bxxx", 16, 16, 0, 1, 31, 63, 31, 11, 5, 0)
    auth = VERSION + b"\x01\x02" + bytes(16) + bytes(4)
    frame = pack(">BxH4Hi", 0, 1, 0, 0, 1, 1, 7) + b"\x80\x12\x34\x56"
    for offered, setup in ((rgb32, b""), (rgb32[:13] + b"abc", b""), (rgb16, bytes(4) + rgb32)):
        init = pack(">HH", 1, 1) + offered + pack(">I", 9) + b"Slate VNC"
        sock = Mock(spec=socket.socket)
        probe = Probe(sock, io.BytesIO(auth + init + frame * 2))
        sock.setsockopt.assert_called_with(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        assert probe.login(KEY) == (1, 1)
        sock.sendall.assert_called_with(b"\x01")
        sock.sendall.reset_mock()
        probe.update(1, 1, encoding="tight")
        sock.sendall.assert_called_once_with(setup + enc(7) + request(0, 0, 0, 1, 1))
        sock.sendall.reset_mock()
        probe.update(1, 1, True)
        sock.sendall.assert_called_once_with(request(1, 0, 0, 1, 1))


def test_setup_delivery():
    # The same initial pixel must arrive for joined, separate and fragmented writes.
    fmt = pack(">I4B3H3Bxxx", 0, 16, 16, 1, 1, 31, 63, 31, 11, 5, 0)
    encoding = enc(7)
    update = request(0, 0, 0, 1, 1)
    batch = fmt + encoding + update
    with fixture("view-only") as (port, _, _):
        fragments = (batch[:19], batch[19:25], batch[25:31], batch[31:])
        for writes in ((batch,), (fmt, encoding, update), fragments):
            with connect(port) as s:
                for data in writes:
                    s.sendall(data)
                assert header(s) == (0, 0, 1, 1, 7)
                assert read(s, 3) == b"\x80\x11\xaa"

        # A partial next message must never hold up a palette or extension reply.
        with connect(port) as s:
            extensions = enc(0, -312, -313)
            s.sendall(pack(">I4B12x", 0, 8, 8, 0, 0) + extensions[:-1])
            assert read(s, 6) == bytes([1, 0, 0, 0, 1, 0])
            read(s, 1536)
            s.sendall(extensions[-1:] + update[:-1])
            assert read(s, 10) == fence(0x80000001) + bytes([150])
            s.sendall(update[-1:])
            assert header(s) == (0, 0, 1, 1, 0)
            assert read(s, 1) == b"\x05"


def test_pointer_boundaries():
    def pointer(x, y, buttons=0):
        return pack(">BBHH", 5, buttons, x, y)

    def barrier():
        # A clipboard marker follows all earlier input on the reader thread.
        sock.sendall(pack(">BxxxI", 6, 4) + b"done")
        assert events.readline().strip() == "paste done"

    with fixture() as (port, signal, events), connect(port) as sock:
        sock.sendall(request())
        assert header(sock) == (0, 0, 131, 75, 0)
        read(sock, 131*75*4)
        signal("split")
        sock.sendall(pointer(0, 0))  # Still looking at the old layout.
        barrier()
        sock.sendall(request())
        assert header(sock) == (0, 0, 131, 75, 0)
        read(sock, 131*75*4)
        sock.sendall(pointer(50, 25) + pointer(80, 74, 8) + pointer(81, 14, 4) +
                     pointer(131, 15) + pointer(0, 75) + pointer(65535, 65535))
        barrier()
        sock.sendall(pointer(49, 74, 1) + pointer(70, 50, 1) + pointer(81, 15, 1) +
                     pointer(130, 74) + pointer(130, 74, 1) + pointer(0, 0))
        for expected in ("mouse 1 -1 94", "mouse 0 31 35", "mouse 0 80 94",
                         "mouse 1 80 94", "mouse 0 -50 20"):
            assert events.readline().strip() == expected
        barrier()


def test_handoff():
    with fixture("view-only") as (port, signal, _), connect(port) as s:
        streams = decoder(7)
        s.sendall(enc(7) + request())
        assert header(s) == (0, 0, 131, 75, 7)
        assert tight_rgb(s, streams, 131, 75) == b"".join(
            pixel(x, y)[::-1] for y in range(75) for x in range(131))
        # A new source supplies the same desktop with different padding.
        # The next incremental update should only contain the real change.
        s.sendall(request(1))
        signal("padding")
        signal("change")
        assert header(s) == (70, 1, 1, 1, 7)
        assert tight_rgb(s, streams, 1, 1) == b"\xff\xff\xff"


def test_startup():
    if not SPLIT:
        # A local start reserves the port before saving the settings. A fast
        # viewer must wait for the new selection, even if an old one was valid.
        with fixture("view-only") as (port, signal, _):
            signal("prepare")
            signal("prepare")  # Stop before a layout arrives.
            with dial(port) as s:
                assert not select.select([s], [], [], 0.05)[0]
                signal("resize")
                authenticate(s)
                s.sendall(b"\x01" + request(0, 0, 0, 1, 1))
                server_init(s, 90, 65)
                assert header(s) == (0, 0, 1, 1, 0)
                assert read(s, 4) == pixel(0, 0) + b"\0"
            signal("prepare")
            with dial(port) as s:
                signal("suspend")
                assert s.recv(1) == b""

    with fixture("trace") as (port, signal, events):
        with dial(port) as s:
            previous = authenticate(s, wrong=True)
            assert s.recv(1) == b""
        # A rejected connection must never have triggered the capture callback.
        signal("change")
        with dial(port) as s:
            assert authenticate(s) != previous
            # Wait for capture to wake before sending ClientInit. A display
            # change here must affect both ServerInit and the first pixels.
            assert events.readline().strip() == "authenticated"
            signal("resize")
            s.sendall(b"\x01" + enc(0) + request(0, 70, 1, 1, 1))
            server_init(s, 90, 65)
            assert header(s) == (70, 1, 1, 1, 0)
            assert read(s, 4) == pixel(70, 1) + b"\0"
        assert events.readline().strip() == "released"
        with dial(port) as s:
            authenticate(s)
            assert events.readline().strip() == "authenticated"
            # The dropped session can report its release before the fixture
            # acknowledges the command.
            signal("suspend", wait=False)
            assert s.recv(1) == b""
            assert {events.readline().strip() for _ in range(2)} == {"ok", "released"}

    with fixture() as (port, _, _), contextlib.ExitStack() as stack:
        viewers = [stack.enter_context(connect(port)) for _ in range(6)]
        with dial(port) as extra:
            assert extra.recv(1) == b""
        for i, s in enumerate(viewers):
            s.sendall(request(0, i, 0, 1, 1))
            assert header(s) == (i, 0, 1, 1, 0)
            assert read(s, 4) == pixel(i, 0) + b"\0"


def test_tight_streams():
    # Alternate stored and compressed blocks, small synchronous updates and
    # parallel jobs on the same connection. Compare all channels with Raw.
    with fixture() as (port, signal, _), connect(port) as s:
        signal("wide")
        s.sendall(enc(0, -223) + request(0, 0, 0, 3840, 1200))
        assert header(s) == (0, 0, 3840, 1200, -223)
        assert read(s, 2) == bytes(2)
        raw = bytearray(3840 * 1200 * 4)
        for _ in range(unpack(">H", read(s, 2))[0]):
            x, y, w, h, kind = unpack(">HHHHi", read(s, 12))
            assert kind == 0
            data = read(s, w * h * 4)
            for row in range(h):
                offset = 4 * (3840 * (y + row) + x)
                raw[offset:offset + 4*w] = data[row*4*w:(row+1)*4*w]
        s.sendall(enc(7, -223))
        streams = [zlib.decompressobj() for _ in range(4)]
        for area in [(0, 0, 3840, 1200), (1500, 200, 191, 157), (33, 25, 173, 113),
                     (1555, 180, 512, 512), (0, 0, 3840, 1200)]:
            s.sendall(request(0, *area))
            assert read(s, 2) == bytes(2)
            total = 0
            for _ in range(unpack(">H", read(s, 2))[0]):
                x, y, w, h, kind = unpack(">HHHHi", read(s, 12))
                assert kind == 7
                data = tight_rgb(s, streams, w, h)
                for row in range(h):
                    offset = 4 * (3840 * (y + row) + x)
                    for channel in range(3):
                        assert (data[3*w*row+channel:3*w*(row+1):3] ==
                                raw[offset+2-channel:offset+4*w:4])
                total += w*h
            assert total == area[2]*area[3]
        # Abandon a parallel update while the workers still own the frame.
        s.sendall(request(0, 0, 0, 3840, 1200))
        assert read(s, 2) == bytes(2)
        signal("disconnect")


def test_tight_batches():
    # Accumulate a real viewer image across batches, single rectangles and
    # forced strips. Compare it with an independent Raw viewer after each set.
    width, height = 1024, 512
    full = (0, 0, width, height)
    with fixture("view-only") as (port, signal, _), contextlib.ExitStack() as stack:
        signal("grid")
        sockets = []
        for encoding in (7, 0):
            sock = stack.enter_context(dial(port, 5))
            authenticate(sock)
            sock.sendall(b"\x01")
            server_init(sock, width, height)
            sock.sendall(enc(encoding))
            sockets.append(sock)
        tight, raw = sockets
        streams = decoder(7)
        screen = bytearray(width * height * 3)

        def receive(sock, target, region, incremental=False):
            sock.sendall(request(incremental, *region))
            assert read(sock, 2) == bytes(2)
            count = unpack(">H", read(sock, 2))[0]
            remaining = {(x, y, 60, 60) for x in range(2, width, 64) for y in range(2, height, 64)}
            for _ in range(count):
                x, y, w, h, kind = unpack(">HHHHi", read(sock, 12))
                assert w and h and x+w <= width and y+h <= height
                if incremental:
                    remaining.remove((x, y, w, h))
                if sock is tight:
                    assert kind == 7
                    rgb = tight_rgb(sock, streams, w, h)
                else:
                    assert kind == 0
                    data = read(sock, w*h*4)
                    rgb = bytearray(w*h*3)
                    for channel in range(3):
                        rgb[channel::3] = data[2-channel::4]
                for row in range(h):
                    offset = 3 * ((y + row) * width + x)
                    target[offset:offset+3*w] = rgb[3*w*row:3*w*(row+1)]
            assert not incremental or not remaining

        receive(tight, screen, full)
        for region in [(13, 9, 256, 256), (5, 6, 40, 37), full]:
            signal("patches")
            receive(tight, screen, full, True)
            reference = bytearray(len(screen))
            receive(raw, reference, full)
            assert screen == reference
            receive(tight, screen, region)
            assert screen == reference


def test_rgbx_viewer():
    # A canvas client asks for RGBX, a software pointer and a shared
    # connection. Keep an independent Raw viewer as a pixel oracle.
    width, height = 1024, 768
    screen = (0, 0, width, height)
    fmt = pack(">I4B3H3Bxxx", 0, 32, 24, 0, 1, 255, 255, 255, 0, 8, 16)
    offers = enc(16, 5, 6, 2, 1, 0, -223, -224)
    with fixture("view-only") as (port, signal, _), contextlib.ExitStack() as stack:
        signal("page")

        def viewer(encodings):
            sock = stack.enter_context(dial(port, 5))
            authenticate(sock)
            sock.sendall(b"\x01")
            server_init(sock, width, height)
            sock.sendall(fmt)
            sock.sendall(encodings)
            return sock

        client, raw = viewer(offers), viewer(enc(0))
        image = bytearray(width * height * 4)
        streams = {6: decoder(6), 16: decoder(16)}

        def receive(sock, target, incremental=False, region=screen, shift=None):
            sock.sendall(request(incremental, *region))
            assert read(sock, 2) == bytes(2)
            count = unpack(">H", read(sock, 2))[0]
            kinds, copies = [], []
            for _ in range(count):
                x, y, w, h, kind = unpack(">HHHHi", read(sock, 12))
                assert w and h and x+w <= width and y+h <= height
                if sock is raw:
                    assert kind == 0
                if kind == 1:
                    assert incremental and all(k == 1 for k in kinds)
                    sx, sy = unpack(">HH", read(sock, 4))
                    assert sx+w <= width and sy+h <= height
                    if shift is not None:
                        assert (sx-x, sy-y) == shift
                    # Every source still contains pixels from the previous update.
                    assert all(sx+w <= a or a+c <= sx or sy+h <= b or b+d <= sy
                               for a, b, c, d in copies)
                    copies.append((x, y, w, h))
                    # Snapshot the whole source before overwriting overlaps.
                    data = bytearray()
                    for row in range(sy, sy+h):
                        pos = 4 * (width*row + sx)
                        data.extend(target[pos:pos+4*w])
                elif kind == 2:
                    assert number(sock) == 0
                    data = read(sock, 4) * (w*h)
                else:
                    assert kind in (0, 6, 16)
                    data = decode(sock, kind, streams.get(kind), w, h)
                assert len(data) == w*h*4 and not any(data[3::4])
                for row in range(h):
                    pos = 4 * ((y + row) * width + x)
                    target[pos:pos+4*w] = data[row*4*w:(row+1)*4*w]
                kinds.append(kind)
            if shift is not None:
                # One edit or the pointer may split the moved area into pieces.
                dx, dy = shift
                possible = (960-abs(dx)) * (672-abs(dy))
                assert sum(w*h for _, _, w, h in copies) >= possible * 0.90
            return kinds

        def check(incremental=True, shift=None):
            kinds = receive(client, image, incremental, shift=shift)
            reference = bytearray(len(image))
            receive(raw, reference)
            assert image == reference
            return kinds

        assert 6 in check(False)
        assert image[:4] == b"\x12\x34\x56\0"
        for action, shift in (("down", (0, 73)), ("up", (0, -113)), ("edit", (0, 73)),
                              ("down", (0, 73)), ("pan", (53, 0)), ("drag", (-39, -31)),
                              ("down", (-14, 73))):
            signal(action)
            assert 1 in check(shift=shift)
        # A partial refresh or a format reset invalidates the copy base.
        assert 1 not in receive(client, image, False, (0, 0, 32, 16))
        signal("up")
        assert 1 not in check()
        client.sendall(fmt)
        signal("down")
        assert 1 not in check()
        client.sendall(enc(16, 6))
        signal("up")
        assert 1 not in check()
        client.sendall(offers)
        signal("panels")
        kinds = check()
        assert kinds.count(2) == 2 and len(kinds) <= 4
        signal("detail")
        assert set(check()) == {0}
        # The Zlib and ZRLE streams both continue through renegotiation.
        client.sendall(enc(16))
        assert set(check(False)) == {16}
        client.sendall(offers)
        assert 6 in check(False)
        client.sendall(enc(16))
        assert set(check(False)) == {16}
        client.sendall(offers)
        # A burst of disjoint Zlib blocks must be readable by the same
        # decompressor before and after serial, mixed-encoding frames.
        for _ in range(3):
            signal("spots")
            assert check().count(6) == 35
            assert 6 in check(False)
            # Neighboring changes arrive together, whatever tiles they cross.
            signal("patches")
            kinds = check()
            assert 6 in kinds and len(kinds) <= 8
        signal("change")
        assert check() == [0]


def test_initial_input():
    # React to the last byte of a small first image as soon as it arrives.
    # The clipboard marker also makes a dropped first event fail promptly.
    key = pack(">BBxxI", 4, 1, 65)
    click = pack(">BBHH", 5, 1, 4, 5) + pack(">BBHH", 5, 0, 4, 5)
    marker = pack(">BxxxI", 6, 4) + b"done"
    with fixture() as (port, _, events):
        for i in range(8):
            with connect(port) as sock:
                sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                if i == 0:
                    # A reply with no pixels must not enable input.
                    sock.sendall(request(0, 150, 0, 1, 1))
                    assert read(sock, 4) == bytes(4)
                sock.sendall(key + click + marker)
                assert events.readline().strip() == "paste done"
                sock.sendall(request(0, 0, 0, 1, 1))
                assert header(sock) == (0, 0, 1, 1, 0)
                assert read(sock, 4) == pixel(0, 0) + b"\0"
                sock.sendall(key + click + marker)
                for expected in ("key 1 65", "mouse 1 -46 25", "mouse 0 -46 25", "paste done"):
                    assert events.readline().strip() == expected


def test_initial_refresh():
    # Queue a duplicate full request while the first update is still
    # blocked on the socket. A fence distinguishes it from later refreshes.
    with fixture() as (port, signal, events):
        signal("large")
        with dial(port, 5) as sock:
            authenticate(sock)
            sock.sendall(b"\x01")
            server_init(sock, 3840, 2160)
            full = request(0, 0, 0, 3840, 2160)
            sock.sendall(enc(0, -312) + full)
            assert read(sock, 9) == fence(0x80000001)
            assert read(sock, 2) == bytes(2)
            count = unpack(">H", read(sock, 2))[0]
            # Input is still blocked while part of the image is outstanding.
            key = pack(">BBxxI", 4, 1, 65)
            marker = pack(">BxxxI", 6, 4) + b"sent"
            sock.sendall(full + fence(0x80000001) + key + marker)
            assert events.readline().strip() == "paste sent"
            for _ in range(count):
                _, _, w, h, kind = unpack(">HHHHi", read(sock, 12))
                assert kind == 0
                read(sock, 4*w*h)
            sock.sendall(key + marker)
            assert events.readline().strip() == "key 1 65"
            assert events.readline().strip() == "paste sent"
            assert read(sock, 9) == fence(1)
            sock.sendall(full)
            assert read(sock, 2) == bytes(2) and unpack(">H", read(sock, 2))[0] > 0
            assert unpack(">8xi", read(sock, 12))[0] == 0
            signal("disconnect")


def test_initial_strips():
    # Cross the strip limit with a non-aligned region and check every byte
    # across the early rectangle, the rest of the frame and a second refresh.
    area = (11, 9, 511, 259)
    ax, ay, width, height = area
    expected = b"".join(pixel(x, y) + b"\0" for y in range(ay, ay + height)
                        for x in range(ax, ax + width))
    with fixture() as (port, signal, _):
        signal("large")
        for encoding in (0, 5, 6, 7, 16):
            with dial(port) as s:
                authenticate(s)
                s.sendall(b"\x01" + enc(encoding))
                server_init(s, 3840, 2160)
                stream = decoder(encoding)
                for iteration in range(2):
                    s.sendall(request(0, *area))
                    assert read(s, 2) == bytes(2)
                    n = unpack(">H", read(s, 2))[0]
                    # Decode in wire order, then assemble by position. Parallel
                    # strips after the first can finish in any order.
                    result = bytearray(len(expected))
                    seen = set()
                    for i in range(n):
                        x, y, w, h, kind = unpack(">HHHHi", read(s, 12))
                        assert (x, w, kind) == (ax, width, encoding)
                        assert ay <= y < y+h <= ay+height
                        if not iteration and not i:
                            assert y == ay and 0 < w*h <= 1024
                        rows = range(y, y+h)
                        assert seen.isdisjoint(rows)
                        seen.update(rows)
                        start = (y-ay)*width*4
                        result[start:start+w*h*4] = decode(s, kind, stream, w, h)
                    assert len(seen) == height and result == expected


def test_paused_capture():
    # A viewer that stops asking lets capture pause. Its next request must
    # wait for a new look at the desktop, never receive the old image.
    def pause(expected):
        signal("pause", wait=False)
        assert events.readline().strip() == expected
        assert events.readline().strip() == "ok"

    def silent(sock):
        # The server replies to the Fence but sends no update before it.
        sock.sendall(fence(0x80000000, b"held"))
        assert read(sock, 13) == fence(0, b"held")

    with fixture() as (port, signal, events), connect(port) as sock:
        sock.sendall(enc(0, -223, -312))
        assert read(sock, 9) == fence(0x80000001)
        sock.sendall(request())
        assert header(sock) == (0, 0, 131, 75, 0)
        read(sock, 131*75*4)
        silent(sock)
        pause("paused")
        silent(sock)
        sock.sendall(request(1))
        assert events.readline().strip() == "wanted"
        pause("busy")
        signal("change")
        silent_until = time.monotonic() + 0.2
        sock.settimeout(0.2)
        try:
            assert not sock.recv(1), "sent an image before capture resumed"
        except socket.timeout:
            assert time.monotonic() >= silent_until - 0.05
        sock.settimeout(4)
        signal("resume")
        assert header(sock) == (70, 1, 1, 1, 0)
        assert read(sock, 4) == b"\xff\xff\xff\0"
        # Nothing changed this time. A full request still gets its answer and
        # an incremental one stays open for the next change.
        for full in (True, False):
            silent(sock)
            pause("paused")
            sock.sendall(request(not full))
            assert events.readline().strip() == "wanted"
            signal("resume")
            if full:
                assert header(sock) == (0, 0, 131, 75, 0)
                read(sock, 131*75*4)
        silent(sock)
        pause("busy")
        signal("cursor")
        assert header(sock) == (32, 55, 2, 1, 0)
        read(sock, 8)
        silent(sock)
        pause("paused")
        # Another viewer connecting wakes capture for its first image.
        with connect(port) as other:
            other.sendall(enc(0, -312))
            assert read(other, 9) == fence(0x80000001)
            other.sendall(request())
            assert events.readline().strip() == "wanted"
            signal("resume")
            assert header(other) == (0, 0, 131, 75, 0)
            read(other, 131*75*4)
            other.sendall(request(1))
            for _ in range(2):  # The second reply follows the request itself.
                silent(other)
            pause("busy")
        # A disconnected viewer no longer counts as waiting.
        end = time.monotonic() + 2
        while True:
            signal("pause", wait=False)
            state = events.readline().strip()
            assert events.readline().strip() == "ok"
            if state == "paused":
                break
            assert time.monotonic() < end
            time.sleep(0.01)
        # A new layout discards the old image and the pause with it.
        signal("resize")
        sock.sendall(request())
        assert header(sock) == (0, 0, 90, 65, -223)
        assert header(sock) == (0, 0, 90, 65, 0)
        read(sock, 90*65*4)


def test_interrupted_frame():
    with fixture() as (port, signal, events):
        signal("page")
        with dial(port) as sock:
            authenticate(sock)
            sock.sendall(b"\x01")
            server_init(sock, 1024, 768)
            sock.sendall(enc(0, -223, -312) + request(0, 0, 0, 1, 1))
            assert read(sock, 9) == fence(0x80000001)
            assert header(sock) == (0, 0, 1, 1, 0)
            assert read(sock, 4) == pixel(0, 0) + b"\0"
            signal("interrupt", wait=False)
            assert events.readline().strip() == "rows"
            # The first pixel has changed but the image is incomplete. Input
            # still works on the previous image and no update may slip out.
            sock.sendall(request(1, 0, 0, 1, 1) + pack(">BBHH", 5, 0, 4, 5))
            assert events.readline().strip() == "mouse 0 -46 25"
            for _ in range(2):
                sock.sendall(fence(0x80000001))
                assert read(sock, 9) == fence(1)
            signal("replace")
            assert header(sock) == (0, 0, 90, 65, -223)
            assert header(sock) == (0, 0, 90, 65, 0)
            assert read(sock, 90*65*4) == b"".join(
                pixel(x, y) + b"\0" for y in range(65) for x in range(90))


def test_handover():
    # Viewers stay connected while one desktop process replaces another. Input
    # counts again once they have seen the new desktop.
    click = pack(">BBHH", 5, 1, 4, 5) + pack(">BBHH", 5, 0, 4, 5)
    marker = pack(">BxxxI", 6, 4) + b"done"
    clicked = ["mouse 1 -46 25", "mouse 0 -46 25", "paste done"]

    def lines(count):
        return [events.readline().strip() for _ in range(count)]

    def enter(viewer):
        authenticate(viewer)
        viewer.sendall(b"\x01")
        return viewer

    with fixture() as (port, signal, events), connect(port) as sock:
        for overlap in (False, True, False):
            sock.sendall(request())
            assert header(sock) == (0, 0, 131, 75, 0)
            read(sock, 131*75*4)
            sock.sendall(click + marker)
            assert lines(3) == clicked
            signal("handover", wait=False)
            assert lines(1) == ["gone"]
            # Fill the five remaining slots while there is no desktop.
            # A replacement may connect just before the old viewers leave.
            # Nobody should have to wait for the next desktop check.
            with contextlib.ExitStack() as stack:
                with contextlib.ExitStack() as leaving:
                    group = [enter(leaving.enter_context(dial(port))) for _ in range(5)]
                    assert not select.select(group, [], [], 0.05)[0]
                    if overlap:
                        early = stack.enter_context(dial(port))
                        assert not select.select([early], [], [], 0.01)[0]
                waiting = [enter(early)] if overlap else []
                waiting.extend(enter(stack.enter_context(dial(port))) for _ in range(5 - len(waiting)))
                sock.sendall(request(1) + click + marker)
                assert lines(1) == ["paste done"]
                assert not select.select([sock, *waiting], [], [], 0.3)[0], "there was nothing to show"
                signal("continue")
                for viewer in waiting:
                    server_init(viewer)
                    viewer.sendall(request())
                for viewer in [sock, *waiting]:
                    assert header(viewer) == (0, 0, 131, 75, 0)
                    read(viewer, 131*75*4)


def test_held_connections():
    # A viewer that never closes its side must not hold up Disconnect or Stop.
    with contextlib.ExitStack() as held, fixture() as (port, signal, _):
        signal("large")

        def open_viewer():
            s = held.enter_context(Channel(socket.socket()))
            s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 65536)
            s.settimeout(3)
            s.connect(("127.0.0.1", port))
            return s

        def wait():
            assert read(open_viewer(), 12) == VERSION

        def log_in():
            s = open_viewer()
            authenticate(s)
            s.sendall(b"\x01")
            server_init(s, 3840, 2160)
            return s

        def stall():
            s = log_in()
            s.sendall(enc(0) + request(0, 0, 0, 3840, 2160))
            assert read(s, 1) == b"\0"

        # Fill every slot with viewers waiting for input, output and login.
        for _ in range(2):
            log_in()
            stall()
        wait()
        wait()
        assert open_viewer().recv(1) == b""
        signal("disconnect")
        # All six slots must be free again without any viewer closing.
        end = time.monotonic() + 2
        for viewer in [log_in, stall, log_in, stall, wait, wait]:
            while True:
                try:
                    viewer()
                    break
                except (AssertionError, OSError):
                    assert time.monotonic() < end, "Disconnect waited for a viewer"
                    time.sleep(0.05)
        # Leaving the fixture stops the server while these are still open.


class Records:
    """TLS over a connection with every byte that travels in the test's hands."""

    def __init__(self, s):
        self.s, self.arrived, self.departing = s, ssl.MemoryBIO(), ssl.MemoryBIO()
        self.tls = trusting().wrap_bio(self.arrived, self.departing)

    def run(self, operation, *args, step=65536):
        while True:
            try:
                result = operation(*args)
            except ssl.SSLWantReadError:
                result = None
            data = self.departing.read()
            for i in range(0, len(data), step):
                self.s.sendall(data[i:i+step])
            if result is not None or operation == self.tls.do_handshake and self.tls.version():
                return result
            self.arrived.write(self.s.recv(65536))

    def seal(self, data):
        self.tls.write(data)
        return self.departing.read()


def test_slow_log():
    # A busy status channel can take longer than the wait for a free slot.
    # The next viewer should be admitted while the old logs are pending.
    with fixture("slow-log") as (port, _, _):
        with contextlib.ExitStack() as held:
            for _ in range(6):
                held.enter_context(connect(port))
        with connect(port) as viewer:
            viewer.sendall(request(0, 0, 0, 1, 1))
            assert header(viewer) == (0, 0, 1, 1, 0)
            assert read(viewer, 4) == pixel(0, 0) + b"\0"


def test_restart():
    # A viewer that never closes its side must not keep the port busy after Stop.
    with contextlib.ExitStack() as held:
        with fixture() as (port, signal, _):
            # Reuse the same listener object after both an idle stop and a
            # busy one. Every new connection must receive the greeting.
            for count, disconnect in ((0, False), (3, False), (3, True)):
                clients = [held.enter_context(connect(port)) for _ in range(count)]
                if disconnect:
                    # Even a previous Disconnect all must release the port
                    # while the old viewers leave their sockets open.
                    signal("disconnect")
                    for client in clients:
                        assert client.recv(1) == b""
                signal("restart")
            for _ in range(3):
                client = held.enter_context(connect(port))
                client.sendall(enc(0) + request(0, 0, 0, 1, 1))
                assert header(client) == (0, 0, 1, 1, 0)
                assert read(client, 4) == pixel(0, 0) + b"\0"
        with socket.socket() as following:
            if exclusive := getattr(socket, "SO_EXCLUSIVEADDRUSE", None):
                following.setsockopt(socket.SOL_SOCKET, exclusive, 1)
            following.bind(("127.0.0.1", port))


def test_encryption():
    key = pack(">BBxxI", 4, 1, 65)

    def closed(s):
        try:
            return s.recv(1) == b""
        except ConnectionError:
            return True

    with fixture() as (port, signal, events):
        # Nothing but the offered type leads to a password prompt.
        with dial(port) as s:
            greet(s)
            assert read(s, 2) == SECURITY
            s.sendall(b"\x02")
            assert closed(s)
        with dial(port) as s:
            greet(s, 3)
            assert number(s) == 0 and read(s, number(s)) == b"This server requires encryption"
            assert closed(s)
        for options in ({"version": b"\0\x01"}, {"kind": 258}):
            with dial(port) as s:
                greet(s)
                assert not negotiate(s, **options) and closed(s)
        connect(port).close()  # Success clears the limit on failed attempts.
        for old in ({"maximum_version": ssl.TLSVersion.TLSv1_1}, {"ciphers": "ECDHE-ECDSA-AES128-SHA256"}):
            with dial(port) as s:
                greet(s)
                assert negotiate(s)
                context = trusting()
                if "ciphers" in old:
                    context.maximum_version = ssl.TLSVersion.TLSv1_2
                    context.set_ciphers(old["ciphers"])
                else:
                    context.minimum_version = ssl.TLSVersion.MINIMUM_SUPPORTED
                    context.maximum_version = old["maximum_version"]
                try:
                    context.wrap_socket(s.sock)
                    raise RuntimeError("weak TLS accepted")
                except (ssl.SSLError, ConnectionError):
                    pass
        with dial(port) as s:
            greet(s)
            assert negotiate(s)
            s.sendall(bytes(16) + b"\x01")  # A password reply without TLS
            answer = b""
            with contextlib.suppress(ConnectionError):
                while part := s.recv(64):
                    answer += part
            assert answer[:1] in (b"", b"\x15") and len(answer) < 16

        # Every connection shows the same key, and the certificate names no PC.
        certificates = set()
        for _ in range(2):
            with connect(port) as s:
                assert s.version() == "TLSv1.2" and "-GCM-" in s.cipher()[0]
                certificates.add(s.getpeercert(True))
        certificate, = certificates
        assert certificate.count(b"\x06\x03\x55\x04") == certificate.count(b"\x0c\x09Slate VNC") == 2

        # Deliver the handshake and the password one byte at a time.
        with dial(port) as s:
            s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            greet(s)
            assert negotiate(s)
            records = Records(s)
            records.run(records.tls.do_handshake, step=1)
            nonce = records.run(records.tls.read, 16)
            records.run(records.tls.write, DES.new(KEY, DES.MODE_ECB).encrypt(nonce) + b"\x01", step=1)
            assert records.run(records.tls.read, 4) == bytes(4)
            assert records.run(records.tls.read, 64)[24:] == b"Slate VNC"
            # Input only counts once the viewer has an image to act on.
            s.sendall(records.seal(request(0, 0, 0, 1, 1)))
            assert records.run(records.tls.read, 64)[16:] == pixel(0, 0) + b"\0"
            # Several messages in one record, then one message across records.
            marker = pack(">BxxxI", 6, 4) + b"done"
            s.sendall(records.seal(key * 2) + records.seal(key[:3]) + records.seal(key[3:]) +
                      records.seal(marker))
            for _ in range(3):
                assert events.readline().strip() == "key 1 65"
            assert events.readline().strip() == "paste done"
            # A changed byte ends the session before the event can take effect.
            damaged = bytearray(records.seal(key))
            damaged[-1] ^= 1
            s.sendall(damaged)
            while not closed(s):
                pass
            signal("copy")  # Confirms that no input event came first.

        # Stop does not wait for a handshake or a record that never completes.
        with dial(port) as begun, dial(port) as s:
            greet(begun)
            assert negotiate(begun)
            begun.sendall(b"\x16\x03\x01")
            authenticate(s)
            started = time.monotonic()
            signal("disconnect")
            assert closed(begun) and time.monotonic() - started < 2


def test_encrypted_duplex():
    # Input must arrive in order while large updates occupy the other direction.
    width, height, frames = 3840, 2160, 3
    rows = [b"".join(bytes([(x+y) & 255, y, x, 0]) for x in range(256)) * (width//256) for y in range(256)]
    corner = pixel(0, 0) + b"\0"
    arrived = queue.Queue()
    with fixture() as (port, signal, events):
        signal("large")
        # Windows pipes hold 4 KB. A full one would block the fixture and with it the input.
        threading.Thread(target=lambda: [arrived.put(line) for line in events], daemon=True).start()
        with dial(port) as s:
            authenticate(s)
            s.sendall(b"\x01" + enc(0))
            server_init(s, width, height)
            s.sendall(request(0, 0, 0, 1, 1))
            header(s)
            assert read(s, 4) == corner
            sent = 0
            for frame in range(frames):
                s.sendall(request(0, 0, 0, width, height))
                assert read(s, 2) == bytes(2)
                area = 0
                for _ in range(unpack(">H", read(s, 2))[0]):
                    x, y, w, h, kind = unpack(">HHHHi", read(s, 12))
                    assert not kind
                    area += w*h
                    for i in range(y, y + h):
                        row = rows[i & 255]
                        if i < 64:
                            row = corner * 64 + row[256:]
                        assert read(s, 4*w) == row[4*x:4*(x+w)]
                        if not i % 3:
                            sent += 1
                            s.sendall(pack(">BBxxI", 4, 1, sent))
                assert area == width * height
            for i in range(sent):
                assert arrived.get(timeout=4).strip() == f"key 1 {i+1}"


def test_word_streams():
    # Keep one decoder per encoding. The same rectangle switches between
    # a scrolling page and noise, so compressed and stored blocks mix.
    with fixture("view-only") as (port, signal, _):
        signal("page")
        with dial(port) as s:
            authenticate(s)
            s.sendall(b"\x01")
            server_init(s, 1024, 768)
            streams = {kind: decoder(kind) for kind in (7, 16, 6)}
            box = (320, 128, 256, 128)

            def receive(kind):
                s.sendall(enc(kind) + request(0, *box))
                assert header(s) == (*box, kind)
                return decode(s, kind, streams.get(kind), *box[2:], rgb565=True)

            for big in (0, 1):
                s.sendall(format565(big))
                for action in ("down", "detail", "up"):
                    signal(action)
                    reference = receive(0)
                    for kind in (5, *streams):
                        assert receive(kind) == reference


def check_reduced_color(s):
    # Cover all 256 intensities in every channel, including an odd tail.
    for big in (0, 1):
        s.sendall(format565(big) + enc(0))
        for w, h in ((257, 1), (1, 257)):
            s.sendall(request(0, 64, 64, w, h))
            assert header(s) == (64, 64, w, h, 0)
            values = [rgb565(*pixel(64+x, 64+y)) for y in range(h) for x in range(w)]
            assert read(s, 514) == pack(">257H" if big else "<257H", *values)

    # Short rows and large rectangles take different paths. Check the
    # viewer's chosen channel order and the server's own color map.
    for shifts in ((5, 2, 0), (0, 3, 6), None):
        if shifts:
            s.sendall(pack(">I4B3H3Bxxx", 0, 8, 8, 0, 1, 7, 7, 3, *shifts))
        else:
            s.sendall(pack(">I4B12x", 0, 8, 8, 0, 0))
            assert read(s, 6) == bytes([1, 0, 0, 0, 1, 0])
            read(s, 1536)
        for w, h in ((257, 1), (5, 257)):
            s.sendall(request(0, 64, 64, w, h))
            assert header(s) == (64, 64, w, h, 0)
            values = bytearray()
            for y in range(h):
                for x in range(w):
                    b, g, r = pixel(64+x, 64+y)
                    if shifts:
                        value = sum(((v*m + 127)//255) << shift
                                    for v, m, shift in zip((r, g, b), (7, 7, 3), shifts))
                    else:
                        value = (r & 224) | ((g >> 3) & 28) | (b >> 6)
                    values.append(value)
            assert read(s, w*h) == values


def test_protocol():
    with fixture() as (port, signal, events):
        for minor in (7, 8) if ENCRYPTED else (3, 7, 8):
            with connect(port, minor, wrong=True) as s:
                assert s.recv(1) == b""
            with connect(port, minor) as s:
                s.sendall(request())
                assert header(s) == (0, 0, 131, 75, 0)
                assert read(s, 131*75*4)[:4] == b"\x56\x34\x12\0"
        expected = b"".join(pixel(x, y)+b"\0" for y in range(75) for x in range(131))
        for encoding in (0, 5, 6, 7, 16):
            with connect(port) as s:
                stream = decoder(encoding)
                s.sendall(enc(encoding))
                for _ in range(2):
                    s.sendall(request())
                    assert header(s) == (0, 0, 131, 75, encoding)
                    assert decode(s, encoding, stream, 131, 75) == expected
        with connect(port) as s:
            for big in (0, 1):
                s.sendall(format565(big) +
                          request(0, 2, 3, 1, 1))
                assert header(s) == (2, 3, 1, 1, 0)
                assert read(s, 2) == pack(">H" if big else "<H", 0x11aa)
            s.sendall(pack(">I4B12x", 0, 8, 8, 0, 0)+request(0, 1, 1, 1, 1))
            assert read(s, 6) == bytes([1, 0, 0, 0, 1, 0])
            assert read(s, 1536)[-6:] == b"\xff"*6
            assert header(s) == (1, 1, 1, 1, 0)
            assert read(s, 1) == b"\x05"
            s.sendall(pack(">I4B3H3Bxxx", 0, 32, 24, 0, 1, 255, 255, 255, 250, 8, 0))
            assert s.recv(1) == b""
        with connect(port) as s:
            s.sendall(enc(0, -223, -312, -313, -239, -232)+request())
            assert read(s, 9) == fence(0x80000001)
            assert read(s, 1) == bytes([150])
            assert header(s, 2) == (0, 0, 0, 0, -239)
            read(s, 12+len(expected))
            s.sendall(fence(0x80000007, b"abc")+request(1))
            assert read(s, 12) == fence(7, b"abc")
            s.sendall(pack(">BBxxI", 4, 1, 65)+pack(">BBHH", 5, 1, 10, 11)+
                      pack(">BxxxI", 6, 5)+b"hello")
            assert events.readline().strip() == "key 1 65"
            assert events.readline().strip() == "mouse 1 -40 31"
            assert events.readline().strip() == "paste hello"
            signal("copy")
            assert read(s, 16) == pack(">BxxxI", 3, 8)+b"outbound"
            signal("change")
            assert header(s) == (70, 1, 1, 1, 0)
            assert read(s, 4) == b"\xff\xff\xff\0"
            s.sendall(pack(">BBHHHH", 150, 1, 0, 0, 131, 75))
            signal("cursor")
            assert header(s, 2) == (1, 0, 2, 1, -239)
            assert read(s, 9) == b"\x44\xbb\x22"+bytes(5)+b"\x80"
            assert read(s, 12) == pack(">HHHHi", 33, 55, 0, 0, -232)
            signal("resize")
            assert header(s) == (0, 0, 90, 65, -223)
            assert header(s, 2) == (0, 0, 0, 0, -239)
            read(s, 12+90*65*4)
            signal("suspend")
            assert s.recv(1) == b""
    with fixture("view-only") as (port, signal, events):
        with connect(port) as s:
            s.sendall(enc(0, -308)+request())
            assert header(s) == (0, 0, 131, 75, -308)
            read(s, 20)
            assert header(s) == (0, 0, 131, 75, 0)
            read(s, 131*75*4)
            s.sendall(pack(">BBxxI", 4, 1, 65)+pack(">BBHH", 5, 1, 4, 5)+
                      pack(">BxxxI", 6, 4)+b"test"+pack(">BxHHBx", 251, 5, 5, 0))
            assert header(s) == (1, 1, 131, 75, -308)
            read(s, 20)
            with connect(port, shared=False) as other:
                assert s.recv(1) == b""
                signal("disconnect")
                assert other.recv(1) == b""
    with fixture() as (port, signal, _):
        with connect(port) as s:
            signal("large")
            streams = [zlib.decompressobj() for _ in range(4)]
            s.sendall(enc(7, -223))
            for iteration in range(2):
                s.sendall(request(0, 0, 0, 3840, 2160))
                if not iteration:
                    assert header(s) == (0, 0, 3840, 2160, -223)
                assert read(s, 2) == b"\0\0"
                n = unpack(">H", read(s, 2))[0]
                seen = 0
                for _ in range(n):
                    x, y, w, h, kind = unpack(">HHHHi", read(s, 12))
                    assert kind == 7 and 0 < w <= 2048 and 0 < h <= 2160
                    data = tight_rgb(s, streams, w, h)
                    for i, j in [(0, 0), (w//2, h//2), (w-1, h-1)]:
                        p = 3*(j*w+i)
                        r, g = x+i, y+j
                        expected = b"\x12\x34\x56" if r < 64 and g < 64 else bytes([r&255, g&255, (r+g)&255])
                        assert data[p:p+3] == expected
                    seen += w*h
                assert seen == 3840*2160
            check_reduced_color(s)
    with fixture() as (port, signal, _):
        with connect(port) as s:
            s.sendall(enc(0, -223)+request())
            assert header(s) == (0, 0, 131, 75, 0)
            read(s, 131*75*4)
            signal("large")
            s.sendall(request())
            assert header(s) == (0, 0, 3840, 2160, -223)
            # A stalled reader must never block local disconnect or shutdown.
            read(s, 16)
            signal("disconnect")
    with fixture() as (port, _, _events):
        # The server never accepts security type None.
        with dial(port, 3) as s:
            assert read(s, 12) == VERSION
            s.sendall(VERSION)
            assert read(s, 2) == SECURITY
            s.sendall(b"\x01")
            assert s.recv(1) == b""
        with connect(port) as first, connect(port) as second:
            first.sendall(request(0, 0, 0, 2, 1))
            second.sendall(enc(7) + request(0, 0, 0, 2, 1))
            assert header(second) == (0, 0, 2, 1, 7)
            assert read(second, 4) == b"\x80\x12\x34\x56"
            assert header(first) == (0, 0, 2, 1, 0)
            assert read(first, 8) == b"\x56\x34\x12\x00" * 2
            first.sendall(pack(">BxxxI", 6, 1024*1024+1))
            assert first.recv(1) == b""
        for attempt in range(5):
            with connect(port, wrong=True) as s:
                assert s.recv(1) == b""
        with dial(port, 3) as blocked:
            assert blocked.recv(1) == b""
    print("RFB loopback checks passed")


if __name__ == "__main__":
    test_probe()
    if ENCRYPTED:
        test_encryption()
        test_encrypted_duplex()
    else:
        test_probe_writes()
    test_probe_copies()
    test_palettes()
    test_word_streams()
    test_setup_delivery()
    test_pointer_boundaries()
    test_startup()
    test_handoff()
    test_initial_input()
    test_initial_strips()
    test_tight_streams()
    test_tight_batches()
    test_rgbx_viewer()
    test_initial_refresh()
    test_paused_capture()
    if SPLIT:
        test_interrupted_frame()
        test_handover()
    test_held_connections()
    test_slow_log()
    test_restart()
    test_protocol()
