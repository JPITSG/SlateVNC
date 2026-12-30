#include "pair.hpp"
#include "pattern.hpp"
#include <iostream>
#include <thread>
using namespace slate;
using namespace std::chrono_literals;

struct Observer : Events {
    std::mutex guard;
    bool trace = false, slowLog = false;
    std::shared_ptr<PairedChannel> input; // Pasted text takes a shorter way than input does.
    void print(std::string s) {
        std::lock_guard lock(guard);
        std::cout << s << std::endl;
    }
    void log(std::string s) override {
        if (slowLog && s.starts_with("Disconnected from ")) std::this_thread::sleep_for(325ms);
        std::cerr << s << std::endl;
    }
    void connected() override {
        if (trace) print("authenticated");
    }
    void wanted() override { print("wanted"); }
    void release(ClientId) override {
        if (trace) print("released");
    }
    void key(ClientId, bool down, std::uint32_t sym) override {
        print("key " + std::to_string(down) + " " + std::to_string(sym));
    }
    bool pointer(ClientId, Byte buttons, int x, int y, const Display& target) override {
        if (!target.bounds.contains(x, y)) throw std::logic_error("Pointer outside target");
        print("mouse " + std::to_string(buttons) + " " + std::to_string(x) + " " + std::to_string(y));
        return true;
    }
    void paste(std::string s) override {
        std::shared_ptr<PairedChannel> earlier;
        {
            std::lock_guard lock(guard);
            earlier = input;
        }
        if (earlier) earlier->settle();
        print("paste " + s);
    }
};
// The desktop's end of the link, as if it had a process of its own.
struct Desktop {
    PairedChannel::Ends ends = PairedChannel::create();
    ServerLink link;
    std::jthread reports, orders;
    Desktop(DesktopLink& server, Observer& events)
        : link(*ends.first, events), reports([this] { link.run(); }),
          orders([this, &server] { server.run(ends.second); }) {
        std::lock_guard lock(events.guard);
        events.input = ends.second;
    }
    ~Desktop() { ends.first->close(); }
};
int main(int argc, char** argv) {
    if (argc < 2) return 1;
    // A last argument of "tls" serves encrypted connections. "split" keeps the
    // desktop and the server apart, joined only by the link between processes.
    auto last = [&](const char* mode) { return argc > 2 && std::string(argv[argc - 1]) == mode && argc--; };
    const bool encrypted = last("tls"), split = last("split");
    int webPort = 0;
    if (argc > 2 && std::string(argv[argc - 1]).starts_with("web=")) webPort = std::stoi(argv[--argc] + 4);
    Observer events;
    events.trace = argc > 2 && std::string(argv[2]) == "trace";
    events.slowLog = argc > 2 && std::string(argv[2]) == "slow-log";
    Server local(events);
    DesktopLink remote(events);
    auto desktop = split ? std::make_unique<Desktop>(remote, events) : nullptr;
    Server& listener = split ? remote.server : local;
    auto server = [&]() -> Screen& { return split ? static_cast<Screen&>(desktop->link) : local; };
    Settings s;
    s.port = std::stoi(argv[1]);
    s.webPort = webPort;
    s.password.value = {'T', 'e', 's', 't', '1', '2', '3', '!'};
    s.viewOnly = argc > 2;
    s.clipboard = true;
    s.encrypted = encrypted;
    if (encrypted) s.identity = createIdentity();
    std::uint64_t epoch = 0;
    unsigned sequence = 0;
    unsigned top = 0;
    std::unique_ptr<Composer> image;
    auto create = [&](int w, int h, bool mixed = false) {
        Layout layout = selectDisplays({{L"d", L"Monitor", L"display", {-50, 20, w, h}}}, {L"d"});
        server().layout(layout, ++epoch);
        image = std::make_unique<Composer>(layout, epoch);
        std::vector<Pixel> colors;
        if (mixed)
            colors = pattern(layout.screen(), true);
        else {
            colors.resize(w * h);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    colors[y * w + x] =
                        x < 64 && y < 64 ? 0x123456 : ((x & 255) << 16) | ((y & 255) << 8) | ((x + y) & 255);
        }
        image->blit({0, 0, w, h}, colors.data(), w * 4);
        server().publish(image->publish());
    };
    listener.start(s);
    create(131, 75);
    if (split) desktop->ends.first->settle();
    events.print("ready");
    if (encrypted) events.print(keyPin(s.identity));
    for (std::string cmd; std::getline(std::cin, cmd);) {
        if (cmd == "quit") break;
        if (split) desktop->ends.second->settle();
        if (cmd == "prepare") {
            listener.stop();
            listener.start(s, Server::Start::AfterLayout);
        }
        if (cmd == "restart") {
            listener.stop();
            listener.start(s);
            create(131, 75);
        }
        if (cmd.starts_with("set ")) {
            // Changes the settings of the running server, for instance "set port=5901 tls=0".
            Settings next = s;
            std::istringstream list(cmd.substr(4));
            for (std::string item; list >> item;) {
                const auto split = item.find('=');
                const auto name = item.substr(0, split), value = item.substr(split + 1);
                if (name == "address") next.address = value;
                if (name == "port") next.port = std::stoi(value);
                if (name == "web") next.webPort = std::stoi(value);
                if (name == "view") next.viewOnly = value == "1";
                if (name == "tls") next.encrypted = value == "1";
                if (name == "password") std::copy_n(value.begin(), 8, next.password.value.begin());
            }
            try {
                const bool done = listener.change(next);
                if (done) s = next;
                events.print(done ? "changed" : "busy");
            } catch (const std::exception& e) {
                events.print(std::string(listener.running() ? "kept " : "stopped ") + e.what());
            }
        }
        if (cmd == "resize") create(90, 65);
        if (cmd == "split" || cmd == "monitors") {
            // Same outer bounds as the initial desktop. The middle monitor
            // and the space above the shorter right monitor are private.
            Layout layout = selectDisplays({{L"a", L"Left", L"1", {-50, 20, 50, 75}, true},
                                            {L"b", L"Middle", L"2", {0, 20, 31, 75}},
                                            {L"c", L"Right", L"3", {31, 35, 50, 60}}},
                                           {L"a", L"c"});
            if (cmd == "monitors") {
                // Larger than a phone viewport for actual-size and panning checks.
                layout = selectDisplays({{L"a", L"Landscape", L"1", {-1280, 0, 1280, 720}, true},
                                         {L"c", L"Portrait", L"3", {0, -180, 600, 900}}},
                                        {L"a", L"c"});
            }
            server().layout(layout, ++epoch);
            image = std::make_unique<Composer>(layout, epoch);
            for (const auto& monitor : layout.displays) {
                auto r = layout.local(monitor.bounds);
                std::vector<Pixel> color(r.w * r.h, monitor.primary ? 0x4267ab : 0xb05038);
                image->blit(r, color.data(), r.w * 4);
            }
            server().publish(image->publish());
        }
        if (cmd == "handover") {
            // Like signing in: a new process shows another desktop to the same viewers.
            desktop.reset();
            events.print("gone");
            std::getline(std::cin, cmd);
            desktop = std::make_unique<Desktop>(remote, events);
            epoch = 0;
            create(131, 75);
        }
        if (cmd == "large") create(3840, 2160);
        if (cmd == "wide") create(3840, 1200, true);
        if (cmd == "grid") create(1024, 512);
        if (cmd == "page" || cmd == "down" || cmd == "up" || cmd == "edit" || cmd == "pan" || cmd == "drag") {
            if (cmd == "page") {
                create(1024, 768);
                top = 0;
            } else if (cmd != "pan") {
                top += cmd == "up" ? -113 : cmd == "drag" ? -31 : 73;
            }
            const int left = cmd == "pan" ? 53 : cmd == "drag" ? 14 : 0;
            server().publish(scrollingPage(*image, left, top, cmd == "edit" || cmd == "drag"));
        }
        if (split && cmd == "interrupt") {
            // Stop a repaint of the page after the server has staged its first
            // rows. A new layout invalidates the rest while it is in flight.
            desktop->ends.first->afterNextSend([&] {
                desktop->ends.first->settle();
                events.print("rows");
                std::string next;
                std::getline(std::cin, next);
                server().layout({}, ++epoch, true);
            });
            std::vector<Pixel> repaint(1024 * 768, 0xabcdef);
            image->blit({0, 0, 1024, 768}, repaint.data(), 1024 * 4);
            server().publish(image->publish());
            create(90, 65);
        }
        if (cmd == "panels") {
            std::vector<Pixel> panel(160 * 640, ++sequence * 0x13245);
            for (int x : {64, 800})
                image->blit({x, 64, 160, 640}, panel.data(), 160 * 4);
            server().publish(image->publish());
        }
        if (cmd == "detail") {
            std::mt19937 noise(++sequence);
            std::vector<Pixel> pixels(512 * 384);
            for (auto& pixel : pixels)
                pixel = noise();
            image->blit({288, 128, 512, 384}, pixels.data(), 512 * 4);
            server().publish(image->publish());
        }
        if (cmd == "patches") {
            patches(*image, ++sequence);
            server().publish(image->publish());
        }
        if (cmd == "spots") {
            // Squares that straddle tiles, too far apart to join.
            std::mt19937 noise(++sequence);
            std::vector<Pixel> spot(64 * 64);
            for (int y = 40; y + 64 <= 768; y += 144)
                for (int x = 40; x + 64 <= 1024; x += 144) {
                    for (size_t i = 0; i < spot.size(); i += 4)
                        std::fill_n(spot.data() + i, 4, noise() & 0xffffff);
                    image->blit({x, y, 64, 64}, spot.data(), 64 * 4);
                }
            server().publish(image->publish());
        }
        if (cmd == "counts") {
            auto stats = listener.stats();
            events.print(std::to_string(stats.viewers) + " " + std::to_string(stats.webViewers));
        }
        if (cmd == "pause") events.print(server().pause(0ms) ? "paused" : "busy");
        if (cmd == "resume") server().resume();
        if (cmd == "suspend") server().layout({}, ++epoch);
        if (cmd == "copy") listener.copy("outbound");
        if (cmd == "disconnect") server().disconnect();
        if (cmd == "colors") {
            std::vector<Pixel> colors(131 * 75);
            for (int y = 0; y < 75; ++y) {
                int count = y < 48 ? 2 : y < 60 ? 4 : 16;
                for (int x = 0; x < 131; ++x) {
                    int i = y < 48 ? x + y : x / 4 + y / 4;
                    colors[y * 131 + x] = 0x100000 + i % count * 0x050703;
                }
            }
            image->blit({0, 0, 131, 75}, colors.data(), 131 * 4);
            if (auto frame = image->publish()) server().publish(std::move(frame));
        }
        if (cmd == "shades" || cmd == "accent") {
            std::vector<Pixel> colors(131 * 75);
            for (int i = 0; i < int(colors.size()); ++i)
                colors[i] = (i & 255) * 0x010101;
            if (cmd == "accent") colors.back() = 0xabcdef;
            image->blit({0, 0, 131, 75}, colors.data(), 131 * 4);
            if (auto frame = image->publish()) server().publish(std::move(frame));
        }
        if (cmd == "padding") {
            // Repaint the top-left tile with identical RGB but a different high byte.
            std::vector<Pixel> tile(64 * 64, 0xff123456);
            image->blit({0, 0, 64, 64}, tile.data(), 64 * 4);
            if (auto frame = image->publish()) server().publish(std::move(frame));
        }
        if (cmd == "change") {
            Pixel white = 0xffffff;
            image->blit({70, 1, 1, 1}, &white, 4);
            server().publish(image->publish());
        }
        if (cmd == "cursor") {
            auto shape = std::make_shared<CursorShape>(CursorShape{2, 1, 1, 0, {0xff22bb44, 0}});
            server().publish(image->publish({33, 55, shape}));
        }
        if (split) desktop->ends.first->settle();
        events.print("ok");
    }
    listener.stop();
}
