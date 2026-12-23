#pragma once
#include "server.hpp"
#include <condition_variable>
#include <map>
#include <mutex>

// The desktop and the server can run in separate processes, so nothing that
// listens on the network needs access to the screen, the keyboard or the mouse.
namespace slate {
class Reader;
struct Message;
// Pixels that one end of a channel writes and the other end reads.
struct Memory {
    Pixel* data{};
    size_t size{};
    virtual ~Memory() = default;
};
// Whole messages between two processes, or two threads in a test.
class Channel {
  public:
    virtual ~Channel() = default;
    // Any thread may send. These return false once either end has closed.
    virtual bool send(View message) = 0;
    virtual bool receive(Bytes& message) = 0;
    virtual void close() = 0;
    // The ticket lets the other end open the same pixels.
    virtual std::unique_ptr<Memory> share(size_t pixels, std::uint64_t& ticket) = 0;
    virtual std::unique_ptr<Memory> open(std::uint64_t ticket, size_t pixels) = 0;
};

// A server in another process, as capture sees it.
class ServerLink final : public Screen {
    using Clock = std::chrono::steady_clock;
    Channel& channel;
    Events& events;
    std::mutex acting; // Held while input takes effect. Lock it before "state".
    mutable std::mutex state;
    std::condition_variable reply;
    Layout current;
    std::uint64_t epoch{};
    std::shared_ptr<Memory> pixels;
    Damage damage;
    std::shared_ptr<const CursorShape> cursor; // The last one sent.
    std::map<ClientId, Byte> blocked;          // Buttons to ignore until they are released.
    unsigned count{}, question{}, answer{};
    Clock::time_point nextQuestion{};
    bool open = true, drawing = false, wanted = false, quiet = false;
    void handle(Reader&);
    Byte& ignoredButtons(ClientId);

  public:
    ServerLink(Channel& c, Events& e) : channel(c), events(e) {}
    void run(); // Handles what the server reports until the channel closes.
    bool running() const override;
    unsigned viewers() const override;
    void disconnect() override;
    void layout(Layout, std::uint64_t epoch, bool transient = false) override;
    void publish(std::shared_ptr<const Frame>) override;
    bool pause(std::chrono::milliseconds quiet) override;
    bool waiting() const override;
    void resume() override;
};

// Runs a server for a desktop in another process.
class DesktopLink final : public Events {
    Events& owner; // Receives log lines and pasted text.
    std::mutex guard, counting;
    std::shared_ptr<Channel> channel;
    std::atomic<std::uint64_t> shown{}; // The desktop's own epoch for the current layout.
    std::atomic<bool> available{};
    std::uint64_t epoch{};
    Layout layout;
    std::unique_ptr<Composer> canvas;
    std::unique_ptr<Memory> pixels;
    size_t staged = 0; // Pixels copied so far for the next image.
    std::shared_ptr<const CursorShape> cursor;
    void readPixels(Reader&);
    void handle(Channel&, Reader&);
    void send(const Message&);
    void show(Layout, bool transient);
    void count();
    void connected() override { count(); }
    void disconnected() override { count(); }
    void wanted() override;
    void log(std::string text) override { owner.log(std::move(text)); }
    void key(ClientId, bool, std::uint32_t) override;
    bool pointer(ClientId, Byte, int, int, const Display&) override;
    void release(ClientId) override;
    void paste(std::string text) override { owner.paste(std::move(text)); }

  public:
    Server server{*this, true};
    explicit DesktopLink(Events& e) : owner(e) {}
    // Serves this desktop until its channel closes. Viewers stay connected, so
    // another one can take over, for instance after someone signs in.
    void run(std::shared_ptr<Channel>);
    bool visible() const { return available; } // Whether a desktop is shown at the moment.
};
} // namespace slate
