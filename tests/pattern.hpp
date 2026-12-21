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

// Smooth color with independent grain in each channel. Pixels rarely repeat,
// so nearly all the savings come from variable-length codes.
inline std::vector<slate::Pixel> photo(slate::Rect screen) {
    std::vector<slate::Pixel> pixels(screen.w * screen.h);
    std::mt19937 noise(42);
    for (int y = 0; y < screen.h; ++y)
        for (int x = 0; x < screen.w; ++x) {
            unsigned grain = noise() & 0x0f0f0f;
            unsigned r = 40 + x * 160 / screen.w, g = 40 + y * 160 / screen.h,
                     b = 40 + (x + y) * 160 / (screen.w + screen.h);
            pixels[y * screen.w + x] = (r << 16 | g << 8 | b) + grain;
        }
    return pixels;
}

// 128 disjoint changes inside a 1024 x 512 desktop. Short runs of color
// keep the workload between flat UI and incompressible random noise.
inline void patches(slate::Composer& source, unsigned seed) {
    std::mt19937 noise(seed);
    std::vector<slate::Pixel> patch(60 * 60);
    for (int y = 2; y < 512; y += 64)
        for (int x = 2; x < 1024; x += 64) {
            for (size_t i = 0; i < patch.size(); i += 3)
                std::fill_n(patch.data() + i, 3, noise() & 0xffffff);
            source.blit({x, y, 60, 60}, patch.data(), 60 * 4);
        }
}
