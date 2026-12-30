"""Installs the Slate VNC service and uses it the way the app and viewers do.

This changes Windows services, Program Files and the firewall and locks the
screen, so it needs an administrator and a PC that nobody else relies on. Pass
SlateVNC.exe and slate_service_client.exe, then optionally the ticket of a
signed release and its program. Add "emulated" to leave out what Wine cannot show.
"""
import base64
import contextlib
import operator
import os
import queue
import re
import select
import shutil
import signal
import socket
import subprocess
import sys
import threading
import time
import zlib
from pathlib import Path
from struct import pack, unpack

EMULATED = "emulated" in sys.argv
if EMULATED:
    sys.argv.remove("emulated")
from wire import authenticate, dial, enc, number, read, request

SYSTEM, NETWORK = "S-1-5-18", "S-1-5-19"
STOPPED, STARTING, LISTENING = 0, 1, 3
finished = []
seen = {}  # Pictures to show if something fails.


def tell(line):
    print(line, flush=True)


def wine_kill(option):
    """Ends one process of the service in this Wine prefix. Others may run on the same PC."""
    ours = [v for v in Path("/proc/self/environ").read_bytes().split(b"\0") if v.startswith(b"WINEPREFIX=")]
    for process in Path("/proc").glob("[0-9]*"):
        with contextlib.suppress(OSError):
            line = (process / "cmdline").read_bytes().replace(b"\0", b" ")
            if f"SlateVNC.exe {option} ".encode() not in line:
                continue
            if set(ours) <= set((process / "environ").read_bytes().split(b"\0")):
                os.kill(int(process.name), signal.SIGKILL)


class Client:
    """Stands in for the app. Takes one command and prints one report per line."""

    def __init__(self, *command):
        self.process = subprocess.Popen(command, stdin=-1, stdout=-1, text=True, errors="replace")
        self.lines = queue.Queue()
        threading.Thread(target=self.listen, daemon=True).start()

    def listen(self):
        for line in self.process.stdout:
            tell("    " + line.rstrip())
            self.lines.put(line.rstrip())

    def tell(self, line):
        tell("  > " + line)
        self.process.stdin.write(line + "\n")
        self.process.stdin.flush()

    def expect(self, pattern, timeout=20):
        end = time.monotonic() + timeout
        while True:
            try:
                line = self.lines.get(timeout=max(0.01, end - time.monotonic()))
            except queue.Empty:
                raise AssertionError(f"no report of {pattern!r}") from None
            if found := re.match(pattern, line):
                return found

    def ask(self, line, pattern):
        self.tell(line)
        return self.expect(pattern)

    def phase(self, phase, more=""):
        return self.expect(rf"state phase={phase} {more}")

    def connect(self, timeout=30):
        end = time.monotonic() + timeout
        while self.ask("connect", "(connected|refused .*)$")[1] != "connected":
            assert time.monotonic() < end, "the service does not answer"
            time.sleep(0.25)
        profile = self.expect(r"profile (\S+) control=(\d) key=(\d) complete=(\d) enabled=(\d)")
        self.enabled = profile[5]
        return profile

    def processes(self):
        self.tell("processes")
        found = []
        while line := self.expect(r"process (\d+) session=(\d+) account=(\S*) integrity=(\d+)|processes done"):
            if not line[1]:
                return found
            found.append((int(line[1]), int(line[2]), line[3], int(line[4])))


class Picture:
    def __init__(self, width, height, parts):
        self.width, self.height = width, height
        self.pixels = bytearray(4 * width * height)
        for x, y, w, h, pixels in parts:
            for row in range(h):
                at = 4 * ((y + row) * width + x)
                self.pixels[at:at + 4 * w] = pixels[4 * w * row:4 * w * (row + 1)]

    def colors(self):
        return memoryview(self.pixels).cast("I")

    def changes(self, other):
        """How many pixels differ."""
        if (self.width, self.height) != (other.width, other.height):
            return self.width * self.height
        return sum(map(operator.ne, self.colors(), other.colors()))

    def address(self):
        """A small copy in four shades as text. A browser opens it like an address."""
        def chunk(kind, data):
            return pack(">I", len(data)) + kind + data + pack(">I", zlib.crc32(kind + data))

        for scale in (2, 3, 4, 6, 8):
            width, height = self.width // scale // 4 * 4, self.height // scale
            rows = b""
            for y in range(height):
                start = 4 * self.width * scale * y + 1
                shades = [green >> 6 for green in self.pixels[start:start + 4 * scale * width:4 * scale]]
                rows += b"\0" + bytes(a << 6 | b << 4 | c << 2 | d for a, b, c, d in zip(*[iter(shades)] * 4))
            image = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", pack(">IIBBBBB", width, height, 2, 0, 0, 0, 0))
            image += chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b"")
            if len(image) < 6700:
                break
        return "data:image/png;base64," + base64.b64encode(image).decode()


class Viewer:
    def __init__(self, port, start=True, host="127.0.0.1"):
        self.sock = dial(port, 20, host)
        self.text = []
        try:
            authenticate(self.sock)
            self.sock.sendall(b"\1")
            if start:
                self.start()
        except (AssertionError, OSError):
            self.close()
            raise

    def start(self):
        """Learns about the desktop, which the server describes once it can show one."""
        self.width, self.height = unpack(">HH", read(self.sock, 4))
        read(self.sock, 16)
        assert read(self.sock, number(self.sock)) == b"Slate VNC"
        self.sock.sendall(enc(0, -223))

    def waits(self, seconds):
        """Whether the server neither sends anything nor hangs up for so long."""
        return not select.select([self.sock], [], [], seconds)[0]

    def update(self):
        """The whole desktop, as rectangles of pixels."""
        self.sock.sendall(request(w=self.width, h=self.height))
        parts = []
        while not parts:
            while (kind := read(self.sock, 1)[0]) != 0:
                assert kind == 3
                read(self.sock, 3)
                self.text.append(read(self.sock, number(self.sock)))
            read(self.sock, 1)
            for _ in range(unpack(">H", read(self.sock, 2))[0]):
                x, y, w, h, encoding = unpack(">HHHHi", read(self.sock, 12))
                if encoding == -223:  # The desktop has a new size. The pixels follow.
                    self.width, self.height = w, h
                    continue
                assert encoding == 0
                parts.append((x, y, w, h, read(self.sock, w * h * 4)))
        return parts

    def picture(self):
        parts = self.update()  # This can change the size.
        picture = Picture(self.width, self.height, parts)
        seen.pop("Last", None)
        seen["Last"] = picture
        return picture

    def calm(self, name):
        """The picture after Windows has finished its animations. Only a caret may still blink."""
        def still():
            before = self.picture()
            time.sleep(0.7)
            return before.changes(self.picture()) < 100
        settle(still, 30)
        seen.pop(name, None)  # The latest one comes last.
        seen[name] = seen.pop("Last")
        return seen[name]

    def move(self, x, y, buttons=0):
        self.sock.sendall(pack(">BBHH", 5, buttons, x, y))

    def press(self, *keys):
        for down in (1, 0):
            for key in keys if down else reversed(keys):
                self.sock.sendall(pack(">BBxxI", 4, down, key))

    def paste(self, text):
        self.sock.sendall(pack(">BxxxI", 6, len(text)) + text)

    def close(self):
        # Reset the connection, so its port is free again at once.
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, pack("@ii", 1, 0))
        self.sock.close()


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def firewall_rules():
    """How many rules let viewers connect to the installed program."""
    rules = subprocess.run(["netsh", "advfirewall", "firewall", "show", "rule", "name=Slate VNC service",
                            "verbose"], capture_output=True, text=True, errors="replace").stdout
    tell(rules)
    return rules.count(os.path.expandvars(r"%ProgramFiles%\SlateVNC\SlateVNC.exe"))


def attention_policy():
    """Whether services may send Ctrl+Alt+Del, if someone has decided that."""
    import winreg
    path = r"SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System"
    with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, path) as key:
        try:
            return winreg.QueryValueEx(key, "SoftwareSASGeneration")[0]
        except FileNotFoundError:
            return None


def settle(check, timeout=15):
    """Repeats a check until it returns something."""
    end = time.monotonic() + timeout
    while not (result := check()):
        assert time.monotonic() < end, "nothing happened in time"
        time.sleep(0.1)
    return result


@contextlib.contextmanager
def step(title):
    tell(f"-- {title}")
    started = time.monotonic()
    try:
        yield
    except Exception:
        for name, picture in list(seen.items())[-3:]:
            tell(f"{name}: {picture.address()}")
        raise
    finished.append(f"{title} {time.monotonic() - started:.1f} s")
    tell("-- " + finished[-1])


def main():
    app, helper, *release = sys.argv[1:]
    admin = Client(helper)
    account = admin.expect(r"account (\S+)")[1]

    def session():
        """The session of this test, the one at the PC, and whether the first is locked."""
        return admin.ask("session", r"session (\d+) of (\d+) locked=(.)").groups()

    here = session()
    seated = here[0] == here[1]  # Whether this test runs where the service looks.
    # Windows starts apps without administrator rights, so test the service like that.
    client = Client(helper) if EMULATED else Client(helper, "without-rights")
    assert client.expect(r"account (\S+)")[1] == account
    port = free_port()

    def configure(options, restart=True, host="127.0.0.1"):
        nonlocal port
        if EMULATED and restart:  # Linux does not free a port as soon as its viewers are gone.
            port = free_port()
        client.ask(f"configure {host} {port} Test123! {options}", "configured")

    def attempt(host="127.0.0.1"):
        try:
            return Viewer(port, host=host)
        except (AssertionError, OSError):
            return None

    def view(host="127.0.0.1"):
        # The report that a picture is available can be faster than the picture.
        return settle(lambda: attempt(host))

    def setup(*args):
        return subprocess.run([app, *args], timeout=150).returncode

    def roles():
        """The service, the process that viewers reach and the one that captures."""
        all = admin.processes()
        if EMULATED:  # Every process has the same account there.
            return all[:3]
        return [next((p for p in all if p[2] == who and (p[1] != 0) == remote), None)
                for who, remote in ((SYSTEM, False), (NETWORK, False), (SYSTEM, True))]

    def kill(process, option):
        if EMULATED:  # Wine has no privilege that overrides access rules.
            wine_kill(option)
        else:
            admin.ask(f"kill {process[0]}", "killed")

    def person():
        """The app that the service opened for whoever is at the PC."""
        return next((p for p in admin.processes() if p[1:3] == (int(here[1]), account)), None)

    def app_state():
        """Whether there is a taskbar, the app and its icon."""
        return admin.ask("tray", r"tray taskbar=(\d) app=(\d) icon=(\d)").groups()

    def reaches(viewer, x, y):
        viewer.move(x, y)
        return client.ask("cursor", r"cursor (-?\d+) (-?\d+)").groups() == (str(x), str(y))

    with step("Install"):
        assert setup("--service-install", account) == 0
        profile = client.connect()
        assert profile[2] == "1", "whoever installs the service controls it"
        assert profile[4] == "0", "a new service has no settings"
        client.phase(STOPPED)

    with step("Start and view"):
        configure("sc")
        client.phase(LISTENING, ".* available=1")
        viewer = view()
        client.phase(LISTENING, "viewers=1")
        assert viewer.width >= 640 and viewer.height >= 480
        viewer.update()

    with step("Accounts"):
        service, network, desktop = settle(lambda: (r := roles()) and None not in r and r)
        if not EMULATED:
            assert network[3] == 4096, "the process that viewers reach may change next to nothing"
            assert desktop[1] == int(here[1]) and desktop[3] == service[3] == 16384

    if seated:
        with step("Pointer and clipboard"):
            for spot in ((123, 45), (67, 89)):
                settle(lambda: reaches(viewer, *spot))
            viewer.paste(b"from the viewer")
            client.expect("paste from the viewer")
            client.tell("copy here")
            settle(lambda: viewer.update() and b"here" in viewer.text)

    with step("Lose the desktop process"):
        kill(desktop, "--desktop")
        client.phase(LISTENING, "viewers=1 available=0")
        client.phase(LISTENING, "viewers=1 available=1")
        viewer.update()
        if seated:
            settle(lambda: reaches(viewer, 210, 98))

    with step("Lose the network process"):
        if EMULATED:
            viewer.close()
            client.phase(LISTENING, "viewers=0")
        kill(network, "--server")
        client.phase(STARTING)
        client.phase(LISTENING, ".* available=1")
        viewer = view()
        viewer.update()

    def watch(host="127.0.0.1"):
        """Connects a viewer and waits until the service has counted it."""
        viewer = view(host)
        client.phase(LISTENING, "viewers=1")
        viewer.update()
        return viewer

    def dismiss(viewer):
        viewer.close()
        client.phase(LISTENING, "viewers=0")

    with step("Change while listening"):
        # Viewers keep what they connected to. Without any, the same processes
        # take the new settings, or keep the earlier ones if they cannot.
        client.phase(LISTENING, "viewers=1")
        before, other = roles(), free_port()
        client.ask(f"configure 127.0.0.1 {other} Test123! sc", "configured")
        client.expect("state .* problem=Someone is connected")
        viewer.update()
        dismiss(viewer)
        with socket.socket() as taken:
            taken.bind(("127.0.0.1", 0))
            taken.listen()
            client.ask(f"configure 127.0.0.1 {taken.getsockname()[1]} Test123! sc", "configured")
            client.expect("state .* problem=Address or port unavailable.* Nothing has changed")
            dismiss(watch())
        former, port = port, other
        client.ask(f"configure 127.0.0.1 {port} Test123! sc", "configured")
        client.expect(f"log Listening on 127.0.0.1:{port} ")
        viewer = watch()
        assert roles() == before
        port = former
        assert not attempt()
        port = other
        dismiss(viewer)

    if not EMULATED:
        with step("Lose the service"):
            kill(service, "--service")
            client.expect("lost")
            client.connect()  # Windows starts it again.
            client.phase(LISTENING, ".* available=1")
            view().update()

        with step("Firewall"):
            host = socket.gethostbyname(socket.gethostname())
            for _ in range(2):  # The rule is there the second time.
                configure("c", host=host)
                client.phase(STOPPED)
                configure("sc", host=host)
                client.phase(LISTENING, ".* available=1")
            dismiss(watch(host))
            assert firewall_rules() == 1

    with step("View only"):
        configure("sv", restart=False)
        client.expect(f"log Listening on 127.0.0.1:{port} .* View only")
        viewer = view()
        viewer.update()
        if seated:
            before = client.ask("cursor", r"cursor (-?\d+) (-?\d+)")[0]
            viewer.move(31, 32)
            time.sleep(0.5)
            assert client.ask("cursor", r"cursor (-?\d+) (-?\d+)")[0] == before

    with step("Without a selected display"):
        # Nothing is shared unless someone selects it. Viewers wait a while,
        # because some displays disappear from Windows while they sleep.
        configure("svo", restart=False)
        client.phase(LISTENING, ".* available=0")
        viewer = Viewer(port, start=False)
        assert viewer.waits(10)
        assert not viewer.waits(8) and viewer.sock.recv(1) == b""
        viewer = Viewer(port, start=False)
        assert viewer.waits(1)
        configure("sv", restart=False)
        client.phase(LISTENING, ".* available=1")
        viewer.start()
        viewer.update()

    with step("Stop and start"):
        configure("c")
        client.phase(STOPPED)
        assert not attempt()
        configure("sc")
        client.phase(LISTENING, ".* available=1")
        viewer = view()
        viewer.update()

    with step("Exit in the app"):
        viewer.close()
        client.phase(LISTENING, "viewers=0")
        client.tell("exit")
        client.phase(STOPPED)
        client.tell("close")
        assert client.connect()[4] == client.enabled == "1"
        client.phase(LISTENING, ".* available=1")

    if release:
        with step("Update"):
            package = Path("package.bin")
            package.write_bytes(b"".join(Path(part).read_bytes() for part in release))
            client.ask(f"update {package}", "sent")
            client.expect("lost", timeout=60)
            client.connect()
            client.phase(LISTENING, ".* available=1")
            view().update()

    def remove():
        client.tell("remove")
        client.expect("removed", timeout=30)
        settle(lambda: client.ask("connect", "(connected|refused .*)$")[1] == "refused 0")

    if seated:
        with step("Tray icon"):
            client.tell("close")
            if EMULATED:  # Wine cannot tell the service who has signed in.
                subprocess.Popen([app])
                settle(lambda: app_state()[1] == "1")
            else:
                settle(person, 30)
                settle(lambda: app_state()[2] == "1")
            client.connect()
            client.phase(LISTENING, ".* available=1")

        with step("Switch to the account"):
            # The app continues with the same settings, and so can the viewers.
            view().close()
            remove()
            viewer = view()
            viewer.update()
            viewer.close()

        with step("Switch to the service"):
            assert setup("--service-install", account) == 0
            client.connect()
            client.phase(LISTENING, ".* available=1")
            view().update()

    def attention(before):
        """Ctrl+Alt+Del must open the page for the password and leave the policy as it was."""
        policy = attention_policy()
        viewer.press(0xFFE3, 0xFFE9, 0xFFFF)
        settle(lambda: before.changes(viewer.picture()) > 1000)
        viewer.calm("Password")
        settle(lambda: attention_policy() == policy)

    def enter(*fields):
        """Signs in. The text must arrive as it is, whatever Caps Lock is."""
        for key in (0xFFE5, *"\t".join(fields).encode(), 0xFFE5):
            viewer.press(0xFF09 if key == 9 else key)
        viewer.calm("Typed")
        viewer.press(0xFF0D)

    def back():
        """Waits for the desktop of this test."""
        settle(lambda: session() == here, 30)
        settle(lambda: desktop.changes(viewer.picture()) < half, 30)

    def leave(how):
        """Has Windows show another session at the PC. The service must follow."""
        before = roles()[2]
        how()
        settle(lambda: (now := roles()[2]) and now[0] != before[0], 30)

    def setting(path, name, value, kind="REG_DWORD"):
        """Changes how that PC lets people sign in."""
        subprocess.run(["reg", "add", rf"HKLM\SOFTWARE\{path}", "/v", name, "/t", kind, "/d", value, "/f"],
                       check=True)

    def visitor():
        """The app that the service opened for the other account."""
        time.sleep(1)
        there = int(session()[1])
        return next((p for p in admin.processes() if p[1] == there and p[2] != SYSTEM), None)

    def visitor_icon():
        """Whether that account sees its icon. Only a program in the same session can tell."""
        subprocess.run(["schtasks", "/run", "/tn", "tray"])
        time.sleep(2)
        with contextlib.suppress(OSError):
            report = Path(os.environ["PUBLIC"], "tray.txt").read_text()
            tell(report)
            return "icon=1" in report

    if seated and not EMULATED:
        with step("Lock screen"):
            viewer = view()
            desktop = viewer.picture()
            half = viewer.width * viewer.height // 2
            admin.ask("lock", "locked")
            settle(lambda: desktop.changes(viewer.picture()) > half and session()[2] == "1")
            locked = viewer.calm("Locked")
            assert len(set(locked.colors())) > 1, "the picture is empty"

        with step("Ctrl+Alt+Del"):
            attention(locked)

        if "GITHUB_ACTIONS" in os.environ:  # Nobody needs the password of that PC afterwards.
            with step("Unlock"):
                password = "Test123!"
                subprocess.run(["net", "user", os.environ["USERNAME"], password], check=True)
                enter(password)
                back()

            with step("Sign-in screen"):
                # That PC signs in by itself, but only knows the password from before.
                setting(r"Microsoft\Windows NT\CurrentVersion\Winlogon", "AutoAdminLogon", "0", "REG_SZ")
                # Windows asks for one in another session, where nobody has signed in.
                leave(lambda: admin.ask("switch", "switched"))
                attention(viewer.calm("Sign-in screen"))
                enter(password)
                back()

            with step("Another account"):
                subprocess.run(["net", "user", "visitor", password, "/add"], check=True)
                public = Path(os.environ["PUBLIC"])
                shutil.copy(helper, public / "helper.exe")
                (public / "tray.cmd").write_text('@cd /d "%~dp0"\n@echo tray| helper.exe > tray.txt\n')
                subprocess.run(["powershell", "-Command", "Register-ScheduledTask tray"
                                f" -Action (New-ScheduledTaskAction '{public / 'tray.cmd'}')"
                                " -Principal (New-ScheduledTaskPrincipal visitor -LogonType Interactive)"],
                               check=True)
                # Windows must ask for the name, but not for anything else.
                setting(r"Microsoft\Windows\CurrentVersion\Policies\System", "dontdisplaylastusername", "1")
                setting(r"Policies\Microsoft\Windows\OOBE", "DisablePrivacyExperience", "1")
                leave(lambda: admin.ask("switch", "switched"))
                attention(viewer.calm("Sign-in screen"))
                enter("visitor", password)
                # The service opens the app there before Windows shows the taskbar.
                guest = settle(visitor, 90)
                settle(visitor_icon, 90)
                visited = viewer.picture()
                assert visited.changes(seen["Typed"]) > half
                leave(lambda: subprocess.run(["logoff", str(guest[1])], check=True))
                assert visited.changes(viewer.calm("Signed out")) > half
                assert guest[0] not in [p[0] for p in admin.processes()]

    with step("Remove"):
        remove()
        assert setup("--service-remove") == 0, "there is nothing left to remove"
        for process in admin.processes():  # Only the app is left.
            admin.ask(f"kill {process[0]}", "killed")
    for helper in (client, admin):
        helper.process.stdin.close()
        assert helper.process.wait(timeout=10) == 0
    tell("Service checks passed: " + ", ".join(finished))


if __name__ == "__main__":
    main()
