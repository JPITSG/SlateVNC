#include "encoding.hpp"
#include "pattern.hpp"
#include <chrono>
#include <cstdio>
#include <string_view>

using namespace slate;
using Timer = std::chrono::steady_clock;
double elapsed(Timer::time_point t) {
    return std::chrono::duration<double, std::milli>(Timer::now() - t).count();
}
int main(int argc, char** argv) {
    bool wide = argc == 2 && std::string_view(argv[1]) == "--wide";
    bool fragmented = argc == 2 && std::string_view(argv[1]) == "--patches";
    bool grainy = argc == 2 && std::string_view(argv[1]) == "--photo";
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
                    *frame, parts, encoding, canvas ? rgbx : Format{}, false, false, false,
                    [&](View packet) {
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
