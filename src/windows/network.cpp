#include "service.hpp"

namespace slate::service {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
// Whether this PC still has the address. Windows can only bind to its own.
bool assigned(const std::string& address) {
    sockaddr_storage any{};
    auto& v4 = reinterpret_cast<sockaddr_in&>(any);
    auto& v6 = reinterpret_cast<sockaddr_in6&>(any);
    const bool old = address.find(':') == std::string::npos;
    any.ss_family = old ? AF_INET : AF_INET6;
    inet_pton(any.ss_family, address.c_str(), old ? (void*)&v4.sin_addr : (void*)&v6.sin6_addr);
    SOCKET probe = socket(any.ss_family, SOCK_DGRAM, IPPROTO_UDP);
    const bool ok = !bind(probe, reinterpret_cast<sockaddr*>(&any), old ? sizeof(v4) : sizeof(v6));
    closesocket(probe);
    return ok;
}

// Everything that viewers send is read here.
struct Network final : Events {
    Pipe control;
    DesktopLink link{*this};
    std::shared_ptr<Pipe> channel;
    std::thread desktop;
    std::mutex guard;
    std::condition_variable_any activity;
    std::jthread watcher;
    explicit Network(const Text& pipe) : control(connectPipe(pipe)) {}

    void log(std::string text) override {
        // Each arrival and departure posts a log entry. Wake the tray
        // reporter without waiting for the next traffic sample.
        {
            std::lock_guard lock(guard);
            activity.notify_one();
        }
        report(FromNetwork::Log, text);
    }
    void paste(std::string text) override { report(FromNetwork::Paste, text); }
    void report(FromNetwork kind, const std::string& text) {
        Message m(kind);
        put(m, text);
        control.send(m);
    }
    void serve(const Preferences& p) {
        auto refuse = [&](bool again, const std::string& reason) {
            Message m(FromNetwork::Refused);
            m.u8(again); // Worth another attempt later.
            put(m, reason);
            m.u8(link.server.running()); // Still with the settings it had.
            control.send(m);
        };
        try {
            if (!link.server.running())
                link.server.start(p.settings);
            else if (!link.server.change(p.settings))
                return refuse(false, viewersRemain);
        } catch (const std::exception& e) {
            return refuse(dynamic_cast<const BindError*>(&e) != nullptr, e.what());
        }
        control.send(Message(FromNetwork::Listening));
        watcher = std::jthread(
            [this, address = p.settings.address](std::stop_token stop) { watch(stop, address); });
    }
    void watch(std::stop_token stop, const std::string& address) {
        Stats sent;
        auto shown = Clock::now();
        auto checkAddress = shown + 5s;
        bool lost = false;
        for (;;) {
            {
                std::unique_lock lock(guard);
                activity.wait_for(lock, stop, 500ms, [&] { return link.server.viewers() != sent.viewers; });
            }
            if (stop.stop_requested()) return;
            if (const auto now = link.server.stats(); now != sent) {
                sent = now;
                Message m(FromNetwork::Stats);
                m.u32(now.viewers);
                m.u32(now.webViewers);
                m.u64(now.bytes);
                m.u64(now.updates);
                control.send(m);
            }
            // Viewers wait while someone signs in or out or a display turns on,
            // but not for long.
            if (link.visible() || !link.server.viewers())
                shown = Clock::now();
            else if (Clock::now() - shown > 15s) {
                link.server.disconnect();
                shown = Clock::now(); // Whoever comes back may wait again.
            }
            // A listener for one address stops working when that address goes
            // away, for instance with a VPN. Start over once it is back.
            if (Clock::now() < checkAddress) continue;
            checkAddress = Clock::now() + 5s;
            const bool here = assigned(address);
            if (here && lost) {
                log("The address is back. Starting the server again.");
                control.close();
            }
            lost = !here;
        }
    }
    void serveDesktop(Handle pipe) {
        if (channel) channel->close();
        if (desktop.joinable()) desktop.join();
        channel = std::make_shared<Pipe>(std::move(pipe));
        desktop = std::thread([this] { link.run(channel); });
    }
    void run() {
        Bytes message;
        while (control.receive(message)) {
            Reader m(message);
            switch (ToNetwork(m.u8())) {
            case ToNetwork::Serve: {
                Preferences p;
                const bool complete = readPreferences(m, p);
                wipe(message);
                if (complete) serve(p);
                break;
            }
            case ToNetwork::Desktop:
                serveDesktop(Handle(reinterpret_cast<HANDLE>(std::uintptr_t(m.u64()))));
                break;
            case ToNetwork::Copy:
                link.server.copy(m.text());
                break;
            case ToNetwork::Disconnect:
                link.server.disconnect();
                break;
            }
        }
    }
    ~Network() override {
        watcher = {};
        if (channel) channel->close();
        if (desktop.joinable()) desktop.join();
        link.server.stop();
    }
};
} // namespace

int runNetwork(const Text& pipe) {
    Network(pipe).run();
    return 0;
}
} // namespace slate::service
