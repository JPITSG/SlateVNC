#pragma once
#include <algorithm>
#include <cstdint>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace slate {
using Byte = std::uint8_t;
using Bytes = std::vector<Byte>;
using View = std::span<const Byte>;
using Pixel = std::uint32_t; // Desktop BGRA in little endian memory.
struct Rect {
    int x{}, y{}, w{}, h{};
    bool empty() const { return w <= 0 || h <= 0; }
    int right() const { return x + w; }
    int bottom() const { return y + h; }
    bool contains(int px, int py) const { return px >= x && py >= y && px < right() && py < bottom(); }
    bool operator==(const Rect&) const = default;
};
Rect intersect(Rect a, Rect b);
Rect unite(Rect a, Rect b);

struct Display {
    std::wstring id, name, device;
    Rect bounds;
    bool primary{};
    bool operator==(const Display&) const = default;
};
using Selection = std::set<std::wstring>;
struct Layout {
    Rect bounds; // physical Windows coordinates, possibly negative
    std::vector<Display> displays;
    bool valid() const;
    const Display* displayAt(int desktopX, int desktopY) const;
    bool allows(int x, int y) const { return displayAt(x, y) != nullptr; }
    bool sameSources(const Layout&) const;
    Rect local(Rect r) const {
        r.x -= bounds.x;
        r.y -= bounds.y;
        return r;
    }
    Rect screen() const { return {0, 0, bounds.w, bounds.h}; }
    bool operator==(const Layout&) const = default;
};
Layout selectDisplays(const std::vector<Display>& active, const Selection& selected);

constexpr int tileSize = 64;
struct Tile {
    Pixel data[tileSize * tileSize];
    std::uint64_t stamp, predecessor;
    Rect delta; // changed bounds relative to predecessor, in screen coordinates
};
struct CursorShape {
    int w{}, h{}, hotX{}, hotY{};
    std::vector<Pixel> pixels; // ARGB, unpremultiplied
};
struct Cursor {
    int x{}, y{}; // hotspot in framebuffer coordinates
    std::shared_ptr<const CursorShape> shape;
    bool operator==(const Cursor&) const = default;
    Rect bounds() const;
};
struct Frame {
    Layout layout;
    std::uint64_t epoch{};
    int columns{};
    std::vector<std::shared_ptr<const Tile>> tiles;
    Cursor cursor;
    void read(Rect r, Pixel* out, bool paintCursor) const;
};

struct ScrollCopy {
    Rect destination;
    int sourceY;
};

// Requires a complete previous framebuffer in the same pixel format.
// The copies precede the remaining pixel rectangles in the update.
std::vector<ScrollCopy> findScroll(const Frame& previous, const Frame& next, bool softwareCursor,
                                   std::vector<Rect>& pixels);

// One producer, immutable snapshots. A slow viewer retains only the snapshot
// being encoded. No full-size copies on cursor motion or static desktops.
class Composer {
    struct Pending {
        std::shared_ptr<Tile> tile;
        Rect dirty;
    };
    Frame frame;
    std::vector<Pending> staging;
    std::uint64_t serial{};
    Rect quiet;
    bool first = true, pending = false;

  public:
    Composer(const Layout&, std::uint64_t epoch, std::size_t blankBytes = 0);
    Composer(const Composer&) = delete;
    Composer& operator=(const Composer&) = delete;
    void blit(Rect target, const void* src, int pitch);
    std::shared_ptr<const Frame> publish(Cursor cursor = {});
    // Changes confined to this area wait until something beside them changes.
    void ignore(Rect area);
};

class Damage {
    struct Seen {
        std::uint64_t stamp{};
        Rect area{}, repaint{};
    };
    std::vector<Seen> seen;
    Cursor previous;
    std::uint64_t epoch{};

  public:
    // The previous snapshot narrows changes in tiles that moved on more than
    // one generation since the viewer last received them.
    std::vector<Rect> take(const Frame&, Rect area, bool force, bool softwareCursor,
                           const Frame* before = nullptr);
};

// Join nearby rectangles for viewers that spend more time per rectangle than
// per pixel. Pointer footprints stay separate from other changes.
void coalesce(std::vector<Rect>& areas, Rect oldPointer = {}, Rect newPointer = {});
} // namespace slate
