#include "server.hpp"
#include "encoding.hpp"
#include "tls.hpp"
#include "web.hpp"
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <semaphore>
#include <stdexcept>
#include <thread>
#include <utility>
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
    std::optional<web::WebSocket> browser{};
    std::mutex webWrite{}; // Serialize ping/close replies with the RFB writer.
    using Epoch = std::optional<std::uint64_t>;
    std::mutex delivery{};
    Epoch shown{};
    Epoch displayed() {
        std::lock_guard guard(delivery);
        return shown;
    }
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
        if (!browser) return pull(p, n);
        size_t got = browser->read(reinterpret_cast<Byte*>(p), n);
        if (!got) throw Closed{};
        return got;
    }
    size_t pull(void* p, size_t n) {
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
    void webFrame(Byte op, View v, Epoch image = {}) {
        std::lock_guard lock(webWrite);
        Byte header[]{Byte(128 | op), Byte(v.size() < 126 ? v.size() : 126), Byte(v.size() >> 8),
                      Byte(v.size())};
        const size_t size = v.size() < 126 ? 2 : 4;
        // A short RFB message fits comfortably in one TLS record or TCP write.
        if (v.size() <= 1024) {
            Byte packet[1028];
            std::memcpy(packet, header, size);
            if (!v.empty()) std::memcpy(packet + size, v.data(), v.size());
            return sendBytes({packet, size + v.size()}, image);
        }
        sendBytes({header, size});
        sendBytes(v, image);
    }
    void write(View v, Epoch image = {}) {
        if (!browser) return sendBytes(v, image);
        while (!v.empty()) {
            auto part = v.first(std::min<size_t>(v.size(), 65535));
            webFrame(2, part, part.size() == v.size() ? image : std::nullopt);
            v = v.subspan(part.size());
        }
    }
    void sendBytes(View v, Epoch image = {}) {
        if (!tls) return transmit(v, image);
        while (!v.empty()) {
            auto part = v.first(std::min(v.size(), sealBatch));
            {
                std::lock_guard guard(tlsLock);
                if (!tls->write(part, sealed)) throw Closed{};
            }
            transmit(sealed, part.size() == v.size() ? image : std::nullopt);
            sealed.clear();
            v = v.subspan(part.size());
        }
    }
    void transmit(View v, Epoch image = {}) {
        while (!v.empty()) {
#ifdef _WIN32
            int flags = 0;
#else
            int flags = MSG_NOSIGNAL;
#endif
            // A viewer can react to the last byte before send() returns.
            // Serialize the first image of a new layout with input only
            // across that nonblocking call, never while waiting for space.
            std::unique_lock guard(delivery, std::defer_lock);
            if (image && image != shown && v.size() <= sendBuffer) guard.lock();
            // Bound the system memory used to buffer each call.
            int n = send(socket, reinterpret_cast<const char*>(v.data()),
                         int(std::min<size_t>(v.size(), sendBuffer)), flags);
            if (n < 0 && wouldBlock()) {
                if (guard.owns_lock()) guard.unlock();
                // Drop a viewer that accepts nothing for this long.
                wait(true, Clock::now() + 8s);
                continue;
            }
            if (n <= 0) throw Closed{};
            if (guard.owns_lock() && size_t(n) == v.size()) shown = image;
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
Packet sizePacket(Rect screen, bool extended, bool denied = false, const Layout* shared = nullptr) {
    Packet p;
    p.update(1);
    p.rect({int(denied), int(denied), screen.w, screen.h}, extended ? ExtendedSize : DesktopSize);
    if (!extended) return p;
    // Keep one logical screen for native clients and for layouts that cannot
    // fit the one-byte screen count. Never send Windows device IDs.
    unsigned count = 1;
    if (shared && shared->displays.size() > 1 && shared->displays.size() <= 255)
        count = unsigned(shared->displays.size());
    p.u32(count << 24);
    for (unsigned id = 0; id < count; ++id) {
        Rect r = count == 1 ? screen : shared->local(shared->displays[id].bounds);
        p.u32(id);
        p.u16(r.x);
        p.u16(r.y);
        p.u16(r.w);
        p.u16(r.h);
        p.u32(0); // flags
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
    Socket listener = invalid, webListener = invalid;
#ifdef _WIN32
    WSAEVENT incoming[2]{};
#endif
    std::thread acceptor;
    std::atomic<bool> closing{true};
    bool changing = false; // Admits no viewer until the new settings apply. Guarded by state.
    std::atomic<bool> awaitingLayout{};
    std::atomic<bool> awaitingSlot{};
    std::atomic<unsigned> viewers{};
    unsigned webViewers{}; // Change both counts under state.
    std::atomic<std::uint64_t> bytes{}, updates{};
    std::mutex state, peersLock;
    std::condition_variable wake, vacancy;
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
        const bool browser;
        std::atomic<bool> cancel{};
        Clock::time_point releaseAfter{};
        Byte blockedButtons{};
        std::deque<Command> queue;
        Peer(Socket s, ClientId id, const char* host, bool web)
            : socket(s), id(id), name(host), browser(web) {}
        void end(bool byServer = false) {
            if (cancel.exchange(true)) return;
            if (byServer) {
                releaseAfter = Clock::now() + 100ms;
                shutdown(socket, 1); // No further output. Let the viewer acknowledge the close.
            } else
                shutdown(socket, 2);
        }
        // On an exclusive Windows listener an old connection can keep the port
        // busy. Finish a server-initiated close as soon as the viewer replies.
        void release() {
            char discard[4096];
            for (int drained = 0; drained < 64 * 1024;) {
                auto left =
                    std::chrono::duration_cast<std::chrono::microseconds>(releaseAfter - Clock::now());
                if (left.count() <= 0) break;
                int n = recv(socket, discard, sizeof(discard), 0);
                if (!n) return;
                if (n > 0) {
                    drained += n;
                    continue;
                }
                if (!wouldBlock()) break;
                fd_set set;
                FD_ZERO(&set);
                FD_SET(socket, &set);
                timeval limit{0, long(left.count())};
                if (select(int(socket) + 1, &set, nullptr, nullptr, &limit) <= 0) break;
            }
            // A stalled viewer must not hold up the next start.
            const linger reset{1, 0};
            setsockopt(socket, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&reset), sizeof(reset));
        }
        ~Peer() { closeSocket(socket); }
    };
    // Keep the first reader and writer ready. Grow only for concurrent
    // connections. Every session has its own Wire, encoder and input state.
    struct Slot {
        std::thread reader, writer;
        std::condition_variable ready;
        std::optional<Peer> peer;
        std::binary_semaphore begin{0}, finished{0};
        Wire* wire{};
        Rect screen;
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
    void notifyCancelled() {
        // The socket loops also read cancel without this lock. Pair the
        // wakeup with the lock so it cannot slip between a sender's last
        // check of cancel and its wait for work.
        std::lock_guard lock(state);
        wake.notify_all();
    }
    void drop(Peer* except = nullptr) {
        {
            std::lock_guard lock(peersLock);
            for (auto& slot : slots)
                if (slot.peer && &*slot.peer != except) slot.peer->end(true);
        }
        notifyCancelled();
    }
    void configured() {
        if (awaitingLayout.exchange(false)) awaitingLayout.notify_one();
    }
    static void release(Socket& socket) {
        if (socket != invalid) closeSocket(std::exchange(socket, invalid));
    }
    // Ends every connection and thread. New connections can wait at listeners that stay open.
    void halt(bool keepListeners) {
        {
            std::lock_guard lock(peersLock);
            closing = true;
        }
        configured(); // Startup may have failed before the first layout.
        if (acceptor.joinable()) {
            // Stop also runs on the window thread. Wake an idle listener
            // before joining so the controls can respond immediately.
            vacancy.notify_one();
#ifdef _WIN32
            if (incoming[0]) WSASetEvent(incoming[0]);
#elif defined(__linux__)
            // This ends the listener too. One that stays notices within 100 ms.
            if (!keepListeners) shutdown(listener, SHUT_RDWR);
#endif
            acceptor.join();
        }
        if (!keepListeners) {
            release(listener);
            release(webListener);
        }
        drop();
        for (auto& slot : slots) {
            slot.ready.notify_one();
            if (slot.reader.joinable()) slot.reader.join();
            if (slot.writer.joinable()) {
                slot.begin.release(); // No reader remains to supply another Wire.
                slot.writer.join();
            }
        }
    }
    void stop() {
        halt(false);
#ifdef _WIN32
        for (auto& event : incoming)
            if (event) WSACloseEvent(std::exchange(event, WSA_INVALID_EVENT));
#endif
        config = Settings{};
        secure.reset();
        std::lock_guard lock(state);
        changing = false;
        frame.reset();
        clip.clear();
    }
    static Socket bindPort(const std::string& address, int port, bool browser) {
        sockaddr_storage addr{};
        int family = address.find(':') == std::string::npos ? AF_INET : AF_INET6;
        addr.ss_family = static_cast<unsigned short>(family);
        auto& v4 = reinterpret_cast<sockaddr_in&>(addr);
        auto& v6 = reinterpret_cast<sockaddr_in6&>(addr);
        if (family == AF_INET)
            v4.sin_port = htons(static_cast<unsigned short>(port));
        else
            v6.sin6_port = htons(static_cast<unsigned short>(port));
        if (inet_pton(family, address.c_str(),
                      family == AF_INET ? (void*)&v4.sin_addr : (void*)&v6.sin6_addr) != 1)
            throw std::runtime_error("Enter an IPv4 or IPv6 address");
        Socket target = socket(family, SOCK_STREAM, IPPROTO_TCP);
        if (target == invalid) throw std::runtime_error("Cannot create TCP listener");
#ifdef _WIN32
        option(target, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
#else
        option(target, SOL_SOCKET, SO_REUSEADDR, 1);
#endif
        if (family == AF_INET6) option(target, IPPROTO_IPV6, IPV6_V6ONLY, 1);
        if (bind(target, reinterpret_cast<sockaddr*>(&addr), family == AF_INET ? sizeof(v4) : sizeof(v6)) ||
            listen(target, 8) || !setNonBlocking(target)) {
            closeSocket(target);
            throw BindError(browser ? "Browser port unavailable. Check the port and retry."
                                    : "Address or port unavailable. Check your adapter or retry shortly.");
        }
        return target;
    }
    static void validate(const Settings& s) {
        if (!s.password.valid()) throw std::runtime_error("Set an eight-character VNC password");
        if (s.port < 1 || s.port > 65535) throw std::runtime_error("Port must be 1 to 65535");
        if (s.webPort < 0 || s.webPort > 65535 || s.webPort == s.port)
            throw std::runtime_error("Choose a separate browser port between 1 and 65535");
    }
    void start(const Settings& s, Start when) {
        if (!closing) throw std::runtime_error("Server already running");
        validate(s);
        if (s.encrypted) secure = std::make_unique<TlsServer>(s.identity);
        config = s;
        try {
            listener = bindPort(s.address, s.port, false);
            if (s.webPort) webListener = bindPort(s.address, s.webPort, true);
        } catch (...) {
            stop();
            throw;
        }
        bytes = 0;
        updates = 0;
        awaitingLayout = when == Start::AfterLayout;
        run();
    }
    // Replaces the listeners whose address or port differs. If that fails, the old ones serve on.
    void rebind(const Settings& s) {
        struct Port {
            Socket& socket;
            int before, after;
            bool changes;
            Socket fresh = invalid;
        };
        const bool moved = s.address != config.address;
        Port ports[]{{listener, config.port, s.port, moved || config.port != s.port},
                     {webListener, config.webPort, s.webPort, moved || config.webPort != s.webPort}};
        auto open = [&] {
            try {
                for (auto& p : ports)
                    if (p.changes && p.after) p.fresh = bindPort(s.address, p.after, &p != ports);
            } catch (...) {
                for (auto& p : ports)
                    release(p.fresh);
                throw;
            }
        };
        try {
            open();
        } catch (const BindError&) {
            // The old listeners can be what is in the way, for instance when
            // the two ports trade places or one address includes the other.
            if (std::none_of(std::begin(ports), std::end(ports), [&](auto& p) {
                    return p.changes && p.before && (p.before == s.port || p.before == s.webPort);
                }))
                throw;
            for (auto& p : ports)
                if (p.changes) release(p.socket);
            try {
                open();
            } catch (...) {
                for (auto& p : ports)
                    if (p.changes && p.before) p.socket = bindPort(config.address, p.before, &p != ports);
                throw;
            }
        }
        for (auto& p : ports) {
            if (!p.changes) continue;
            release(p.socket);
            p.socket = p.fresh;
        }
    }
    bool change(const Settings& s) {
        if (closing) throw std::runtime_error("Server not running");
        validate(s);
        auto next = s.encrypted ? std::make_unique<TlsServer>(s.identity) : nullptr;
        {
            std::lock_guard lock(state);
            if (viewers) return false;
            changing = true;
        }
        halt(true); // Only connections without a password remain.
        std::exception_ptr problem;
        try {
            rebind(s);
            config = s;
            secure = std::move(next);
        } catch (...) {
            problem = std::current_exception();
        }
        if (listener == invalid || (config.webPort && webListener == invalid))
            stop();
        else
            run();
        if (problem) std::rethrow_exception(problem);
        return true;
    }
    // Admits viewers with the current settings and listeners.
    void run() {
#ifdef _WIN32
        // Selecting again also reports a connection that arrived in the meantime.
        auto watch = [](Socket socket, WSAEVENT& event) {
            const auto before =
                std::exchange(event, socket == invalid ? WSA_INVALID_EVENT : WSACreateEvent());
            if (event && WSAEventSelect(socket, event, FD_ACCEPT))
                WSACloseEvent(std::exchange(event, WSA_INVALID_EVENT));
            if (before) WSACloseEvent(before);
        };
        watch(listener, incoming[0]);
        watch(webListener, incoming[1]);
#endif
        {
            std::lock_guard lock(state);
            changing = false;
        }
        closing = false;
        try {
            startSlot(slots.front());
            acceptor = std::thread([this] { acceptLoop(); });
        } catch (...) {
            stop();
            throw;
        }
    }
    void startSlot(Slot& slot) {
        if (!slot.writer.joinable())
            slot.writer = std::thread([this, &slot] {
                for (;;) {
                    slot.begin.acquire();
                    if (!slot.wire) return;
                    try {
                        writeLoop(*slot.peer, *slot.wire, slot.screen);
                    } catch (const Closed&) {
                    } catch (const std::exception&) {
                        events.log("Could not encode the desktop");
                    }
                    slot.peer->end();
                    slot.finished.release();
                }
            });
        slot.reader = std::thread([this, &slot] {
            std::unique_lock lock(peersLock);
            for (;;) {
                slot.ready.wait(lock, [&] { return closing || slot.peer; });
                if (closing) {
                    slot.peer.reset();
                    return;
                }
                lock.unlock();
                auto message = session(slot);
                // The writer is done. Synchronize with drop() too before
                // reading the shutdown time, then let all peers drain together.
                lock.lock();
                if (slot.peer->releaseAfter != Clock::time_point{}) {
                    lock.unlock();
                    slot.peer->release();
                    lock.lock();
                }
                slot.peer.reset();
                vacancy.notify_one();
                // A slow activity log must not keep a finished connection
                // in the six-viewer limit. A new socket may wait here
                // until the report has been delivered.
                if (!message.empty()) {
                    lock.unlock();
                    events.log(std::move(message));
                    lock.lock();
                }
            }
        });
    }
    Socket connectionReady() {
#ifdef _WIN32
        if (incoming[0] && (webListener == invalid || incoming[1])) {
            DWORD count = webListener == invalid ? 1 : 2;
            auto result = WSAWaitForMultipleEvents(count, incoming, FALSE, 1000, FALSE);
            if (result == WSA_WAIT_TIMEOUT || closing) return invalid;
            auto index = result - WSA_WAIT_EVENT_0;
            Socket socket = index == 0 ? listener : webListener;
            WSANETWORKEVENTS events{};
            if (index < count && !WSAEnumNetworkEvents(socket, incoming[index], &events))
                return (events.lNetworkEvents & FD_ACCEPT) ? socket : invalid;
        }
#endif
        // Also works if a socket provider cannot signal an event.
        fd_set set;
        FD_ZERO(&set);
        FD_SET(listener, &set);
        Socket last = listener;
        if (webListener != invalid) {
            FD_SET(webListener, &set);
            last = std::max(last, webListener);
        }
        timeval timeoutVal{0, 100000};
        if (select(int(last) + 1, &set, nullptr, nullptr, &timeoutVal) <= 0) return invalid;
        return FD_ISSET(listener, &set) ? listener : webListener;
    }
    // Count browser attempts only at upgrade. Page and asset requests must
    // neither consume nor reset the shared VNC password attempt allowance.
    bool admit(const std::string& host) {
        std::lock_guard guard(state);
        if (!patient && !layout.valid()) return false;
        auto now = Clock::now();
        std::erase_if(attempts,
                      [now](auto& it) { return it.second.empty() || it.second.back() + 60s < now; });
        if (attempts.size() >= 1024 && !attempts.count(host)) return false;
        auto& q = attempts[host];
        while (!q.empty() && q.front() + 60s < now)
            q.pop_front();
        if (q.size() >= 5) return false;
        q.push_back(now);
        return true;
    }
    void acceptLoop() {
        // The socket backlog holds early connections. Do not send a
        // greeting or admit a viewer against the previous selection.
        awaitingLayout.wait(true);
        while (!closing) {
            auto source = connectionReady();
            if (source == invalid) continue;
            bool browser = source == webListener;
            std::unique_lock lock(peersLock);
            auto vacant = [&] {
                return std::find_if(slots.begin(), slots.end(), [](auto& slot) { return !slot.peer; });
            };
            auto slot = vacant();
            if (slot == slots.end() && !closing) {
                // A replacement can connect just before the old viewer
                // leaves. Without a desktop there may be no other activity
                // to wake the readers, even after the socket has closed.
                const auto started = Clock::now();
                if (patient) {
                    std::lock_guard guard(state);
                    if (!layout.valid()) {
                        awaitingSlot = true;
                        wake.notify_all();
                    }
                }
                auto available = [&] {
                    slot = vacant();
                    return closing || slot != slots.end();
                };
                const auto limit = started + (awaitingSlot ? 120ms : 50ms);
                // Check for a departure *after* waiting. A reader can
                // still be releasing input or finishing a socket shutdown.
                if (!vacancy.wait_until(lock, limit, available) &&
                    std::any_of(slots.begin(), slots.end(),
                                [](auto& slot) { return slot.peer->cancel.load(); }))
                    vacancy.wait_until(lock, started + 250ms, available);
                awaitingSlot = false;
            }
            if (closing) return;
            sockaddr_storage addr{};
            Len len = sizeof(addr);
            Socket s = accept(source, reinterpret_cast<sockaddr*>(&addr), &len);
            if (s == invalid) continue;
#ifdef _WIN32
            // A new socket inherits the listener's event association.
            if (incoming[browser]) WSAEventSelect(s, nullptr, 0);
#endif
            char host[INET6_ADDRSTRLEN]{};
            const void* ip = addr.ss_family == AF_INET
                                 ? (void*)&reinterpret_cast<sockaddr_in*>(&addr)->sin_addr
                                 : (void*)&reinterpret_cast<sockaddr_in6*>(&addr)->sin6_addr;
            inet_ntop(addr.ss_family, ip, host, sizeof(host));
            if (slot == slots.end() || (!browser && !admit(host)) || !setNonBlocking(s)) {
                closeSocket(s);
                continue;
            }
            option(s, IPPROTO_TCP, TCP_NODELAY, 1);
            option(s, SOL_SOCKET, SO_KEEPALIVE, 1);
            option(s, SOL_SOCKET, SO_SNDBUF, sendBuffer);
            try {
                if (!slot->reader.joinable()) startSlot(*slot);
                slot->peer.emplace(s, ++next, host, browser);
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
    void serveBrowser(Peer& peer, Wire& wire) {
        if (secure) wire.encrypt(*secure);
        std::string request;
        constexpr size_t limit = 16384;
        while (request.find("\r\n\r\n") == request.npos) {
            if (request.size() == limit || Clock::now() > wire.deadline) throw Closed{};
            char buffer[2048];
            auto n = wire.pull(buffer, std::min(sizeof(buffer), limit - request.size()));
            request.append(buffer, n);
        }
        auto reply = web::respond(request, bool(secure));
        if (reply.upgrade && !admit(peer.name))
            reply = {"HTTP/1.1 429 Too Many Requests\r\nConnection: close\r\nContent-Length: 0\r\n\r\n"};
        wire.write({reinterpret_cast<const Byte*>(reply.headers.data()), reply.headers.size()});
        if (!reply.upgrade) {
            wire.write(reply.body);
            throw Closed{};
        }
        wire.browser.emplace(
            [&wire](Byte* p, size_t n) {
                if (Clock::now() > wire.deadline) throw Closed{};
                return wire.pull(p, n);
            },
            [&wire](Byte opcode, View data) { wire.webFrame(opcode, data); });
        wire.deadline = Clock::now() + 12s;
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
        if (secure && !peer.browser) {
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
                wire.check();
                wake.wait_for(guard, awaitingSlot ? 5ms : 250ms);
            }
            screen = layout.screen();
        }
        if (!shared) drop(&peer);
        Packet p;
        p.reserve(33);
        p.u16(screen.w);
        p.u16(screen.h);
        Format{}.describe(p);
        // Browser controls reflect host policy only after authentication.
        std::string name = "Slate VNC";
        if (peer.browser) {
            if (!config.viewOnly) name += " / control";
            if (config.clipboard) name += " / clipboard";
        }
        p.text(name);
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

    std::string session(Slot& slot) {
        Peer& peer = *slot.peer;
        Wire wire{peer.socket, peer.cancel, Clock::now() + 12s, bytes};
        bool authenticated = false;
        try {
            if (peer.browser) serveBrowser(peer, wire);
            authenticate(peer, wire);
            // Overlap capture with ClientInit. Only a verified viewer is
            // counted, and the writer still waits for initialization.
            {
                std::lock_guard guard(state);
                if (changing) throw Closed{};
                lastWaited = Clock::now();
                ++viewers;
                if (peer.browser) ++webViewers;
            }
            authenticated = true;
            events.connected();
            events.log("Connected from " + peer.name +
                       (peer.browser ? (secure ? " via HTTPS" : " via HTTP") : "") +
                       (config.viewOnly ? " (view only" : " (interactive") + (secure ? ", encrypted)" : ")"));
            slot.screen = initialize(peer, wire);
            slot.wire = &wire;
            slot.begin.release();
            while (!peer.cancel)
                receive(peer, wire);
        } catch (const Closed&) {
        } catch (const std::exception& e) {
            events.log(e.what());
        }
        // Browser responses and WebSocket close frames can still be in flight.
        peer.end(peer.browser);
        if (slot.wire) notifyCancelled();
        if (authenticated) events.release(peer.id);
        if (slot.wire) {
            // End all writes before destroying this session or reusing its slot.
            slot.finished.acquire();
            slot.wire = nullptr;
        }
        if (!authenticated) return {};
        {
            std::lock_guard guard(state);
            --viewers;
            if (peer.browser) --webViewers;
        }
        events.disconnected();
        return "Disconnected from " + peer.name;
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
                const auto shown = w.displayed();
                std::lock_guard guard(state);
                if (shown == epoch && layout.valid()) events.key(peer.id, pressed, sym);
            }
            return;
        }
        case 5: {
            auto buttons = w.u8();
            int x = int(w.u16()), y = int(w.u16());
            if (!config.viewOnly && !peer.cancel) {
                const auto shown = w.displayed();
                std::lock_guard guard(state);
                x += layout.bounds.x;
                y += layout.bounds.y;
                auto* target = shown == epoch && layout.valid() ? layout.displayAt(x, y) : nullptr;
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
            // Adding/removing a shared monitor can leave the outer size unchanged.
            bool newLayout = peer.browser && (!previous || f->epoch != previous->epoch);
            if (resized || ((full || newLayout) && options.extended))
                wire.write(sizePacket(next, options.extended, false, peer.browser ? &f->layout : nullptr));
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
            // Keep small requests responsive when several viewers share
            // the memory bandwidth needed by large uncompressed updates.
            if (options.encoding == Raw)
                extras.allowRawWorkers = viewers.load(std::memory_order_relaxed) <= 2;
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
                [&](View packet, bool lastPacket) {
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
                    if (lastPacket && !parts.empty())
                        wire.write(packet, f->epoch);
                    else
                        wire.write(packet);
                },
                extras);
            ++updates;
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
void Server::start(const Settings& s, Start when) {
    impl->start(s, when);
}
bool Server::change(const Settings& s) {
    return impl->change(s);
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
    std::lock_guard guard(impl->state);
    return {impl->viewers.load(), impl->webViewers, impl->bytes.load(), impl->updates.load()};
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
    impl->configured();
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
