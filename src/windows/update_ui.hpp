#pragma once
#include "controls.hpp"
#include "update.hpp"
#include <future>

namespace slate::update {
class Dialog {
    Server& server;
    const bool& locked;
    const bool& night;
    HWND owner{}, window{};
    std::unique_ptr<Fonts> fonts;
    std::unique_ptr<Request> request;
    std::future<void> worker;
    bool automatic = true, pending = false, ready = false, newer = false, reopen = false, applying = false;
    bool blocked = false, unreadFailure = false, composing = false;
    int footer{}, actionTop{};
    Text ignored, available, heading, message, advice, caption = L"App updates";
    enum class Tone { Normal, Error, Success } tone{};
    const Theme& palette() const { return night ? dark : light; }
    bool setCaption(Text label);
    void refresh();
    void status(Text title, Text detail, Tone style = Tone::Normal);
    void fail(Problem problem);
    void inspect(bool manual);
    void cancel();
    void start(bool automaticCheck);
    void progress(int percent);
    void show();
    void action(int id);
    RECT layout();
    void present(const RECT& bounds);
    void paint(HDC dc);
    void drawButton(HDC dc, const DRAWITEMSTRUCT& item);
    static INT_PTR CALLBACK procedure(HWND, UINT, WPARAM, LPARAM);

  public:
    Dialog(Server& s, const bool& isLocked, const bool& isDark)
        : server(s), locked(isLocked), night(isDark) {}
    void init(HWND parent, bool restored);
    void shutdown();
    void poll();
    void hourly();
    bool checking() const { return worker.valid(); }
    const Text& label() const { return caption; }
    HWND handle() const { return window; }
    void click();
};
} // namespace slate::update
