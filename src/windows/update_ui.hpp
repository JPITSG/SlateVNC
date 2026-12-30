#pragma once
#include "controls.hpp"
#include "update.hpp"
#include <future>

namespace slate::update {
// The app around the dialog. It replaces its own file, or its service does that.
class Host {
  public:
    virtual unsigned viewers() const = 0;
    virtual InstallPlan access() const = 0;
    // ERROR_IO_PENDING means that the new version will ask this one to close.
    virtual DWORD install(HWND dialog, const Bytes& package, bool reopen) = 0;

  protected:
    ~Host() = default;
};
class Dialog {
    Host& host;
    const bool& locked;
    const bool& night;
    HWND owner{}, window{};
    std::unique_ptr<Fonts> fonts;
    std::unique_ptr<Request> request;
    std::future<void> worker;
    bool automatic = true, pending = false, ready = false, newer = false, reopen = false, applying = false;
    bool blocked = false, unreadFailure = false, composing = false;
    int footer{}, actionTop{};
    Text ignored, available, heading, message, advice, caption;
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
    Dialog(Host& app, const bool& isLocked, const bool& isDark)
        : host(app), locked(isLocked), night(isDark) {}
    // Returns whether this version has just replaced another one.
    bool init(HWND parent, bool updated);
    void shutdown();
    void poll();
    void hourly();
    bool installing() const { return applying; }
    void undone(DWORD error);
    void leave(); // Closes the app, starting with this dialog.
    bool checking() const { return worker.valid(); }
    // What the title bar shows in place of the version, if anything.
    const Text& label() const { return caption; }
    HWND handle() const { return window; }
    void click();
};
} // namespace slate::update
