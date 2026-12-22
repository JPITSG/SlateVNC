#pragma once
#include "auth.hpp"
#include "tls.hpp"
#include <atomic>
#include <chrono>
#include <functional>
#include <optional>
#include <stdexcept>

namespace slate {
struct BindError : std::runtime_error {
    using std::runtime_error::runtime_error;
};
struct Settings {
    std::string address = "127.0.0.1";
    int port = 5900;
    Password password;
    bool viewOnly = true, clipboard = false;
    bool encrypted = false; // Refuse viewers that cannot use TLS.
    Identity identity;      // Needed for encryption only.
};

using ClientId = std::uint64_t;
struct Events {
    virtual ~Events() = default;
    virtual void connected() {}
    virtual void wanted() {} // A viewer needs a fresh image while capture is paused.
    virtual void log(std::string) {}
    virtual void key(ClientId, bool, std::uint32_t) {}
    virtual bool pointer(ClientId, Byte, int, int, const Display&) { return false; }
    virtual void release(ClientId) {}
    virtual void paste(std::string) {}
};
struct Stats {
    unsigned viewers{};
    std::uint64_t bytes{}, updates{};
};
class Server {
    struct Impl;
    std::unique_ptr<Impl> impl;

  public:
    explicit Server(Events&);
    ~Server();
    void start(const Settings&);
    void stop();
    void disconnect();
    bool running() const;
    Stats stats() const;
    // The owner assigns a new epoch on every topology/configuration change.
    void layout(Layout, std::uint64_t epoch, bool transient = false);
    void publish(std::shared_ptr<const Frame>);
    // Capture may pause once no viewer has waited for an update for this long.
    // Later requests are held until resume() confirms the image is current.
    bool pause(std::chrono::milliseconds quiet);
    bool waiting() const; // A viewer needs an image, or none are connected.
    void resume();
    void copy(std::string latin1);
};
} // namespace slate
