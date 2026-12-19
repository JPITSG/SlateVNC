#include "encoding.hpp"
#include <chrono>
#include <cstdio>

using namespace slate;
using Timer = std::chrono::steady_clock;
double elapsed(Timer::time_point t) {
    return std::chrono::duration<double, std::milli>(Timer::now() - t).count();
}
int main() {
    Rect screen{0, 0, 1920, 1080};
    Layout layout = selectDisplays({{L"d", L"monitor", L"display", screen}}, {L"d"});
    Composer source(layout, 1);
    std::vector<Pixel> pixels(screen.w * screen.h);
    for (int y = 0; y < screen.h; ++y)
        for (int x = 0; x < screen.w; ++x) {
            unsigned v = ((x / 8) ^ (y / 16)) % 7;
            pixels[y * screen.w + x] = (y % 16 < 3 || x % 8 == 0) ? 0xfafafa : v * 0x181818;
        }
    source.blit(screen, pixels.data(), screen.w * 4);
    auto frame = source.publish();
    for (auto encoding : {Raw, Hextile, Zlib, Tight, Zrle}) {
        Encoder encoder;
        for (Rect area : {screen, Rect{64, 64, 64, 64}}) {
            std::vector<double> times, first;
            size_t bytes = 0;
            for (int i = 0; i < 32; ++i) {
                size_t size = 0;
                auto start = Timer::now();
                encoder.update(*frame, {area}, encoding, Format{}, false, false, false, [&](View packet) {
                    if (i >= 2 && !size) first.push_back(elapsed(start));
                    size += packet.size();
                });
                if (i >= 2) {
                    times.push_back(elapsed(start));
                    bytes += size;
                }
            }
            std::sort(times.begin(), times.end());
            std::sort(first.begin(), first.end());
            std::printf(
                "encoding %2d   %4d x %4d    median ms %7.3f    first write ms %7.3f    mean bytes %zu\n",
                int(encoding), area.w, area.h, times[15], first[15], bytes / 30);
        }
    }
}
