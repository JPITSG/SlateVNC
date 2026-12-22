#include "server.hpp"
#include "pattern.hpp"
#include <iostream>
#include <mutex>
using namespace slate;
using namespace std::chrono_literals;

struct Observer : Events {
    std::mutex guard;
    bool trace = false;
    void print(std::string s) {
        std::lock_guard lock(guard);
        std::cout << s << std::endl;
    }
    void log(std::string s) override { std::cerr << s << std::endl; }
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
    void paste(std::string s) override { print("paste " + s); }
};
int main(int argc, char** argv) {
    if (argc < 2) return 1;
    // A last argument of "tls" serves encrypted connections.
    bool encrypted = std::string(argv[argc - 1]) == "tls";
    argc -= encrypted;
    Observer events;
    events.trace = argc > 2 && std::string(argv[2]) == "trace";
    Server server(events);
    Settings s;
    s.port = std::stoi(argv[1]);
    s.password.value = {'T', 'e', 's', 't', '1', '2', '3', '!'};
    s.viewOnly = argc > 2;
    s.clipboard = true;
    s.encrypted = encrypted;
    if (encrypted) s.identity = createIdentity();
    std::uint64_t epoch = 0;
    unsigned sequence = 0;
    int top = 0;
    std::unique_ptr<Composer> image;
    auto create = [&](int w, int h, bool mixed = false) {
        Layout layout = selectDisplays({{L"d", L"Monitor", L"display", {-50, 20, w, h}}}, {L"d"});
        server.layout(layout, ++epoch);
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
        server.publish(image->publish());
    };
    server.start(s);
    create(131, 75);
    events.print("ready");
    if (encrypted) events.print(keyPin(s.identity));
    for (std::string cmd; std::getline(std::cin, cmd);) {
        if (cmd == "quit") break;
        if (cmd == "resize") create(90, 65);
        if (cmd == "split") {
            // Same outer bounds as the initial desktop. The middle monitor
            // and the space above the shorter right monitor are private.
            Layout layout = selectDisplays({{L"a", L"Left", L"1", {-50, 20, 50, 75}, true},
                                            {L"b", L"Middle", L"2", {0, 20, 31, 75}},
                                            {L"c", L"Right", L"3", {31, 35, 50, 60}}},
                                           {L"a", L"c"});
            server.layout(layout, ++epoch);
            image = std::make_unique<Composer>(layout, epoch);
            server.publish(image->publish());
        }
        if (cmd == "large") create(3840, 2160);
        if (cmd == "wide") create(3840, 1200, true);
        if (cmd == "grid") create(1024, 512);
        if (cmd == "page" || cmd == "down" || cmd == "up" || cmd == "edit") {
            if (cmd == "page") {
                create(1024, 768);
                top = 0;
            } else {
                top += cmd == "up" ? -113 : 73;
            }
            // A scrolling pane with fixed margins, a translucent pointer
            // and an optional one-pixel change inside the moved area.
            Rect pane{31, 41, 960, 672};
            std::vector<Pixel> pixels(pane.w * pane.h);
            for (int y = 0; y < pane.h; ++y) {
                std::mt19937 noise(unsigned(top + y) + 1);
                for (int x = 0; x < pane.w; x += 8)
                    std::fill_n(pixels.data() + y * pane.w + x, 8, noise() & 0xffffff);
            }
            if (cmd == "edit") pixels[230 * pane.w + 389] ^= 1;
            image->blit(pane, pixels.data(), pane.w * 4);
            auto shape = std::make_shared<CursorShape>(
                CursorShape{17, 21, 3, 5, std::vector<Pixel>(17 * 21, 0x80e05212)});
            server.publish(image->publish({517, 285, shape}));
        }
        if (cmd == "panels") {
            std::vector<Pixel> panel(160 * 640, ++sequence * 0x13245);
            for (int x : {64, 800})
                image->blit({x, 64, 160, 640}, panel.data(), 160 * 4);
            server.publish(image->publish());
        }
        if (cmd == "detail") {
            std::mt19937 noise(++sequence);
            std::vector<Pixel> pixels(512 * 384);
            for (auto& pixel : pixels)
                pixel = noise();
            image->blit({288, 128, 512, 384}, pixels.data(), 512 * 4);
            server.publish(image->publish());
        }
        if (cmd == "patches") {
            patches(*image, ++sequence);
            server.publish(image->publish());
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
            server.publish(image->publish());
        }
        if (cmd == "pause") events.print(server.pause(0ms) ? "paused" : "busy");
        if (cmd == "resume") server.resume();
        if (cmd == "suspend") server.layout({}, ++epoch);
        if (cmd == "copy") server.copy("outbound");
        if (cmd == "disconnect") server.disconnect();
        if (cmd == "padding") {
            // Repaint the top-left tile with identical RGB but a different high byte.
            std::vector<Pixel> tile(64 * 64, 0xff123456);
            image->blit({0, 0, 64, 64}, tile.data(), 64 * 4);
            if (auto frame = image->publish()) server.publish(std::move(frame));
        }
        if (cmd == "change") {
            Pixel white = 0xffffff;
            image->blit({70, 1, 1, 1}, &white, 4);
            server.publish(image->publish());
        }
        if (cmd == "cursor") {
            auto shape = std::make_shared<CursorShape>(CursorShape{2, 1, 1, 0, {0xff22bb44, 0}});
            server.publish(image->publish({33, 55, shape}));
        }
        events.print("ok");
    }
}
