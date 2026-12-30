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
    int webPort = 0; // Zero disables the browser listener. Both ports follow encrypted.
    Password password;
    bool viewOnly = true, clipboard = false;
    bool encrypted = false; // Refuse viewers that cannot use TLS.
    Identity identity;      // Needed for encryption only.
};

using ClientId = std::uint64_t;
struct Events {
    virtual ~Events() = default;
    virtual void connected() {}
    virtual void disconnected() {}
    virtual void wanted() {} // A viewer needs a fresh image while capture is paused.
    virtual void log(std::string) {}
    virtual void key(ClientId, bool, std::uint32_t) {}
    virtual bool pointer(ClientId, Byte, int, int, const Display&) { return false; }
    virtual void release(ClientId) {}
    virtual void paste(std::string) {}
};
struct Stats {
    unsigned viewers{}, webViewers{}; // Browser viewers are included in the total.
    std::uint64_t bytes{}, updates{};
    bool operator==(const Stats&) const = default;
};
// Where capture sends its images: a server in this process, or a link to one.
class Screen {
  public:
    virtual ~Screen() = default;
    virtual bool running() const = 0;
    virtual unsigned viewers() const = 0;
    virtual void disconnect() = 0;
    // The owner assigns a new epoch on every topology/configuration change.
    virtual void layout(Layout, std::uint64_t epoch, bool transient = false) = 0;
    virtual void publish(std::shared_ptr<const Frame>) = 0;
    // Capture may pause once no viewer has waited for an update for this long.
    // Later requests are held until resume() confirms the image is current.
    virtual bool pause(std::chrono::milliseconds quiet) = 0;
    virtual bool waiting() const = 0; // A viewer needs an image, or none are connected.
    virtual void resume() = 0;
};
class Server final : public Screen {
    struct Impl;
    std::unique_ptr<Impl> impl;

  public:
    // A patient server lets viewers wait for a desktop once they have entered
    // the password. Its owner decides when to give up. Others refuse them.
    explicit Server(Events&, bool patient = false);
    ~Server() override;
    // The local app reserves the port before saving its profile. Queue
    // connections until layout() confirms the selection for this start.
    enum class Start { Immediate, AfterLayout };
    void start(const Settings&, Start = Start::Immediate);
    // Replaces the settings of a running server. Returns false and changes
    // nothing while a viewer is connected. Listeners stay open unless their
    // address or port differs. After an exception the old settings still
    // apply, or the server has stopped if it lost its own ports.
    bool change(const Settings&);
    void stop();
    Stats stats() const;
    void copy(std::string latin1);
    bool running() const override;
    unsigned viewers() const override;
    void disconnect() override;
    void layout(Layout, std::uint64_t epoch, bool transient = false) override;
    void publish(std::shared_ptr<const Frame>) override;
    bool pause(std::chrono::milliseconds quiet) override;
    bool waiting() const override;
    void resume() override;
};
} // namespace slate
