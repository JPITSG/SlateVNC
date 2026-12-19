#include "encoding.hpp"
#include <cstring>
#include <stdexcept>
#include <thread>
#include <semaphore>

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
void Deflater::compress(View in, Bytes& out) {
    if (!stream.state && deflateInit(&stream, 2) != Z_OK) throw std::runtime_error("deflateInit");
    out.resize(deflateBound(&stream, static_cast<uLong>(in.size())) + 32);
    stream.next_in = const_cast<Byte*>(in.data());
    stream.avail_in = uInt(in.size());
    stream.next_out = out.data();
    stream.avail_out = uInt(out.size());
    if (deflate(&stream, Z_SYNC_FLUSH) != Z_OK || stream.avail_in || !stream.avail_out)
        throw std::runtime_error("deflate");
    out.resize(out.size() - stream.avail_out);
}

namespace {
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
        rgb = bytes == 3 && full && !f.big && f.rs == 0 && f.gs == 8 && f.bs == 16;
    }
    void put(Packet& p, const Pixel* row, int count) const {
        auto start = p.size();
        p.resize(start + bytes * count);
        Byte* dst = p.data() + start;
        if (bgr && bytes == 4) {
            for (int i = 0; i < count; ++i) {
                Pixel v = row[i] & 0xffffff;
                std::memcpy(dst + i * 4, &v, 4);
            }
        } else if (rgb || bgr) {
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

void Encoder::rectangle(Rect r, int encoding, const Format& fmt, int stream) {
    packet.rect(r, encoding);
    Writer writer(fmt, encoding);
    const auto* src = pixels.data();
    if (encoding == Raw) {
        writer.put(packet, src, r.w * r.h);
        return;
    }
    data.clear();
    if (encoding == Tight) {
        if (solid(src, r.w, r.h, r.w)) {
            packet.u8(0x80);
            writer.put(packet, src, 1);
            return;
        }
        packet.u8(stream << 4); // Basic, copy filter
        writer.put(data, src, r.w * r.h);
        if (data.size() < 12) {
            packet.append(data);
            return;
        }
        tightStream.compress(data, packed);
        compact(packet, unsigned(packed.size()));
    } else {
        if (encoding == Zlib) {
            writer.put(data, src, r.w * r.h);
            zlibStream.compress(data, packed);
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
            zrleStream.compress(data, packed);
        }
        packet.u32(unsigned(packed.size()));
    }
    packet.append(packed);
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

// Tight has four independent DEFLATE histories. Give each a permanent
// owner. A batch has at most one rectangle per history, emitted in wire
// order. Small damage stays entirely on the sending thread.
struct Encoder::Worker {
    Encoder codec;
    std::binary_semaphore start{0}, done{0};
    const Frame* frame{};
    Rect area;
    Format format;
    bool software{};
    std::exception_ptr error;
    std::thread thread;
    explicit Worker(int stream)
        : thread([this, stream] {
              for (;;) {
                  start.acquire();
                  if (!frame) return;
                  try {
                      codec.packet.clear();
                      codec.pixels.resize(area.w * area.h);
                      frame->read(area, codec.pixels.data(), software);
                      codec.rectangle(area, Tight, format, stream);
                  } catch (...) {
                      error = std::current_exception();
                  }
                  done.release();
              }
          }) {}
    ~Worker() {
        frame = nullptr;
        start.release();
        thread.join();
    }
};
Encoder::Encoder() = default;
Encoder::~Encoder() = default;

void Encoder::parallel(const Frame& f, const std::vector<Rect>& chunks, const Format& fmt, bool software,
                       const Send& send) {
    if (workers.empty()) {
        auto threads = std::clamp(std::thread::hardware_concurrency(), 1u, 4u);
        for (unsigned n = 1; n < threads; ++n)
            workers.push_back(std::make_unique<Worker>(n));
    }
    for (size_t base = 0; base < chunks.size(); base += workers.size() + 1) {
        size_t jobs = std::min(workers.size(), chunks.size() - base - 1);
        for (size_t j = 0; j < jobs; ++j) {
            Worker& w = *workers[j];
            w.frame = &f;
            w.format = fmt;
            w.software = software;
            w.area = chunks[base + 1 + j];
            w.start.release();
        }
        size_t finished = 0;
        try {
            auto r = chunks[base];
            pixels.resize(r.w * r.h);
            f.read(r, pixels.data(), software);
            rectangle(r, Tight, fmt);
            send(packet);
            packet.clear();
            while (finished < jobs) {
                Worker& w = *workers[finished++];
                w.done.acquire();
                if (w.error) std::rethrow_exception(w.error);
                send(w.codec.packet);
            }
        } catch (...) {
            // Complete all reads before releasing the caller's frame.
            while (finished < jobs)
                workers[finished++]->done.acquire();
            throw;
        }
    }
}

void Encoder::update(const Frame& frame, const std::vector<Rect>& areas, int encoding, const Format& fmt,
                     bool localCursor, bool shape, bool position, const Send& send) {
    // Limit time to the first write, scratch memory and Tight's 22-bit lengths.
    std::vector<Rect> chunks;
    for (Rect r : areas)
        for (int x = r.x; x < r.right(); x += 2048) {
            int w = std::min(2048, r.right() - x);
            int height = std::max(64, (131072 / w / 64) * 64);
            for (int y = r.y; y < r.bottom(); y += height)
                chunks.push_back({x, y, w, std::min(height, r.bottom() - y)});
        }
    int count = int(chunks.size()) + int(shape) + int(position);
    if (count > 65535) throw std::runtime_error("Too many rectangles");
    packet.clear();
    packet.update(count);
    if (shape) cursor(frame.cursor, fmt);
    if (position) packet.rect({frame.cursor.x, frame.cursor.y, 0, 0}, PointerPos);
    if (encoding == Tight && chunks.size() >= 2 &&
        std::any_of(chunks.begin(), chunks.end(), [](Rect r) { return r.w * r.h >= 65536; }))
        return parallel(frame, chunks, fmt, !localCursor, send);
    for (auto r : chunks) {
        pixels.resize(r.w * r.h);
        frame.read(r, pixels.data(), !localCursor);
        rectangle(r, encoding, fmt);
        if (packet.size() >= 16384) {
            send(packet);
            packet.clear();
        }
    }
    if (!packet.empty()) send(packet);
}
} // namespace slate
