#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "server.hpp"
#include <map>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace slate {
using Text = std::wstring;
inline Text widen(const std::string& s) {
    return {s.begin(), s.end()};
}
struct Preferences {
    Settings settings;
    Selection selected;
    bool acceleration = true;
    int fps = 60;
};
bool load(Preferences&);
bool save(const Preferences&);
bool autoStart();
bool autoStart(bool);
bool darkTheme();
void setDark(bool);
std::vector<std::string> addresses();
enum class DisplayQuery { Details, Capture };
std::vector<Display> displays(DisplayQuery query = DisplayQuery::Details);
bool setText(HWND, const Text&);
std::optional<std::string> clipboardText(HWND);
class Input {
    std::mutex guard;
    struct State {
        std::map<std::uint32_t, WORD> down;
        Byte buttons{};
    };
    std::map<ClientId, State> clients;

  public:
    void pointer(ClientId, Byte, int, int);
    void key(ClientId, bool, std::uint32_t);
    void release(ClientId);
    void clear();
};
class Capture {
    Server& server;
    Events& events;
    std::uint64_t epoch{};
    std::mutex idle;
    std::condition_variable_any arrival;
    std::jthread worker;
    void loop(std::stop_token, Layout, std::uint64_t, bool, int);

  public:
    std::atomic<int> accelerated{-1};
    Capture(Server& server, Events& events) : server(server), events(events) {}
    ~Capture();
    void wake();
    void pause();
    void configure(const Layout&, bool hardware, int fps);
};
} // namespace slate
