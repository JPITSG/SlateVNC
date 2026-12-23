#pragma once
#include "service.hpp"
#include <deque>

namespace slate::service {
// The app's connection to the service.
class Client {
    const UINT event;
    std::unique_ptr<Pipe> pipe;
    std::thread reader;
    std::mutex guard;
    std::deque<Bytes> messages;

  public:
    // Posts "event" to the window whenever there is something to read.
    explicit Client(UINT event) : event(event) {}
    ~Client() { close(); }
    bool connect(HWND window, DWORD process); // Only to the process that runs the service.
    bool connected() const { return pipe != nullptr; }
    void close();
    // An empty message says that the service has gone.
    std::optional<Bytes> next();

    bool send(const Message& m) { return pipe && pipe->send(m); }
    bool send(FromApp kind) { return send(Message(kind)); }
    bool send(FromApp kind, bool on);
    // Someone who starts the server wants to know soon whether that fails.
    bool configure(const Preferences&, bool starting);
    bool icon(Rect area);
    bool copy(const std::string& text);
    bool update(const Bytes& package);
};
} // namespace slate::service
