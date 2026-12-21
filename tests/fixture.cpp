#include "server.hpp"
#include "pattern.hpp"
#include <iostream>
#include <mutex>
using namespace slate;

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
    void release(ClientId) override {
        if (trace) print("released");
    }
    void key(ClientId, bool down, std::uint32_t sym) override {
        print("key " + std::to_string(down) + " " + std::to_string(sym));
    }
    void pointer(ClientId, Byte buttons, int x, int y) override {
        print("mouse " + std::to_string(buttons) + " " + std::to_string(x) + " " + std::to_string(y));
    }
    void paste(std::string s) override { print("paste " + s); }
};
int main(int argc, char** argv) {
    if (argc < 2) return 1;
    Observer events;
    events.trace = argc > 2 && std::string(argv[2]) == "trace";
    Server server(events);
    Settings s;
    s.port = std::stoi(argv[1]);
    s.password.value = {'T', 'e', 's', 't', '1', '2', '3', '!'};
    s.viewOnly = argc > 2;
    s.clipboard = true;
    std::uint64_t epoch = 0;
    unsigned sequence = 0;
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
    for (std::string cmd; std::getline(std::cin, cmd);) {
        if (cmd == "quit") break;
        if (cmd == "resize") create(90, 65);
        if (cmd == "large") create(3840, 2160);
        if (cmd == "wide") create(3840, 1200, true);
        if (cmd == "grid") create(1024, 512);
        if (cmd == "patches") {
            patches(*image, ++sequence);
            server.publish(image->publish());
        }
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
