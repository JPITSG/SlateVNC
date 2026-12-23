#include "server.hpp"
#include "encoding.hpp"
#include "tls.hpp"
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace slate {
using namespace std::chrono_literals;
namespace {
using Clock = std::chrono::steady_clock;
#ifdef _WIN32
using Socket = SOCKET;
constexpr Socket invalid = INVALID_SOCKET;
using Len = int;
void closeSocket(Socket s) {
    closesocket(s);
}
bool setNonBlocking(Socket s) {
    u_long on = 1;
    return !ioctlsocket(s, FIONBIO, &on);
}
bool wouldBlock() {
    return WSAGetLastError() == WSAEWOULDBLOCK;
}
#else
using Socket = int;
constexpr Socket invalid = -1;
using Len = socklen_t;
void closeSocket(Socket s) {
    close(s);
}
bool setNonBlocking(Socket s) {
    int flags = fcntl(s, F_GETFL);
    return flags >= 0 && !fcntl(s, F_SETFL, flags | O_NONBLOCK);
}
bool wouldBlock() {
    return errno == EAGAIN || errno == EWOULDBLOCK;
}
#endif
void option(Socket s, int level, int key, int value) {
    setsockopt(s, level, key, reinterpret_cast<const char*>(&value), sizeof(value));
}
constexpr int sendBuffer = 256 * 1024;
// Encrypt four TLS records per send, so the network stays busy meanwhile.
constexpr size_t sealBatch = 4 * 16384;
struct Closed {};
struct Wire {
    Socket socket;
    const std::atomic<bool>& cancel;
    Clock::time_point deadline;
    std::atomic<std::uint64_t>& sent;
    char input[4096]{};
    size_t pos = 0, end = 0;
    // One session serves the reading and the writing thread. Hold the lock only
    // while encrypting or decrypting, never while waiting for the network.
    std::optional<TlsSession> tls{};
    std::mutex tlsLock{};
    Bytes sealed{};
    // Share one writer wakeup across SetPixelFormat, SetEncodings and
    // FramebufferUpdateRequest. Never wait for another byte to complete a batch.
    bool setupFollows(int type) const {
        if ((type != 0 && type != 2) || pos == end) return false;
        const auto* next = reinterpret_cast<const Byte*>(input + pos);
        size_t available = end - pos;
        if (next[0] == 3) return available >= 10;
        if (type != 0 || next[0] != 2 || available < 4) return false;
        unsigned count = (next[2] << 8) | next[3];
        return available >= 4 + 4 * count;
    }
    // Windows does not promise that shutdown() wakes a blocked recv() or send()
    // in another thread. Without that, a viewer that keeps its side open could
    // hold up Stop indefinitely. Wait in short steps and check for ourselves.
    void wait(bool output, Clock::time_point limit) const {
        for (;;) {
            if (cancel || Clock::now() > limit) throw Closed{};
            fd_set set;
            FD_ZERO(&set);
            FD_SET(socket, &set);
            timeval step{0, 100000};
            // The next call on the socket reports any error found here.
            if (select(int(socket) + 1, output ? nullptr : &set, output ? &set : nullptr, nullptr, &step))
                return;
        }
    }
    // Returns -1 when nothing has arrived and 0 when nothing more will.
    int fetch(void* p, size_t n) const {
        if (cancel) return 0;
        int got = recv(socket, static_cast<char*>(p), int(n), 0);
        return got < 0 && !wouldBlock() ? 0 : got;
    }
    size_t receive(char* p, size_t n) {
        for (;;) {
            int got;
            if (tls) {
                std::lock_guard guard(tlsLock);
                got = tls->read(p, n);
            } else
                got = fetch(p, n);
            if (got > 0) return size_t(got);
            if (!got) throw Closed{};
            wait(false, deadline);
        }
    }
    // Everything after this call is encrypted.
    void encrypt(const TlsServer& server) {
        tls.emplace(server, [this](void* p, size_t n) { return fetch(p, n); });
        for (;;) {
            int done = tls->handshake(sealed);
            transmit(sealed); // Includes the alert that explains a failure.
            sealed.clear();
            if (done > 0) return;
            if (!done) throw Closed{};
            wait(false, deadline);
        }
    }
    void read(void* output, size_t n) {
        char* p = static_cast<char*>(output);
        while (n) {
            if (pos == end) {
                // Keep authentication reads exact. Once connected, receive
                // input events and update requests together when available.
                bool handshake = deadline != Clock::time_point::max();
                if (handshake && Clock::now() > deadline) throw Closed{};
                if (handshake || n >= sizeof(input)) {
                    auto got = receive(p, n);
                    p += got;
                    n -= got;
                    continue;
                }
                end = receive(input, sizeof(input));
                pos = 0;
            }
            auto take = std::min(n, end - pos);
            std::memcpy(p, input + pos, take);
            pos += take;
            p += take;
            n -= take;
        }
    }
    Byte u8() {
        Byte b;
        read(&b, 1);
        return b;
    }
    unsigned u16() {
        Byte b[2];
        read(b, 2);
        return (b[0] << 8) | b[1];
    }
    std::uint32_t u32() {
        auto hi = u16();
        return (hi << 16) | u16();
    }
    void skip(size_t n) {
        Byte scratch[512];
        while (n) {
            auto m = std::min(n, sizeof(scratch));
            read(scratch, m);
            n -= m;
        }
    }
    Rect area() { return {int(u16()), int(u16()), int(u16()), int(u16())}; }
    // Notices a viewer that leaves while nobody reads what it sends.
    void check() {
        char next;
        const auto n = recv(socket, &next, 1, MSG_PEEK);
        if (!n || (n < 0 && !wouldBlock())) throw Closed{};
    }
    void write(View v) {
        if (!tls) return transmit(v);
        while (!v.empty()) {
            auto part = v.first(std::min(v.size(), sealBatch));
            {
                std::lock_guard guard(tlsLock);
                if (!tls->write(part, sealed)) throw Closed{};
            }
            transmit(sealed);
            sealed.clear();
            v = v.subspan(part.size());
        }
    }
    void transmit(View v) {
        while (!v.empty()) {
#ifdef _WIN32
            int flags = 0;
#else
            int flags = MSG_NOSIGNAL;
#endif
            // Bound the system memory used to buffer each call.
            int n = send(socket, reinterpret_cast<const char*>(v.data()),
                         int(std::min<size_t>(v.size(), sendBuffer)), flags);
            if (n < 0 && wouldBlock()) {
                // Drop a viewer that accepts nothing for this long.
                wait(true, Clock::now() + 8s);
                continue;
            }
            if (n <= 0) throw Closed{};
            sent.fetch_add(n, std::memory_order_relaxed);
            v = v.subspan(n);
        }
    }
};
struct Command {
    int type{};
    Format format;
    std::vector<int> encodings;
    Rect area;
    std::uint32_t flags{};
    Bytes payload;
};
struct Options {
    int encoding = Raw;
    bool copy = false, zlib = false, rre = false;
    bool cursor = false, position = false, resize = false, extended = false, continuous = false,
         fence = false;
    void set(const std::vector<int>& enc) {
        auto has = [&](int e) { return std::find(enc.begin(), enc.end(), e) != enc.end(); };
        auto best = std::find_if(enc.begin(), enc.end(), supported);
        encoding = best == enc.end() ? Raw : *best;
        copy = has(CopyRect);
        zlib = has(Zlib);
        rre = has(Rre);
        cursor = has(RichCursor);
        position = cursor && has(PointerPos);
        resize = has(DesktopSize);
        extended = has(ExtendedSize);
        continuous = has(Continuous);
        fence = has(Fence);
    }
};
Packet sizePacket(Rect screen, bool extended, bool denied = false) {
    Packet p;
    p.update(1);
    p.rect({int(denied), int(denied), screen.w, screen.h}, extended ? ExtendedSize : DesktopSize);
    if (extended) {
        p.u32(1u << 24); // one logical screen
        p.u32(0);
        p.u32(0);
        p.u16(screen.w);
        p.u16(screen.h);
        p.u32(0);
    }
    return p;
}
Packet fencePacket(std::uint32_t flags, View payload) {
    Packet p;
    p.u32(248u << 24);
    p.u32(flags);
    p.u8(unsigned(payload.size()));
    p.append(payload);
    return p;
}
constexpr unsigned maxClipboard = 1024 * 1024;
} // namespace

struct Server::Impl {
    Events& events;
    const bool patient;
    Settings config;
    std::unique_ptr<TlsServer> secure; // Every connection must use it when present.
    Socket listener = invalid;
    std::thread acceptor;
    std::atomic<bool> closing{true};
    std::atomic<unsigned> viewers{};
    std::atomic<std::uint64_t> bytes{}, updates{};
    std::mutex state, peersLock;
    std::condition_variable wake;
    Layout layout;
    std::uint64_t epoch{}, clipSerial{};
    std::shared_ptr<const Frame> frame;
    std::string clip;
    unsigned waiting = 0; // Viewers with an unanswered request or a stream.
    Clock::time_point lastWaited{};
    bool paused = false;
    struct Peer {
        Socket socket;
        ClientId id;
        std::string name;
        std::atomic<bool> cancel{};
        std::atomic<std::uint64_t> shown{};
        Byte blockedButtons{};
        std::deque<Command> queue;
        Peer(Socket s, ClientId id, const char* host) : socket(s), id(id), name(host) {}
        void end() {
            if (!cancel.exchange(true)) shutdown(socket, 2);
        }
        ~Peer() { closeSocket(socket); }
    };
    // Keep a reader ready for the first greeting. Grow only for concurrent
    // connections and give each session a fresh socket, queue and input state.
    struct Slot {
        std::thread reader;
        std::condition_variable ready;
        std::optional<Peer> peer;
    };
    ClientId next = 0;
    std::array<Slot, 6> slots;
    std::map<std::string, std::deque<Clock::time_point>> attempts;
    Impl(Events& e, bool patient) : events(e), patient(patient) {
#ifdef _WIN32
        WSADATA w{};
        if (WSAStartup(MAKEWORD(2, 2), &w)) throw std::runtime_error("Winsock unavailable");
#endif
    }
    ~Impl() {
        stop();
#ifdef _WIN32
        WSACleanup();
#endif
    }
    void drop(Peer* except = nullptr) {
        std::lock_guard lock(peersLock);
        for (auto& slot : slots)
            if (slot.peer && &*slot.peer != except) slot.peer->end();
        wake.notify_all();
    }
    void stop() {
        closing = true;
        if (acceptor.joinable()) acceptor.join();
        if (listener != invalid) {
            closeSocket(listener);
            listener = invalid;
        }
        drop();
        for (auto& slot : slots) {
            slot.ready.notify_one();
            if (slot.reader.joinable()) slot.reader.join();
        }
        config = Settings{};
        secure.reset();
        std::lock_guard lock(state);
        frame.reset();
        clip.clear();
    }
    void start(const Settings& s) {
        if (!closing) throw std::runtime_error("Server already running");
        if (!s.password.valid()) throw std::runtime_error("Set an eight-character VNC password");
        if (s.port < 1 || s.port > 65535) throw std::runtime_error("Port must be 1 to 65535");
        sockaddr_storage addr{};
        int family = s.address.find(':') == std::string::npos ? AF_INET : AF_INET6;
        addr.ss_family = static_cast<unsigned short>(family);
        auto& v4 = reinterpret_cast<sockaddr_in&>(addr);
        auto& v6 = reinterpret_cast<sockaddr_in6&>(addr);
        if (family == AF_INET)
            v4.sin_port = htons(static_cast<unsigned short>(s.port));
        else
            v6.sin6_port = htons(static_cast<unsigned short>(s.port));
        if (inet_pton(family, s.address.c_str(),
                      family == AF_INET ? (void*)&v4.sin_addr : (void*)&v6.sin6_addr) != 1)
            throw std::runtime_error("Enter an IPv4 or IPv6 address");
        if (s.encrypted) secure = std::make_unique<TlsServer>(s.identity);
        config = s;
        listener = socket(family, SOCK_STREAM, IPPROTO_TCP);
        if (listener == invalid) {
            stop();
            throw std::runtime_error("Cannot create TCP listener");
        }
#ifdef _WIN32
        option(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
        option(listener, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
        if (family == AF_INET6) option(listener, IPPROTO_IPV6, IPV6_V6ONLY, 1);
        if (bind(listener, reinterpret_cast<sockaddr*>(&addr), family == AF_INET ? sizeof(v4) : sizeof(v6)) ||
            listen(listener, 8) || !setNonBlocking(listener)) {
            stop();
            throw BindError("Address or port unavailable. Check your adapter or retry shortly.");
        }
        bytes = 0;
        updates = 0;
        closing = false;
        try {
            startReader(slots.front());
            acceptor = std::thread([this] { acceptLoop(); });
        } catch (...) {
            stop();
            throw;
        }
    }
    void startReader(Slot& slot) {
        slot.reader = std::thread([this, &slot] {
            std::unique_lock lock(peersLock);
            for (;;) {
                slot.ready.wait(lock, [&] { return closing || slot.peer; });
                if (closing) {
                    slot.peer.reset();
                    return;
                }
                lock.unlock();
                session(*slot.peer);
                if (closing) release(slot.peer->socket);
                lock.lock();
                slot.peer.reset();
            }
        });
    }
    // Windows keeps a port busy until every viewer has closed its side. Give
    // them a moment to notice the end, then make way for the next start.
    static void release(Socket s) {
        std::this_thread::sleep_for(100ms);
        const linger reset{1, 0};
        setsockopt(s, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&reset), sizeof(reset));
    }
    void acceptLoop() {
        while (!closing) {
            fd_set set;
            FD_ZERO(&set);
            FD_SET(listener, &set);
            timeval timeoutVal{0, 100000};
            int ready = select(int(listener) + 1, &set, nullptr, nullptr, &timeoutVal);
            if (ready <= 0) continue;
            std::lock_guard lock(peersLock);
            if (closing) return;
            sockaddr_storage addr{};
            Len len = sizeof(addr);
            Socket s = accept(listener, reinterpret_cast<sockaddr*>(&addr), &len);
            if (s == invalid) continue;
            char host[INET6_ADDRSTRLEN]{};
            const void* ip = addr.ss_family == AF_INET
                                 ? (void*)&reinterpret_cast<sockaddr_in*>(&addr)->sin_addr
                                 : (void*)&reinterpret_cast<sockaddr_in6*>(&addr)->sin6_addr;
            inet_ntop(addr.ss_family, ip, host, sizeof(host));
            auto slot = std::find_if(slots.begin(), slots.end(), [](auto& s) { return !s.peer; });
            bool allow = slot != slots.end();
            {
                std::lock_guard guard(state);
                auto now = Clock::now();
                std::erase_if(attempts,
                              [now](auto& it) { return it.second.empty() || it.second.back() + 60s < now; });
                allow =
                    allow && (patient || layout.valid()) && (attempts.size() < 1024 || attempts.count(host));
                if (allow) {
                    auto& q = attempts[host];
                    while (!q.empty() && q.front() + 60s < now)
                        q.pop_front();
                    if (q.size() >= 5)
                        allow = false;
                    else
                        q.push_back(now);
                }
            }
            if (!allow || !setNonBlocking(s)) {
                closeSocket(s);
                continue;
            }
            option(s, IPPROTO_TCP, TCP_NODELAY, 1);
            option(s, SOL_SOCKET, SO_KEEPALIVE, 1);
            option(s, SOL_SOCKET, SO_SNDBUF, sendBuffer);
            try {
                if (!slot->reader.joinable()) startReader(*slot);
                slot->peer.emplace(s, ++next, host);
                slot->ready.notify_one();
            } catch (...) {
                closeSocket(s);
            }
        }
    }
    // VeNCrypt 0.2 with its X509Vnc type: TLS first, then the password as usual.
    // It is the only offer, so a viewer cannot fall back to an open connection.
    void encrypt(Peer& peer, Wire& wire, int minor) {
        constexpr Byte vencrypt = 19;
        constexpr std::uint32_t x509Vnc = 261;
        try {
            Packet p;
            if (minor < 7) {
                p.u32(0);
                p.text("This server requires encryption");
                wire.write(p);
                throw Closed{};
            }
            p.u8(1);
            p.u8(vencrypt);
            wire.write(p);
            if (wire.u8() != vencrypt) throw Closed{};
            p.clear();
            p.u16(2); // Version 0.2
            wire.write(p);
            bool known = wire.u16() == 2;
            p.clear();
            p.u8(known ? 0 : 255);
            if (known) {
                p.u8(1);
                p.u32(x509Vnc);
            }
            wire.write(p);
            if (!known) throw Closed{};
            known = wire.u32() == x509Vnc;
            wire.write(Bytes{Byte(known)});
            if (!known) throw Closed{};
            wire.encrypt(*secure);
        } catch (const Closed&) {
            if (!peer.cancel)
                events.log("No encrypted session with " + peer.name +
                           ". Its viewer may not support VeNCrypt X509Vnc.");
            throw;
        }
        // Leave time to check an unknown certificate and enter the password.
        wire.deadline = Clock::now() + 60s;
    }
    void authenticate(Peer& peer, Wire& wire) {
        constexpr char version[] = "RFB 003.008\n";
        wire.write({reinterpret_cast<const Byte*>(version), 12});
        // Generate a fresh challenge during version negotiation, and compute
        // the expected reply while the viewer processes the challenge.
        const Block nonce = challenge();
        char data[12];
        wire.read(data, 12);
        if (std::memcmp(data, "RFB 003.", 8) || data[11] != '\n' ||
            !std::all_of(data + 8, data + 11, [](char c) { return c >= '0' && c <= '9'; }))
            throw Closed{};
        int minor = 100 * (data[8] - '0') + 10 * (data[9] - '0') + data[10] - '0';
        if (minor < 3) throw Closed{};
        Packet p;
        p.reserve(32);
        if (secure) {
            encrypt(peer, wire, minor);
            wire.write(nonce);
        } else if (minor >= 7) {
            p.u8(1);
            p.u8(2);
            wire.write(p);
            if (wire.u8() != 2) throw Closed{};
            wire.write(nonce);
        } else {
            p.u32(2);
            p.append(nonce);
            wire.write(p);
        }
        const Block expected = response(nonce, config.password);
        Block received{};
        wire.read(received.data(), received.size());
        p.clear();
        if (!matches(expected, received)) {
            p.u32(1);
            if (minor >= 8) p.text("Authentication failed");
            wire.write(p);
            events.log("Authentication failed from " + peer.name);
            throw Closed{};
        }
        p.u32(0);
        wire.write(p);
    }
    Rect initialize(Peer& peer, Wire& wire) {
        bool shared = wire.u8() != 0;
        Rect screen;
        {
            std::unique_lock guard(state);
            attempts.erase(peer.name);
            while (!layout.valid()) {
                if (!patient || peer.cancel) throw Closed{};
                wake.wait_for(guard, 250ms);
                wire.check();
            }
            screen = layout.screen();
        }
        if (!shared) drop(&peer);
        Packet p;
        p.reserve(33);
        p.u16(screen.w);
        p.u16(screen.h);
        Format{}.describe(p);
        p.text("Slate VNC");
#if defined(_WIN32) && defined(SIO_TCP_SET_ACK_FREQUENCY)
        // A viewer using Nagle can hold its request until its first setup
        // write is acknowledged. This hint affects only the authenticated
        // socket. Older providers can decline it without breaking RFB.
        TCP_ACK_FREQUENCY_PARAMETERS frequency{1};
        DWORD returned{};
        WSAIoctl(peer.socket, SIO_TCP_SET_ACK_FREQUENCY, &frequency, sizeof(frequency), nullptr, 0, &returned,
                 nullptr, nullptr);
#endif
        wire.write(p);
#if defined(__linux__) && defined(TCP_QUICKACK)
        // Linux's hint is transient. Arm it after sending ServerInit.
        option(peer.socket, IPPROTO_TCP, TCP_QUICKACK, 1);
#endif
        wire.deadline = Clock::time_point::max();
        return screen;
    }

    void session(Peer& peer) {
        Wire wire{peer.socket, peer.cancel, Clock::now() + 12s, bytes};
        std::thread writer;
        bool authenticated = false;
        try {
            authenticate(peer, wire);
            // Overlap capture with ClientInit. Only a verified viewer is
            // counted, and the writer still waits for initialization.
            authenticated = true;
            {
                std::lock_guard guard(state);
                lastWaited = Clock::now();
            }
            ++viewers;
            events.connected();
            events.log("Connected from " + peer.name + (config.viewOnly ? " (view only" : " (interactive") +
                       (secure ? ", encrypted)" : ")"));
            Rect screen = initialize(peer, wire);
            writer = std::thread([&, screen] {
                try {
                    writeLoop(peer, wire, screen);
                } catch (const Closed&) {
                } catch (const std::exception&) {
                    events.log("Could not encode the desktop");
                }
                peer.end();
                wake.notify_all();
            });
            while (!peer.cancel)
                receive(peer, wire);
        } catch (const Closed&) {
        } catch (const std::exception& e) {
            events.log(e.what());
        }
        peer.end();
        wake.notify_all();
        if (authenticated) events.release(peer.id);
        if (writer.joinable()) writer.join();
        if (authenticated) {
            --viewers;
            events.disconnected();
            events.log("Disconnected from " + peer.name);
        }
    }

    void receive(Peer& peer, Wire& w) {
        Command c;
        c.type = w.u8();
        switch (c.type) {
        case 0: {
            w.skip(3);
            Format& f = c.format;
            f.bits = w.u8();
            f.depth = w.u8();
            f.big = w.u8() != 0;
            f.color = w.u8() != 0;
            f.red = w.u16();
            f.green = w.u16();
            f.blue = w.u16();
            f.rs = w.u8();
            f.gs = w.u8();
            f.bs = w.u8();
            w.skip(3);
            if (!f.valid()) throw Closed{};
            break;
        }
        case 1:
            w.skip(3);
            w.skip(w.u16() * 6);
            return;
        case 2: {
            w.skip(1);
            unsigned n = w.u16();
            if (n > 2048) throw Closed{};
            while (n--)
                c.encodings.push_back(static_cast<std::int32_t>(w.u32()));
            break;
        }
        case 3:
        case 150:
            c.flags = w.u8();
            c.area = w.area();
            break;
        case 4: {
            bool pressed = w.u8() != 0;
            w.skip(2);
            auto sym = w.u32();
            if (!config.viewOnly && !peer.cancel) {
                std::lock_guard guard(state);
                if (peer.shown == epoch && layout.valid()) events.key(peer.id, pressed, sym);
            }
            return;
        }
        case 5: {
            auto buttons = w.u8();
            int x = int(w.u16()), y = int(w.u16());
            if (!config.viewOnly && !peer.cancel) {
                std::lock_guard guard(state);
                x += layout.bounds.x;
                y += layout.bounds.y;
                auto* target = peer.shown == epoch && layout.valid() ? layout.displayAt(x, y) : nullptr;
                peer.blockedButtons &= buttons;
                if (!target ||
                    !events.pointer(peer.id, Byte(buttons & ~peer.blockedButtons), x, y, *target)) {
                    // End a drag at the boundary. Holding a button through
                    // a private area must not start a new click on re-entry.
                    peer.blockedButtons = buttons;
                    events.release(peer.id);
                }
            }
            return;
        }
        case 6: {
            w.skip(3);
            unsigned len = w.u32();
            if (len > maxClipboard) throw Closed{};
            if (!config.clipboard || config.viewOnly) {
                w.skip(len);
                return;
            }
            std::string text(len, 0);
            w.read(text.data(), len);
            if (!peer.cancel) events.paste(std::move(text));
            return;
        }
        case 248:
            w.skip(3);
            c.flags = w.u32();
            c.payload.resize(w.u8());
            if (c.payload.size() > 64) throw Closed{};
            w.read(c.payload.data(), c.payload.size());
            break;
        case 251: {
            w.skip(5);
            unsigned n = w.u8();
            w.skip(1 + n * 16);
            break;
        }
        default:
            throw Closed{};
        }
        bool moreSetup = w.setupFollows(c.type);
        {
            std::lock_guard guard(state);
            if (peer.queue.size() >= 256) throw Closed{};
            peer.queue.push_back(std::move(c));
        }
        if (!moreSetup) wake.notify_all();
    }
    // Tracks whether one viewer is waiting. Change it with "state" locked.
    struct Demand {
        Impl& server;
        bool active = false;
        void set(bool on) {
            if (on == active) return;
            active = on;
            server.waiting += on ? 1 : -1;
            server.lastWaited = Clock::now();
        }
        ~Demand() {
            std::lock_guard guard(server.state);
            set(false);
        }
    };
    void writeLoop(Peer& peer, Wire& wire, Rect screen) {
        Options options;
        Encoder encoder;
        Damage damage;
        Format format;
        bool requested = false, full = false, stream = false, refreshCursor = false;
        bool announcedStream = false, announcedFence = false, complete = false;
        Rect region{}, continuousRegion{};
        Packet deferred;
        Cursor last;
        std::uint64_t lastClip = 0;
        {
            std::lock_guard guard(state);
            lastClip = clipSerial;
        }
        std::shared_ptr<const Frame> seen;
        Demand demand{*this};
        bool fresh = false; // Commands since the last look at the frame.
        while (!peer.cancel) {
            std::deque<Command> commands;
            std::shared_ptr<const Frame> f;
            std::string outgoing;
            bool newClip = false, stale;
            {
                std::unique_lock lock(state);
                demand.set(requested || stream);
                wake.wait_for(lock, 1s, [&] {
                    return peer.cancel || !peer.queue.empty() ||
                           (config.clipboard && clipSerial != lastClip) ||
                           ((requested || stream) && frame && !paused && (fresh || frame != seen));
                });
                if (peer.cancel) return;
                commands.swap(peer.queue);
                f = frame;
                stale = paused;
                if (config.clipboard && lastClip != clipSerial) {
                    outgoing = clip;
                    lastClip = clipSerial;
                    newClip = true;
                }
            }
            if (newClip) {
                Packet p;
                p.u32(3u << 24);
                p.text(outgoing);
                wire.write(p);
            }
            for (auto& c : commands) {
                if (!deferred.empty()) {
                    wire.write(deferred);
                    deferred.clear();
                }
                switch (c.type) {
                case 0:
                    format = c.format;
                    damage = {};
                    complete = false;
                    refreshCursor = true;
                    if (!format.color) {
                        Packet p;
                        format.palette(p);
                        wire.write(p);
                    }
                    break;
                case 2: {
                    bool hadCursor = options.cursor;
                    options.set(c.encodings);
                    if (hadCursor != options.cursor) complete = false;
                    refreshCursor = true;
                    Packet announcements;
                    if (options.fence && !announcedFence) {
                        announcements = fencePacket(0x80000001u, {});
                        announcedFence = true;
                    }
                    if (options.continuous && !announcedStream) {
                        announcements.u8(150);
                        announcedStream = true;
                    }
                    if (!announcements.empty()) wire.write(announcements);
                    if (!options.continuous) stream = false;
                    break;
                }
                case 3:
                    if (stream && c.flags) break;
                    region = requested ? unite(region, c.area) : c.area;
                    requested = true;
                    full = full || !c.flags;
                    break;
                case 150:
                    if (options.continuous) {
                        stream = c.flags != 0;
                        continuousRegion = c.area;
                        if (!stream) wire.write(Bytes{150});
                    }
                    break;
                case 248:
                    if (options.fence && (c.flags & 0x80000000u)) {
                        auto p = fencePacket(c.flags & 7, c.payload);
                        if (c.flags & 4)
                            deferred = std::move(p);
                        else
                            wire.write(p);
                    }
                    break;
                case 251:
                    if (options.extended) wire.write(sizePacket(screen, true, true));
                    break;
                }
            }
            fresh = fresh || !commands.empty();
            if (requested || stream) {
                {
                    std::lock_guard guard(state);
                    demand.set(true); // Capture cannot pause from here on.
                    stale = stale || paused;
                }
                // The last image may be minutes old. Wait for a new look at the
                // desktop, even if that finds nothing to change.
                if (stale) {
                    events.wanted();
                    continue;
                }
            }
            if (!f || (!requested && !stream) || (seen == f && !fresh)) continue;
            fresh = false;
            auto previous = std::move(seen);
            seen = f;
            Rect next = f->layout.screen();
            bool resized = next != screen;
            if (resized && !options.resize && !options.extended) throw Closed{};
            if (resized || (full && options.extended)) wire.write(sizePacket(next, options.extended));
            if (resized) {
                screen = next;
                region = screen;
                full = true;
                if (stream) continuousRegion = screen;
            }
            Rect area =
                intersect(screen, stream ? unite(continuousRegion, requested ? region : Rect{}) : region);
            bool initial = !previous && !stream && !resized && !options.extended && area == screen;
            bool shape = options.cursor && (refreshCursor || full || f->cursor.shape != last.shape);
            bool position = options.position && f->cursor.shape && (shape || last != f->cursor);
            auto parts = damage.take(*f, area, full, !options.cursor, previous.get());
            // Only reuse a known, fully delivered image. Forced requests,
            // partial coverage and format changes need ordinary pixels.
            UpdateExtras extras;
            extras.zlib = options.zlib;
            extras.rre = options.rre;
            if (options.copy && complete && previous && !full && area == screen && !parts.empty())
                extras.copies = findScroll(*previous, *f, !options.cursor, parts);
            previous.reset();
            if (extras.canvas(options.encoding, format))
                coalesce(parts, last.bounds(), options.cursor ? Rect{} : f->cursor.bounds());
            complete = area == screen;
            if (!shape && !position && parts.empty() && extras.copies.empty() && !(requested && area.empty()))
                continue;
            encoder.update(
                *f, parts, options.encoding, format, options.cursor, shape, position,
                [&](View packet) {
                    if (peer.cancel) throw Closed{};
                    // A viewer may ask for the first image both on
                    // connect and on its first screenshot. Only fold
                    // identical full requests already queued BEFORE
                    // this write. A subsequent refresh must succeed.
                    if (initial) {
                        std::lock_guard lock(state);
                        while (frame == f && !peer.queue.empty()) {
                            const auto& c = peer.queue.front();
                            if (c.type != 3 || c.flags || c.area != screen) break;
                            peer.queue.pop_front();
                        }
                    }
                    wire.write(packet);
                },
                extras);
            ++updates;
            peer.shown = f->epoch;
            last = f->cursor;
            refreshCursor = false;
            requested = false;
            full = false;
            region = {};
        }
    }
};

Server::Server(Events& e, bool patient) : impl(std::make_unique<Impl>(e, patient)) {}
Server::~Server() = default;
void Server::start(const Settings& s) {
    impl->start(s);
}
void Server::stop() {
    impl->stop();
}
void Server::disconnect() {
    impl->drop();
}
bool Server::running() const {
    return !impl->closing;
}
unsigned Server::viewers() const {
    return impl->viewers;
}
Stats Server::stats() const {
    return {impl->viewers.load(), impl->bytes.load(), impl->updates.load()};
}
void Server::layout(Layout l, std::uint64_t epoch, bool transient) {
    bool unavailable = !l.valid();
    {
        std::lock_guard guard(impl->state);
        impl->layout = std::move(l);
        impl->epoch = epoch;
        impl->frame.reset();
        impl->paused = false;
    }
    if (unavailable && !transient) impl->drop();
    impl->wake.notify_all();
}
void Server::publish(std::shared_ptr<const Frame> frame) {
    {
        std::lock_guard guard(impl->state);
        if (frame && (frame->epoch != impl->epoch || frame->layout != impl->layout)) return;
        if (!frame) impl->paused = false;
        impl->frame = std::move(frame);
    }
    impl->wake.notify_all();
}
bool Server::pause(std::chrono::milliseconds quiet) {
    std::lock_guard guard(impl->state);
    if (impl->waiting || Clock::now() - impl->lastWaited < quiet) return false;
    return impl->paused = true;
}
bool Server::waiting() const {
    std::lock_guard guard(impl->state);
    return impl->waiting || !impl->viewers;
}
void Server::resume() {
    {
        std::lock_guard guard(impl->state);
        impl->paused = false;
    }
    impl->wake.notify_all();
}
void Server::copy(std::string text) {
    if (text.size() > maxClipboard || !impl->viewers) return;
    {
        std::lock_guard guard(impl->state);
        impl->clip = std::move(text);
        ++impl->clipSerial;
    }
    impl->wake.notify_all();
}
} // namespace slate
