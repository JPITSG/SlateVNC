#pragma once
#include "frame.hpp"
#include <random>

// A reproducible mix of repeated UI elements and a detailed, off-grid panel.
inline std::vector<slate::Pixel> pattern(slate::Rect screen, bool wide) {
    std::vector<slate::Pixel> pixels(screen.w * screen.h);
    std::mt19937 noise(42);
    for (int y = 0; y < screen.h; ++y)
        for (int x = 0; x < screen.w; ++x) {
            unsigned v = ((x / 8) ^ (y / 16)) % 7;
            pixels[y * screen.w + x] = (y % 16 < 3 || x % 8 == 0) ? 0xfafafa : v * 0x181818;
            if (wide && x >= 1341 && x < 2437 && y >= 61 && y < 1112)
                pixels[y * screen.w + x] = noise() & 0xffffff;
        }
    return pixels;
}
