#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "handle.hpp"
#include "profile.hpp"
#include <map>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace slate {
using Text = std::wstring;
inline Text widen(const std::string& s) {
    return {s.begin(), s.end()};
}
bool load(Preferences&);
bool save(const Preferences&);
bool saved(); // Whether there is something to load, readable or not.
// The key that viewers recognize this PC by. Loading fails if none is usable.
bool load(Identity&);
bool save(const Identity&);
// The encryption choice, saved as soon as it changes.
bool encryption();
bool encryption(bool);
bool autoStart();
bool autoStart(bool);
bool startsAtSignIn(); // This copy or another one.
bool darkTheme();
void setDark(bool);
std::vector<std::string> addresses();
enum class DisplayQuery { Details, Capture };
std::vector<Display> displays(DisplayQuery query = DisplayQuery::Details);
bool setText(HWND, const Text&);
// Where a notification icon is visible on the taskbar, or empty.
Rect trayIconArea(HWND owner, UINT id);
std::optional<std::string> clipboardText(HWND);
// The desktop that receives keyboard and mouse input. It is a person's own, or
// a secure one that Windows shows for signing in and administrator prompts.
Text inputDesktop(); // Its name, or empty if this process may not see it.
inline bool personal(const Text& desktop) {
    return !_wcsicmp(desktop.c_str(), L"Default");
}
// Whether the session of this process is locked. Windows shows the first page of
// its lock screen on the person's own desktop.
bool sessionLocked();
// Attaches the calling thread to it. That thread must not have any windows.
class InputDesktop {
    HDESK previous = GetThreadDesktop(GetCurrentThreadId()), opened;
    Text name;

  public:
    InputDesktop();
    ~InputDesktop();
    InputDesktop(const InputDesktop&) = delete;
    InputDesktop& operator=(const InputDesktop&) = delete;
    bool current() const { return !name.empty() && name == inputDesktop(); }
    bool secure() const { return !personal(name); }
};
class Input {
    std::mutex guard;
    struct State {
        std::map<std::uint32_t, WORD> down;
        Byte buttons{};
    };
    std::map<ClientId, State> clients;

  public:
    bool pointer(ClientId, Byte, int, int, const Display&);
    // Where Windows asks for a password, characters without a key may get lost.
    void key(ClientId, bool, std::uint32_t, bool secure = false);
    // Whether this key completes Ctrl+Alt+Del, which only Windows can generate.
    bool attention(ClientId, std::uint32_t);
    void release(ClientId);
    void clear();
};
class Capture {
    Screen& server;
    Events& events;
    const bool follow; // Continue on whichever desktop receives input.
    std::uint64_t epoch{};
    std::mutex idle;
    std::condition_variable_any arrival;
    Rect quiet; // Desktop coordinates, guarded by "idle".
    Handle inputEvent{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    std::atomic<bool> listening{};
    std::jthread worker;
    void loop(std::stop_token, Layout, std::uint64_t, bool, int);

  public:
    std::atomic<int> accelerated{-1};
    Capture(Screen& server, Events& events, bool follow = false)
        : server(server), events(events), follow(follow) {}
    ~Capture();
    void wake();
    void afterInput();
    void pause();
    // Slate VNC flashes its tray icon while viewers are connected. Leave that
    // out of their updates, where it would look like activity on the desktop.
    void ignore(Rect desktop);
    void configure(const Layout&, bool hardware, int fps, bool hold = false);
};
} // namespace slate
