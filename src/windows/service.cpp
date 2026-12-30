#include "service.hpp"
#include "install.hpp"
#include "setup.hpp"
#include <userenv.h>
#include <wtsapi32.h>
#include <deque>
#include <list>

namespace slate::service {
void put(Message& m, const std::string& text) {
    m.bytes({reinterpret_cast<const Byte*>(text.data()), text.size()});
}
void put(Message& m, const View& view) {
    m.u8(view.available);
    m.u32(std::uint32_t(view.accelerated));
    m.displays(view.displays);
}
void put(Message& m, const State& s) {
    m.u8(unsigned(s.phase));
    m.u32(s.stats.viewers);
    m.u32(s.stats.webViewers);
    m.u64(s.stats.bytes);
    m.u64(s.stats.updates);
    put(m, s.view);
    put(m, s.problem);
}
void put(Message& m, const Preferences& p) {
    m.reserve(16384); // Leave no copies of the secrets behind while the message grows.
    const auto& s = p.settings;
    m.u8(s.encrypted);
    m.u8(s.password.valid());
    if (!s.password.valid()) return;
    auto text = profileText(p);
    m.wide(text);
    wipe(text);
    auto identity = identityBytes(s.identity);
    m.bytes(identity);
    wipe(identity);
}
View readView(Reader& m) {
    View view;
    view.available = m.flag();
    view.accelerated = int(m.u32());
    view.displays = m.displays();
    return view;
}
State readState(Reader& m) {
    State s;
    s.phase = Phase(m.u8());
    s.stats.viewers = m.u32();
    s.stats.webViewers = m.u32();
    s.stats.bytes = m.u64();
    s.stats.updates = m.u64();
    s.view = readView(m);
    s.problem = m.text();
    return s;
}
bool readPreferences(Reader& m, Preferences& p) {
    const bool encrypted = m.flag();
    p.settings.encrypted = encrypted;
    if (!m.flag()) return false;
    auto text = m.wide();
    const bool complete = parseProfile(text, p);
    wipe(text);
    // Without a usable key, an encrypted server refuses to start.
    parseIdentity(m.bytes(), p.settings.identity);
    p.settings.encrypted = encrypted;
    return complete;
}

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr DWORD nobody = DWORD(-1);
constexpr wchar_t policies[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System";
constexpr wchar_t attentionPolicy[] = L"SoftwareSASGeneration";

// The account that Windows has for services that need few rights, without the
// privileges that would let it act for other accounts.
Handle networkToken() {
    Handle account, limited;
    if (LogonUserW(L"LocalService", L"NT AUTHORITY", nullptr, LOGON32_LOGON_SERVICE, LOGON32_PROVIDER_DEFAULT,
                   &account.value))
        CreateRestrictedToken(account.value, DISABLE_MAX_PRIVILEGE, 0, nullptr, 0, nullptr, 0, nullptr,
                              &limited.value);
    return limited;
}
// Windows then denies the process write access to most of the PC, whatever its
// account may do. It needs none once it is connected to the service.
bool lowerIntegrity(HANDLE process) {
    Handle token;
    TOKEN_MANDATORY_LABEL label{};
    if (!OpenProcessToken(process, TOKEN_ADJUST_DEFAULT, &token.value) ||
        !ConvertStringSidToSidW(L"S-1-16-4096", &label.Label.Sid))
        return false;
    label.Label.Attributes = SE_GROUP_INTEGRITY;
    const bool lowered = SetTokenInformation(token.value, TokenIntegrityLevel, &label,
                                             sizeof(label) + GetLengthSid(label.Label.Sid));
    LocalFree(label.Label.Sid);
    return lowered;
}
// The rights of this service in the session at the PC. Windows shows its
// sign-in screen to nobody else.
Handle desktopToken(DWORD session) {
    Handle own, token;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE, &own.value) &&
        DuplicateTokenEx(own.value, TOKEN_ALL_ACCESS, nullptr, SecurityIdentification, TokenPrimary,
                         &token.value) &&
        !SetTokenInformation(token.value, TokenSessionId, &session, sizeof(session)))
        token.reset();
    return token;
}
bool administrator(HANDLE token) {
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD size = sizeof(sid);
    BOOL member{};
    return CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, sid, &size) &&
           CheckTokenMembership(token, sid, &member) && member;
}

enum class Role { Network, Desktop, App };
// Another process and the thread that reads what it sends.
struct Peer {
    const Role role;
    const unsigned id;
    Pipe pipe;
    Handle process; // Only if the service started it.
    DWORD session = nobody;
    bool ready = false, finished = false;
    bool control = false; // May change settings.
    bool hold = false;    // Shows a password at the moment.
    Rect icon;
    const Clock::time_point since = Clock::now();
    Clock::time_point deadline = Clock::time_point::max();
    std::thread reader;
    Peer(Role role, unsigned id, Handle pipe, size_t largest, DWORD patience)
        : role(role), id(id), pipe(std::move(pipe), largest, patience) {}
    ~Peer() {
        pipe.close();
        if (reader.joinable()) reader.join();
    }
};
// Wait longer each time a process fails soon after it was started.
struct Restart {
    unsigned failures = 0;
    Clock::time_point next{};
    void after(const Peer& peer) {
        const auto now = Clock::now();
        if (now - peer.since > 30s) failures = 0;
        next = now + std::min<Clock::duration>(250ms * (1 << std::min(failures++, 8u)), 30s);
    }
};

// One thread makes every decision. The others only hand it work.
class Supervisor {
    std::mutex guard;
    std::condition_variable arrived, space;
    std::deque<std::function<void()>> work;
    std::atomic<bool> ending{};
    std::atomic<unsigned> last{};

    std::list<std::shared_ptr<Peer>> peers;
    Peer *network{}, *desktop{};
    Restart networkRestart, desktopRestart, appRestart;
    std::shared_ptr<Peer> spare; // Waits for the next app. Guarded by "guard".
    std::thread door;

    const Text owner = setup::owner();
    Preferences prefs;
    std::optional<Preferences> earlier; // Used until the running server has taken the new ones.
    bool known = false;                 // Whether the settings are complete.
    std::atomic<bool> settled{};        // Whether that is certain.
    bool listening = false, removing = false;
    bool manual = false; // Someone is waiting for the server to start.
    unsigned attempts = 0;
    Clock::time_point nextAttempt{}, nextAttention{}, policyEnd = Clock::time_point::max();
    const Clock::time_point started = Clock::now();
    Clock::time_point cleaning = started + 1min, reading = started;
    DWORD console = nobody;
    // Someone chose Exit in this session while this one was at the PC.
    bool resting = false, signedOut = false;
    DWORD restedBy = nobody;
    Stats stats;
    View view;
    std::string problem;
    DWORD undone = setup::updateError(); // Why the last update did not succeed.
    State sent;
    Bytes shown;
    struct Entry {
        std::uint64_t time;
        Text text;
    };
    std::deque<Entry> history;

    void post(std::function<void()> task) {
        std::unique_lock lock(guard);
        space.wait(lock, [&] { return ending || work.size() < 256; });
        work.push_back(std::move(task));
        arrived.notify_one();
    }
    void post(unsigned id, std::function<void(Peer&)> task) {
        post([this, id, task = std::move(task)] {
            for (auto& peer : peers) {
                if (peer->id != id) continue;
                try {
                    task(*peer);
                } catch (const std::exception&) {
                    peer->pipe.close(); // It does not follow the protocol.
                }
                return;
            }
        });
    }
    void read(Peer& peer) {
        peer.reader = std::thread([this, &peer, id = peer.id] {
            const auto process = peer.process.value;
            const bool expected =
                !process || (peer.pipe.accept(process, 20000) && peer.pipe.client() == GetProcessId(process));
            if (expected) post(id, [this](Peer& p) { joined(p); });
            Bytes message;
            while (expected && peer.pipe.receive(message)) {
                post(id, [this, message](Peer& p) mutable {
                    receive(p, message);
                    wipe(message);
                });
                wipe(message);
            }
            post(id, [this](Peer& p) { left(p); });
        });
    }
    template <typename Condition> void broadcast(const Message& m, Condition condition) {
        for (auto& peer : peers)
            if (peer->role == Role::App && peer->ready && condition(*peer)) peer->pipe.send(m);
    }
    void broadcast(const Message& m) {
        broadcast(m, [](const Peer&) { return true; });
    }
    static Message entry(const Entry& e) {
        Message m(ToApp::Log);
        m.u64(e.time);
        m.wide(e.text);
        return m;
    }
    void log(Text text) {
        FILETIME now{};
        GetSystemTimeAsFileTime(&now);
        history.push_back({std::uint64_t(now.dwHighDateTime) << 32 | now.dwLowDateTime, std::move(text)});
        if (history.size() > 256) history.pop_front();
        broadcast(entry(history.back()));
    }

    // Starts another copy of this program that connects through a private pipe.
    Peer* launch(Role role, const wchar_t* argument, const Handle& token, Text desktopName,
                 const wchar_t* rules) {
        const auto pipe = privateName(), program = update::module();
        auto peer = std::make_shared<Peer>(role, ++last, createPipe(pipe, AccessRules(rules)),
                                           2 * 1024 * 1024, 10000);
        // Nothing else that runs under the same account may look into it.
        AccessRules access(L"D:P(A;;GA;;;SY)(A;;0x1000;;;BA)");
        auto line = L"\"" + program + L"\" " + argument + L" " + pipe;
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.lpDesktop = desktopName.data();
        PROCESS_INFORMATION pi{};
        if (!CreateProcessAsUserW(token.value, program.c_str(), line.data(), &access.attributes,
                                  &access.attributes, FALSE, 0, nullptr, update::folderOf(program).c_str(),
                                  &si, &pi)) {
            const auto error = GetLastError();
            peer.reset();
            SetLastError(error);
            return nullptr;
        }
        CloseHandle(pi.hThread);
        peer->process.reset(pi.hProcess);
        peers.push_back(peer);
        read(*peer);
        return peer.get();
    }
    // A process leaves on its own once its pipe closes, or is stopped after a while.
    void retire(Peer*& peer) {
        if (!peer) return;
        peer->pipe.close();
        peer->deadline = Clock::now() + 3s;
        peer = nullptr;
    }
    void sweep() {
        std::erase_if(peers, [](auto& peer) {
            const auto process = peer->process.value;
            if (!process) return peer->finished;
            if (WaitForSingleObject(process, 0) == WAIT_OBJECT_0) return peer->finished;
            if (Clock::now() > peer->deadline) TerminateProcess(process, ERROR_TIMEOUT);
            return false;
        });
    }
    bool leaving(Role role) const {
        return std::any_of(peers.begin(), peers.end(), [&](auto& p) {
            return p->role == role && p.get() != network && p.get() != desktop;
        });
    }

    // Windows may not be able to decrypt the settings right after it started.
    // Until then no app may connect, because it would replace them with its own.
    void recall(Clock::time_point now) {
        reading = now + 2s;
        known = load(prefs);
        load(prefs.settings.identity);
        prefs.settings.encrypted = encryption();
        settled = known || !saved() || now - started > 1min;
    }
    bool wanted() const { return known && prefs.serverEnabled && !resting && !removing; }
    void supervise() {
        sweep();
        const auto now = Clock::now();
        const auto session = WTSGetActiveConsoleSessionId();
        if (session != console) {
            // Whoever enables the service already has the app open. It needs a
            // moment to connect.
            appRestart = {0, now + (console == nobody ? 5s : 0s)};
            desktopRestart = {};
            console = session;
            resting = signedOut = false;
        }
        if (!settled && now >= reading) recall(now);
        if (!wanted()) {
            retire(desktop);
            retire(network);
            forgetListener();
        } else if (!network) {
            if (now >= networkRestart.next && !leaving(Role::Network)) startNetwork();
        } else if (network->ready && !listening && now >= nextAttempt)
            serve();
        if (desktop && (!listening || desktop->session != session)) retire(desktop);
        if (!desktop) {
            view.available = false;
            view.accelerated = -1;
        }
        if (listening && !desktop && session != nobody && now >= desktopRestart.next &&
            !leaving(Role::Desktop))
            startDesktop(session);
        showApp(now);
        if (now > policyEnd) restorePolicy();
        if (now > cleaning) {
            cleaning = Clock::time_point::max();
            setup::cleanUp();
        }
        if (removing && !leaving(Role::Network) && !leaving(Role::Desktop)) {
            setup::forget();
            broadcast(Message(ToApp::Removed));
            ending = true;
        }
        report();
    }
    void report() {
        State s;
        s.phase = !wanted()             ? Phase::Stopped
                  : listening           ? Phase::Listening
                  : attempts && !manual ? Phase::Waiting
                                        : Phase::Starting;
        s.stats = stats;
        s.view = view;
        s.problem = problem;
        if (s == sent) return;
        sent = std::move(s);
        Message m(ToApp::State);
        put(m, sent);
        broadcast(m);
    }

    void startNetwork() {
        const auto token = networkToken();
        // It may only connect to the pipe. Creating further instances takes another right.
        if (token)
            network = launch(Role::Network, L"--server", token, L"", L"D:P(A;;GA;;;SY)(A;;0x12019b;;;LS)");
        if (!network) {
            const auto error = GetLastError();
            networkRestart.next = Clock::now() + 5s;
            log(L"Windows could not start the server (error " + std::to_wstring(error) + L")");
        }
    }
    void startDesktop(DWORD session) {
        const auto token = desktopToken(session);
        if (token)
            desktop = launch(Role::Desktop, L"--desktop", token, L"winsta0\\default", L"D:P(A;;GA;;;SY)");
        if (desktop)
            desktop->session = session;
        else
            desktopRestart.next = Clock::now() + 1s; // Windows may still be preparing the session.
    }
    void serve() {
        nextAttempt = Clock::time_point::max();
        Message m(ToNetwork::Serve);
        put(m, prefs);
        network->pipe.send(m);
        wipe(m);
    }
    void forgetListener() {
        listening = false;
        attempts = 0;
        nextAttempt = {};
        stats = {};
        earlier.reset();
    }
    // Copies a handle into another process and returns its value there.
    static std::uint64_t give(HANDLE handle, const Peer& peer, DWORD access = 0) {
        HANDLE theirs{};
        DuplicateHandle(GetCurrentProcess(), handle, peer.process.value, &theirs, access, FALSE,
                        access ? 0 : DUPLICATE_SAME_ACCESS);
        return reinterpret_cast<std::uintptr_t>(theirs);
    }
    void joined(Peer& peer) {
        if (&peer == network) {
            peer.ready = true;
            if (!lowerIntegrity(peer.process.value)) log(L"The server runs without its integrity limit");
        } else if (&peer == desktop && network) {
            peer.ready = true;
            // Images and input pass between these two directly.
            const auto [first, second] = connectedPipes();
            Message connect(ToDesktop::Connect);
            connect.u64(give(first.value, peer));
            connect.u64(give(network->process.value, peer, PROCESS_DUP_HANDLE));
            peer.pipe.send(connect);
            shown.clear();
            show();
            Message serve(ToNetwork::Desktop);
            serve.u64(give(second.value, *network));
            network->pipe.send(serve);
        }
    }
    void left(Peer& peer) {
        peer.finished = true;
        peer.deadline = std::min(peer.deadline, Clock::now() + 3s);
        if (&peer == network) {
            network = nullptr;
            networkRestart.after(peer);
            forgetListener();
        } else if (&peer == desktop) {
            desktop = nullptr;
            desktopRestart.after(peer);
        }
        if (peer.role == Role::App) show();
    }
    // Tells the desktop process what to share.
    void show() {
        if (!desktop || !desktop->ready) return;
        Message m(ToDesktop::Show);
        m.u16(unsigned(prefs.selected.size()));
        for (auto& id : prefs.selected)
            m.wide(id);
        m.u8(unsigned(prefs.fps));
        m.u8(prefs.acceleration);
        m.u8(prefs.settings.viewOnly);
        bool hold = false;
        Rect icon;
        for (auto& peer : peers) {
            if (peer->finished) continue;
            hold |= peer->hold;
            if (peer->session == console && !peer->icon.empty()) icon = peer->icon;
        }
        m.u8(hold);
        m.area(icon);
        if (m == shown) return;
        shown = m;
        desktop->pipe.send(m);
    }

    // Whoever is at the PC can see at any time whether it is shared.
    void showApp(Clock::time_point now) {
        if (console == nobody || resting || signedOut || removing) return;
        for (auto& peer : peers)
            if (peer->role == Role::App && peer->session == console && !peer->finished) {
                // A new version replaces the app within this time.
                if (now - peer->since > 1min) appRestart.failures = 0;
                appRestart.next = now + 5s;
                return;
            }
        if (now < appRestart.next) return;
        appRestart.next = now + 1s;
        Handle token;
        if (!WTSQueryUserToken(console, &token.value)) return; // Nobody has signed in.
        // Their settings are not there yet right after they signed in.
        HKEY own{};
        if (RegOpenKeyExW(HKEY_USERS, setup::account(token.value).c_str(), 0, KEY_READ, &own)) return;
        RegCloseKey(own);
        appRestart.next =
            now + std::min<Clock::duration>(5s * (1 << 2 * std::min(appRestart.failures++, 4u)), 10min);
        void* environment{};
        if (!CreateEnvironmentBlock(&environment, token.value, FALSE)) return;
        const auto program = update::module();
        auto line = L"\"" + program + L"\" --startup";
        Text place = L"winsta0\\default";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.lpDesktop = place.data();
        PROCESS_INFORMATION pi{};
        if (CreateProcessAsUserW(token.value, program.c_str(), line.data(), nullptr, nullptr, FALSE,
                                 CREATE_UNICODE_ENVIRONMENT, environment, update::folderOf(program).c_str(),
                                 &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        DestroyEnvironmentBlock(environment);
    }
    // Everyone at this PC may connect, but only the owner and administrators
    // can change anything.
    std::shared_ptr<Peer> open(bool first) {
        auto end =
            createPipe(pipeName, AccessRules(L"D:P(A;;GA;;;SY)(A;;0x12019b;;;BA)(A;;0x12019b;;;IU)"), first);
        return end ? std::make_shared<Peer>(Role::App, ++last, std::move(end), 65536, 2000) : nullptr;
    }
    // Another instance is always ready for the next app.
    void admit(std::shared_ptr<Peer> peer) {
        bool first = !peer;
        auto next = [&](std::shared_ptr<Peer> instance) {
            while (!instance && !ending) {
                std::this_thread::sleep_for(250ms);
                instance = open(first);
            }
            first = false;
            std::lock_guard lock(guard);
            return spare = ending ? nullptr : std::move(instance);
        };
        while (!settled && !ending)
            std::this_thread::sleep_for(20ms);
        for (peer = next(std::move(peer)); peer;) {
            const bool connected = peer->pipe.accept();
            auto guest = std::exchange(peer, next(open(false)));
            Bytes hello;
            if (!connected || !guest->pipe.receive(hello, 2000) || hello != Message(FromApp::Hello)) continue;
            const auto token = guest->pipe.clientToken();
            guest->session = guest->pipe.clientSession();
            guest->control = token && (administrator(token.value) || setup::account(token.value) == owner);
            post([this, guest] { welcome(guest); });
        }
    }
    void welcome(const std::shared_ptr<Peer>& peer) {
        const auto apps =
            std::count_if(peers.begin(), peers.end(), [](auto& p) { return p->role == Role::App; });
        if (apps >= 16) return;
        // Large enough for a new version of the program.
        if (peer->control) peer->pipe.allow(101 * 1024 * 1024);
        peers.push_back(peer);
        peer->ready = true;
        resting = false;
        if (undone && peer->control) {
            Message failed(ToApp::Failed);
            failed.u32(std::exchange(undone, 0));
            peer->pipe.send(failed);
        }
        introduce(peer.get());
        for (auto& e : history)
            peer->pipe.send(entry(e));
        Message m(ToApp::State);
        put(m, sent);
        peer->pipe.send(m);
        read(*peer);
    }
    // Sends the settings to one app, or to all of them.
    void introduce(const Peer* only, const Peer* except = nullptr) {
        for (bool control : {false, true}) {
            auto visible = prefs;
            visible.settings.identity = {};
            if (!control && known) visible.settings.password.value.fill('*');
            Message m(ToApp::Profile);
            m.wide(SLATE_VERSION);
            m.u8(control);
            m.u8(!prefs.settings.identity.key.empty());
            put(m, visible);
            broadcast(
                m, [&](const Peer& p) { return p.control == control && (only ? &p == only : &p != except); });
            wipe(m);
        }
    }

    void receive(Peer& peer, const Bytes& message) {
        Reader m(message);
        switch (peer.role) {
        case Role::Network:
            return fromNetwork(peer, m);
        case Role::Desktop:
            return fromDesktop(peer, m);
        case Role::App:
            return fromApp(peer, m);
        }
    }
    // Viewers can influence these messages, so trust nothing about them.
    void fromNetwork(Peer& peer, Reader& m) {
        if (&peer != network) return;
        switch (FromNetwork(m.u8())) {
        case FromNetwork::Listening:
            listening = true;
            manual = false;
            attempts = 0;
            problem.clear();
            for (auto& line :
                 earlier ? announcement(earlier->settings, prefs.settings) : announcement(prefs.settings))
                log(line);
            earlier.reset();
            break;
        case FromNetwork::Refused: {
            const bool again = m.flag();
            const auto reason = m.text();
            const bool running = m.flag();
            if (earlier)
                restore(running, reason);
            else
                refused(again, reason);
            break;
        }
        case FromNetwork::Stats:
            stats.viewers = m.u32();
            stats.webViewers = std::min(stats.viewers, m.u32());
            stats.bytes = m.u64();
            stats.updates = m.u64();
            break;
        case FromNetwork::Log: {
            auto text = m.text().substr(0, 200);
            std::replace_if(text.begin(), text.end(), [](char c) { return c < 32 || c > 126; }, '?');
            log(widen(text));
            break;
        }
        case FromNetwork::Paste: {
            Message paste(ToApp::Paste);
            put(paste, m.text());
            if (prefs.settings.clipboard && !prefs.settings.viewOnly)
                broadcast(paste, [&](const Peer& p) { return p.control && p.session == console; });
            break;
        }
        }
    }
    void refused(bool again, const std::string& reason) {
        ++attempts;
        nextAttempt = Clock::now() + (!again ? 60s : attempts < 10 ? 1s : 5s);
        // Windows can need a moment to release a port that was just in use.
        if (again && attempts < (manual ? 10u : 3u)) return;
        if (problem != reason) log(widen(reason));
        problem = reason;
        if (!manual) return;
        manual = prefs.serverEnabled = false;
        save(prefs);
        introduce(nullptr);
    }
    // The server could not take the new settings. Continue with the earlier ones.
    void restore(bool running, const std::string& reason) {
        prefs = std::move(*earlier);
        if (!running) forgetListener(); // It lost its ports. Try to get them back.
        earlier.reset();
        manual = false;
        store();
        problem = reason + (running ? " Nothing has changed." : "");
        log(widen(problem));
        show();
        introduce(nullptr);
    }
    bool store() {
        encryption(prefs.settings.encrypted);
        return save(prefs) && (prefs.settings.identity.key.empty() || save(prefs.settings.identity));
    }
    void fromDesktop(Peer& peer, Reader& m) {
        if (&peer != desktop) return;
        switch (FromDesktop(m.u8())) {
        case FromDesktop::View:
            view = readView(m);
            break;
        case FromDesktop::Attention:
            attention();
            break;
        }
    }
    void fromApp(Peer& peer, Reader& m) {
        const auto kind = FromApp(m.u8());
        // Anyone at the PC may stop others from watching.
        if (peer.control || peer.session == console) {
            switch (kind) {
            case FromApp::Disconnect:
                if (network) network->pipe.send(Message(ToNetwork::Disconnect));
                return;
            case FromApp::Icon:
                peer.icon = m.area();
                return show();
            case FromApp::Exit:
                resting = true;
                restedBy = peer.session;
                return log(L"Sharing is off until Slate VNC opens again or someone signs out");
            case FromApp::Leave:
                signedOut = signedOut || peer.session == console;
                return;
            default:
                break;
            }
        }
        if (!peer.control) return;
        switch (kind) {
        case FromApp::Configure:
            return configure(peer, m);
        case FromApp::Encrypt:
            if (wanted()) break; // Not while viewers rely on it.
            encryption(prefs.settings.encrypted = m.flag());
            introduce(nullptr, &peer);
            break;
        case FromApp::Hold:
            peer.hold = m.flag();
            return show();
        case FromApp::Copy:
            if (network && prefs.settings.clipboard && peer.session == console) {
                Message copy(ToNetwork::Copy);
                put(copy, m.text());
                network->pipe.send(copy);
            }
            break;
        case FromApp::ClearLog:
            history.clear();
            break;
        case FromApp::Update: {
            const auto package = m.bytes();
            const auto error = stats.viewers ? DWORD(update::viewersConnected)
                                             : setup::stage({package.begin(), package.end()});
            cleaning = Clock::time_point::max(); // The new version tidies up.
            if (!error) break;
            Message failed(ToApp::Failed);
            failed.u32(error);
            peer.pipe.send(failed);
            break;
        }
        case FromApp::Remove:
            removing = true;
            break;
        default:
            break;
        }
    }
    void configure(Peer& peer, Reader& m) {
        Preferences next;
        const bool someone = m.flag();
        if (!readPreferences(m, next)) return;
        // Viewers remember the key, so it stays the same.
        if (!prefs.settings.identity.key.empty()) next.settings.identity = prefs.settings.identity;
        const bool same = known && sameListener(prefs.settings, next.settings);
        const bool starting = next.serverEnabled && !(same && wanted());
        const bool stopping = wanted() && !next.serverEnabled;
        if (starting && stats.viewers) {
            // Whoever changed this did not know yet that someone has connected.
            problem = viewersRemain;
            return introduce(&peer);
        }
        // A running server takes new settings without a restart.
        const bool changing = starting && listening && !earlier;
        auto before = std::exchange(prefs, std::move(next));
        known = true;
        problem.clear();
        if (!store()) problem = "Windows could not save the settings";
        if (starting) {
            manual = someone;
            if (!loopback(prefs.settings) && !setup::allowConnections(update::module()))
                log(L"Windows Firewall did not accept a rule for Slate VNC. Viewers may be unable to "
                    L"connect");
            if (changing) {
                earlier = std::move(before);
                serve();
            } else {
                retire(network);
                retire(desktop);
                forgetListener();
                networkRestart = {};
            }
        }
        if (stopping) log(L"Server stopped");
        show();
        introduce(nullptr, &peer);
    }

    // Asks Windows for Ctrl+Alt+Del. It accepts this from a service only if a
    // policy says so. Set that for a moment unless an administrator has.
    void attention() {
        if (Clock::now() < nextAttention) return;
        nextAttention = Clock::now() + 1s;
        DWORD allowed{}, size = sizeof(allowed);
        const bool decided = RegGetValueW(HKEY_LOCAL_MACHINE, policies, attentionPolicy, RRF_RT_REG_DWORD,
                                          nullptr, &allowed, &size) == ERROR_SUCCESS;
        if (decided && !(allowed & 1))
            return log(L"A Windows policy does not let services send Ctrl+Alt+Del");
        if (!decided || policyEnd != Clock::time_point::max()) {
            if (!setup::markPolicy(true)) return;
            allowed = 1;
            RegSetKeyValueW(HKEY_LOCAL_MACHINE, policies, attentionPolicy, REG_DWORD, &allowed,
                            sizeof(allowed));
            policyEnd = Clock::now() + 3s;
        }
        if (HMODULE library = LoadLibraryExW(L"sas.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
            using Send = void(WINAPI*)(BOOL);
            if (auto send =
                    reinterpret_cast<Send>(reinterpret_cast<void*>(GetProcAddress(library, "SendSAS"))))
                send(FALSE);
            FreeLibrary(library);
        }
    }
    void restorePolicy() {
        policyEnd = Clock::time_point::max();
        if (setup::markPolicy(false)) RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, policies, attentionPolicy);
    }

  public:
    Supervisor() {
        restorePolicy(); // In case the PC lost power in the wrong moment.
        log(L"Slate VNC " SLATE_VERSION L" started as a Windows service");
        if (undone) log(L"The last update was undone. " + update::installProblem(undone).reason);
        door = std::thread([this, first = open(true)]() mutable { admit(std::move(first)); });
    }
    void stop() {
        std::lock_guard lock(guard);
        ending = true;
        arrived.notify_all();
        space.notify_all();
    }
    void sessionChanged(DWORD event, DWORD session) {
        post([this, event, session] {
            if (event == WTS_SESSION_LOGOFF && session == restedBy) resting = false;
            if (event == WTS_SESSION_LOGON && session == console) {
                signedOut = false;
                appRestart = {};
            }
        });
    }
    void run() {
        while (!ending) {
            supervise();
            std::function<void()> next;
            {
                std::unique_lock lock(guard);
                arrived.wait_for(lock, 250ms, [&] { return ending || !work.empty(); });
                if (!work.empty()) {
                    next = std::move(work.front());
                    work.pop_front();
                }
            }
            space.notify_one();
            if (next) next();
        }
        stop();
        {
            std::lock_guard lock(guard);
            if (spare) spare->pipe.close();
        }
        door.join();
        retire(desktop);
        retire(network);
        while (leaving(Role::Network) || leaving(Role::Desktop)) {
            for (auto& peer : peers)
                peer->finished = true; // Nobody handles their messages any more.
            sweep();
            std::this_thread::sleep_for(20ms);
        }
        peers.clear();
        if (policyEnd != Clock::time_point::max()) restorePolicy();
    }
};

SERVICE_STATUS_HANDLE status;
void report(DWORD state, DWORD error = ERROR_SUCCESS) {
    SERVICE_STATUS s{};
    s.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    s.dwCurrentState = state;
    s.dwWin32ExitCode = error;
    if (state == SERVICE_RUNNING)
        s.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SESSIONCHANGE;
    else if (state != SERVICE_STOPPED)
        s.dwWaitHint = 15000;
    SetServiceStatus(status, &s);
}
DWORD WINAPI control(DWORD code, DWORD event, void* data, void* context) {
    auto& supervisor = *static_cast<std::unique_ptr<Supervisor>*>(context);
    switch (code) {
    case SERVICE_CONTROL_STOP:
        report(SERVICE_STOP_PENDING);
        if (supervisor) supervisor->stop();
        return NO_ERROR;
    case SERVICE_CONTROL_SESSIONCHANGE:
        if (supervisor)
            supervisor->sessionChanged(event, static_cast<WTSSESSION_NOTIFICATION*>(data)->dwSessionId);
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}
void WINAPI serve(DWORD, LPWSTR*) {
    static std::unique_ptr<Supervisor> supervisor;
    status = RegisterServiceCtrlHandlerExW(setup::serviceName, control, &supervisor);
    if (!status) return;
    report(SERVICE_START_PENDING);
    try {
        supervisor = std::make_unique<Supervisor>();
        report(SERVICE_RUNNING);
        supervisor->run();
        report(SERVICE_STOPPED);
    } catch (const std::exception&) {
        // Windows starts the service again. The other processes leave on their own.
        TerminateProcess(GetCurrentProcess(), ERROR_UNHANDLED_EXCEPTION);
    }
}
} // namespace

int runService() {
    Text name = setup::serviceName;
    SERVICE_TABLE_ENTRYW table[]{{name.data(), serve}, {nullptr, nullptr}};
    return StartServiceCtrlDispatcherW(table) ? ERROR_SUCCESS : int(GetLastError());
}

bool command(const Text& line, DWORD& result) {
    const auto space = line.find(L' ');
    const auto action = line.substr(0, space), argument = space == Text::npos ? L"" : line.substr(space + 1);
    auto run = [&]() -> std::optional<DWORD> {
        if (action == L"--service") return runService();
        if (action == L"--server") return runNetwork(argument);
        if (action == L"--desktop") return runDesktop(argument);
        if (action == L"--service-install") return setup::install(argument);
        if (action == L"--service-remove") return setup::remove();
        if (action == L"--service-update") return setup::replace(argument);
        return {};
    };
    if (line.rfind(L"--se", 0) && line.rfind(L"--desktop ", 0)) return false;
    // Nobody could close an error message in a session without a desktop.
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    try {
        const auto code = run();
        result = code.value_or(ERROR_INVALID_PARAMETER);
    } catch (const std::exception&) {
        result = ERROR_GEN_FAILURE;
    }
    return true;
}
} // namespace slate::service
