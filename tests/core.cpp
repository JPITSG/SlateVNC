#include "auth.hpp"
#include "encoding.hpp"
#include "windows/cadence.hpp"
#include "windows/duplication.hpp"
#include "windows/profile.hpp"
#include <cstring>
#include <iostream>
#include <random>
using namespace slate;
#define CHECK(test)                                                                                          \
    do {                                                                                                     \
        if (!(test)) {                                                                                       \
            std::cerr << "Failed at " << __LINE__ << ": " #test "\n";                                        \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)
int main() {
    using namespace std::chrono_literals;
    auto start = std::chrono::steady_clock::time_point{};
    for (int fps : {30, 60, 90, 120, 144}) {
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
        Preferences empty;
        CHECK(!parseProfile(L"2\n::1\n5910\n90\n011\na\nTest123!", empty));
        CHECK(!parseProfile(L"2\n::1\n5910\n90\n0112\na\nTest123!", empty));
        CHECK(!parseProfile(L"2\n::1\n5910\n90\n0111\na\nshort", empty));
        CHECK(!empty.serverEnabled && !empty.settings.password.valid());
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
        auto draw = [&](int offset, Pixel pad) {
            for (auto& display : layout.displays) {
                Rect box = layout.local(display.bounds);
                std::vector<Pixel> pixels(box.w * box.h);
                for (int y = 0; y < box.h; ++y)
                    for (int x = 0; x < box.w; ++x)
                        pixels[y * box.w + x] = pad | (unsigned(y + offset) << 10) | unsigned(x);
                scroll.blit(box, pixels.data(), box.w * 4);
            }
            return scroll.publish();
        };
        auto base = draw(0, 0);
        draw(17, 0);
        auto now = draw(41, 0xff000000);
        std::vector<Rect> pixels{layout.screen()};
        auto copies = findScroll(*base, *now, false, pixels);
        CHECK(!copies.empty());
        for (auto copy : copies) {
            Rect dst = copy.destination;
            Rect src{dst.x, copy.sourceY, dst.w, dst.h};
            CHECK(src.y == dst.y + 41);
            CHECK(std::any_of(layout.displays.begin(), layout.displays.end(), [&](const Display& display) {
                Rect r = layout.local(display.bounds);
                return intersect(src, r) == src && intersect(dst, r) == dst;
            }));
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
        for (Rect r : viewer.take(*frame, request, step % 31 == 0, paint)) {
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
