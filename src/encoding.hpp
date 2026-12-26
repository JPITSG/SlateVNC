#pragma once
#include "frame.hpp"
#include <atomic>
#include <functional>
#include <zlib.h>

namespace slate {
using Send = std::function<void(View, bool last)>;
struct Packet : Bytes {
    void u8(unsigned v) { push_back(Byte(v)); }
    void u16(unsigned v) {
        u8(v >> 8);
        u8(v);
    }
    void u32(std::uint32_t v) {
        u16(v >> 16);
        u16(v);
    }
    void append(View s) { insert(end(), s.begin(), s.end()); }
    void text(const std::string& str) {
        u32(unsigned(str.size()));
        insert(end(), str.begin(), str.end());
    }
    void rect(Rect r, int encoding) {
        u16(r.x);
        u16(r.y);
        u16(r.w);
        u16(r.h);
        u32(encoding);
    }
    void update(int n) {
        u16(0);
        u16(n);
    }
};

struct Format {
    int bits = 32, depth = 24;
    bool big = false, color = true;
    unsigned red = 255, green = 255, blue = 255;
    int rs = 16, gs = 8, bs = 0;
    bool rgbx() const {
        return color && bits == 32 && depth == 24 && !big && red == 255 && green == 255 && blue == 255 &&
               rs == 0 && gs == 8 && bs == 16;
    }
    bool valid() const;
    void describe(Packet&) const;
    void palette(Packet&) const;
};
enum Encoding : int {
    Raw = 0,
    CopyRect = 1,
    Rre = 2,
    Hextile = 5,
    Zlib = 6,
    Tight = 7,
    Zrle = 16,
    PointerPos = -232,
    RichCursor = -239,
    DesktopSize = -223,
    ExtendedSize = -308,
    Fence = -312,
    Continuous = -313
};
bool supported(int encoding);
struct UpdateExtras {
    bool zlib = false, rre = false;
    bool allowRawWorkers = true;
    std::vector<ScrollCopy> copies;
    // Browser canvases usually decode on one thread in a scripting language.
    // Choose an encoding for each rectangle that needs little work there.
    bool canvas(int encoding, const Format& f) const { return encoding == Zrle && zlib && f.rgbx(); }
};
enum class Method { Match, Entropy, Store };
struct Deflater {
    z_stream stream{};
    Method current{};
    bool history = false;
    Deflater() = default;
    Deflater(const Deflater&) = delete;
    ~Deflater();
    View compress(View in, Bytes& out, Method = Method::Match, bool wrapped = true);
    void forget(); // Later output will not refer to earlier input.
};

class Encoder {
    enum class Mode { Default, RGBX, RGBXWithFill };
    Deflater tightStream, zrleStream, zlibStream;
    bool firstPixels = true;
    Packet packet, data, sending;
    Bytes packed;
    std::vector<Pixel> pixels;
    struct Worker;
    std::atomic<unsigned> ready{};
    std::vector<std::unique_ptr<Worker>> workers;
    void rectangle(const Frame&, Rect, int encoding, const Format&, bool software, Mode mode = Mode::Default,
                   int stream = -1);
    void parallel(const Frame&, const std::vector<Rect>&, int encoding, const Format&, bool, Mode,
                  const Send&);
    void cursor(const Cursor&, const Format&);
    void forget();

  public:
    Encoder();
    ~Encoder();
    void update(const Frame& frame, const std::vector<Rect>& areas, int encoding, const Format& fmt,
                bool localCursor, bool shape, bool position, const Send&, const UpdateExtras& = {});
};
} // namespace slate
