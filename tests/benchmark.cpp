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

// Use the same sequence as the loopback viewer. Time the search as well
// as encoding, with the last image still available to the viewer.
void benchmarkMotion(const Format& format) {
    constexpr Rect screen{0, 0, 1024, 768};
    Layout layout = selectDisplays({{L"d", L"monitor", L"display", screen}}, {L"d"});
    for (auto encoding : {Tight, Zrle}) {
        struct Step {
            const char* name;
            int left, dy;
            bool edit = false;
            std::vector<double> times{};
            size_t bytes = 0, copied = 0;
        } steps[]{{"down", 0, 73}, {"up", 0, -113},         {"edit", 0, 73, true}, {"clear", 0, 73},
                  {"pan", 53, 0},  {"drag", 14, -31, true}, {"return", 0, 73}};
        Composer source(layout, 1);
        unsigned top = 0;
        auto current = scrollingPage(source, 0, top, false);
        Encoder encoder;
        Damage viewer;
        auto full = viewer.take(*current, screen, true, true);
        encoder.update(*current, full, encoding, format, false, false, false, [](View, bool) {});
        for (int i = 0; i < 32; ++i) {
            for (auto& step : steps) {
                top += step.dy;
                auto next = scrollingPage(source, step.left, top, step.edit);
                auto parts = viewer.take(*next, screen, false, true, current.get());
                UpdateExtras extras;
                size_t size = 0;
                auto start = Timer::now();
                extras.copies = findScroll(*current, *next, true, parts);
                encoder.update(
                    *next, parts, encoding, format, false, false, false,
                    [&](View packet, bool) { size += packet.size(); }, extras);
                if (i >= 2) {
                    step.times.push_back(elapsed(start));
                    step.bytes += size;
                    for (auto copy : extras.copies)
                        step.copied += copy.destination.w * copy.destination.h;
                }
                current = std::move(next);
            }
        }
        for (auto& step : steps) {
            auto& ms = step.times;
            std::sort(ms.begin(), ms.end());
            std::printf(
                "%-7s %-7s median ms %7.3f    p95 ms %7.3f    mean bytes %zu    mean pixels copied %zu\n",
                encoding == Tight ? "tight" : "zrle", step.name, (ms[14] + ms[15]) / 2, ms[28],
                step.bytes / ms.size(), step.copied / ms.size());
        }
    }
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
        else if (scene.empty() &&
                 (option == "--wide" || option == "--patches" || option == "--photo" || option == "--motion"))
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
    if (scene == "--motion") {
        benchmarkMotion(format);
        return 0;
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
