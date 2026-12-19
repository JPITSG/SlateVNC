#include "auth.hpp"
#include "encoding.hpp"
#include <iostream>
using namespace slate;
#define CHECK(test)                                                                                          \
    do {                                                                                                     \
        if (!(test)) {                                                                                       \
            std::cerr << "Failed at " << __LINE__ << ": " #test "\n";                                        \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)
int main() {
    Password password{{'T', 'e', 's', 't', '1', '2', '3', '!'}};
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
    CHECK(!selectDisplays({b}, {L"a", L"c"}).valid());
    CHECK(!selectDisplays({a, a}, {L"a"}).valid());
    CHECK(selectDisplays({c, b}, {L"c"}).bounds == c.bounds);
    Composer canvas(l, 1);
    std::vector<Pixel> source(10000, 0x123456);
    canvas.blit(l.local(a.bounds), source.data(), 400);
    auto first = canvas.publish();
    CHECK(first && !canvas.publish());
    Damage d;
    auto all = d.take(*first, l.screen(), false, true);
    CHECK(all.size() == 1 && all.front() == l.screen());
    CHECK(d.take(*first, l.screen(), false, true).empty());
    canvas.blit(l.local(a.bounds), source.data(), 400);
    CHECK(!canvas.publish());
    Pixel color = 0xabcdef;
    canvas.blit({30, 50, 1, 1}, &color, 4);
    auto second = canvas.publish();
    CHECK(second && second->tiles[1] == first->tiles[1]);
    CHECK(d.take(*second, {0, 0, 5, 5}, false, true).size() == 1);
    CHECK(d.take(*second, {0, 0, 5, 5}, false, true).empty());
    auto diff = d.take(*second, l.screen(), false, true);
    CHECK((diff.size() == 1 && diff[0] == Rect{0, 0, 64, 64}));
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
    CHECK(d.take(*third, l.screen(), false, true).size() == 1);
    CHECK(d.take(*third, l.screen(), false, false).size() == 1);
    Format f;
    CHECK(f.valid());
    f.rs = 255;
    CHECK(!f.valid());
    f.rs = 0;
    CHECK(!f.valid());
    std::cout << "Authentication, selection, damage, cursor and format tests passed\n";
}
