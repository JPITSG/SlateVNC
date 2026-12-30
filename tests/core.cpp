#include "auth.hpp"
#include "check.hpp"
#include "encoding.hpp"
#include "windows/cadence.hpp"
#include "windows/duplication.hpp"
#include "windows/profile.hpp"
#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <random>
using namespace slate;
void testMessages();
void testLink();
void testDamagedMessages();
// One viewer keeps its decompressors for a whole connection. Rectangles from
// different workers, methods and encodings must all continue those streams.
struct Viewer {
    Rect screen;
    std::vector<Pixel> image;
    z_stream streams[6]{}; // Four for Tight, then Zlib and ZRLE.
    Bytes wire, plain;
    size_t pos = 0;
    explicit Viewer(Rect r) : screen(r), image(r.w * r.h, 0xff000000) {
        for (auto& stream : streams)
            CHECK(inflateInit(&stream) == Z_OK);
    }
    ~Viewer() {
        for (auto& stream : streams)
            inflateEnd(&stream);
    }
    unsigned number(int bytes) {
        unsigned v = 0;
        while (bytes--)
            v = v << 8 | wire.at(pos++);
        return v;
    }
    const Byte* take(size_t n) {
        CHECK(wire.size() - pos >= n);
        pos += n;
        return wire.data() + pos - n;
    }
    // Allow a little extra space to detect output beyond the rectangle.
    const Byte* expand(z_stream& stream, size_t length, size_t limit) {
        plain.resize(limit + 1);
        stream.next_in = const_cast<Byte*>(take(length));
        stream.avail_in = uInt(length);
        stream.next_out = plain.data();
        stream.avail_out = uInt(plain.size());
        CHECK(inflate(&stream, Z_SYNC_FLUSH) == Z_OK && !stream.avail_in);
        plain.resize(plain.size() - stream.avail_out);
        return plain.data();
    }
    void apply(const Format& format) {
        pos = 0;
        CHECK(number(2) == 0);
        for (int count = int(number(2)); count--;) {
            Rect r;
            for (int* value : {&r.x, &r.y, &r.w, &r.h})
                *value = int(number(2));
            const int kind = int(number(4)), size = r.w * r.h;
            CHECK(!r.empty() && intersect(r, screen) == r);
            // Pixels in Tight are always RGB. The others follow the format.
            auto color = [&](const Byte* p, bool rgb) {
                return rgb ? Pixel(p[0] << 16 | p[1] << 8 | p[2]) : Pixel(p[2] << 16 | p[1] << 8 | p[0]);
            };
            auto paint = [&](Rect part, const Byte* p, int bytes, bool rgb, bool flat = false) {
                for (int y = part.y; y < part.bottom(); ++y)
                    for (int x = part.x; x < part.right(); ++x, p += flat ? 0 : bytes)
                        image[y * screen.w + x] = color(p, rgb);
            };
            auto indexed = [&](Rect part, const Byte* palette, int colors, int bits, const Byte* p,
                               bool rgb) {
                int stride = (part.w * bits + 7) / 8;
                int mask = (1 << bits) - 1;
                for (int y = part.y; y < part.bottom(); ++y, p += stride) {
                    for (int x = 0; x < part.w; ++x) {
                        int bit = x * bits;
                        int index = (p[bit / 8] >> (8 - bits - bit % 8)) & mask;
                        CHECK(index < colors);
                        image[y * screen.w + part.x + x] = color(palette + 3 * index, rgb);
                    }
                    int padding = stride * 8 - part.w * bits;
                    CHECK(!(p[stride - 1] & ((1 << padding) - 1)));
                }
            };
            const bool rgbx = format.rgbx();
            if (kind == Raw)
                paint(r, take(size * 4), 4, rgbx);
            else if (kind == Rre) {
                CHECK(number(4) == 0);
                paint(r, take(4), 4, rgbx, true);
            } else if (kind == Hextile) {
                const Byte *background = nullptr, *foreground = nullptr;
                for (int y = r.y; y < r.bottom(); y += 16)
                    for (int x = r.x; x < r.right(); x += 16) {
                        Rect tile = intersect(r, {x, y, 16, 16});
                        unsigned flags = number(1);
                        if (flags == 1) {
                            paint(tile, take(tile.w * tile.h * 4), 4, rgbx);
                            background = foreground = nullptr;
                            continue;
                        }
                        if (flags & 2) background = take(4);
                        CHECK(background);
                        paint(tile, background, 4, rgbx, true);
                        flags &= ~2u;
                        if (!flags) continue;
                        CHECK(flags == 8 || flags == 12 || flags == 24);
                        if (flags == 12) foreground = take(4);
                        if (flags == 24) foreground = nullptr;
                        CHECK(foreground || flags == 24);
                        for (unsigned n = number(1); n; --n) {
                            const Byte* pixel = foreground ? foreground : take(4);
                            int xy = number(1), wh = number(1);
                            Rect part{x + (xy >> 4), y + (xy & 15), (wh >> 4) + 1, (wh & 15) + 1};
                            CHECK(intersect(part, tile) == part);
                            paint(part, pixel, 4, rgbx, true);
                        }
                    }
            } else if (kind == Zlib) {
                auto* data = expand(streams[4], number(4), size * 4);
                CHECK(plain.size() == size_t(size) * 4);
                paint(r, data, 4, rgbx);
            } else if (kind == Zrle) {
                auto* data = expand(streams[5], number(4), size * 3 + (r.w / 64 + 1) * (r.h / 64 + 1));
                auto* end = data + plain.size();
                for (int y = r.y; y < r.bottom(); y += 64)
                    for (int x = r.x; x < r.right(); x += 64) {
                        Rect tile = intersect(r, {x, y, 64, 64});
                        CHECK(data < end && *data <= 16);
                        int mode = *data++;
                        if (mode >= 2) {
                            int bits = mode == 2 ? 1 : mode <= 4 ? 2 : 4;
                            int bytes = mode * 3 + ((tile.w * bits + 7) / 8) * tile.h;
                            CHECK(end - data >= bytes);
                            indexed(tile, data, mode, bits, data + mode * 3, rgbx);
                            data += bytes;
                            continue;
                        }
                        const bool flat = mode == 1;
                        const int length = flat ? 3 : tile.w * tile.h * 3;
                        CHECK(end - data >= length);
                        paint(tile, data, 3, rgbx, flat);
                        data += length;
                    }
                CHECK(data == end);
            } else {
                CHECK(kind == Tight);
                const unsigned control = number(1);
                if (control == 0x80) {
                    paint(r, take(3), 3, true, true);
                    continue;
                }
                CHECK(!(control & 0x8f));
                const Byte* palette = nullptr;
                int colors = 0, bits = 24;
                if (control & 0x40) {
                    CHECK(number(1) == 1);
                    colors = int(number(1)) + 1;
                    CHECK(colors >= 2);
                    palette = take(3 * colors);
                    bits = colors == 2 ? 1 : 8;
                }
                size_t bytes = ((r.w * bits + 7) / 8) * r.h;
                const Byte* data;
                if (bytes < 12)
                    data = take(bytes);
                else {
                    unsigned length = 0;
                    for (int shift = 0; shift < 21; shift += 7) {
                        unsigned v = number(1);
                        length |= (shift < 14 ? v & 127 : v) << shift;
                        if (!(v & 128)) break;
                    }
                    data = expand(streams[(control >> 4) & 3], length, bytes);
                    CHECK(plain.size() == bytes);
                }
                if (palette)
                    indexed(r, palette, colors, bits, data, true);
                else
                    paint(r, data, 3, true);
            }
        }
        CHECK(pos == wire.size());
    }
};

void testPalettes() {
    // An odd width leaves padding bits in every packed format. Alternate
    // palette and ordinary pixels on the same connection in both byte orders
    // of the color channels, with the pointer on the server or the viewer.
    const Rect screen{0, 0, 63, 35};
    Composer source(selectDisplays({{L"d", L"monitor", L"display", screen}}, {L"d"}), 1);
    std::vector<Pixel> pixels(screen.w * screen.h), expected(pixels.size());
    auto pointer = std::make_shared<CursorShape>(CursorShape{3, 2, 0, 0, std::vector<Pixel>(6, 0x80ffa023)});
    Encoder encoder;
    Viewer viewer(screen);
    for (int colors : {2, 3, 4, 17, 5, 8, 16, 2}) {
        for (int y = 0; y < screen.h; ++y)
            for (int x = 0; x < screen.w; ++x) {
                unsigned i = (x + y / 2) % colors;
                pixels[y * screen.w + x] = (Pixel(x + y / 2) << 24) | (0x100000 + i * 0x050703);
            }
        source.blit(screen, pixels.data(), screen.w * 4);
        auto frame = source.publish({61, 32, pointer});
        CHECK(frame);
        for (bool local : {true, false}) {
            frame->read(screen, expected.data(), !local);
            for (auto& pixel : expected)
                pixel &= 0xffffff;
            for (bool rgb : {false, true}) {
                Format format;
                if (rgb) std::swap(format.rs, format.bs);
                for (int kind : {Tight, Zrle, Hextile}) {
                    viewer.wire.clear();
                    encoder.update(*frame, {screen}, kind, format, local, false, false,
                                   [&](View bytes, bool last) {
                                       CHECK(last);
                                       viewer.wire.insert(viewer.wire.end(), bytes.begin(), bytes.end());
                                   });
                    viewer.apply(format);
                    CHECK(viewer.image == expected);
                    if (local && kind == Hextile && colors == 2) {
                        // The checkerboard uses both colors again on tile two.
                        CHECK(viewer.wire.at(16) == 14);
                        unsigned runs = viewer.wire.at(16 + 1 + 8);
                        CHECK(viewer.wire.at(16 + 1 + 8 + 1 + 2 * runs) == 8);
                    }
                    if (local && kind == Tight) CHECK(bool(viewer.wire.at(16) & 0x40) == (colors <= 16));
                    if (local && kind == Zrle) CHECK(viewer.plain.at(0) == (colors <= 16 ? colors : 0));
                }
            }
        }
    }
}

void testShades() {
    // All 256 shades fit the Tight filter, with index 255 and a palette
    // length byte of 255. One more color must use ordinary pixels.
    const Rect screen{0, 0, 131, 75};
    Composer source(selectDisplays({{L"d", L"monitor", L"display", screen}}, {L"d"}), 1);
    std::vector<Pixel> pixels(screen.w * screen.h);
    Encoder encoder;
    Viewer viewer(screen);
    for (int colors : {2, 3, 17, 256, 257, 255, 2}) {
        for (int i = 0; i < int(pixels.size()); ++i) {
            int k = i % colors;
            // A third color can turn up late in a vector of 16 indices.
            if (colors == 3) k = i == 2 * screen.w + 27 ? 2 : i % 2;
            pixels[i] = (Pixel(i) << 24) | (k == 256 ? 0xabcdef : k * 0x010101);
        }
        source.blit(screen, pixels.data(), screen.w * 4);
        auto frame = source.publish();
        CHECK(frame);
        viewer.wire.clear();
        encoder.update(*frame, {screen}, Tight, {}, true, false, false, [&](View bytes, bool last) {
            CHECK(last);
            viewer.wire.assign(bytes.begin(), bytes.end());
        });
        viewer.apply({});
        for (auto& pixel : pixels)
            pixel &= 0xffffff;
        CHECK(viewer.image == pixels);
        CHECK(bool(viewer.wire.at(16) & 0x40) == (colors <= 256));
        if (colors <= 256) CHECK(viewer.wire.at(18) == colors - 1);
    }
}

void testStreams() {
    const Rect screen{0, 0, 1121, 703};
    std::mt19937 random(7);
    auto upTo = [&](int n) { return int(random() % n); };
    Composer source(selectDisplays({{L"d", L"monitor", L"display", screen}}, {L"d"}), 1);
    std::vector<Pixel> pixels(screen.w * screen.h), expected(pixels.size());
    source.blit(screen, pixels.data(), screen.w * 4);
    auto frame = source.publish();
    std::unique_ptr<Encoder> encoder;
    std::unique_ptr<Viewer> viewer;
    Damage damage;
    for (int step = 0; step < 144; ++step) {
        const bool connect = step % 12 == 0;
        if (connect) {
            encoder = std::make_unique<Encoder>();
            viewer = std::make_unique<Viewer>(screen);
            damage = {};
            // Start on noise or a flat color. Neither needs Zlib, so a later
            // rectangle has to supply the header of a canvas viewer's stream.
            const Pixel base = random();
            for (int j = 0; j < screen.w * screen.h * 2 / 3; ++j)
                pixels[j] = step % 24 ? base : Pixel(random());
            source.blit({0, 0, screen.w, screen.h * 2 / 3}, pixels.data(), screen.w * 4);
        }
        // Alternate a few large windows with many scattered changes.
        const bool scattered = !connect && upTo(3) == 0;
        for (int i = connect ? 0 : scattered ? 150 : 1 + upTo(3); i--;) {
            int w = 1 + upTo(scattered ? 90 : screen.w), h = 1 + upTo(scattered ? 90 : screen.h);
            Rect r{upTo(screen.w - w + 1), upTo(screen.h - h + 1), w, h};
            const int content = upTo(4);
            const Pixel base = random() & 0x7f7f7f;
            for (int j = 0; j < w * h; ++j) {
                Pixel p = base; // Flat, text-like, grain or uniform noise.
                if (content == 1 && (j % 7 == 0 || j / w % 5 == 0)) p = base ^ 0x404040;
                if (content == 2) p += random() & 0x1f1f1f;
                if (content == 3) p = random();
                pixels[j] = p;
            }
            source.blit(r, pixels.data(), w * 4);
        }
        if (auto next = source.publish()) frame = std::move(next);
        Format format;
        UpdateExtras extras;
        int encoding = std::array{Raw, Hextile, Tight, Zlib, Zrle, Zrle, Zrle}[upTo(7)];
        if (connect) encoding = Zrle;
        // Exercise Raw above the parallel threshold on the same connection
        // as compressed frames, including a partial tile at both edges.
        const bool rawRefresh = step % 12 == 1;
        if (rawRefresh) encoding = Raw;
        extras.allowRawWorkers = step % 24 < 12;
        if (connect || upTo(2)) {
            format.rs = 0;
            format.bs = 16;
            extras.zlib = connect || upTo(4) != 0;
            extras.rre = upTo(2) != 0;
        }
        viewer->wire.clear();
        bool complete = false;
        encoder->update(
            *frame, damage.take(*frame, screen, upTo(4) == 0 || rawRefresh, false), encoding, format, true,
            false, false,
            [&](View packet, bool last) {
                CHECK(!complete && !packet.empty());
                viewer->wire.insert(viewer->wire.end(), packet.begin(), packet.end());
                complete = last;
            },
            extras);
        CHECK(complete);
        viewer->apply(format);
        frame->read(screen, expected.data(), false);
        for (auto& p : expected)
            p &= 0xffffff;
        CHECK(viewer->image == expected);
    }
}

void testCoalesce() {
    using Areas = std::vector<Rect>;
    auto join = [](Areas areas, Rect from = {}, Rect to = {}) {
        coalesce(areas, from, to);
        return areas;
    };
    // One line of text spans several tiles, each with its own bounds.
    CHECK((join({{10, 70, 54, 11}, {64, 68, 64, 14}, {128, 70, 64, 9}, {192, 71, 30, 8}}) ==
           Areas{{10, 68, 212, 14}}));
    // A clock and a window at opposite ends of the screen stay apart.
    Areas apart{{40, 40, 300, 200}, {1800, 1050, 60, 14}};
    CHECK(join(apart) == apart);
    // Both ends of a pointer move stay apart, each in one piece.
    Rect from{100, 100, 32, 32}, to{160, 110, 32, 32};
    Areas moved{{100, 100, 28, 28}, {128, 100, 4, 28},  {100, 128, 28, 4},
                {128, 128, 4, 4},   {160, 110, 32, 18}, {160, 128, 32, 14}};
    CHECK((join(moved, from, to) == Areas{from, to}));
    CHECK(join(moved).size() == 1);
    // A button lighting up below the pointer already covers it.
    moved.push_back({150, 90, 90, 70});
    CHECK((join(moved, from, to) == Areas{{150, 90, 90, 70}, from}));

    // A flashing icon sends nothing by itself, wherever the tiles split it.
    Layout l = selectDisplays({{L"d", L"", L"", {0, 0, 256, 128}}}, {L"d"});
    Composer canvas(l, 1);
    std::vector<Pixel> image(256 * 128, 0x202020), icon(16 * 16, 0xff0000);
    canvas.blit(l.screen(), image.data(), 1024);
    auto shown = canvas.publish();
    Damage damage;
    damage.take(*shown, l.screen(), true, true);
    const Rect tray{120, 100, 16, 16};
    Pixel text = 0xffffff, p;
    auto blink = [&](Pixel color) {
        std::fill(icon.begin(), icon.end(), color);
        canvas.blit(tray, icon.data(), 64);
    };
    canvas.ignore({116, 96, 24, 24});
    for (Pixel color : {0xff0000, 0x808080, 0xff0000}) {
        blink(color);
        CHECK(!canvas.publish());
    }
    // A change beside it goes out, along with the icon in that tile only.
    canvas.blit({70, 70, 1, 1}, &text, 4);
    shown = canvas.publish();
    CHECK((shown && damage.take(*shown, l.screen(), false, true) == Areas{{70, 70, 58, 46}}));
    shown->read({130, 105, 1, 1}, &p, false);
    CHECK(p == 0x202020);
    CHECK(!canvas.publish());
    // Something else at that spot is shown again, including what was held back.
    canvas.ignore({});
    shown = canvas.publish();
    CHECK((shown && damage.take(*shown, l.screen(), false, true) == Areas{{128, 100, 8, 16}}));
    shown->read({130, 105, 1, 1}, &p, false);
    CHECK(p == 0xff0000 && !canvas.publish());

    std::mt19937 rng(5);
    for (int step = 0; step < 200; ++step) {
        Areas areas;
        std::vector<bool> changed(320 * 200), sent(changed.size());
        auto fill = [&](std::vector<bool>& map, Rect r) {
            for (int y = r.y; y < r.bottom(); ++y)
                std::fill_n(map.begin() + y * 320 + r.x, r.w, true);
        };
        for (int n = 1 + int(rng() % 40); n--;)
            areas.push_back(intersect({0, 0, 320, 200}, {int(rng() % 319), int(rng() % 199),
                                                         1 + int(rng() % 60), 1 + int(rng() % 30)}));
        for (Rect r : areas)
            fill(changed, r);
        auto result = join(areas, areas[0], areas.back());
        CHECK(!result.empty() && result.size() <= areas.size());
        for (Rect r : result) {
            CHECK(!r.empty() && intersect({0, 0, 320, 200}, r) == r);
            fill(sent, r);
        }
        for (size_t i = 0; i < sent.size(); ++i)
            CHECK(sent[i] || !changed[i]);
    }
}

int main() {
    testPalettes();
    testShades();
    testStreams();
    testCoalesce();
    testMessages();
    testLink();
    testDamagedMessages();
    using namespace std::chrono_literals;
    auto start = std::chrono::steady_clock::time_point{};
    for (int fps : {30, 60, 90, 120, 144}) {
        Cadence check(fps, start);
        auto normal = check.next(start, false);
        auto period = normal - start;
        auto paint = fps == 30 ? start + 9ms : fps == 60 ? start + period / 2 : normal;
        CHECK(check.afterInput(start, 2ms) == paint);
        CHECK(check.afterInput(normal - 6ms, 1ms) == normal);
        CHECK(check.afterInput(start, 25ms) == normal);
        CHECK(check.midpoint(start + 2ms, 2ms) == (fps <= 60 ? normal - period / 2 : normal));
        CHECK(check.midpoint(normal - 3ms, 2ms) == normal);
        CHECK(check.midpoint(start, period / 2) == normal);
        CHECK(!check.mayMissPaint(normal - 17ms));
        CHECK(check.mayMissPaint(normal - 16ms));
        CHECK(check.next(normal, false) == normal + (normal - start));
        Cadence cadence(fps, start);
        auto deadline = start;
        for (int i = 0; i < fps; ++i)
            deadline = cadence.next(deadline + 1ms, false);
        CHECK(deadline <= start + 1s && deadline > start + 999ms);
        CHECK(cadence.next(start + 2s, false) == start + 2s);
        CHECK(cadence.next(start + 2s, true) == start + 2004ms);
        CHECK(cadence.next(start + 2004ms, false) > start + 2010ms);
    }
    Password password{{'T', 'e', 's', 't', '1', '2', '3', '!'}};
    {
        Preferences p;
        CHECK(!p.serverEnabled);
        // A saved password in an older profile is not a recorded Start choice.
        CHECK(parseProfile(L"1\n::1\n5910\n90\n011\na\nc\nTest123!", p));
        CHECK(!p.serverEnabled && p.settings.password.value == password.value);
        for (bool enabled : {true, false}) {
            p.serverEnabled = enabled;
            Preferences loaded;
            CHECK(parseProfile(profileText(p), loaded));
            CHECK(loaded.serverEnabled == enabled);
            CHECK(loaded.settings.address == "::1" && loaded.settings.port == 5910);
            CHECK(loaded.settings.viewOnly && loaded.settings.clipboard && !loaded.acceleration);
            CHECK(loaded.fps == 90 && loaded.settings.password.value == password.value);
            CHECK((loaded.selected == Selection{L"a", L"c"}));
        }
        CHECK(!p.settings.webPort);
        CHECK(parseProfile(L"2\n::1\n5910\n90\n0111\na\nTest123!", p));
        CHECK(p.serverEnabled && !p.settings.webPort);
        p.settings.webPort = 5800;
        CHECK(browserUrl(p.settings) == L"http://[::1]:5800/");
        Preferences web;
        CHECK(parseProfile(profileText(p), web));
        CHECK(web.settings.webPort == 5800 && web.selected == p.selected && web.serverEnabled);
        web.settings.encrypted = true;
        web.settings.address = "0.0.0.0";
        CHECK(browserUrl(web.settings) == L"https://127.0.0.1:5800/");
        for (auto invalid : {0, 65536, 5910, -1}) {
            auto value = L"3\n::1\n5910\n90\n0111\n" + std::to_wstring(invalid) + L"\na\nTest123!";
            CHECK(!parseProfile(value, web));
        }
        CHECK(trayColor({}, true) == TrayColor::Normal);
        CHECK(trayColor({1, 0}, true) == TrayColor::Red);
        CHECK(trayColor({1, 1}, true) == TrayColor::Orange);
        CHECK(trayColor({2, 2}, false) == TrayColor::Normal);
        CHECK(trayColor({2, 1}, true) == TrayColor::Orange);
        CHECK(trayColor({2, 1}, false) == TrayColor::Red);
        Preferences empty;
        CHECK(!parseProfile(L"2\n::1\n5910\n90\n011\na\nTest123!", empty));
        CHECK(!parseProfile(L"2\n::1\n5910\n90\n0112\na\nTest123!", empty));
        CHECK(!parseProfile(L"2\n::1\n5910\n90\n0111\na\nshort", empty));
        CHECK(!empty.serverEnabled && !empty.settings.password.valid());
        // The activity log names only what a change affects, never the password.
        using Lines = std::vector<std::wstring>;
        const Settings before = p.settings;
        auto now = before;
        CHECK(sameListener(before, now) && announcement(before, now).empty());
        now.webPort = 5801;
        CHECK(!sameListener(before, now));
        CHECK(announcement(before, now) == Lines{L"Browser  ·  http://[::1]:5801/"});
        now.webPort = 0;
        CHECK(!sameListener(before, now));
        CHECK(announcement(before, now) == Lines{L"Browser access is off"});
        now = before;
        now.password.value[0] = 'C';
        CHECK(!sameListener(before, now));
        CHECK(announcement(before, now) == Lines{L"The VNC password has changed"});
        now = before;
        now.viewOnly = !now.viewOnly;
        CHECK(!sameListener(before, now) && announcement(before, now).size() == 1);
        now = before;
        now.identity = createIdentity();
        CHECK(!sameListener(before, now));
    }
    {
        auto unusable = [](const Identity& identity) {
            try {
                TlsServer server(identity);
                return false;
            } catch (const std::runtime_error&) {
                return true;
            }
        };
        const Identity first = createIdentity(), second = createIdentity();
        CHECK(!unusable(first) && keyPin(first).size() == 44 && keyPin(first) != keyPin(second));
        Identity loaded;
        Bytes saved = identityBytes(first);
        CHECK(parseIdentity(saved, loaded) && loaded.key == first.key);
        CHECK(loaded.certificate == first.certificate && keyPin(loaded) == keyPin(first));
        // Neither damage nor a certificate for another key may replace a usable identity.
        CHECK(unusable({}) && unusable({first.key, second.certificate}) && unusable({first.key, {}}));
        for (size_t size : {size_t(0), size_t(1), size_t(2), size_t(60), saved.size() - 1})
            CHECK(!parseIdentity(View(saved).first(size), loaded));
        CHECK(!parseIdentity(identityBytes({second.key, first.certificate}), loaded));
        CHECK(loaded.key == first.key);

        // Encryption without a usable key must not fall back to an open listener.
        Events events;
        Server server(events);
        Settings settings;
        settings.password = password;
        settings.encrypted = true;
        try {
            server.start(settings);
            CHECK(false);
        } catch (const std::runtime_error&) {
        }
        CHECK(!server.running());
    }
    Block n{};
    for (int i = 0; i < 16; ++i)
        n[i] = Byte(i);
    Block expected{0xc5, 0xbc, 0x86, 0xb9, 0x19, 0x78, 0xf2, 0x55,
                   0xe6, 0xe3, 0x88, 0x62, 0x03, 0x26, 0x7e, 0x59};
    CHECK(matches(expected, response(n, password)));
    CHECK(!matches(challenge(), challenge()));
    Display a{L"a", L"A", L"1", {-100, -20, 100, 100}}, b{L"b", L"B", L"2", {0, 0, 50, 100}},
        c{L"c", L"C", L"3", {50, 20, 90, 120}};
    auto l = selectDisplays({a, b, c}, {L"a", L"c"});
    CHECK((l.bounds == Rect{-100, -20, 240, 160}));
    CHECK(l.allows(-100, -20) && !l.allows(1, 1) && l.allows(139, 139) && !l.allows(140, 140));
    CHECK(l.displayAt(-1, 79) == &l.displays[0] && l.displayAt(50, 20) == &l.displays[1]);
    CHECK(!l.displayAt(0, 79) && !l.displayAt(49, 20) && !l.displayAt(50, 19));
    CHECK(!selectDisplays({b}, {L"a", L"c"}).valid());
    CHECK(!selectDisplays({a, a}, {L"a"}).valid());
    CHECK(selectDisplays({c, b}, {L"c"}).bounds == c.bounds);

    // Capture can omit friendly names. It must still match each selected
    // monitor, including mirror membership, GDI binding and geometry.
    auto current = [&](const std::vector<Display>& active) {
        return l.sameSources(selectDisplays(active, {L"a", L"c"}));
    };
    auto renamed = c;
    renamed.name.clear();
    CHECK(current({a, b, renamed}));
    CHECK(!current({a, b, c, c}));
    CHECK(!current({a, b}));
    auto moved = c;
    moved.bounds.x++;
    moved.bounds.w--; // Keep the outside edges of the shared desktop unchanged.
    CHECK(!current({a, b, moved}));
    auto rebound = c;
    rebound.device = L"4";
    CHECK(!current({a, b, rebound}));
    auto primary = c;
    primary.primary = true;
    CHECK(!current({a, b, primary}));
    auto mirrored = c;
    mirrored.id += L"|clone";
    CHECK(!current({a, b, mirrored}));

    // Pointer-only acquisitions cannot start duplication. The first
    // presentation must be copied in full, even with dirty rectangles.
    CHECK(desktopCopy(false, 0, 0) == DesktopCopy::Skip);
    CHECK(desktopCopy(false, 1, 16) == DesktopCopy::Full);
    CHECK(desktopCopy(true, 0, 0) == DesktopCopy::Skip);
    CHECK(desktopCopy(true, 2, 16) == DesktopCopy::Regions);
    CHECK(desktopCopy(true, 3, 0) == DesktopCopy::Full);
    CHECK(desktopCopy(true, 4, 262145) == DesktopCopy::Full);

    // Both displays scroll, with a private gap and partial edge tiles.
    // A copy must stay within one display and use the exact old RGB, even
    // when the unused high byte changes and the viewer skipped a frame.
    {
        Display left{L"l", L"L", L"1", {-457, -10, 411, 287}};
        Display right{L"r", L"R", L"2", {0, 3, 341, 313}};
        auto layout = selectDisplays({left, right}, {L"l", L"r"});
        Composer scroll(layout, 3);
        auto draw = [&](int dx, int dy, Pixel pad) {
            for (auto& display : layout.displays) {
                Rect box = layout.local(display.bounds);
                std::vector<Pixel> pixels(box.w * box.h);
                for (int y = 0; y < box.h; ++y)
                    for (int x = 0; x < box.w; ++x)
                        pixels[y * box.w + x] = pad | ((unsigned(y + dy) & 1023) << 10) |
                                                (unsigned(x + dx) & 1023) |
                                                (display.id == L"l" ? 0x800000 : 0);
                // Break one match at the end of a tile row. A copy must
                // avoid the changed pixel even if its neighbors match.
                if (dy || dx) pixels[63 * box.w + 63] ^= 1;
                scroll.blit(box, pixels.data(), box.w * 4);
            }
            return scroll.publish();
        };
        auto base = draw(0, 0, 0);
        draw(0, 17, 0); // Skip an intermediate snapshot.
        auto now = base;
        for (auto [dx, dy] : {std::pair{0, 41}, {17, 0}, {-31, 43}, {65, -17}, {12, 27}, {-33, -17}}) {
            now = draw(dx, dy, 0xff000000);
            std::vector<Rect> pixels{layout.screen()};
            auto copies = findScroll(*base, *now, false, pixels);
            CHECK(!copies.empty());
            for (auto copy : copies) {
                Rect dst = copy.destination;
                Rect src{copy.sourceX, copy.sourceY, dst.w, dst.h};
                CHECK(src.x == dst.x + dx && src.y == dst.y + dy);
                std::vector<Pixel> original(src.w * src.h), moved(original.size());
                base->read(src, original.data(), false);
                now->read(dst, moved.data(), false);
                for (size_t i = 0; i < original.size(); ++i)
                    CHECK(!((original[i] ^ moved[i]) & 0xffffff));
                CHECK(
                    std::any_of(layout.displays.begin(), layout.displays.end(), [&](const Display& display) {
                        Rect r = layout.local(display.bounds);
                        return intersect(src, r) == src && intersect(dst, r) == dst;
                    }));
            }
        }
        Frame changed = *now;
        auto rejected = [&] {
            std::vector<Rect> all{layout.screen()};
            return findScroll(*base, changed, false, all).empty() &&
                   all == std::vector<Rect>{layout.screen()};
        };
        ++changed.epoch;
        CHECK(rejected());
        changed.epoch = base->epoch;
        changed.layout.displays.front().id = L"replacement";
        CHECK(rejected());
    }

    // Nothing from the old picture can be reused. Leave the damage
    // unchanged when the initial probes find no matching pixels.
    {
        Rect size{0, 0, 1024, 512};
        Composer source(selectDisplays({{L"d", L"monitor", L"display", size}}, {L"d"}), 1);
        auto before = source.publish();
        std::vector<Pixel> picture(size.w * size.h, 0xabcdef);
        source.blit(size, picture.data(), size.w * 4);
        auto after = source.publish();
        std::vector<Rect> pixels{size};
        CHECK(findScroll(*before, *after, false, pixels).empty());
        CHECK(pixels == std::vector<Rect>{size});
    }

    // Switch sources with different padding, then change one pixel and
    // finally present a genuinely black desktop.
    {
        auto single = selectDisplays({a}, {L"a"});
        Rect r = single.screen();
        Composer handoff(single, 1);
        std::vector<Pixel> pixels(r.w * r.h, 0x123456);
        auto present = [&] {
            handoff.blit(r, pixels.data(), r.w * 4);
            return handoff.publish();
        };
        Damage viewer;
        auto initial = present();
        CHECK(initial && viewer.take(*initial, r, true, false) == std::vector<Rect>{r});
        for (auto& pixel : pixels)
            pixel |= 0xff000000;
        CHECK(!present());
        // A byte pitch can put the second scanline at an odd address.
        Byte rows[17]{};
        std::memcpy(rows, pixels.data(), 8);
        std::memcpy(rows + 9, pixels.data(), 8);
        handoff.blit({63, 63, 2, 2}, rows, 9);
        CHECK(!handoff.publish());
        pixels[15 * r.w + 70] ^= 1;
        auto changed = present();
        CHECK((changed && viewer.take(*changed, r, false, false) == std::vector<Rect>{{70, 15, 1, 1}}));
        std::fill(pixels.begin(), pixels.end(), 0);
        auto black = present();
        CHECK(black && viewer.take(*black, r, false, false) == std::vector<Rect>{r});
        black->read(r, pixels.data(), false);
        CHECK(std::all_of(pixels.begin(), pixels.end(), [](Pixel value) { return value == 0; }));
    }

    // Prime the first row and part of the second. Both preallocated and
    // on-demand tiles must keep gaps black across partial, padded writes.
    Composer canvas(l, 1, 5 * sizeof(Tile) + 1);
    std::vector<Pixel> source(10000, 0x123456);
    canvas.blit(l.local(a.bounds), source.data(), 400);
    // Two displays, a padded pitch and black gaps within and between tiles.
    std::vector<Pixel> padded(96 * c.bounds.h, 0xabcdef);
    for (int y = 0; y < c.bounds.h; ++y)
        std::fill_n(padded.data() + y * 96, c.bounds.w, Pixel(y + 1));
    canvas.blit(l.local(c.bounds), padded.data(), 96 * 4);
    auto first = canvas.publish();
    CHECK(first && !canvas.publish());
    {
        Frame edge = *first;
        edge.cursor = {
            99, 50,
            std::make_shared<CursorShape>(CursorShape{3, 1, 0, 0, {0xffffffff, 0xffffffff, 0xffffffff}})};
        Pixel row[3]{};
        edge.read({99, 50, 3, 1}, row, true);
        CHECK(row[0] == 0xffffff && !row[1] && !row[2]);
    }
    std::vector<Pixel> reference(l.bounds.w * l.bounds.h);
    first->read(l.screen(), reference.data(), false);
    for (int y = 0; y < l.bounds.h; ++y)
        for (int x = 0; x < l.bounds.w; ++x) {
            Pixel expectedColor = l.local(a.bounds).contains(x, y)   ? source[0]
                                  : l.local(c.bounds).contains(x, y) ? Pixel(y - l.local(c.bounds).y + 1)
                                                                     : 0;
            CHECK(reference[y * l.bounds.w + x] == expectedColor);
        }
    Damage d;
    auto all = d.take(*first, l.screen(), false, true);
    CHECK(all.size() == 1 && all.front() == l.screen());
    CHECK(d.take(*first, l.screen(), false, true).empty());
    Rect partial{38, 42, 59, 39};
    CHECK(d.take(*first, partial, true, true) == std::vector<Rect>{partial});
    CHECK(d.take(*first, l.screen(), false, true).empty());
    canvas.blit(l.local(a.bounds), source.data(), 400);
    CHECK(!canvas.publish());
    Pixel color = 0xabcdef;
    canvas.blit({30, 50, 1, 1}, &color, 4);
    canvas.blit({30, 50, 1, 1}, source.data(), 4);
    CHECK(!canvas.publish());
    canvas.blit({30, 50, 1, 1}, &color, 4);
    auto second = canvas.publish();
    CHECK(second && second->tiles[1] == first->tiles[1]);
    CHECK(d.take(*second, {0, 0, 5, 5}, false, true).empty());
    CHECK(d.take(*second, {0, 0, 5, 5}, false, true).empty());
    auto diff = d.take(*second, l.screen(), false, true);
    CHECK((diff.size() == 1 && diff[0] == Rect{30, 50, 1, 1}));
    Pixel p;
    first->read({30, 50, 1, 1}, &p, false);
    CHECK(p == source[0]);
    second->read({30, 50, 1, 1}, &p, false);
    CHECK(p == color);
    second->read({101, 51, 1, 1}, &p, false);
    CHECK(p == 0);
    Cursor cur{10, 10, std::make_shared<CursorShape>(CursorShape{1, 1, 0, 0, {0xffff0000}})};
    auto third = canvas.publish(cur);
    third->read({10, 10, 1, 1}, &p, true);
    CHECK(p == 0xff0000);
    CHECK(d.take(*third, l.screen(), false, true) == std::vector<Rect>{cur.bounds()});
    CHECK(d.take(*third, l.screen(), false, false) == std::vector<Rect>{cur.bounds()});
    Damage slow;
    slow.take(*first, l.screen(), true, false);
    canvas.blit({11, 51, 1, 1}, &color, 4);
    auto fourth = canvas.publish();
    CHECK((slow.take(*fourth, l.screen(), false, false) == std::vector<Rect>{{0, 0, 64, 64}}));
    {
        // With the image it last received, a slow viewer gets only the changes.
        Damage exact;
        exact.take(*first, l.screen(), true, false);
        CHECK((exact.take(*fourth, l.screen(), false, false, first.get()) ==
               std::vector<Rect>{{11, 50, 20, 2}}));
        // A caret that blinks back between two updates changes nothing, and
        // the next change is again relative to the current image.
        auto shown = canvas.publish({1, 1, {}});
        exact.take(*shown, l.screen(), false, false, fourth.get());
        Pixel caret = 0x112233;
        canvas.blit({40, 9, 1, 1}, &caret, 4);
        CHECK(canvas.publish());
        canvas.blit({40, 9, 1, 1}, source.data(), 4);
        auto back = canvas.publish();
        CHECK(back && exact.take(*back, l.screen(), false, false, shown.get()).empty());
        canvas.blit({41, 9, 1, 1}, &caret, 4);
        fourth = canvas.publish();
        CHECK((exact.take(*fourth, l.screen(), false, false) == std::vector<Rect>{{41, 9, 1, 1}}));
        // An unrelated snapshot never stands in for the last image.
        Damage other;
        other.take(*first, l.screen(), true, false);
        CHECK(
            (other.take(*fourth, l.screen(), false, false, back.get()) == std::vector<Rect>{{0, 0, 64, 64}}));
    }

    // Keep a naive viewer and compare all requested pixels, including
    // partial requests, missed frames, edge tiles and moving cursors.
    std::mt19937 rng(31);
    std::vector<Pixel> screen(l.bounds.w * l.bounds.h, 0xdeadbeef), expectedPixels(screen.size());
    std::vector<Pixel> buf(screen.size());
    auto randomRect = [&] {
        return intersect(l.screen(), {int(rng() % l.bounds.w), int(rng() % l.bounds.h), int(rng() % 100 + 1),
                                      int(rng() % 100 + 1)});
    };
    auto frame = fourth;
    frame->read(l.screen(), reference.data(), false);
    Damage viewer;
    std::shared_ptr<const Frame> received;
    for (int step = 0; step < 500; ++step) {
        for (int i = 0; i < 3; ++i) {
            Rect r = randomRect();
            std::fill_n(buf.data(), r.w * r.h, Pixel(rng()) & 0xffffff);
            canvas.blit(r, buf.data(), r.w * 4);
            for (int y = 0; y < r.h; ++y)
                std::copy_n(buf.data() + y * r.w, r.w, reference.data() + (y + r.y) * l.bounds.w + r.x);
        }
        cur.x = int(rng() % l.bounds.w);
        cur.y = int(rng() % l.bounds.h);
        if (auto changed = canvas.publish(cur)) frame = changed;
        frame->read(l.screen(), buf.data(), false);
        CHECK(buf == reference);
        if (step % 5 == 0) continue;
        Rect request = step % 3 ? randomRect() : l.screen();
        bool paint = step % 7 != 0;
        auto parts = viewer.take(*frame, request, step % 31 == 0, paint, step % 4 ? received.get() : nullptr);
        if (step % 2) coalesce(parts, received ? received->cursor.bounds() : Rect{}, frame->cursor.bounds());
        received = frame;
        for (Rect r : parts) {
            CHECK(!r.empty() && intersect(r, request) == r);
            frame->read(r, buf.data(), paint);
            for (int y = 0; y < r.h; ++y)
                std::copy_n(buf.data() + y * r.w, r.w, screen.data() + (y + r.y) * l.bounds.w + r.x);
        }
        frame->read(request, expectedPixels.data(), paint);
        for (int y = 0; y < request.h; ++y) {
            auto row = expectedPixels.data() + y * request.w;
            CHECK(std::equal(row, row + request.w, screen.data() + (y + request.y) * l.bounds.w + request.x));
        }
    }
    Format f;
    CHECK(f.valid());
    f.rs = 255;
    CHECK(!f.valid());
    f.rs = 0;
    CHECK(!f.valid());
    std::cout << "Authentication, selection, damage, cursor and format tests passed\n";
}
