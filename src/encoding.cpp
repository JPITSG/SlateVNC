#include "encoding.hpp"
#include <bit>
#include <bitset>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <thread>
#include <semaphore>
#if defined(__x86_64__) || defined(_M_X64)
#include <tmmintrin.h>
#ifdef _MSC_VER
#include <intrin.h>
#endif
#endif

namespace slate {
bool Format::valid() const {
    if ((bits != 8 && bits != 16 && bits != 32) || depth < 1 || depth > bits) return false;
    if (!color) return true;
    auto validChannel = [&](unsigned max, int shift) {
        return max > 0 && max <= 65535 && !(max & (max + 1)) && shift >= 0 && shift < bits &&
               (std::uint64_t(max) << shift) < (std::uint64_t(1) << bits);
    };
    if (!validChannel(red, rs) || !validChannel(green, gs) || !validChannel(blue, bs)) return false;
    unsigned r = red << rs, g = green << gs, b = blue << bs;
    return !(r & g || r & b || g & b);
}
void Format::describe(Packet& p) const {
    p.u8(bits);
    p.u8(depth);
    p.u8(big);
    p.u8(color);
    p.u16(red);
    p.u16(green);
    p.u16(blue);
    p.u8(rs);
    p.u8(gs);
    p.u8(bs);
    p.insert(p.end(), 3, 0);
}
void Format::palette(Packet& p) const {
    p.u16(256);
    p.u16(0);
    p.u16(256);
    for (unsigned i = 0; i < 256; ++i) {
        p.u16(((i >> 5) * 65535) / 7);
        p.u16((((i >> 2) & 7) * 65535) / 7);
        p.u16(((i & 3) * 65535) / 3);
    }
}
bool supported(int e) {
    return e == Raw || e == Hextile || e == Zlib || e == Tight || e == Zrle;
}
Deflater::~Deflater() {
    if (stream.state) deflateEnd(&stream);
}
View Deflater::compress(View in, Bytes& out, Method method, bool wrapped) {
    const int desired = method == Method::Store ? 0 : 2;
    const int matching = method == Method::Entropy ? Z_HUFFMAN_ONLY : Z_DEFAULT_STRATEGY;
    if (!stream.state) {
        if (deflateInit2(&stream, desired, Z_DEFLATED, wrapped ? MAX_WBITS : -MAX_WBITS, 8, matching) != Z_OK)
            throw std::runtime_error("deflateInit2");
        current = method;
    }
    auto bound = deflateBound(&stream, static_cast<uLong>(in.size())) + 32;
    if (out.size() < bound) out.resize(bound);
    stream.next_out = out.data();
    stream.avail_out = uInt(out.size());
    // Every previous rectangle ended with a flush. Switch methods
    // before setting the next input so the decoder keeps its history.
    if (current != method) {
        stream.next_in = nullptr;
        if (deflateParams(&stream, desired, matching) != Z_OK) throw std::runtime_error("deflateParams");
        current = method;
    }
    stream.next_in = const_cast<Byte*>(in.data());
    stream.avail_in = uInt(in.size());
    if (deflate(&stream, Z_SYNC_FLUSH) != Z_OK || stream.avail_in || !stream.avail_out)
        throw std::runtime_error("deflate");
    history = true;
    return View(out).first(out.size() - stream.avail_out);
}
void Deflater::forget() {
    if (!history) return;
    // The previous flush ended on a byte boundary. A full flush now adds
    // only an empty block, which the viewer never needs to see.
    Byte unused[64];
    stream.next_in = nullptr;
    stream.avail_in = 0;
    stream.next_out = unused;
    stream.avail_out = sizeof(unused);
    if (deflate(&stream, Z_FULL_FLUSH) != Z_OK || !stream.avail_out) throw std::runtime_error("deflate");
    history = false;
}

namespace {
#if defined(__x86_64__) || defined(_M_X64)
bool hasShuffle() {
#ifdef _MSC_VER
    int cpu[4];
    __cpuid(cpu, 1);
    return (cpu[2] & (1 << 9)) != 0;
#else
    return __builtin_cpu_supports("ssse3");
#endif
}
// Convert exactly 16 BGRA pixels to 48 RGB or BGR bytes at a time.
// The stores fit even at the end of an unaligned ZRLE tile row.
#if defined(__GNUC__)
__attribute__((target("ssse3")))
#endif
void pack24(Byte* dst, const Pixel* row, int count, bool rgb) {
    const auto mask = rgb ? _mm_setr_epi8(2, 1, 0, 6, 5, 4, 10, 9, 8, 14, 13, 12, -1, -1, -1, -1)
                          : _mm_setr_epi8(0, 1, 2, 4, 5, 6, 8, 9, 10, 12, 13, 14, -1, -1, -1, -1);
    for (int i = 0; i < count; i += 16) {
        const auto* src = reinterpret_cast<const __m128i*>(row + i);
        auto* out = reinterpret_cast<__m128i*>(dst + 3 * i);
        auto a = _mm_shuffle_epi8(_mm_loadu_si128(src), mask);
        auto b = _mm_shuffle_epi8(_mm_loadu_si128(src + 1), mask);
        auto c = _mm_shuffle_epi8(_mm_loadu_si128(src + 2), mask);
        auto d = _mm_shuffle_epi8(_mm_loadu_si128(src + 3), mask);
        _mm_storeu_si128(out, _mm_or_si128(a, _mm_slli_si128(b, 12)));
        _mm_storeu_si128(out + 1, _mm_or_si128(_mm_srli_si128(b, 4), _mm_slli_si128(c, 8)));
        _mm_storeu_si128(out + 2, _mm_or_si128(_mm_srli_si128(c, 8), _mm_slli_si128(d, 4)));
    }
}
#endif

// Select the common format once per run. Unused alpha never goes on the wire.
struct Writer {
    Format f;
    int bytes, offset = 0;
    bool rgb = false, bgr = false;
    Writer(const Format& fmt, int encoding) : f(fmt), bytes(f.bits / 8) {
        if (!f.color) return;
        bool full = f.bits == 32 && f.red == 255 && f.green == 255 && f.blue == 255;
        if (encoding == Tight && full && f.depth == 24) {
            rgb = true;
            bytes = 3;
            return;
        }
        if (encoding == Zrle && f.bits == 32 && f.depth <= 24) {
            unsigned mask = (f.red << f.rs) | (f.green << f.gs) | (f.blue << f.bs);
            if (!(mask & 0xff000000))
                bytes = 3;
            else if (!(mask & 255)) {
                bytes = 3;
                offset = 8;
            }
        }
        bgr = full && !f.big && f.rs == 16 && f.gs == 8 && f.bs == 0;
        rgb = full && !f.big && f.rs == 0 && f.gs == 8 && f.bs == 16;
    }
    void put(Packet& p, const Pixel* row, int count) const {
        auto start = p.size();
        p.resize(start + bytes * count);
        write(p.data() + start, row, count);
    }
    void put(Packet& p, const Frame& frame, Rect r) const {
        auto start = p.size();
        p.resize(start + bytes * r.w * r.h);
        frame.rows(r, [&](int offset, const Pixel* row, int count) {
            write(p.data() + start + offset * bytes, row, count);
        });
    }
    void putTile(Packet& p, const Pixel* tile, int w, int h, int pitch) const {
        if (w == pitch) return put(p, tile, w * h);
        auto start = p.size();
        p.resize(start + bytes * w * h);
        for (int y = 0; y < h; ++y) {
            auto* out = p.data() + start + y * w * bytes;
            if (w == 16) // Common Hextile width.
                write(out, tile + y * pitch, 16);
            else
                write(out, tile + y * pitch, w);
        }
    }
    bool tryPalette(int area) const { return area >= 256 && f.color && (bytes == 3 || bytes == 2); }
    void write(Byte* dst, const Pixel* row, int count) const {
        if (f.color && f.bits == 16 && f.red == 31 && f.green == 63 && f.blue == 31 && f.rs == 11 &&
            f.gs == 5 && f.bs == 0) {
            // RGB565 is common on low-bandwidth links. Keep the usual
            // rounding and pack whole words so the loop can vectorize.
            for (int i = 0; i < count; ++i) {
                unsigned v = row[i];
                unsigned r = (((v >> 16) & 255) * 31 + 127) / 255;
                unsigned g = (((v >> 8) & 255) * 63 + 127) / 255;
                unsigned b = ((v & 255) * 31 + 127) / 255;
                auto code = std::uint16_t((r << 11) | (g << 5) | b);
                std::memcpy(dst + 2 * i, &code, 2);
            }
            if (f.big != (std::endian::native == std::endian::big))
                for (int i = 0; i < count; ++i)
                    std::swap(dst[2 * i], dst[2 * i + 1]);
        } else if (rgb && bytes == 4) {
            // Browser canvases commonly request RGBX. Swap red and blue
            // without per-channel scaling and always clear the padding.
            for (int i = 0; i < count; ++i) {
                Pixel v = row[i];
                v = ((v & 255) << 16) | (v & 0xff00) | ((v >> 16) & 255);
                std::memcpy(dst + i * 4, &v, 4);
            }
        } else if (bgr && bytes == 4) {
            for (int i = 0; i < count; ++i) {
                Pixel v = row[i] & 0xffffff;
                std::memcpy(dst + i * 4, &v, 4);
            }
        } else if (rgb || bgr) {
#if defined(__x86_64__) || defined(_M_X64)
            static const bool shuffle = hasShuffle();
            if (shuffle && count >= 16) {
                int n = count & ~15;
                pack24(dst, row, n, rgb);
                dst += n * 3;
                row += n;
                count -= n;
            }
#endif
            int r = rgb ? 0 : 2, b = 2 - r;
            for (int i = 0; i < count; ++i, dst += 3) {
                Pixel v = row[i];
                dst[r] = Byte(v >> 16);
                dst[1] = Byte(v >> 8);
                dst[b] = Byte(v);
            }
        } else if (bytes == 1 && !f.color) {
            for (int i = 0; i < count; ++i)
                dst[i] = index(row[i]);
        } else if (bytes == 1 && count >= 1024) {
            // In a long run the viewer's 8-bit channel tables pay for
            // themselves. Smaller rectangles use the same conversion below.
            Byte red[256], green[256], blue[256];
            for (unsigned i = 0; i < 256; ++i) {
                red[i] = Byte(color(i << 16));
                green[i] = Byte(color(i << 8));
                blue[i] = Byte(color(i));
            }
            for (int i = 0; i < count; ++i) {
                auto p = row[i];
                dst[i] = red[(p >> 16) & 255] | green[(p >> 8) & 255] | blue[p & 255];
            }
        } else {
            for (int i = 0; i < count; ++i) {
                unsigned v = (f.color ? color(row[i]) : index(row[i])) >> offset;
                for (int j = 0; j < bytes; ++j)
                    *dst++ = Byte(v >> (8 * (f.big ? bytes - 1 - j : j)));
            }
        }
    }
    static Byte index(Pixel v) { return Byte(((v >> 16) & 224) | ((v >> 11) & 28) | ((v >> 6) & 3)); }
    unsigned color(Pixel v) const {
        unsigned r = (v >> 16) & 255, g = (v >> 8) & 255, b = v & 255;
        return (((r * f.red + 127) / 255) << f.rs) | (((g * f.green + 127) / 255) << f.gs) |
               (((b * f.blue + 127) / 255) << f.bs);
    }
};

// Tight allows 256 colors, enough for every shade of gray in text.
// Small areas and ZRLE tiles use at most 16. A collision or a full
// table means using ordinary pixels for the whole rectangle.
struct Palette {
    Pixel colors[256];
    int count = 0;
#if defined(__x86_64__) || defined(_M_X64)
    // Once we know two colors, check 16 pixels at a time. Leave the
    // entire group to the scalar loop if a third color appears in it.
    int binary(const Pixel* row, int w, Byte* out) const {
        const auto bg = _mm_set1_epi32(int(colors[0]));
        const auto fg = _mm_set1_epi32(int(colors[1]));
        int x = 0;
        for (; x <= w - 16; x += 16) {
            __m128i hit[4];
            auto valid = _mm_set1_epi32(-1);
            for (int i = 0; i < 4; ++i) {
                auto p = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + x + 4 * i));
                auto rgb = _mm_and_si128(p, _mm_set1_epi32(0xffffff));
                hit[i] = _mm_cmpeq_epi32(rgb, fg);
                valid = _mm_and_si128(valid, _mm_or_si128(_mm_cmpeq_epi32(rgb, bg), hit[i]));
            }
            if (_mm_movemask_epi8(valid) != 0xffff) break;
            auto left = _mm_packs_epi32(hit[0], hit[1]);
            auto right = _mm_packs_epi32(hit[2], hit[3]);
            auto indices = _mm_sub_epi8(_mm_setzero_si128(), _mm_packs_epi16(left, right));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x), indices);
        }
        return x;
    }
#endif
    template <int limit = 16>
    bool index(const Pixel* src, int w, int h, int pitch, Byte* out, const Writer& writer) {
        constexpr int bits = limit == 16 ? 8 : 10;
        const bool reduced = writer.f.red < 255 || writer.f.green < 255 || writer.f.blue < 255;
        unsigned codes[limit];
        Pixel slots[1 << bits];
        Byte indices[1 << bits];
        // No RGB value has a set high byte, so even black can be a key.
        std::fill_n(slots, 1 << bits, 0xffffffffu);
        for (int y = 0; y < h; ++y) {
            const auto* row = src + y * pitch;
            if (y && !std::memcmp(row, row - pitch, w * sizeof(Pixel))) {
                std::memcpy(out, out - w, w);
                out += w;
                continue;
            }
            int x = 0;
#if defined(__x86_64__) || defined(_M_X64)
            if (count == 2) {
                x = binary(row, w, out);
                out += x;
            }
#endif
            for (; x < w; ++x) {
                Pixel color = row[x] & 0xffffff;
                unsigned k = (color * 2654435761u) >> (32 - bits);
                if (slots[k] != color) {
                    if (slots[k] != 0xffffffffu || count == limit) return false;
                    slots[k] = color;
                    int index = count;
                    if (reduced) {
                        // Different source colors can round to the same
                        // output. Reuse its first palette entry in that case.
                        auto code = writer.color(color);
                        index = int(std::find(codes, codes + count, code) - codes);
                        if (index == count) codes[index] = code;
                    }
                    indices[k] = Byte(index);
                    if (index == count) colors[count++] = color;
                }
                *out++ = indices[k];
            }
        }
        return count >= 2;
    }
};

// Indices start at the high bit of each byte. Pad the end of each
// row separately. Tight packs two-color data in place.
template <int bits> int packIndices(Byte* dst, const Byte* src, int w, int h) {
    constexpr int perByte = 8 / bits;
    Byte* first = dst;
    for (int y = 0; y < h; ++y, src += w) {
        int x = 0;
        for (; x <= w - perByte; x += perByte) {
            unsigned byte = 0;
            for (int i = 0; i < perByte; ++i)
                byte = (byte << bits) | src[x + i];
            *dst++ = Byte(byte);
        }
        if (x != w) {
            unsigned byte = 0;
            for (int shift = 8 - bits; x < w; ++x, shift -= bits)
                byte |= src[x] << shift;
            *dst++ = Byte(byte);
        }
    }
    return int(dst - first);
}

bool indexedTile(Packet& dst, const Pixel* tile, int w, int h, int pitch, const Writer& writer) {
    Palette palette;
    Byte indices[tileSize * tileSize];
    if (!palette.index(tile, w, h, pitch, indices, writer)) return false;
    dst.u8(palette.count);
    writer.put(dst, palette.colors, palette.count);
    const int bits = palette.count == 2 ? 1 : palette.count <= 4 ? 2 : 4;
    auto start = dst.size();
    dst.resize(start + ((w * bits + 7) / 8) * h);
    auto* out = dst.data() + start;
    if (bits == 1)
        packIndices<1>(out, indices, w, h);
    else if (bits == 2)
        packIndices<2>(out, indices, w, h);
    else
        packIndices<4>(out, indices, w, h);
    return true;
}

bool solid(const Pixel* src, int w, int h, int pitch) {
    // Reject busy tiles cheaply, then check whole rows without a branch
    // per pixel. The high byte is not part of the desktop color.
    Pixel ref = *src;
    if (((src[w - 1] ^ ref) | (src[w / 2] ^ ref)) & 0xffffff) return false;
    for (int y = 0; y < h; ++y) {
        Pixel changes = 0;
        for (int x = 0; x < w; ++x)
            changes |= src[y * pitch + x] ^ ref;
        if (changes & 0xffffff) return false;
    }
    return true;
}

// One bit per non-background pixel. Skip gaps in text without a branch
// at each pixel. SSE2 handles a full Hextile row in four comparisons.
unsigned foregroundMask(const Pixel* row, int width, Pixel bg) {
    unsigned mask = 0;
#if defined(__x86_64__) || defined(_M_X64)
    if (width == 16) {
        for (int x = 0; x < 16; x += 4) {
            const auto pixels = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + x));
            const auto rgb = _mm_and_si128(pixels, _mm_set1_epi32(0xffffff));
            const auto same = _mm_cmpeq_epi32(rgb, _mm_set1_epi32(int(bg)));
            mask |= unsigned(_mm_movemask_ps(_mm_castsi128_ps(same))) << x;
        }
        return mask ^ 0xffff;
    }
#endif
    for (int x = 0; x < width; ++x)
        mask |= unsigned((row[x] & 0xffffff) != bg) << x;
    return mask;
}

struct TileColors {
    std::optional<Pixel> background, foreground;
};
// Hextile colors carry over within one rectangle, never past a raw
// tile. Use the top-left color and describe the remaining horizontal runs.
// Equal adjacent rows can share their subrectangles.
bool hextile(Packet& dst, const Pixel* tile, int w, int h, int pitch, const Writer& writer,
             TileColors& previous) {
    const Pixel bg = *tile & 0xffffff;
    const bool reuse = previous.background == bg;
    struct Run {
        Pixel color;
        Byte position, size;
    };
    Run runs[64];
    int count = 0;
    bool single = true, sendForeground = false;
    if (!solid(tile, w, h, pitch)) {
        // Three different corners usually indicate a photo or gradient.
        Pixel right = tile[w - 1] & 0xffffff, bottom = tile[(h - 1) * pitch] & 0xffffff;
        if (w * h < 16 || (bg != right && bg != bottom && right != bottom)) return false;
        for (int y = 0; y < h;) {
            const auto* row = tile + y * pitch;
            int next = y + 1;
            while (next < h && !std::memcmp(row, tile + next * pitch, w * sizeof(Pixel)))
                ++next;
            unsigned used = foregroundMask(row, w, bg);
            while (used) {
                int start = std::countr_zero(used);
                int x = start + 1;
                Pixel color = row[start] & 0xffffff;
                if (count == 64) return false;
                if (count && color != runs[0].color) single = false;
                while (x < w && (row[x] & 0xffffff) == color)
                    ++x;
                used &= ~0u << x;
                runs[count++] = {color, Byte((start << 4) | y),
                                 Byte(((x - start - 1) << 4) | (next - y - 1))};
            }
            y = next;
        }
        // Background, foreground color(s), count and two bytes per run.
        sendForeground = count && single && previous.foreground != runs[0].color;
        int colors = int(!reuse) + (single ? int(sendForeground) : count);
        if (writer.bytes * colors + 1 + 2 * count >= writer.bytes * w * h) return false;
    }
    previous.background = bg;
    unsigned flags = reuse ? 0 : 2;
    if (count) flags |= 8;
    if (sendForeground) flags |= 4;
    if (!single) {
        flags |= 16;
        previous.foreground.reset(); // Colored runs leave no reusable foreground.
    }
    dst.u8(flags);
    if (!reuse) writer.put(dst, &bg, 1);
    if (!count) return true;
    if (sendForeground) {
        previous.foreground = runs[0].color;
        writer.put(dst, &runs[0].color, 1);
    }
    dst.u8(count);
    for (int i = 0; i < count; ++i) {
        if (!single) writer.put(dst, &runs[i].color, 1);
        dst.u8(runs[i].position);
        dst.u8(runs[i].size);
    }
    return true;
}

// With aligned ZRLE tiles the original frame is already in tile order.
// Otherwise src is the contiguous image, including any software cursor.
void writeTiles(Packet& dst, const Frame& frame, const Pixel* src, Rect r, const Writer& writer, bool hex,
                Method method) {
    const int side = hex ? 16 : tileSize;
    TileColors previous;
    for (int y = 0; y < r.h; y += side)
        for (int x = 0; x < r.w; x += side) {
            int w = std::min(side, r.w - x), h = std::min(side, r.h - y);
            int tx = r.x + x, ty = r.y + y;
            const auto* tile =
                !src ? frame.tiles[(ty / tileSize) * frame.columns + tx / tileSize]->data : src + y * r.w + x;
            int pitch = src ? r.w : tileSize;
            if (hex) {
                if (hextile(dst, tile, w, h, pitch, writer, previous)) continue;
                previous = {};
            } else if (solid(tile, w, h, pitch)) {
                dst.u8(1);
                writer.put(dst, tile, 1);
                continue;
            } else if (writer.tryPalette(w * h) && method == Method::Match &&
                       indexedTile(dst, tile, w, h, pitch, writer)) {
                continue;
            }
            dst.u8(hex ? 1 : 0);
            writer.putTile(dst, tile, w, h, pitch);
        }
}

// A repeated string must also repeat adjacent byte pairs. In n random
// bytes we expect about n*n/(2*65536) pairs of matching positions.
// Allow 10% variation. Above that, try actual compression as usual.
bool looksRandom(View sample) {
    constexpr size_t pairs = 1 << 16;
    std::bitset<pairs> seen;
    const auto expected = sample.size() * sample.size() / (2 * pairs);
    const auto limit = expected + expected / 10;
    size_t repeats = 0;
    for (size_t i = 1; i < sample.size(); ++i) {
        const unsigned pair = (sample[i - 1] << 8) | sample[i];
        if (seen.test(pair) && ++repeats >= limit) return false;
        seen.set(pair);
    }
    return true;
}

// Sample the output words, since depth reduction can create runs
// even when the full-color source appears noisy.
Method wordMethod(View data) {
    if (data.size() < 32768) return Method::Match;
    constexpr int pieces = 16, length = 256;
    Byte sample[pieces * length];
    for (int i = 0; i < pieces; ++i) {
        auto* src = data.data() + i * (data.size() - length) / (pieces - 1);
        if (!std::memcmp(src, src + 2, 16)) return Method::Match;
        std::memcpy(sample + i * length, src, length);
    }
    if (looksRandom(sample)) return Method::Store;
    Bytes trial;
    return Deflater{}.compress(sample, trial).size() >= sizeof(sample) ? Method::Store : Method::Match;
}

// A detailed photo can cost several milliseconds to compress without
// saving bytes. Try excerpts from paired scanlines before spending that
// time. Flat UI and text usually reject the fast path on the first row.
Method sampleMethod(const Pixel* src, Rect r, const Frame& frame) {
    if (r.w < 32 || r.h < 2 || r.w * r.h < 16384) return Method::Match;
    // A wide panel can end in a thin strip. Trade sample width for more
    // pairs of rows there, keeping the same total at every width.
    constexpr int samples = 1024;
    const int span = r.w >= 128 ? 128 : r.w >= 64 ? 64 : 32;
    const int pairs = samples / span;
    const int pitch = src ? r.w : span;
    Byte sample[samples * 2 * 3];
    for (int i = 0; i < pairs; ++i) {
        const int x = (r.w - span) * ((i * 3) % pairs) / (pairs - 1);
        const int y = i * (r.h - 2) / (pairs - 1);
        Pixel local[2 * 128];
        if (!src) frame.read({r.x + x, r.y + y, span, 2}, local, false);
        const auto* line = src ? src + y * r.w + x : local;
        if (!std::memcmp(line, line + pitch, 8 * sizeof(Pixel)) ||
            !std::memcmp(line, line + 1, 7 * sizeof(Pixel)))
            return Method::Match;
        for (int j = 0; j < 2; ++j) {
            auto* p = sample + (i * 2 + j) * span * 3;
            for (int k = 0; k < span; ++k) {
                auto v = line[j * pitch + k];
                *p++ = Byte(v >> 16);
                *p++ = Byte(v >> 8);
                *p++ = Byte(v);
            }
        }
    }
    if (looksRandom(sample)) return Method::Store;
    Deflater matched, entropy;
    Bytes trial;
    auto size = matched.compress(sample, trial, Method::Match).size();
    if (size >= sizeof(sample)) return Method::Store;
    // Grainy photos and video seldom repeat. Searching them for matches
    // takes most of the time while variable-length codes save the bytes.
    if (size < sizeof(sample) / 2) return Method::Match;
    return entropy.compress(sample, trial, Method::Entropy).size() <= size + sizeof(sample) / 100
               ? Method::Entropy
               : Method::Match;
}

// For large updates, separate detailed panels from flat UI. A quick
// tile classification only guides the cuts. All pixels still go on the wire,
// and the compressor independently checks its savings for each rectangle.
bool detailed(const Tile& tile, Rect part) {
    if (part.w < 4) return false;
    for (int i = 0; i < 4; ++i) {
        int x = part.x % tileSize + i * (part.w - 4) / 3;
        int y = part.y % tileSize + i * (part.h - 1) / 3;
        const auto* p = tile.data + y * tileSize + x;
        // A text edge can divide a probe into two flat pairs. Treat it
        // as UI so it doesn't split an adjacent photo into tiny panels.
        if (!((p[0] ^ p[1]) & 0xffffff) || !((p[2] ^ p[3]) & 0xffffff)) return false;
    }
    return true;
}

void splitPanels(const Frame& frame, Rect area, const auto& emit) {
    struct Panel {
        Rect bounds;
        bool detailed;
    };
    // Busy mosaics should use ordinary strips, not thousands of fragments.
    Panel panels[16];
    int count = 0;
    for (int y = area.y; y < area.bottom();) {
        int h = std::min(tileSize - y % tileSize, area.bottom() - y);
        auto detailAt = [&](int x) {
            int w = std::min(tileSize - x % tileSize, area.right() - x);
            return detailed(*frame.tiles[(y / tileSize) * frame.columns + x / tileSize], {x, y, w, h});
        };
        for (int x = area.x; x < area.right();) {
            bool busy = detailAt(x);
            int next = x;
            do {
                next += std::min(tileSize - next % tileSize, area.right() - next);
            } while (next < area.right() && detailAt(next) == busy);
            auto* end = panels + count;
            auto* above = std::find_if(panels, end, [&](const Panel& p) {
                return p.detailed == busy && p.bounds.x == x && p.bounds.right() == next &&
                       p.bounds.bottom() == y;
            });
            if (above != end)
                above->bounds.h += h;
            else if (count == 16)
                return emit(area);
            else
                panels[count++] = {{x, y, next - x, h}, busy};
            x = next;
        }
        y += h;
    }
    for (int i = 0; i < count; ++i)
        emit(panels[i].bounds);
}
void compact(Packet& p, unsigned size) {
    if (size >= 128) {
        p.u8(size | 128);
        size >>= 7;
    }
    if (size >= 128) {
        p.u8(size | 128);
        size >>= 7;
    }
    p.u8(size);
}
} // namespace

void Encoder::rectangle(const Frame& frame, Rect r, int encoding, const Format& fmt, bool software, Mode mode,
                        int stream) {
    const int size = r.w * r.h;
    // For Raw, convert rows directly into the outgoing packet. Keep
    // the scratch image when blending a cursor or using 8-bit tables.
    const bool blend = software && frame.cursor.shape && !intersect(r, frame.cursor.bounds()).empty();
    if (encoding == Raw && fmt.bits != 8 && !blend) {
        packet.rect(r, Raw);
        Writer(fmt, Raw).put(packet, frame, r);
        return;
    }
    // Aligned tiles already have the order a ZRLE viewer needs.
    const bool tiled =
        mode == Mode::Default && encoding == Zrle && !(r.x % tileSize || r.y % tileSize) && !blend;
    const Pixel* src = nullptr;
    if (!tiled) {
        if (pixels.size() < std::size_t(size)) pixels.resize(size);
        frame.read(r, pixels.data(), software);
        src = pixels.data();
    }
    // RGBX viewers can inflate Zlib directly into display order. Skip
    // compression and tile decoding for tiny changes and noisy panels.
    auto method = Method::Match;
    if (mode != Mode::Default) {
        // The first Zlib block on a connection carries the stream header.
        // In a parallel batch it has to come from the sender's codec.
        const bool header = stream == 0 && !zlibStream.stream.state;
        if (!header && mode == Mode::RGBXWithFill && size > 2 && solid(src, r.w, r.h, r.w)) {
            packet.rect(r, Rre);
            packet.u32(0); // Background only, no subrectangles.
            Writer(fmt, Rre).put(packet, src, 1);
            return;
        }
        method = sampleMethod(src, r, frame);
        encoding = !header && (size <= 16 || method == Method::Store) ? Raw : Zlib;
    }
    packet.rect(r, encoding);
    Writer writer(fmt, encoding);
    if (encoding == Raw) {
        writer.put(packet, src, r.w * r.h);
        return;
    }
    data.clear();
    auto compress = [&](Deflater& codec, bool indexed = false) {
        if (writer.bytes == 2 && !indexed) method = wordMethod(data);
        return codec.compress(data, packed, method, encoding == Tight || stream <= 0);
    };
    View compressed;
    if (encoding == Tight) {
        if (solid(src, r.w, r.h, r.w)) {
            packet.u8(0x80);
            writer.put(packet, src, 1);
            return;
        }
        const int control = std::max(stream, 0) << 4;
        Palette palette;
        bool indexed = false;
        if (writer.tryPalette(size)) {
            data.resize(size);
            indexed = size >= 4096 ? palette.index<256>(src, r.w, r.h, r.w, data.data(), writer)
                                   : palette.index(src, r.w, r.h, r.w, data.data(), writer);
        }
        if (indexed) {
            packet.u8(control | 0x40); // Basic with an explicit filter.
            packet.u8(1);              // Palette filter.
            packet.u8(palette.count - 1);
            writer.put(packet, palette.colors, palette.count);
            if (palette.count == 2) data.resize(packIndices<1>(data.data(), data.data(), r.w, r.h));
        } else {
            packet.u8(control); // Copy filter.
            data.clear();
            writer.put(data, src, r.w * r.h);
        }
        if (data.size() < 12) {
            packet.append(data);
            return;
        }
        if (!indexed && writer.rgb) method = sampleMethod(src, r, frame);
        compressed = compress(tightStream, indexed);
        compact(packet, unsigned(compressed.size()));
    } else {
        if (mode == Mode::Default && encoding != Hextile && writer.bytes >= 3)
            method = sampleMethod(src, r, frame);
        // Padding still compresses when the color channels do not.
        if (method == Method::Store && writer.bytes == 4) method = Method::Entropy;
        if (encoding == Zlib) {
            writer.put(data, src, r.w * r.h);
            compressed = compress(zlibStream);
        } else {
            const bool hex = encoding == Hextile;
            writeTiles(hex ? packet : data, frame, src, r, writer, hex, method);
            if (hex) return;
            compressed = compress(zrleStream);
        }
        packet.u32(unsigned(compressed.size()));
    }
    packet.append(compressed);
}

void Encoder::cursor(const Cursor& c, const Format& format) {
    if (!c.shape) {
        packet.rect({}, RichCursor);
        return;
    }
    const auto& s = *c.shape;
    packet.rect({s.hotX, s.hotY, s.w, s.h}, RichCursor);
    Writer(format, Raw).put(packet, s.pixels.data(), s.w * s.h);
    int pitch = (s.w + 7) / 8;
    size_t off = packet.size();
    packet.resize(off + pitch * s.h, 0);
    for (int y = 0; y < s.h; ++y)
        for (int x = 0; x < s.w; ++x)
            if ((s.pixels[y * s.w + x] >> 24) >= 96) packet[off + y * pitch + x / 8] |= 128 >> (x % 8);
}

// Tight has four independent histories. Zlib and ZRLE each have a single
// decoder per viewer. Workers contribute byte-aligned DEFLATE blocks to that
// stream and forget their private history before starting another batch.
// Worker zero borrows the sender's codec, which owns the only wrapper, so
// small synchronous updates can continue on the same connection.
// Only the sender touches "sending" while the workers own their codecs.
struct Encoder::Worker {
    std::unique_ptr<Encoder> local;
    Encoder& codec;
    std::binary_semaphore start{0};
    const Frame* frame{};
    std::span<const Rect> areas;
    Format format;
    int encoding{};
    bool software{};
    Mode mode{};
    std::exception_ptr error;
    std::thread thread;
    Worker(int stream, Encoder& parent)
        : local(stream ? std::make_unique<Encoder>() : nullptr), codec(local ? *local : parent),
          thread([this, stream, &parent] {
              for (;;) {
                  start.acquire();
                  if (!frame) return;
                  try {
                      error = nullptr;
                      codec.forget();
                      for (Rect r : areas)
                          codec.rectangle(*frame, r, encoding, format, software, mode, stream);
                  } catch (...) {
                      error = std::current_exception();
                  }
                  parent.ready.fetch_or(1u << stream);
                  parent.ready.notify_one();
              }
          }) {}
    ~Worker() {
        frame = nullptr;
        start.release();
        thread.join();
    }
};
void Encoder::forget() {
    zlibStream.forget();
    zrleStream.forget();
}
Encoder::Encoder() = default;
Encoder::~Encoder() = default;

void Encoder::parallel(const Frame& f, const std::vector<Rect>& chunks, int encoding, const Format& fmt,
                       bool software, Mode mode, const Send& send) {
    if (workers.empty()) workers.resize(std::clamp(std::thread::hardware_concurrency(), 1u, 4u));
    // A moving window can leave hundreds of small, disjoint rectangles.
    // Group them without including the pixels between them.
    // Each batch needs only one worker wakeup and one socket write.
    std::span<const Rect> remaining = chunks;
    auto take = [&](int budget) {
        size_t n = 0;
        do {
            Rect r = remaining[n++];
            budget -= r.w * r.h;
        } while (n < remaining.size() && remaining[n].w * remaining[n].h <= budget);
        auto batch = remaining.first(n);
        remaining = remaining.subspan(n);
        return batch;
    };
    // Rectangles in a batch share their compression history. Larger batches
    // offset the history lost where another worker takes over the stream.
    const int batchPixels = encoding == Tight ? 24576 : 65536;
    auto first = take(4096);
    // Two workers can convert upcoming Raw strips while the sender
    // writes the previous one. More would mostly compete for memory.
    auto count = unsigned(workers.size());
    if (encoding == Raw) count = std::min(count, 2u);
    unsigned pending = 0;
    auto submit = [&](unsigned index) {
        if (!workers[index]) workers[index] = std::make_unique<Worker>(int(index), *this);
        Worker& w = *workers[index];
        w.codec.packet.clear();
        w.frame = &f;
        w.encoding = encoding;
        w.format = fmt;
        w.software = software;
        w.mode = mode;
        w.areas = take(batchPixels);
        ++pending;
        w.start.release();
    };
    // Send ready batches while other streams are busy. Tight histories are
    // independent and each Zlib or ZRLE batch starts without a dictionary.
    // The sender supplies the stream header before any worker data.
    unsigned last = 0;
    auto finish = [&] {
        // Only this thread clears bits. If several streams are ready, rotate
        // through them so a fast one cannot keep the others waiting.
        ready.wait(0);
        const auto done = ready.load();
        do {
            last = (last + 1) % count;
        } while (!(done & (1u << last)));
        ready.fetch_and(~(1u << last));
        --pending;
        return last;
    };
    try {
        for (unsigned i = 1; i < count && !remaining.empty(); ++i)
            submit(i);
        for (Rect r : first)
            rectangle(f, r, encoding, fmt, software, mode, 0);
        sending.swap(packet);
        if (!remaining.empty()) submit(0);
        send(sending, !pending);
        while (pending) {
            auto index = finish();
            Worker& w = *workers[index];
            if (w.error) std::rethrow_exception(w.error);
            // Refill this worker before a socket write can block. Only one
            // outstanding job per stream, all reading the same snapshot.
            sending.swap(w.codec.packet);
            if (!remaining.empty()) submit(index);
            send(sending, !pending);
        }
        forget();
    } catch (...) {
        // Finish outstanding reads before releasing the caller's frame.
        while (pending)
            finish();
        throw;
    }
}

void Encoder::update(const Frame& frame, const std::vector<Rect>& areas, int encoding, const Format& fmt,
                     bool localCursor, bool shape, bool position, const Send& send,
                     const UpdateExtras& extras) {
    bool adaptive = extras.canvas(encoding, fmt);
    Mode mode = !adaptive ? Mode::Default : extras.rre ? Mode::RGBXWithFill : Mode::RGBX;
    // Limit time to the first write, scratch memory and Tight's 22-bit lengths.
    std::vector<Rect> chunks;
    auto divide = [&](Rect r) {
        // Keep detailed windows from forcing compression work on the entire
        // desktop. Balance the strips so the last worker gets a fair share.
        int area = r.w * r.h;
        // Zlib and ZRLE split large areas finely enough to keep every worker
        // busy. A panel that fits in one strip stays whole, so a solid one
        // still needs only a single fill.
        const bool fine = (encoding == Zlib || encoding == Zrle) && area > 131072;
        int width = adaptive ? 8192 : fine ? 1024 : 2048, budget = fine ? 65536 : 131072;
        if (encoding == Tight && (r.h >= 128 || area >= 65536)) {
            // Balance strips in 32-pixel blocks. This leaves only the
            // last strip with a possible tail in the 24-bit packer.
            const int strips = (r.w + 511) / 512, blocks = (r.w + 31) / 32;
            width = (blocks + strips - 1) / strips * 32;
            // Share a medium rectangle (e.g. 256 x 256) across streams.
            // Keep the larger strips for full desktops.
            if (area >= 65536 && area <= 262144) budget = 16384;
        }
        for (int x = r.x; x < r.right(); x += width) {
            int w = std::min(width, r.right() - x);
            int height = adaptive ? budget / w : std::max(64, (budget / w / 64) * 64);
            for (int y = r.y; y < r.bottom(); y += height)
                chunks.push_back({x, y, w, std::min(height, r.bottom() - y)});
        }
    };
    for (Rect r : areas) {
        if (encoding != Raw && encoding != Hextile && r.w * r.h > 262144 && r.w >= 256 && r.h >= 128)
            splitPanels(frame, r, divide);
        else
            divide(r);
    }
    // Interleave panels from top to bottom. Transmitting a Raw strip
    // can then overlap compression of the neighboring UI.
    if (adaptive)
        std::sort(chunks.begin(), chunks.end(),
                  [](Rect a, Rect b) { return a.y == b.y ? a.x < b.x : a.y < b.y; });
    // Send real pixels before starting the compression workers or filling
    // full-size scratch buffers. Keep subsequent updates at normal strip sizes.
    Rect lead{};
    if (firstPixels && chunks.size() > 1) {
        auto& r = chunks.front();
        lead = r;
        if (r.w * r.h > 16384) {
            // Even a noisy panel should yield a decodable rectangle after
            // just a few kilobytes. Always include at least one full row.
            lead.h = std::max(1, 1024 / r.w);
            r.y += lead.h;
            r.h -= lead.h;
        } else
            chunks.erase(chunks.begin());
    }
    if (!chunks.empty()) firstPixels = false;
    int count = int(chunks.size() + extras.copies.size()) + int(!lead.empty()) + int(shape) + int(position);
    if (count > 65535) throw std::runtime_error("Too many rectangles");
    packet.clear();
    packet.update(count);
    for (auto& copy : extras.copies) {
        packet.rect(copy.destination, CopyRect);
        packet.u16(copy.sourceX);
        packet.u16(copy.sourceY);
    }
    if (shape) cursor(frame.cursor, fmt);
    if (position) packet.rect({frame.cursor.x, frame.cursor.y, 0, 0}, PointerPos);
    if (!lead.empty()) {
        rectangle(frame, lead, encoding, fmt, !localCursor, mode);
        send(packet, false);
        packet.clear();
    }
    if (encoding != Hextile && (encoding != Raw || extras.allowRawWorkers) && chunks.size() >= 2) {
        int total = 0;
        for (Rect r : chunks)
            total += r.w * r.h;
        // Raw needs a large transfer to outweigh thread startup and handoff.
        const int minimum = encoding == Raw ? 768 * 1024 : encoding == Tight ? 49152 : 131072;
        if (total >= minimum) return parallel(frame, chunks, encoding, fmt, !localCursor, mode, send);
    }
    for (size_t i = 0; i < chunks.size(); ++i) {
        rectangle(frame, chunks[i], encoding, fmt, !localCursor, mode);
        if (packet.size() >= 16384 && i + 1 < chunks.size()) {
            send(packet, false);
            packet.clear();
        }
    }
    send(packet, true);
}
} // namespace slate
