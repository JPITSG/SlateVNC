#include "frame.hpp"
#include <cstring>
#include <stdexcept>

namespace slate {
Rect intersect(Rect a, Rect b) {
    int x = std::max(a.x, b.x), y = std::max(a.y, b.y);
    return {x, y, std::max(0, std::min(a.right(), b.right()) - x),
            std::max(0, std::min(a.bottom(), b.bottom()) - y)};
}
Rect unite(Rect a, Rect b) {
    if (a.empty()) return b;
    if (b.empty()) return a;
    int x = std::min(a.x, b.x), y = std::min(a.y, b.y);
    return {x, y, std::max(a.right(), b.right()) - x, std::max(a.bottom(), b.bottom()) - y};
}

bool Layout::valid() const {
    return !displays.empty() && !bounds.empty() && bounds.w <= 65535 && bounds.h <= 65535 &&
           std::int64_t(bounds.w) * bounds.h <= 40000000;
}
bool Layout::allows(int x, int y) const {
    return std::any_of(displays.begin(), displays.end(), [&](auto& d) { return d.bounds.contains(x, y); });
}
bool Layout::sameSources(const Layout& other) const {
    // Friendly monitor names are UI labels. Match every physical target
    // (including clones), its GDI device and its place on the desktop.
    return bounds == other.bounds && std::equal(displays.begin(), displays.end(), other.displays.begin(),
                                                other.displays.end(), [](const Display& a, const Display& b) {
                                                    return a.id == b.id && a.device == b.device &&
                                                           a.bounds == b.bounds && a.primary == b.primary;
                                                });
}
Layout selectDisplays(const std::vector<Display>& active, const Selection& selected) {
    Layout result;
    for (auto& d : active) {
        if (d.id.empty() || !selected.count(d.id) || d.bounds.empty()) continue;
        if (std::count_if(active.begin(), active.end(), [&](auto& a) { return a.id == d.id; }) != 1) continue;
        result.displays.push_back(d);
        result.bounds = unite(result.bounds, d.bounds);
    }
    return result;
}

Rect Cursor::bounds() const {
    if (!shape) return {};
    return {x - shape->hotX, y - shape->hotY, shape->w, shape->h};
}

void Frame::read(Rect r, Pixel* out, bool paintCursor) const {
    for (int y = r.y; y < r.bottom(); ++y) {
        Pixel* row = out + (y - r.y) * r.w;
        for (int x = r.x; x < r.right();) {
            const Tile& t = *tiles[(y / tileSize) * columns + x / tileSize];
            int n = std::min(tileSize - x % tileSize, r.right() - x);
            std::memcpy(row + (x - r.x), t.data + (y % tileSize) * tileSize + x % tileSize,
                        n * sizeof(Pixel));
            x += n;
        }
    }
    if (!paintCursor || !cursor.shape) return;
    Rect c = cursor.bounds(), clip = intersect(c, r);
    for (int y = clip.y; y < clip.bottom(); ++y)
        for (int x = clip.x; x < clip.right(); ++x) {
            Pixel p = cursor.shape->pixels[(y - c.y) * c.w + x - c.x];
            unsigned a = p >> 24;
            if (!a) continue;
            Pixel& bg = out[(y - r.y) * r.w + x - r.x];
            Pixel mixed = 0;
            for (int shift : {0, 8, 16})
                mixed |= ((((p >> shift) & 255) * a + ((bg >> shift) & 255) * (255 - a) + 127) / 255)
                         << shift;
            bg = mixed;
        }
}

Composer::Composer(const Layout& l, std::uint64_t epoch, std::size_t blankBytes) {
    if (!l.valid()) throw std::invalid_argument("Invalid display layout");
    frame.layout = l;
    frame.epoch = epoch;
    frame.columns = (l.bounds.w + tileSize - 1) / tileSize;
    frame.tiles.resize(frame.columns * ((l.bounds.h + tileSize - 1) / tileSize));
    staging.resize(frame.tiles.size());
    // Preallocate only blank tiles. Zeroes supply the background for a
    // partial first write across an edge or a gap between displays.
    auto count = std::min(staging.size(), blankBytes / sizeof(Tile));
    for (size_t i = 0; i < count; ++i)
        staging[i].tile = std::make_shared<Tile>();
}

// GDI and DXGI can supply different high bytes for identical desktop RGB.
static bool sameRgb(Pixel a, Pixel b) {
    return ((a ^ b) & 0xffffff) == 0;
}

static bool sameRow(const Pixel* old, const void* source, int width) {
    if (!std::memcmp(old, source, width * sizeof(Pixel))) return true;
    auto* bytes = static_cast<const Byte*>(source);
    auto read = [&](int x) {
        Pixel pixel;
        std::memcpy(&pixel, bytes + x * sizeof(Pixel), sizeof(Pixel)); // May be unaligned.
        return pixel;
    };
    // Exit early for changed tiles. The reduction handles rows of padding
    // differences without branching on every pixel.
    if (!sameRgb(old[0], read(0))) return false;
    Pixel diff = 0;
    for (int i = 1; i < width; ++i)
        diff |= old[i] ^ read(i);
    return !(diff & 0xffffff);
}

void Composer::blit(Rect r, const void* source, int pitch) {
    if (r.empty() || intersect(frame.layout.screen(), r) != r || pitch < r.w * 4)
        throw std::invalid_argument("Invalid capture region");
    const auto* src = static_cast<const Byte*>(source);
    // Write directly into future snapshot tiles. A partial write needs the
    // previous contents (or black for unfilled parts of the first frame).
    for (int ty = r.y / tileSize; ty <= (r.bottom() - 1) / tileSize; ++ty)
        for (int tx = r.x / tileSize; tx <= (r.right() - 1) / tileSize; ++tx) {
            auto i = ty * frame.columns + tx;
            auto& dest = staging[i];
            Rect tile{tx * tileSize, ty * tileSize, tileSize, tileSize};
            Rect part = intersect(r, tile);
            const auto& old = frame.tiles[i];
            auto* in = src + (part.y - r.y) * pitch + (part.x - r.x) * 4;
            int offset = (part.y - tile.y) * tileSize + (part.x - tile.x);
            // GDI supplies the entire display even when it is idle. Leave
            // identical regions alone unless an earlier write overlaps.
            if (old && dest.dirty.empty()) {
                int row = 0;
                while (row < part.h && sameRow(old->data + offset + row * tileSize, in + row * pitch, part.w))
                    ++row;
                if (row == part.h) continue;
            }
            if (!dest.tile) {
                dest.tile = std::make_shared_for_overwrite<Tile>();
                if (part != tile) {
                    if (old)
                        std::memcpy(dest.tile->data, old->data, sizeof(old->data));
                    else
                        std::fill_n(dest.tile->data, tileSize * tileSize, 0u);
                }
            }
            for (int y = 0; y < part.h; ++y)
                std::memcpy(dest.tile->data + offset + y * tileSize, in + y * pitch, part.w * 4);
            dest.dirty = unite(dest.dirty, part);
            pending = true;
        }
}

// Drop unchanged margins once on the producer. Stop the horizontal
// search as soon as both edges are known to have changed.
static Rect changes(Rect box, const Tile& tile, const Tile& old) {
    int x = box.x % tileSize, y = box.y % tileSize;
    const Pixel* data = tile.data + y * tileSize + x;
    const Pixel* prev = old.data + y * tileSize + x;
    auto equal = [&](int row) { return sameRow(data + row * tileSize, prev + row * tileSize, box.w); };
    int top = 0, bottom = box.h;
    while (top < bottom && equal(top))
        ++top;
    if (top == bottom) return {};
    while (bottom > top + 1 && equal(bottom - 1))
        --bottom;
    int left = box.w, right = 0;
    for (int j = top; j < bottom && (left || right < box.w); ++j) {
        const auto* a = data + j * tileSize;
        const auto* b = prev + j * tileSize;
        int i = 0;
        while (i < left && sameRgb(a[i], b[i]))
            ++i;
        left = i;
        i = box.w;
        while (i > right && sameRgb(a[i - 1], b[i - 1]))
            --i;
        right = i;
    }
    return {box.x + left, box.y + top, right - left, bottom - top};
}

std::shared_ptr<const Frame> Composer::publish(Cursor cursor) {
    bool changed = first || cursor != frame.cursor;
    if (!pending && !changed) return {};
    pending = false;
    frame.cursor = std::move(cursor);
    first = false;
    const auto screen = frame.layout.screen();
    for (int i = 0; i < int(staging.size()); ++i) {
        auto& old = frame.tiles[i];
        auto& [t, dirty] = staging[i];
        if (old && dirty.empty()) continue;
        if (!t) t = std::make_shared<Tile>(); // Entire tile in a gap.
        Rect delta = old ? changes(dirty, *t, *old)
                         : intersect(screen, {(i % frame.columns) * tileSize, (i / frame.columns) * tileSize,
                                              tileSize, tileSize});
        dirty = {};
        // Unchanged tiles remain private scratch for the next capture.
        if (delta.empty()) continue;
        t->stamp = ++serial;
        t->predecessor = old ? old->stamp : 0;
        t->delta = delta;
        old = std::move(t);
        changed = true;
    }
    return changed ? std::make_shared<const Frame>(frame) : nullptr;
}

std::vector<Rect> Damage::take(const Frame& f, Rect area, bool force, bool softwareCursor) {
    if (epoch != f.epoch || seen.size() != f.tiles.size()) {
        seen.assign(f.tiles.size(), {});
        epoch = f.epoch;
        previous = {};
    }
    Cursor current = softwareCursor ? f.cursor : Cursor{};
    if (previous != current) {
        // Invalidate both footprints, even outside this update request.
        for (Rect box : {previous.bounds(), current.bounds()}) {
            auto r = intersect(box, f.layout.screen());
            if (!r.empty())
                for (int y = r.y / tileSize; y <= (r.bottom() - 1) / tileSize; ++y)
                    for (int x = r.x / tileSize; x <= (r.right() - 1) / tileSize; ++x) {
                        auto& repaint = seen[y * f.columns + x].repaint;
                        repaint =
                            unite(repaint, intersect(r, {x * tileSize, y * tileSize, tileSize, tileSize}));
                    }
        }
        previous = current;
    }
    std::vector<Rect> runs;
    area = intersect(area, f.layout.screen());
    if (area.empty()) return runs;
    for (int ty = area.y / tileSize; ty <= (area.bottom() - 1) / tileSize; ++ty) {
        for (int tx = area.x / tileSize; tx <= (area.right() - 1) / tileSize; ++tx) {
            auto i = ty * f.columns + tx;
            auto& cache = seen[i];
            auto& tile = *f.tiles[i];
            Rect r = intersect(area, {tx * tileSize, ty * tileSize, tileSize, tileSize});
            Rect covered = r;
            bool knownArea = intersect(cache.area, r) == r;
            if (!force && knownArea) {
                // A skipped generation needs the entire requested part of the
                // tile. A one-step delta is safe only with its exact base.
                if (cache.stamp == tile.stamp)
                    r = intersect(r, cache.repaint);
                else if (cache.stamp == tile.predecessor)
                    r = intersect(r, unite(cache.repaint, tile.delta));
                if (r.empty()) continue;
            }
            // A forced refresh inside an unchanged tile must not shrink
            // the viewer's known area. Keep cursor invalidations conservative.
            if (!knownArea || cache.stamp != tile.stamp || !cache.repaint.empty())
                cache = {tile.stamp, covered, {}};
            if (!runs.empty() && runs.back().y == r.y && runs.back().h == r.h && runs.back().right() == r.x)
                runs.back().w += r.w;
            else
                runs.push_back(r);
        }
    }
    std::vector<Rect> result;
    for (Rect r : runs) {
        if (!result.empty() && result.back().x == r.x && result.back().w == r.w &&
            result.back().bottom() == r.y)
            result.back().h += r.h;
        else
            result.push_back(r);
    }
    // Bound rectangle count for fragmented updates and extreme aspect ratios.
    if (result.size() > 4096) return {area};
    return result;
}
} // namespace slate
