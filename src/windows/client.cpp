#include "client.hpp"

namespace slate::service {
bool Client::connect(HWND window, DWORD process) {
    close();
    auto end = connectPipe(pipeName);
    if (!end) return false;
    pipe = std::make_unique<Pipe>(std::move(end), 2 * 1024 * 1024, 5000);
    // Anyone can create a pipe with this name while the service is not running.
    if (!process || pipe->server() != process || !send(FromApp::Hello)) {
        close();
        return false;
    }
    reader = std::thread([this, window] {
        for (bool open = true; open;) {
            Bytes message;
            open = pipe->receive(message);
            if (!open) message.clear();
            {
                std::lock_guard lock(guard);
                messages.push_back(std::move(message));
            }
            PostMessageW(window, event, 0, 0);
        }
    });
    return true;
}
void Client::close() {
    if (pipe) pipe->close();
    if (reader.joinable()) reader.join();
    pipe.reset();
    for (auto& message : messages)
        wipe(message);
    messages.clear();
}
std::optional<Bytes> Client::next() {
    std::lock_guard lock(guard);
    if (messages.empty()) return {};
    auto message = std::move(messages.front());
    messages.pop_front();
    return message;
}
bool Client::send(FromApp kind, bool on) {
    Message m(kind);
    m.u8(on);
    return send(m);
}
bool Client::configure(const Preferences& p, bool starting) {
    Message m(FromApp::Configure);
    m.u8(starting);
    put(m, p);
    const bool sent = send(m);
    wipe(m);
    return sent;
}
bool Client::icon(Rect area) {
    Message m(FromApp::Icon);
    m.area(area);
    return send(m);
}
bool Client::copy(const std::string& text) {
    Message m(FromApp::Copy);
    put(m, text);
    return send(m);
}
bool Client::update(const Bytes& package) {
    Message m(FromApp::Update);
    m.bytes(package);
    return send(m);
}
} // namespace slate::service
