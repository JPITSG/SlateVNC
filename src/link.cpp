#include "link.hpp"
#include "message.hpp"
#include <utility>

namespace slate {
namespace {
enum class ToServer : Byte { Layout, Image, Blank, Pause, Resume, Disconnect, Rows };
enum class ToDesktop : Byte { Drawn, Viewers, Wanted, Paused, Key, Pointer, Release };
enum class Shape : Byte { None, Same, New };
constexpr size_t spareTiles = 32 * 1024 * 1024;

// Store successive tile columns contiguously in the shared memory. Most
// tiles then take one copy at each end, even on a very wide display.
void columns(Rect r, const auto& copy) {
    for (int x = r.x; x < r.right();) {
        const int width = std::min(tileSize - x % tileSize, r.right() - x);
        copy(Rect{x, r.y, width, r.h});
        x += width;
    }
}
} // namespace

bool ServerLink::running() const {
    std::lock_guard lock(state);
    return open;
}
unsigned ServerLink::viewers() const {
    std::lock_guard lock(state);
    return count;
}
bool ServerLink::waiting() const {
    std::lock_guard lock(state);
    return wanted || !count;
}
void ServerLink::disconnect() {
    channel.send(Message(ToServer::Disconnect));
}
void ServerLink::resume() {
    {
        std::lock_guard lock(state);
        wanted = false;
    }
    channel.send(Message(ToServer::Resume));
}
void ServerLink::layout(Layout next, std::uint64_t id, bool transient) {
    Message m(ToServer::Layout);
    {
        std::lock_guard lock(state);
        current = std::move(next);
        epoch = id;
        const size_t needed = current.valid() ? size_t(current.bounds.w) * current.bounds.h : 0;
        std::uint64_t ticket = 0;
        if (needed && (!pixels || pixels->size < needed)) {
            pixels.reset();
            pixels = channel.share(needed, ticket);
        }
        m.u64(id);
        m.u8(transient);
        m.displays(current.displays);
        m.u64(ticket);
        m.u64(pixels ? pixels->size : 0);
    }
    reply.notify_all();
    channel.send(m);
    // Input for the previous layout has now taken effect or never will.
    std::lock_guard settled(acting);
}
void ServerLink::publish(std::shared_ptr<const Frame> frame) {
    Message m(frame ? ToServer::Image : ToServer::Blank);
    std::unique_lock lock(state);
    if (!frame) {
        damage = {};
        m.u64(epoch);
        lock.unlock();
        channel.send(m);
        return;
    }
    // Only one image can occupy the shared memory. Keep the mapping alive
    // through layout changes and leave the input thread free during copies.
    reply.wait(lock, [&] { return !open || !drawing || frame->epoch != epoch; });
    if (!open || frame->epoch != epoch || frame->layout != current) return;
    drawing = true;
    auto destination = pixels;
    m.u64(epoch);
    const auto& [x, y, shape] = frame->cursor;
    m.u32(std::uint32_t(x));
    m.u32(std::uint32_t(y));
    m.u8(unsigned(!shape ? Shape::None : shape == cursor ? Shape::Same : Shape::New));
    if (shape && shape != cursor) {
        for (int v : {shape->w, shape->h, shape->hotX, shape->hotY})
            m.u16(unsigned(v));
        for (Pixel p : shape->pixels)
            m.u32(p);
        cursor = shape;
    }
    auto parts = damage.take(*frame, frame->layout.screen(), false, false);
    lock.unlock();

    size_t used = 0;
    auto copy = [&](Message& out, Rect r) {
        for (int v : {r.x, r.y, r.w, r.h})
            out.u16(unsigned(v));
        columns(r, [&](Rect part) {
            frame->read(part, destination->data + used, false);
            used += size_t(part.w) * part.h;
        });
    };
    // Hand off large changes a few tile rows at a time. The server can
    // start composing them while we copy the rest into disjoint memory.
    for (auto& r : parts) {
        constexpr int budget = 512 * 1024;
        const int rows = std::max(1, budget / (r.w * tileSize)) * tileSize;
        while (r.h > rows) {
            Message band(ToServer::Rows);
            band.u64(frame->epoch);
            const int height = rows - r.y % tileSize;
            copy(band, {r.x, r.y, r.w, height});
            if (!channel.send(band)) return;
            r.y += height;
            r.h -= height;
        }
    }
    m.u32(unsigned(used));
    m.u16(unsigned(parts.size()));
    for (Rect r : parts)
        copy(m, r);
    channel.send(m);
}
bool ServerLink::pause(std::chrono::milliseconds idle) {
    Message m(ToServer::Pause);
    std::unique_lock lock(state);
    const auto now = Clock::now();
    if (!open || !count || now < nextQuestion) return false;
    nextQuestion = now + idle / 8;
    wanted = false; // Any request from here on may already be waiting for resume().
    const auto id = ++question;
    const auto seen = epoch;
    m.u32(id);
    m.u32(std::uint32_t(idle.count()));
    lock.unlock();
    channel.send(m);
    lock.lock();
    reply.wait(lock, [&] { return !open || answer == id || epoch != seen; });
    return open && answer == id && epoch == seen && quiet;
}
void ServerLink::run() {
    Bytes message;
    try {
        while (channel.receive(message)) {
            Reader m(message);
            handle(m);
        }
    } catch (const std::exception&) {
        // Treat anything unexpected like the end of the connection.
    }
    channel.close();
    {
        std::lock_guard lock(state);
        open = false;
        count = 0;
    }
    reply.notify_all();
    events.disconnected();
}
// The server releases every viewer it reports, and has few of them at a time.
Byte& ServerLink::ignoredButtons(ClientId id) {
    if (blocked.size() >= 64 && !blocked.count(id)) throw std::runtime_error("Too many viewers");
    return blocked[id];
}
void ServerLink::handle(Reader& m) {
    std::lock_guard input(acting);
    std::unique_lock lock(state);
    switch (ToDesktop(m.u8())) {
    case ToDesktop::Drawn:
        drawing = false;
        reply.notify_all();
        break;
    case ToDesktop::Viewers: {
        auto before = std::exchange(count, m.u32());
        const bool more = count > before;
        lock.unlock();
        more ? events.connected() : events.disconnected();
        break;
    }
    case ToDesktop::Wanted:
        wanted = true;
        lock.unlock();
        events.wanted();
        break;
    case ToDesktop::Paused:
        answer = m.u32();
        quiet = m.flag();
        reply.notify_all();
        break;
    case ToDesktop::Key: {
        const auto id = m.u64(), seen = m.u64();
        const bool down = m.flag(), current = seen == epoch;
        const auto symbol = m.u32();
        lock.unlock();
        ignoredButtons(id);
        if (current) events.key(id, down, symbol);
        break;
    }
    case ToDesktop::Pointer: {
        const auto id = m.u64(), seen = m.u64();
        const auto buttons = m.u8();
        const int x = int(m.u32()), y = int(m.u32());
        auto* display = seen == epoch ? current.displayAt(x, y) : nullptr;
        const auto target = display ? *display : Display{};
        lock.unlock();
        // As in the server, a refused drag must not start a new click later.
        auto& ignored = ignoredButtons(id);
        ignored &= buttons;
        if (target.bounds.empty() || !events.pointer(id, Byte(buttons & ~ignored), x, y, target)) {
            ignored = buttons;
            events.release(id);
        }
        break;
    }
    case ToDesktop::Release: {
        const auto id = m.u64();
        lock.unlock();
        blocked.erase(id);
        events.release(id);
        break;
    }
    default:
        throw std::runtime_error("Unknown message");
    }
}

void DesktopLink::send(const Message& m) {
    std::shared_ptr<Channel> target;
    {
        std::lock_guard lock(guard);
        target = channel;
    }
    if (target) target->send(m);
}
void DesktopLink::count() {
    std::lock_guard lock(counting); // The last count to leave must be the latest.
    Message m(ToDesktop::Viewers);
    m.u32(server.viewers());
    send(m);
}
void DesktopLink::wanted() {
    send(Message(ToDesktop::Wanted));
}
void DesktopLink::key(ClientId id, bool down, std::uint32_t symbol) {
    Message m(ToDesktop::Key);
    m.u64(id);
    m.u64(shown);
    m.u8(down);
    m.u32(symbol);
    send(m);
}
bool DesktopLink::pointer(ClientId id, Byte buttons, int x, int y, const Display&) {
    Message m(ToDesktop::Pointer);
    m.u64(id);
    m.u64(shown);
    m.u8(buttons);
    m.u32(std::uint32_t(x));
    m.u32(std::uint32_t(y));
    send(m);
    return true; // The desktop's side ends a drag that Windows refuses.
}
void DesktopLink::release(ClientId id) {
    Message m(ToDesktop::Release);
    m.u64(id);
    send(m);
}
void DesktopLink::run(std::shared_ptr<Channel> desktop) {
    {
        std::lock_guard lock(guard);
        channel = desktop;
    }
    count();
    Bytes message;
    try {
        while (desktop->receive(message)) {
            Reader m(message);
            handle(*desktop, m);
        }
    } catch (const std::exception&) {
        // Treat anything unexpected like the end of the connection.
    }
    desktop->close();
    {
        std::lock_guard lock(guard);
        channel.reset();
    }
    show({}, true);
    pixels.reset();
    cursor.reset();
}
// Starts from an empty image. Viewers cannot send input until they get the next one.
void DesktopLink::show(Layout next, bool transient) {
    layout = std::move(next);
    available = layout.valid();
    canvas.reset();
    staged = 0;
    server.layout(layout, ++epoch, transient);
    // ServerLink has already narrowed the changes. A full refresh or
    // coarser rectangle is safe too, since every pixel in it is supplied.
    if (layout.valid())
        canvas = std::make_unique<Composer>(layout, epoch, server.viewers() ? 0 : spareTiles,
                                            Composer::Input::Changes);
}
void DesktopLink::readPixels(Reader& m) {
    Rect r;
    for (int* v : {&r.x, &r.y, &r.w, &r.h})
        *v = int(m.u16());
    if (r.empty() || size_t(r.w) * r.h > pixels->size - staged)
        throw std::runtime_error("Invalid image size");
    columns(r, [&](Rect part) {
        canvas->blit(part, pixels->data + staged, part.w * int(sizeof(Pixel)));
        staged += size_t(part.w) * part.h;
    });
}
void DesktopLink::handle(Channel& desktop, Reader& m) {
    switch (ToServer(m.u8())) {
    case ToServer::Layout: {
        const auto id = m.u64();
        const bool transient = m.flag();
        Layout next;
        next.displays = m.displays();
        for (auto& d : next.displays)
            next.bounds = unite(next.bounds, d.bounds);
        const auto ticket = m.u64(), size = m.u64();
        if (ticket) pixels = desktop.open(ticket, size_t(size));
        show(std::move(next), transient);
        shown = id; // No viewer can act on the new layout before its first image.
        break;
    }
    case ToServer::Rows:
        // Never publish or acknowledge a partial image. A layout change or
        // broken link discards the whole canvas, including any staged rows.
        if (m.u64() == shown && canvas && pixels) readPixels(m);
        break;
    case ToServer::Image: {
        const bool current = m.u64() == shown && canvas && pixels;
        const int x = int(m.u32()), y = int(m.u32());
        const auto shape = Shape(m.u8());
        if (shape == Shape::New) {
            auto next = std::make_shared<CursorShape>();
            for (int* v : {&next->w, &next->h, &next->hotX, &next->hotY})
                *v = int(m.u16());
            if (next->w > 256 || next->h > 256) throw std::runtime_error("Pointer too large");
            next->pixels.resize(size_t(next->w) * next->h);
            for (Pixel& p : next->pixels)
                p = m.u32();
            cursor = std::move(next);
        }
        if (current) {
            if (m.u32() != staged) throw std::runtime_error("Incomplete image");
            for (unsigned n = m.u16(); n--;)
                readPixels(m);
            staged = 0;
        }
        send(Message(ToDesktop::Drawn));
        if (!current) break;
        Cursor position;
        if (shape != Shape::None) position = {x, y, cursor};
        if (auto frame = canvas->publish(std::move(position))) server.publish(std::move(frame));
        break;
    }
    case ToServer::Blank:
        if (m.u64() == shown) show(std::move(layout), true);
        break;
    case ToServer::Pause: {
        Message answer(ToDesktop::Paused);
        answer.u32(m.u32());
        answer.u8(server.pause(std::chrono::milliseconds(m.u32())));
        send(answer);
        break;
    }
    case ToServer::Resume:
        server.resume();
        break;
    case ToServer::Disconnect:
        server.disconnect();
        break;
    default:
        throw std::runtime_error("Unknown message");
    }
}
} // namespace slate
