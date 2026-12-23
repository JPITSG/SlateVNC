#include "check.hpp"
#include "message.hpp"
#include "pair.hpp"
#include <future>
#include <random>
using namespace slate;
using namespace std::chrono_literals;

namespace {
struct Recorder : Events {
    std::mutex guard;
    std::vector<std::string> seen;
    bool refuse = false;
    void add(std::string what) {
        std::lock_guard lock(guard);
        seen.push_back(std::move(what));
    }
    std::vector<std::string> take() {
        std::lock_guard lock(guard);
        return std::exchange(seen, {});
    }
    void connected() override { add("connected"); }
    void disconnected() override { add("disconnected"); }
    void wanted() override { add("wanted"); }
    void key(ClientId id, bool down, std::uint32_t symbol) override {
        add("key " + std::to_string(id) + (down ? " + " : " - ") + std::to_string(symbol));
    }
    bool pointer(ClientId id, Byte buttons, int x, int y, const Display& target) override {
        CHECK(target.bounds.contains(x, y));
        add("pointer " + std::to_string(id) + " " + std::to_string(buttons) + " " + std::to_string(x) + "," +
            std::to_string(y));
        return !refuse;
    }
    void release(ClientId id) override { add("release " + std::to_string(id)); }
};
using Lines = std::vector<std::string>;
Layout desk(int w, int h) {
    return selectDisplays({{L"a", L"Left", L"1", {-w, 0, w, h}, true}, {L"b", L"Right", L"2", {0, 0, w, h}}},
                          {L"a", L"b"});
}
std::shared_ptr<const Frame> picture(const Layout& layout, std::uint64_t epoch, Pixel color) {
    Composer canvas(layout, epoch);
    std::vector<Pixel> pixels(size_t(layout.bounds.w) * layout.bounds.h, color);
    canvas.blit(layout.screen(), pixels.data(), layout.bounds.w * 4);
    return canvas.publish();
}
} // namespace

void testMessages() {
    Message m(7);
    m.u64(0x0102030405060708);
    m.area({-1920, -5, 1920, 1080});
    m.wide(L"\u00e9\u4e2d");
    m.text("plain");
    m.bytes(Bytes{1, 2, 3});
    m.displays(desk(640, 480).displays);
    auto read = [](View data) {
        Reader r(data);
        CHECK(r.u8() == 7);
        CHECK(r.u64() == 0x0102030405060708);
        CHECK(r.area() == (Rect{-1920, -5, 1920, 1080}));
        CHECK(r.wide() == L"\u00e9\u4e2d");
        CHECK(r.text() == "plain");
        auto part = r.bytes();
        CHECK(Bytes(part.begin(), part.end()) == (Bytes{1, 2, 3}));
        CHECK(r.displays() == desk(640, 480).displays);
    };
    read(m);
    for (size_t size = 0; size < m.size(); ++size) {
        bool complete = true;
        try {
            // Skip the checks above, which would stop at the first difference.
            Reader r(View(m).first(size));
            r.u8();
            r.u64();
            r.area();
            r.wide();
            r.text();
            r.bytes();
            r.displays();
        } catch (const std::runtime_error&) {
            complete = false;
        }
        CHECK(!complete);
    }
}

void testLink() {
    enum { Drawn, Viewers, Wanted, Paused, Key, Pointer, Release }; // What a server's process reports.
    auto [ours, theirs] = PairedChannel::create();
    Recorder events;
    ServerLink link(*ours, events);
    std::thread reports([&] { link.run(); });
    auto report = [&, theirs = theirs](const Message& m) {
        theirs->send(m);
        theirs->settle();
    };
    const auto layout = desk(100, 50);
    link.layout(layout, 5);
    CHECK(link.running() && !link.viewers() && link.waiting() && !link.pause(0ms));
    Message viewers(Viewers);
    viewers.u32(2);
    report(viewers);
    CHECK(link.viewers() == 2 && !link.waiting() && events.take() == Lines{"connected"});

    // Input must belong to the current layout and stay on its displays.
    auto pointer = [&](std::uint64_t epoch, int buttons, int x, int y) {
        Message m(Pointer);
        m.u64(3);
        m.u64(epoch);
        m.u8(buttons);
        m.u32(std::uint32_t(x));
        m.u32(std::uint32_t(y));
        report(m);
    };
    auto key = [&](std::uint64_t epoch) {
        Message m(Key);
        m.u64(3);
        m.u64(epoch);
        m.u8(1);
        m.u32(65);
        report(m);
    };
    pointer(4, 0, 1, 1);
    pointer(5, 0, 100, 1);
    pointer(5, 1, -100, 49);
    key(4);
    key(5);
    CHECK((events.take() == Lines{"release 3", "release 3", "pointer 3 1 -100,49", "key 3 + 65"}));
    // A refused drag stays released until the viewer lets go of the button.
    events.refuse = true;
    pointer(5, 1, 1, 1);
    events.refuse = false;
    pointer(5, 3, 2, 2);
    pointer(5, 0, 2, 2);
    pointer(5, 1, 3, 3);
    CHECK((events.take() ==
           Lines{"pointer 3 1 1,1", "release 3", "pointer 3 2 2,2", "pointer 3 0 2,2", "pointer 3 1 3,3"}));

    // The server reads one image at a time. A new layout must not wait for it.
    link.publish(picture(layout, 5, 1));
    auto second = std::async(std::launch::async, [&] { link.publish(picture(layout, 5, 2)); });
    CHECK(second.wait_for(50ms) == std::future_status::timeout);
    link.layout(layout, 6);
    CHECK(second.wait_for(5s) == std::future_status::ready);
    link.publish(picture(layout, 5, 3)); // Belongs to the previous layout.
    auto third = std::async(std::launch::async, [&] { link.publish(picture(layout, 6, 4)); });
    CHECK(third.wait_for(50ms) == std::future_status::timeout);
    report(Message(Drawn));
    CHECK(third.wait_for(5s) == std::future_status::ready);

    // An answer that arrives after a new layout belongs to no question.
    auto question = std::async(std::launch::async, [&] { return link.pause(0ms); });
    CHECK(question.wait_for(50ms) == std::future_status::timeout);
    link.layout(layout, 7);
    CHECK(!question.get());
    auto answer = [&](unsigned id) {
        Message m(Paused);
        m.u32(id);
        m.u8(1);
        report(m);
    };
    auto next = std::async(std::launch::async, [&] { return link.pause(0ms); });
    answer(1);
    CHECK(next.wait_for(50ms) == std::future_status::timeout);
    answer(2);
    CHECK(next.get() && !link.waiting());
    report(Message(Wanted));
    CHECK(link.waiting());
    link.resume();
    CHECK(!link.waiting());

    // Nothing may wait for a server that has gone.
    report(Message(Drawn));
    link.publish(picture(layout, 7, 5));
    auto last = std::async(std::launch::async, [&] { link.publish(picture(layout, 7, 6)); });
    theirs->close();
    reports.join();
    CHECK(last.wait_for(5s) == std::future_status::ready);
    CHECK(!link.running() && !link.viewers() && link.waiting() && !link.pause(0ms));
    link.publish(picture(layout, 7, 7));
    link.layout({}, 8);
}

// Whatever arrives, each end either handles it or leaves.
void testDamagedMessages() {
    std::mt19937 random(7);
    auto noise = [&](unsigned kinds) {
        Bytes data(1 + random() % 90);
        for (auto& b : data)
            b = Byte(random() % 3 ? random() % 4 : random());
        data[0] = Byte(random() % (kinds + 1));
        return data;
    };
    unsigned handled = 0;
    for (int round = 0; round < 1500; ++round) {
        auto [ours, theirs] = PairedChannel::create();
        Recorder events;
        ServerLink link(*ours, events);
        link.layout(desk(100, 50), 0);
        for (int i = 0; i < 8; ++i)
            theirs->send(noise(7));
        std::thread closing([theirs = theirs] {
            Bytes unread;
            while (theirs->receive(unread)) {
            }
        });
        std::thread reports([&] { link.run(); });
        theirs->settle();
        theirs->close();
        reports.join();
        closing.join();
        handled += unsigned(events.take().size());
    }
    CHECK(handled > 1500);
    for (int round = 0; round < 1500; ++round) {
        auto [ours, theirs] = PairedChannel::create();
        Recorder events;
        DesktopLink desktop(events);
        for (int i = 0; i < 8; ++i)
            ours->send(noise(7));
        std::thread closing([ours = ours] {
            Bytes unread;
            while (ours->receive(unread)) {
            }
        });
        std::thread orders([&, theirs = theirs] { desktop.run(theirs); });
        ours->settle();
        ours->close();
        orders.join();
        closing.join();
    }
}
