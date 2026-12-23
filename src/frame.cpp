#include "frame.hpp"
#include <array>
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
const Display* Layout::displayAt(int x, int y) const {
    for (const auto& d : displays)
        if (d.bounds.contains(x, y)) return &d;
    return nullptr;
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
    // Finish each tile before moving on. Following desktop rows instead
    // would jump between distant tiles every 64 pixels.
    for (int y = r.y, h; y < r.bottom(); y += h) {
        h = std::min(tileSize - y % tileSize, r.bottom() - y);
        for (int x = r.x, w; x < r.right(); x += w) {
            w = std::min(tileSize - x % tileSize, r.right() - x);
            const Pixel* src = tiles[(y / tileSize) * columns + x / tileSize]->data +
                               (y % tileSize) * tileSize + x % tileSize;
            Pixel* dst = out + std::size_t(y - r.y) * r.w + (x - r.x);
            if (r.w == tileSize && w == tileSize) {
                std::memcpy(dst, src, tileSize * h * sizeof(Pixel));
                continue;
            }
            for (int row = 0; row < h; ++row, src += tileSize, dst += r.w)
                if (w == tileSize) // A constant size compiles to a few vector moves.
                    std::memcpy(dst, src, tileSize * sizeof(Pixel));
                else
                    std::memcpy(dst, src, w * sizeof(Pixel));
        }
    }
    if (!paintCursor || !cursor.shape) return;
    Rect c = cursor.bounds(), clip = intersect(c, r);
    for (int y = clip.y; y < clip.bottom(); ++y)
        for (int x = clip.x; x < clip.right(); ++x) {
            Pixel p = cursor.shape->pixels[(y - c.y) * c.w + x - c.x];
            unsigned a = p >> 24;
            // The hotspot may be shared while the arrow extends into a gap.
            if (!a ||
                (layout.displays.size() > 1 && !layout.allows(x + layout.bounds.x, y + layout.bounds.y)))
                continue;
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
            auto* out = dest.tile->data + offset;
            if (part.w == tileSize && pitch == tileSize * 4)
                std::memcpy(out, in, tileSize * 4 * part.h);
            else
                for (int y = 0; y < part.h; ++y)
                    if (part.w == tileSize)
                        std::memcpy(out + y * tileSize, in + y * pitch, tileSize * 4);
                    else
                        std::memcpy(out + y * tileSize, in + y * pitch, part.w * 4);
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
        if (old && intersect(delta, quiet) == delta) {
            dirty = delta; // Keep the difference for a later update.
            continue;
        }
        t->stamp = ++serial;
        t->predecessor = old ? old->stamp : 0;
        t->delta = delta;
        old = std::move(t);
        changed = true;
    }
    return changed ? std::make_shared<const Frame>(frame) : nullptr;
}

void Composer::ignore(Rect area) {
    if (quiet == area) return;
    quiet = area;
    pending = true; // Look again at anything held back until now.
}

std::vector<Rect> Damage::take(const Frame& f, Rect area, bool force, bool softwareCursor,
                               const Frame* before) {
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
    if (before && (before->epoch != f.epoch || before->tiles.size() != f.tiles.size())) before = nullptr;
    for (int ty = area.y / tileSize; ty <= (area.bottom() - 1) / tileSize; ++ty) {
        for (int tx = area.x / tileSize; tx <= (area.right() - 1) / tileSize; ++tx) {
            auto i = ty * f.columns + tx;
            auto& cache = seen[i];
            auto& tile = *f.tiles[i];
            Rect r = intersect(area, {tx * tileSize, ty * tileSize, tileSize, tileSize});
            Rect covered = r;
            bool knownArea = intersect(cache.area, r) == r;
            if (!force && knownArea) {
                // A one-step delta is safe only with its exact base. After a
                // skipped generation compare the pixels if that base is still
                // available, or send the entire requested part of the tile.
                if (cache.stamp == tile.stamp)
                    r = intersect(r, cache.repaint);
                else if (cache.stamp == tile.predecessor)
                    r = intersect(r, unite(cache.repaint, tile.delta));
                else if (before && before->tiles[i]->stamp == cache.stamp) {
                    Rect whole =
                        intersect(f.layout.screen(), {tx * tileSize, ty * tileSize, tileSize, tileSize});
                    Rect delta = changes(whole, tile, *before->tiles[i]);
                    // A blinking caret can return to the image already shown.
                    if (delta.empty()) cache.stamp = tile.stamp;
                    r = intersect(r, unite(cache.repaint, delta));
                }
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
    // Interleaved runs from two changing windows would otherwise never
    // meet. Merge equal spans without painting the gap between windows.
    if (runs.size() > 1)
        std::sort(runs.begin(), runs.end(), [](Rect a, Rect b) {
            if (a.x != b.x) return a.x < b.x;
            if (a.w != b.w) return a.w < b.w;
            return a.y < b.y;
        });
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

void coalesce(std::vector<Rect>& areas, Rect oldPointer, Rect newPointer) {
    if (areas.size() < 2) return;
    auto size = [](Rect r) { return std::int64_t(r.w) * r.h; };
    // Viewers may ignore a small change next to the pointer. Keep both ends of
    // a pointer move apart, or it looks like a change to the desktop between.
    Rect pointers[2];
    std::vector<Rect> rest;
    for (Rect r : areas) {
        if (intersect(r, newPointer) == r)
            pointers[1] = unite(pointers[1], r);
        else if (intersect(r, oldPointer) == r)
            pointers[0] = unite(pointers[0], r);
        else
            rest.push_back(r);
    }
    // Each rectangle has fixed costs for its header, decoder call and copy.
    // Join two whenever that outweighs the unchanged pixels between them.
    constexpr int overhead = 4096;
    std::vector<Rect> merged;
    for (Rect r : rest) {
        for (size_t i = 0; i < merged.size();) {
            Rect both = unite(merged[i], r);
            if (size(both) <= size(merged[i]) + size(r) + overhead) {
                r = both;
                merged[i] = merged.back();
                merged.pop_back();
                i = 0; // The larger area may now reach an earlier one.
            } else
                ++i;
        }
        // Changes spread this widely gain little. Bound the search instead.
        if (merged.size() == 512) return;
        merged.push_back(r);
    }
    for (Rect p : pointers)
        if (!p.empty() &&
            std::none_of(merged.begin(), merged.end(), [&](Rect r) { return intersect(p, r) == p; }))
            merged.push_back(p);
    std::sort(merged.begin(), merged.end(),
              [](Rect a, Rect b) { return a.y == b.y ? a.x < b.x : a.y < b.y; });
    areas.swap(merged);
}

namespace {
const Pixel* rowAt(const Frame& f, int x, int y) {
    auto& t = *f.tiles[(y / tileSize) * f.columns + x / tileSize];
    return t.data + (y % tileSize) * tileSize + x % tileSize;
}

// Sample a few narrow columns. A repeated row or a hash collision can
// suggest the wrong displacement, so this is only a hint for verification.
int scrollOffset(const Frame& before, const Frame& after, Rect box) {
    constexpr int limit = 2048;
    std::array<int, 2 * limit + 1> votes{};
    auto signature = [](const Pixel* row) {
        unsigned value = 0;
        for (int i = 0; i < 8; ++i)
            value = value * 31 + (row[i] & 0xffffff);
        return (value ^ (value >> 16)) & 4095;
    };
    for (int i = 1; i <= 8; ++i) {
        // Keep the entire sample within one tile.
        int x = (box.x + i * box.w / 9) & ~7;
        std::array<int, 4096> index{};
        for (int y = box.y; y < box.bottom(); ++y)
            index[signature(rowAt(before, x, y))] = y + 1;
        for (int y = box.y; y < box.bottom(); y += 4) {
            unsigned key = signature(rowAt(after, x, y));
            int source = index[key];
            int dy = source - 1 - y;
            if (source && dy && dy >= -limit && dy <= limit && key != signature(rowAt(before, x, y)))
                ++votes[dy + limit];
        }
    }
    auto best = std::max_element(votes.begin(), votes.end());
    return *best >= 8 ? int(best - votes.begin()) - limit : 0;
}

// Find the largest rectangle of verified matches. Each column counts
// consecutive matching rows. A stack of increasing heights finds the best
// span ending at this row, even with a scrollbar or fixed header in the way.
Rect matchingBand(const Frame& before, const Frame& after, Rect box, int dy) {
    struct Bar {
        int x, height;
    };
    std::vector<int> heights(after.columns);
    std::vector<Bar> stack;
    Rect best;
    for (int y = box.y; y < box.bottom(); y += 8) {
        int h = std::min(8, box.bottom() - y);
        stack.clear();
        for (int x = box.x;;) {
            int w = std::min(tileSize - x % tileSize, box.right() - x);
            int height = 0;
            if (w) {
                int i = 0;
                while (i < h && sameRow(rowAt(before, x, y + i + dy), rowAt(after, x, y + i), w))
                    ++i;
                auto& column = heights[x / tileSize];
                column = i == h ? column + h : 0;
                height = column;
            }
            int left = x;
            while (!stack.empty() && stack.back().height > height) {
                auto bar = stack.back();
                stack.pop_back();
                left = bar.x;
                if ((x - left) * bar.height > best.w * best.h)
                    best = {left, y + h - bar.height, x - left, bar.height};
            }
            if (!w) break;
            if (height && (stack.empty() || stack.back().height < height)) stack.push_back({left, height});
            x += w;
        }
    }
    return best;
}

int subtract(std::vector<Rect>& areas, Rect remove) {
    if (remove.empty()) return 0;
    int removed = 0;
    std::vector<Rect> rest;
    for (auto r : areas) {
        auto cut = intersect(r, remove);
        if (cut.empty()) {
            rest.push_back(r);
            continue;
        }
        removed += cut.w * cut.h;
        if (r.y < cut.y) rest.push_back({r.x, r.y, r.w, cut.y - r.y});
        if (r.x < cut.x) rest.push_back({r.x, cut.y, cut.x - r.x, cut.h});
        if (r.right() > cut.right()) rest.push_back({cut.right(), cut.y, r.right() - cut.right(), cut.h});
        if (r.bottom() > cut.bottom()) rest.push_back({r.x, cut.bottom(), r.w, r.bottom() - cut.bottom()});
    }
    areas.swap(rest);
    return removed;
}
} // namespace

std::vector<ScrollCopy> findScroll(const Frame& before, const Frame& after, bool software,
                                   std::vector<Rect>& pixels) {
    if (before.epoch != after.epoch || before.layout != after.layout) return {};
    Rect box;
    int changed = 0;
    for (auto r : pixels) {
        box = unite(box, r);
        changed += r.w * r.h;
    }
    if (changed < 65536 || box.w < 128 || box.h < 96 || box.h > 8192 || changed < box.w * box.h / 8)
        return {};
    int dy = scrollOffset(before, after, box);
    if (!dy) return {};
    // Copy only within a single shared display, including when unrelated
    // activity on another monitor also appears in this update.
    Rect best;
    for (auto& display : after.layout.displays) {
        Rect r = intersect(box, after.layout.local(display.bounds));
        r = intersect(r, {r.x, r.y - dy, r.w, r.h});
        if (r.w * r.h <= best.w * best.h) continue;
        Rect band = matchingBand(before, after, r, dy);
        if (band.w * band.h > best.w * best.h) best = band;
    }
    if (best.w * best.h < 32768) return {};

    // Exclude the old cursor translated into destination coordinates and
    // the new cursor. Neither belongs in a copy of the underlying desktop.
    std::vector<Rect> bands{best};
    if (software) {
        auto old = before.cursor.bounds();
        old.y -= dy;
        subtract(bands, old);
        subtract(bands, after.cursor.bounds());
    }
    // Move upward from the top, downward from the bottom. The disjoint
    // destinations then cannot overwrite another copy's source.
    std::sort(bands.begin(), bands.end(), [dy](Rect a, Rect b) { return dy > 0 ? a.y < b.y : a.y > b.y; });
    std::vector<ScrollCopy> copies;
    int saved = 0, copied = 0;
    auto remaining = pixels;
    for (auto dest : bands) {
        int count = subtract(remaining, dest);
        if (!count) continue;
        copies.push_back({dest, dest.y + dy});
        copied += dest.w * dest.h;
        saved += count;
    }
    if (saved < 32768 || saved < copied / 3 || remaining.size() > 4096) return {};
    pixels.swap(remaining);
    return copies;
}
} // namespace slate
