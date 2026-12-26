#include "encoding.hpp"
#include "pattern.hpp"
#include "pair.hpp"
#include <chrono>
#include <cstdio>
#include <string_view>
#include <thread>

using namespace slate;
using Timer = std::chrono::steady_clock;
double elapsed(Timer::time_point t) {
    return std::chrono::duration<double, std::milli>(Timer::now() - t).count();
}
// End at the receiving side of the service link, before any viewer encoding.
// The paired channel stands in for the Windows pipe and memory mapping.
void benchmarkLink(Rect screen) {
    auto ends = PairedChannel::create();
    Events events;
    DesktopLink viewer(events);
    ServerLink capture(*ends.first, events);
    std::jthread reports([&] { capture.run(); }), images([&] { viewer.run(ends.second); });
    Layout layout = selectDisplays({{L"d", L"monitor", L"display", screen}}, {L"d"});
    capture.layout(layout, 1);
    Composer source(layout, 1);
    auto pixels = pattern(screen, false);
    for (bool initial : {true, false}) {
        std::vector<double> times;
        for (int i = 0; i < 32; ++i) {
            // A new connection starts with blank tiles. A repaint changes
            // every pixel compared with the image already at the receiver.
            if (initial) capture.publish(nullptr);
            for (auto& pixel : pixels)
                pixel ^= 0x123456;
            source.blit(screen, pixels.data(), screen.w * 4);
            auto frame = source.publish();
            ends.first->settle();
            auto start = Timer::now();
            capture.publish(frame);
            ends.first->settle();
            if (i >= 2) times.push_back(elapsed(start));
        }
        std::sort(times.begin(), times.end());
        std::printf("%-7s   %4d x %4d    median ms %7.3f    p95 ms %7.3f\n", initial ? "initial" : "repaint",
                    screen.w, screen.h, (times[14] + times[15]) / 2, times[28]);
    }
    ends.first->close();
}
int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--link") {
        benchmarkLink({0, 0, 1920, 1080});
        benchmarkLink({0, 0, 3840, 2160});
        return 0;
    }
    bool rgb565 = false;
    std::string_view scene;
    for (int i = 1; i < argc; ++i) {
        std::string_view option(argv[i]);
        if (option == "--rgb565")
            rgb565 = true;
        else if (scene.empty() && (option == "--wide" || option == "--patches" || option == "--photo"))
            scene = option;
        else
            return 2;
    }
    const bool wide = scene == "--wide", fragmented = scene == "--patches", grainy = scene == "--photo";
    Format format;
    if (rgb565) {
        format = {16, 16, false, true, 31, 63, 31, 11, 5, 0};
        std::puts("16-bit RGB565");
    }
    Rect screen = fragmented ? Rect{0, 0, 1024, 512} : wide ? Rect{0, 0, 3840, 1200} : Rect{0, 0, 1920, 1080};
    Layout layout = selectDisplays({{L"d", L"monitor", L"display", screen}}, {L"d"});
    Composer source(layout, 1);
    auto pixels = grainy ? photo(screen) : pattern(screen, wide);
    source.blit(screen, pixels.data(), screen.w * 4);
    auto frame = source.publish();
    // Canvas viewers prefer ZRLE but also accept Zlib and solid fills in RGBX.
    Format rgbx;
    rgbx.rs = 0;
    rgbx.bs = 16;
    UpdateExtras mixed;
    mixed.zlib = mixed.rre = true;
    struct {
        const char* name;
        Encoding encoding;
        bool canvas = false;
    } modes[]{{"raw", Raw},     {"hextile", Hextile}, {"zlib", Zlib},
              {"tight", Tight}, {"zrle", Zrle},       {"canvas", Zrle, true}};
    for (auto [name, encoding, canvas] : modes) {
        if (canvas && rgb565) continue;
        if ((wide || grainy || fragmented) && (encoding == Raw || encoding == Hextile)) continue;
        Encoder encoder;
        Damage viewer;
        if (fragmented) viewer.take(*frame, screen, true, false);
        for (Rect area :
             {screen, Rect{(screen.w - 512) / 2, (screen.h - 512) / 2, 512, 512}, Rect{64, 64, 64, 64}}) {
            std::vector<double> times, first;
            std::vector<Rect> parts{area};
            size_t bytes = 0;
            for (int i = 0; i < 32; ++i) {
                if (fragmented) {
                    patches(source, i + 1);
                    frame = source.publish();
                    parts = viewer.take(*frame, screen, false, false);
                }
                size_t size = 0;
                auto start = Timer::now();
                encoder.update(
                    *frame, parts, encoding, canvas ? rgbx : format, false, false, false,
                    [&](View packet, bool) {
                        if (i >= 2 && !size) first.push_back(elapsed(start));
                        size += packet.size();
                    },
                    canvas ? mixed : UpdateExtras{});
                if (i >= 2) {
                    times.push_back(elapsed(start));
                    bytes += size;
                }
            }
            std::sort(times.begin(), times.end());
            std::sort(first.begin(), first.end());
            std::printf("%-7s   %4d x %4d    median ms %7.3f    p95 ms %7.3f    first write ms %7.3f "
                        "   mean bytes %zu\n",
                        name, area.w, area.h, (times[14] + times[15]) / 2, times[28],
                        (first[14] + first[15]) / 2, bytes / 30);
            if (fragmented) break;
        }
    }
}
