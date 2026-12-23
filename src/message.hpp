#pragma once
#include "encoding.hpp"
#include <stdexcept>

namespace slate {
// What one Slate VNC process tells another. The first byte says which kind it is.
struct Message : Packet {
    template <typename Kind> explicit Message(Kind kind) { u8(unsigned(kind)); }
    void u64(std::uint64_t v) {
        u32(std::uint32_t(v >> 32));
        u32(std::uint32_t(v));
    }
    void bytes(View v) {
        u32(std::uint32_t(v.size()));
        append(v);
    }
    void wide(std::wstring_view text) {
        u32(std::uint32_t(text.size()));
        for (wchar_t c : text)
            u16(unsigned(c));
    }
    void area(Rect r) {
        for (int v : {r.x, r.y, r.w, r.h})
            u32(std::uint32_t(v));
    }
    void displays(const std::vector<Display>& list) {
        u16(unsigned(list.size()));
        for (auto& d : list) {
            wide(d.id);
            wide(d.name);
            wide(d.device);
            area(d.bounds);
            u8(d.primary);
        }
    }
};

// Reads a message in the order it was written. Throws if anything is missing.
class Reader {
    View rest;

  public:
    explicit Reader(View message) : rest(message) {}
    View take(size_t n) {
        if (n > rest.size()) throw std::runtime_error("Incomplete message");
        auto part = rest.first(n);
        rest = rest.subspan(n);
        return part;
    }
    Byte u8() { return take(1)[0]; }
    bool flag() { return u8() != 0; }
    unsigned u16() {
        auto b = take(2);
        return unsigned(b[0] << 8 | b[1]);
    }
    std::uint32_t u32() {
        auto high = u16();
        return high << 16 | u16();
    }
    std::uint64_t u64() {
        std::uint64_t high = u32();
        return high << 32 | u32();
    }
    View bytes() { return take(u32()); }
    std::string text() {
        auto b = bytes();
        return {b.begin(), b.end()};
    }
    std::wstring wide() {
        auto b = take(size_t(u32()) * 2);
        std::wstring out;
        out.reserve(b.size() / 2);
        for (size_t i = 0; i < b.size(); i += 2)
            out.push_back(wchar_t(b[i] << 8 | b[i + 1]));
        return out;
    }
    Rect area() {
        Rect r;
        for (int* v : {&r.x, &r.y, &r.w, &r.h})
            *v = int(u32());
        return r;
    }
    std::vector<Display> displays() {
        const unsigned count = u16();
        if (count > 256) throw std::runtime_error("Too many displays");
        std::vector<Display> list(count);
        for (auto& d : list) {
            d.id = wide();
            d.name = wide();
            d.device = wide();
            d.bounds = area();
            d.primary = flag();
        }
        return list;
    }
};
} // namespace slate
