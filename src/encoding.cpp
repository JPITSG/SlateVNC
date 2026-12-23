#include "encoding.hpp"
#include <cstring>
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
        Byte* dst = p.data() + start;
        if (rgb && bytes == 4) {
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
        } else
            for (int i = 0; i < count; ++i) {
                unsigned r = (row[i] >> 16) & 255, g = (row[i] >> 8) & 255, b = row[i] & 255;
                unsigned v = f.color ? (((r * f.red + 127) / 255) << f.rs) |
                                           (((g * f.green + 127) / 255) << f.gs) |
                                           (((b * f.blue + 127) / 255) << f.bs)
                                     : (r & 224) | ((g >> 3) & 28) | (b >> 6);
                v >>= offset;
                for (int j = 0; j < bytes; ++j)
                    *dst++ = Byte(v >> (8 * (f.big ? bytes - 1 - j : j)));
            }
    }
};
bool solid(const Pixel* src, int w, int h, int pitch) {
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            if ((src[y * pitch + x] ^ *src) & 0xffffff) return false;
    return true;
}
// A detailed photo can cost several milliseconds to compress without
// saving bytes. Try excerpts from paired scanlines before spending that
// time. Flat UI and text usually reject the fast path on the first row.
Method sampleMethod(const Pixel* src, Rect r) {
    if (r.w < 128 || r.h < 16 || r.w * r.h < 16384) return Method::Match;
    constexpr int pairs = 8, span = 128;
    Byte sample[pairs * 2 * span * 3];
    for (int i = 0; i < pairs; ++i) {
        const int x = (r.w - span) * ((i * 3) % pairs) / (pairs - 1);
        const int y = i * (r.h - 2) / (pairs - 1);
        auto* line = src + y * r.w + x;
        if (!std::memcmp(line, line + r.w, 8 * sizeof(Pixel)) ||
            !std::memcmp(line, line + 1, 7 * sizeof(Pixel)))
            return Method::Match;
        for (int j = 0; j < 2; ++j) {
            auto* p = sample + (i * 2 + j) * span * 3;
            for (int k = 0; k < span; ++k) {
                auto v = line[j * r.w + k];
                *p++ = Byte(v >> 16);
                *p++ = Byte(v >> 8);
                *p++ = Byte(v);
            }
        }
    }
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
        if (!std::memcmp(p, p + 1, 3 * sizeof(Pixel))) return false;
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
    pixels.resize(r.w * r.h);
    frame.read(r, pixels.data(), software);
    const auto* src = pixels.data();
    // RGBX viewers can inflate Zlib directly into display order. Skip
    // compression and tile decoding for tiny changes and noisy panels.
    auto method = Method::Match;
    if (mode != Mode::Default) {
        // The first Zlib block on a connection carries the stream header.
        // In a parallel batch it has to come from the sender's codec.
        const bool header = stream == 0 && !zlibStream.stream.state;
        if (!header && mode == Mode::RGBXWithFill && pixels.size() > 2 && solid(src, r.w, r.h, r.w)) {
            packet.rect(r, Rre);
            packet.u32(0); // Background only, no subrectangles.
            Writer(fmt, Rre).put(packet, src, 1);
            return;
        }
        method = sampleMethod(src, r);
        encoding = !header && (pixels.size() <= 16 || method == Method::Store) ? Raw : Zlib;
    }
    packet.rect(r, encoding);
    Writer writer(fmt, encoding);
    if (encoding == Raw) {
        writer.put(packet, src, r.w * r.h);
        return;
    }
    data.clear();
    View compressed;
    if (encoding == Tight) {
        if (solid(src, r.w, r.h, r.w)) {
            packet.u8(0x80);
            writer.put(packet, src, 1);
            return;
        }
        packet.u8(std::max(stream, 0) << 4); // Basic, copy filter
        writer.put(data, src, r.w * r.h);
        if (data.size() < 12) {
            packet.append(data);
            return;
        }
        if (writer.rgb) method = sampleMethod(src, r);
        compressed = tightStream.compress(data, packed, method);
        compact(packet, unsigned(compressed.size()));
    } else {
        if (mode == Mode::Default && encoding != Hextile && writer.bytes >= 3) method = sampleMethod(src, r);
        // Padding still compresses when the color channels do not.
        if (method == Method::Store && writer.bytes == 4) method = Method::Entropy;
        if (encoding == Zlib) {
            writer.put(data, src, r.w * r.h);
            compressed = zlibStream.compress(data, packed, method, stream <= 0);
        } else {
            const bool hex = encoding == Hextile;
            Packet& dst = hex ? packet : data;
            int side = hex ? 16 : 64;
            for (int y = 0; y < r.h; y += side)
                for (int x = 0; x < r.w; x += side) {
                    int w = std::min(side, r.w - x), h = std::min(side, r.h - y);
                    const auto* tile = src + y * r.w + x;
                    if (solid(tile, w, h, r.w)) {
                        dst.u8(hex ? 2 : 1);
                        writer.put(dst, tile, 1);
                    } else {
                        dst.u8(hex ? 1 : 0);
                        for (int j = 0; j < h; ++j)
                            writer.put(dst, tile + j * r.w, w);
                    }
                }
            if (hex) return;
            compressed = zrleStream.compress(data, packed, method, stream <= 0);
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
    const auto count = unsigned(workers.size());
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
        send(sending);
        while (pending) {
            auto index = finish();
            Worker& w = *workers[index];
            if (w.error) std::rethrow_exception(w.error);
            // Refill this worker before a socket write can block. Only one
            // outstanding job per stream, all reading the same snapshot.
            sending.swap(w.codec.packet);
            if (!remaining.empty()) submit(index);
            send(sending);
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
            int strips = (r.w + 511) / 512;
            width = (r.w + strips - 1) / strips;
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
            lead.h = 8192 / r.w;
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
        packet.u16(copy.destination.x);
        packet.u16(copy.sourceY);
    }
    if (shape) cursor(frame.cursor, fmt);
    if (position) packet.rect({frame.cursor.x, frame.cursor.y, 0, 0}, PointerPos);
    if (!lead.empty()) {
        rectangle(frame, lead, encoding, fmt, !localCursor, mode);
        send(packet);
        packet.clear();
    }
    if (encoding != Raw && encoding != Hextile && chunks.size() >= 2) {
        int total = 0;
        for (Rect r : chunks)
            total += r.w * r.h;
        if (total >= (encoding == Tight ? 49152 : 131072))
            return parallel(frame, chunks, encoding, fmt, !localCursor, mode, send);
    }
    for (auto r : chunks) {
        rectangle(frame, r, encoding, fmt, !localCursor, mode);
        if (packet.size() >= 16384) {
            send(packet);
            packet.clear();
        }
    }
    if (!packet.empty()) send(packet);
}
} // namespace slate
