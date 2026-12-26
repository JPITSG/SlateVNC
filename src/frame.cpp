#include "frame.hpp"
#include <array>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <utility>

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
    rows(r, [&](int offset, const Pixel* src, int count) {
        std::memcpy(out + offset, src, count * sizeof(Pixel));
    });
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

Composer::Composer(const Layout& l, std::uint64_t epoch, std::size_t blankBytes, Input input)
    : compare(input == Input::Capture) {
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
            if (compare && old && dest.dirty.empty()) {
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
        Rect delta = dirty;
        if (!old)
            delta = intersect(
                screen, {(i % frame.columns) * tileSize, (i / frame.columns) * tileSize, tileSize, tileSize});
        else if (compare)
            delta = changes(dirty, *t, *old);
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

struct Shift {
    int x{}, y{}; // Add to the destination to find its source.
    Rect source(Rect r) const { return {r.x + x, r.y + y, r.w, r.h}; }
    Rect destination(Rect r) const { return {r.x - x, r.y - y, r.w, r.h}; }
};

struct Sample {
    unsigned key;
    std::uint16_t x, y;
};
using Samples = std::array<Sample, 8192>;
constexpr int sampleWidth = 16, maxShift = 2048, maxScan = 8192;

// Combine two pixels at a time, ignoring their padding bytes. Repeated
// patterns or collisions can only suggest a shift. Every copied pixel
// is compared below.
unsigned signature(const Pixel* row) {
    auto pair = [&](int x) {
        std::uint64_t v;
        std::memcpy(&v, row + x, sizeof(v));
        return v & 0x00ffffff00ffffffULL;
    };
    // Fold two pairs per step to shorten the chain of multiplications.
    std::uint64_t value = 0;
    for (int x = 0; x < sampleWidth; x += 4)
        value = value * (31 * 31) + pair(x) * 31 + pair(x + 2);
    unsigned key = unsigned(value) ^ (unsigned(value >> 32) * 2654435761u);
    return (key ^ (key >> 16)) | 0x80000000u; // Reserve zero for unused entries.
}

// A row in the new image crosses each sampled column in the old one
// once after a translation. Spread the first four rows over the height.
// Without a vote list we only need to know if anything matched.
bool probeRow(const Frame& after, Rect box, Samples& samples, int i,
              std::vector<std::pair<int, int>>* votes = nullptr) {
    const int y = box.y + ((i * 5) % 23) * box.h / 23;
    bool matched = false;
    for (int x = box.x; x < box.right();) {
        int w = std::min(tileSize - x % tileSize, box.right() - x);
        const auto* row = rowAt(after, x, y);
        for (int j = 0; j <= w - sampleWidth; ++j) {
            unsigned key = signature(row + j);
            auto& at = samples[key % samples.size()];
            if (at.key != key) continue;
            if (!votes) return true;
            matched = true;
            at.key = 0; // At most one vote per pattern.
            int dx = at.x - (x + j), dy = at.y - y;
            if (dx && std::abs(dx) <= maxShift && std::abs(dy) <= maxShift) votes->emplace_back(dx, dy);
        }
        x += w;
    }
    return matched;
}

// Look for scrolling within each column first. Keep the samples from
// the old image in case the window also moved sideways. A zero offset
// leaves that search open. No result rules out both directions.
std::optional<int> scrollOffset(const Frame& before, const Frame& after, Rect box, Samples& samples) {
    constexpr int columns = 12;
    bool related = false;
    std::array<int, 2 * maxShift + 1> votes{};
    for (int i = 1; i <= columns; ++i) {
        // Spread the first three probes out over the changed area.
        int x = box.x + ((i * 5) % (columns + 1)) * (box.w - sampleWidth + 1) / (columns + 1);
        x -= std::max(0, x % tileSize + sampleWidth - tileSize);
        for (int y = box.y; y < box.bottom(); ++y) {
            unsigned key = signature(rowAt(before, x, y));
            samples[key % samples.size()] = {key, std::uint16_t(x), std::uint16_t(y)};
        }
        for (int y = box.y; y < box.bottom(); y += 4) {
            unsigned key = signature(rowAt(after, x, y));
            const auto& source = samples[key % samples.size()];
            if (source.key != key) continue;
            related = true;
            if (source.x != x) continue;
            int dy = source.y - y;
            if (dy && std::abs(dy) <= maxShift && key != signature(rowAt(before, x, y)))
                ++votes[dy + maxShift];
        }
        // Three columns already give up to three votes per four rows.
        // On a clear scroll, skip the rest and verify the pixels directly.
        if (i == 3) {
            auto best = std::max_element(votes.begin(), votes.end());
            if (*best >= box.h / 4) return int(best - votes.begin()) - maxShift;
        }
        // Unrelated images such as successive video frames need no
        // motion search. Check for sideways movement before giving up.
        if (i == columns / 2 && !related && box.w <= maxScan && box.w * box.h >= 262144) {
            for (int j = 1; j <= 4 && !related; ++j)
                related = probeRow(after, box, samples, j);
            if (!related) return std::nullopt;
        }
    }
    auto best = std::max_element(votes.begin(), votes.end());
    return *best >= 2 * columns ? int(best - votes.begin()) - maxShift : 0;
}

Shift windowShift(const Frame& after, Rect box, Samples& samples) {
    if (box.w > maxScan) return {};
    std::vector<std::pair<int, int>> votes;
    for (int i = 1; i <= 22; ++i) {
        probeRow(after, box, samples, i, &votes);
        if (i == 4) {
            if (votes.empty()) break;
            const auto first = votes.front();
            if (votes.size() >= 4 &&
                std::all_of(votes.begin() + 1, votes.end(), [first](auto v) { return v == first; }))
                return {first.first, first.second};
        }
    }
    std::sort(votes.begin(), votes.end());
    Shift best;
    int count = 2; // Require three different samples to agree.
    for (auto at = votes.begin(); at != votes.end();) {
        auto end = std::find_if(at, votes.end(), [&](auto v) { return v != *at; });
        if (end - at > count) {
            best = {at->first, at->second};
            count = int(end - at);
        }
        at = end;
    }
    return best;
}

// Find verified runs and their largest rectangle. Scan down each column
// to finish both tiles before moving on. Each group of rows counts the
// width of its run so far. A stack of increasing widths gives the best
// span ending here, even with a scrollbar or fixed header in the way.
std::vector<Rect> matchingBands(const Frame& before, const Frame& after, Rect box, Shift move) {
    const auto [dx, dy] = move;
    constexpr int rows = 8;
    auto matches = [&](int x, int y, int w, int h) {
        // A run of whole rows can be verified in one comparison. Cross
        // a tile boundary in either image before looking up new pointers.
        while (h) {
            int n = std::min({h, tileSize - y % tileSize, tileSize - (y + dy) % tileSize});
            const Pixel *src = rowAt(before, x + dx, y + dy), *dst = rowAt(after, x, y);
            if (w == tileSize) {
                if (!sameRow(src, dst, tileSize * n)) return false;
            } else {
                for (int i = 0; i < n; ++i)
                    if (!sameRow(src + i * tileSize, dst + i * tileSize, w)) return false;
            }
            h -= n;
            y += n;
        }
        return true;
    };
    struct Bar {
        int y, width;
    };
    std::vector<int> widths((box.h + rows - 1) / rows);
    std::vector<Bar> stack;
    Rect best;
    std::vector<Rect> spans;
    // Retain long runs as well as the single largest box. A caret,
    // a scrollbar or one edited line can split a much larger move.
    auto remember = [&](int right, int y, int width, int h) {
        if (!spans.empty() && spans.back().right() == right && spans.back().w == width &&
            spans.back().bottom() == y)
            spans.back().h += h;
        else if (spans.size() < 64)
            spans.push_back({right - width, y, width, h});
    };
    // Stop at tile boundaries in both images, including on horizontal moves.
    for (int x = box.x; x < box.right();) {
        int w = std::min({tileSize - x % tileSize, tileSize - (x + dx) % tileSize, box.right() - x});
        stack.clear();
        for (int y = box.y;;) {
            int h = std::min(rows, box.bottom() - y);
            int width = 0;
            if (h) {
                auto& row = widths[(y - box.y) / rows];
                if (matches(x, y, w, h)) {
                    row += w;
                    if (x + w == box.right()) remember(x + w, y, row, h);
                } else if (row) {
                    remember(x, y, row, h);
                    row = 0;
                }
                width = row;
            }
            int top = y;
            while (!stack.empty() && stack.back().width > width) {
                auto bar = stack.back();
                stack.pop_back();
                top = bar.y;
                if ((y - top) * bar.width > best.w * best.h)
                    best = {x + w - bar.width, top, bar.width, y - top};
            }
            if (!h) break;
            if (width && (stack.empty() || stack.back().width < width)) stack.push_back({top, width});
            y += h;
        }
        x += w;
    }
    // Keep a single copy unless the extra pieces save at least two
    // more tiles. Fall back to the largest box on fragmented content.
    constexpr int tileArea = tileSize * tileSize;
    std::erase_if(spans, [](Rect r) { return r.w * r.h < tileArea; });
    int covered = 0;
    for (Rect r : spans)
        covered += r.w * r.h;
    if (spans.size() <= 16 && covered > best.w * best.h + 2 * tileArea) return spans;
    return {best};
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

// Never overwrite the source of a later CopyRect. On diagonal moves
// ordering by just one coordinate can fail. Try only a bounded set.
bool orderCopies(std::vector<ScrollCopy>& copies, Shift shift) {
    for (auto first = copies.begin(); first != copies.end(); ++first) {
        auto ready = std::find_if(first, copies.end(), [&](const ScrollCopy& candidate) {
            return std::none_of(first, copies.end(), [&](const ScrollCopy& other) {
                return &candidate != &other &&
                       !intersect(candidate.destination, shift.source(other.destination)).empty();
            });
        });
        if (ready == copies.end()) return false;
        std::iter_swap(first, ready);
    }
    return true;
}

std::vector<ScrollCopy> verifiedCopies(const Frame& before, const Frame& after, Rect box, Shift shift,
                                       bool software, std::vector<Rect>& pixels) {
    if (!shift.x && !shift.y) return {};
    // Copy only within a single shared display, including when unrelated
    // activity on another monitor also appears in this update.
    std::vector<Rect> bands;
    int verified = 0;
    for (auto& display : after.layout.displays) {
        Rect r = intersect(box, after.layout.local(display.bounds));
        r = intersect(r, shift.destination(r));
        if (r.w * r.h <= verified) continue;
        auto found = matchingBands(before, after, r, shift);
        int size = 0;
        for (Rect band : found)
            size += band.w * band.h;
        if (size > verified) {
            bands = std::move(found);
            verified = size;
        }
    }
    if (verified < 32768) return {};

    // Exclude the old cursor translated into destination coordinates and
    // the new cursor. Neither belongs in a copy of the underlying desktop.
    if (software) {
        subtract(bands, shift.destination(before.cursor.bounds()));
        subtract(bands, after.cursor.bounds());
    }
    if (bands.size() > 32) return {};
    std::vector<ScrollCopy> copies;
    int saved = 0, copied = 0;
    auto remaining = pixels;
    for (auto dest : bands) {
        int count = subtract(remaining, dest);
        if (!count) continue;
        copies.push_back({dest, dest.x + shift.x, dest.y + shift.y});
        copied += dest.w * dest.h;
        saved += count;
    }
    // A window can have large flat margins. Apply the same minimum
    // density of changed pixels as in the original search area.
    if (saved < 32768 || saved < copied / 8 || remaining.size() > 4096 || !orderCopies(copies, shift))
        return {};
    pixels.swap(remaining);
    return copies;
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
    if (changed < 65536 || box.w < 128 || box.h < 96 || box.h > maxScan || changed < box.w * box.h / 8)
        return {};
    Samples samples{};
    auto dy = scrollOffset(before, after, box, samples);
    if (!dy) return {};
    auto copies = verifiedCopies(before, after, box, {0, *dy}, software, pixels);
    if (!copies.empty()) return copies;
    return verifiedCopies(before, after, box, windowShift(after, box, samples), software, pixels);
}
} // namespace slate
