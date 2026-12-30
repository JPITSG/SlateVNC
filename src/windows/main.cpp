#include "client.hpp"
#include "install.hpp"
#include "setup.hpp"
#include "update_ui.hpp"
#include <objidl.h>
#include <gdiplus.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>
#include <wtsapi32.h>
#include <deque>
#include <stdexcept>

namespace slate {
namespace {
constexpr wchar_t windowClass[] = L"SlateVNC.Main";
constexpr UINT trayEvent = WM_APP + 10, pendingEvent = WM_APP + 11, serviceEvent = WM_APP + 12,
               approvalEvent = WM_APP + 13, leaveEvent = WM_APP + 14;
constexpr UINT_PTR passwordTimer = 5;
enum Action {
    Idle,
    AppUpdates,
    Identify,
    ThemeButton,
    RefreshButton,
    HelpButton,
    MinButton,
    MaxButton,
    CloseButton,
    ScrollUp,
    ScrollDown,
    Forget,
    Address,
    Port,
    Pass,
    WebPort,
    RevealPassword,
    Addresses,
    Encryption,
    Browser,
    CopyUrl,
    Apply,
    ViewOnly,
    Clipboard,
    GPU,
    Startup,
    SignIn,
    Fps,
    CopyLog,
    ClearLog,
    Disconnect,
    Toggle,
    Share = 100
};
struct Hit {
    Rect area;
    int id;
};
Text dimensions(Rect r) {
    return std::to_wstring(r.w) + L" × " + std::to_wstring(r.h);
}
Text field(HWND h) {
    wchar_t text[128]{};
    GetWindowTextW(h, text, 128);
    return text;
}
int fitDpi(int dpi, RECT work) {
    return std::min({dpi, int(work.right - work.left) * 96 / 940, int(work.bottom - work.top) * 96 / 600});
}
void drawNumber(HDC dc, RECT r, const Text& number) {
    namespace G = Gdiplus;
    G::FontFamily face(L"Segoe UI Semibold");
    const bool semibold = face.GetLastStatus() == G::Ok;
    const auto* family = semibold ? &face : G::FontFamily::GenericSansSerif();
    const auto style = semibold ? G::FontStyleRegular : G::FontStyleBold;
    G::GraphicsPath path;
    G::RectF ink{};
    // Center the entire visible outline, excluding the font's side bearings and line spacing.
    if (family &&
        path.AddString(number.c_str(), -1, family, style, r.bottom * 0.5f, G::PointF{},
                       G::StringFormat::GenericTypographic()) == G::Ok &&
        path.Flatten(nullptr, 0.05f) == G::Ok && path.GetBounds(&ink) == G::Ok && ink.Width > 0 &&
        ink.Height > 0) {
        G::Graphics g(dc);
        g.SetSmoothingMode(G::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(G::PixelOffsetModeHalf);
        g.TranslateTransform((r.right - ink.Width) / 2 - ink.X, (r.bottom - ink.Height) / 2 - ink.Y);
        G::SolidBrush brush(G::Color::White);
        if (g.FillPath(&brush, &path) == G::Ok) return;
    }
    // Keep Identify usable even if the system font has no outline.
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, light.base);
    HFONT font = CreateFontW(-r.bottom / 2, 0, 0, 0, 600, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                             CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI Semibold");
    auto old = SelectObject(dc, font);
    DrawTextW(dc, number.c_str(), -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, old);
    DeleteObject(font);
}
LRESULT CALLBACK badge(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_TIMER) {
        DestroyWindow(h);
        return 0;
    }
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        RECT r{};
        GetClientRect(h, &r);
        compose(h, r.right, r.bottom, [&](HDC dc) {
            SetDCBrushColor(dc, light.button);
            FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
            drawNumber(dc, r, field(h));
        });
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
void identify(const std::vector<Display>& monitors, int size) {
    WNDCLASSW cls{};
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpfnWndProc = badge;
    cls.lpszClassName = L"SlateVNC.Display";
    RegisterClassW(&cls);
    for (int i = 0; i < int(monitors.size()); ++i) {
        auto r = monitors[i].bounds;
        int n = std::min({size, r.w, r.h});
        HWND h =
            CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT,
                            cls.lpszClassName, std::to_wstring(i + 1).c_str(), WS_POPUP, r.x + (r.w - n) / 2,
                            r.y + (r.h - n) / 2, n, n, nullptr, nullptr, cls.hInstance, nullptr);
        if (h) {
            SetWindowRgn(h, CreateRoundRectRgn(0, 0, n + 1, n + 1, n / 4, n / 4), FALSE);
            reveal(h, SW_SHOWNOACTIVATE, [h] { UpdateWindow(h); });
            SetTimer(h, 1, 2200, nullptr);
        }
    }
}
Text timestamp(const SYSTEMTIME& t) {
    wchar_t text[32]{};
    swprintf(text, 32, L"%04d-%02d-%02d %02d:%02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
             t.wSecond);
    return text;
}
// The service captures whatever this PC's own displays show.
bool atConsole() {
    DWORD session{};
    return ProcessIdToSessionId(GetCurrentProcessId(), &session) && session == WTSGetActiveConsoleSessionId();
}
struct UiEvent {
    bool paste;
    std::string text;
};
// How this copy of the app came to run.
struct Launch {
    bool atLogon, restored, updated;
    // The window of the version it replaces.
    bool visible = false, focused = false;
    WINDOWPLACEMENT place{};
};
using service::Phase;
struct App final : Events, update::Host {
    Launch launch;
    explicit App(Launch l) : launch(l) {}
    HWND hwnd{}, edits[4]{};
    HBRUSH fieldBrush{};
    HICON normal{}, live{}, orange{};
    Fonts fonts;
    Input input;
    Server server{*this};
    Capture capture{server, *this};
    Preferences prefs;
    std::vector<Display> active;
    Layout selected;
    std::vector<Hit> hits;
    std::mutex pendingLock;
    std::deque<UiEvent> pending;
    std::deque<std::pair<Text, Text>> history;
    int hot{}, pressed{}, focus{}, blamed{}, firstRow{}, maxRows = 3, logOffset = 0, logRows = 1;
    int width = 1080, height = 724;
    bool night = false, startup = false, trayAdded = false, blink = false, locked = false, failed = false;
    bool changes = false, initialized = false, settingFields = false, hideWhenTrayReady = false;
    bool passwordVisible = false, checkForUpdates = false;
    update::Dialog updates{*this, locked, night};
    // With access at the sign-in screen, a Windows service serves viewers and
    // the app only controls it.
    bool managed = false, controller = false, keyed = false;
    bool introduced = false, stopped = false; // The service does not run at all.
    bool starting = false;                    // Someone here waits for the result.
    std::optional<bool> switching;            // The same for turning access at the sign-in screen on or off.
    bool replaced = false;
    unsigned missed{};
    service::Client client{serviceEvent};
    service::State remote;
    std::future<void> approval;
    Rect iconArea;
    UINT taskbarCreated{};
    unsigned ticks{}, retries{};
    Stats stats{}, previous{};
    ULONGLONG browserStopped{};
    ULONGLONG sampled{}, measured{}; // When these two were current.
    Text hint, rate;
    const Theme& palette() const { return night ? dark : light; }
    Phase phase() const {
        if (managed) return client.connected() ? remote.phase : Phase::Stopped;
        return server.running() ? Phase::Listening : retries ? Phase::Waiting : Phase::Stopped;
    }
    bool running() const { return phase() == Phase::Listening; }
    bool serverEnabled() const { return phase() != Phase::Stopped; }
    // Another account may have set up the service.
    bool mayChange() const { return !managed || (client.connected() && controller); }
    // Viewers rely on the settings, so these can only change while nobody is connected.
    bool editable() const { return mayChange() && (!serverEnabled() || (running() && !stats.viewers)); }
    // Whether the fields hold something that the running server does not use yet.
    bool unapplied() const {
        const auto& s = prefs.settings;
        return running() &&
               (field(edits[0]) != widen(s.address) || field(edits[1]) != std::to_wstring(s.port) ||
                (s.webPort && field(edits[3]) != std::to_wstring(s.webPort)) ||
                GetWindowTextLengthW(edits[2]));
    }
    // Whether viewers can see the desktop at the moment.
    bool sharing() const { return managed ? remote.view.available : !locked && selected.valid(); }
    unsigned viewers() const override { return managed ? remote.stats.viewers : server.stats().viewers; }
    void redraw() { InvalidateRect(hwnd, nullptr, FALSE); }
    int px(int v) const { return fonts.px(v); }
    int dip(int v) const { return fonts.dip(v); }
    void queue(bool paste, std::string text) {
        std::lock_guard lock(pendingLock);
        if (paste) std::erase_if(pending, [](auto& e) { return e.paste; });
        if (pending.size() < 128) {
            pending.push_back({paste, std::move(text)});
            PostMessageW(hwnd, pendingEvent, 0, 0);
        }
    }
    void connected() override { capture.wake(); }
    void wanted() override { capture.wake(); }
    void log(std::string text) override { queue(false, std::move(text)); }
    void paste(std::string text) override { queue(true, std::move(text)); }
    bool pointer(ClientId id, Byte b, int x, int y, const Display& target) override {
        if (!input.pointer(id, b, x, y, target)) return false;
        capture.afterInput();
        return true;
    }
    void key(ClientId id, bool down, std::uint32_t sym) override {
        input.key(id, down, sym);
        if (down) capture.afterInput();
    }
    void release(ClientId id) override { input.release(id); }
    void record(const Text& message) {
        SYSTEMTIME now{};
        GetLocalTime(&now);
        record(now, message);
    }
    void record(const SYSTEMTIME& time, const Text& message) {
        history.emplace_back(timestamp(time), message);
        if (history.size() > 256) history.pop_front();
        logOffset = 0;
        redraw();
    }
    void drain() {
        std::deque<UiEvent> items;
        {
            std::lock_guard lock(pendingLock);
            items.swap(pending);
        }
        for (auto& item : items) {
            if (item.paste)
                pasted(item.text);
            else
                record(widen(item.text));
        }
        updateStats();
    }
    void pasted(const std::string& text) {
        if (!running() || locked || prefs.settings.viewOnly || !prefs.settings.clipboard) return;
        Text value;
        for (unsigned char c : text) {
            if (c == '\n') value += L'\r';
            if (c) value += wchar_t(c);
        }
        setText(hwnd, value);
    }
    void message(const Text& text, bool error = false) {
        hint = text;
        failed = error;
        blamed = hot;
        if (!text.empty()) record(text);
        redraw();
    }
    // Lets the footer show the current state again.
    void quiet() {
        hint.clear();
        failed = false;
    }
    void cancelRetry() {
        KillTimer(hwnd, 3);
        retries = 0;
    }
    void changed() {
        changes = true;
        quiet();
        redraw();
    }
    Text endpoint() const { return slate::endpoint(prefs.settings); }
    Text status() const {
        if (managed && !client.connected()) return stopped ? L"Service stopped" : L"Connecting";
        switch (phase()) {
        case Phase::Stopped:
            return L"Stopped";
        case Phase::Starting:
            return L"Starting";
        case Phase::Waiting:
            return L"Waiting for network";
        case Phase::Listening:
            break;
        }
        if (!sharing()) return L"Suspended";
        if (!stats.viewers) return L"Listening";
        return std::to_wstring(stats.viewers) + (stats.viewers == 1 ? L" viewer" : L" viewers");
    }

    void notification(bool remove = false) {
        NOTIFYICONDATAW n{};
        n.cbSize = sizeof(n);
        n.hWnd = hwnd;
        n.uID = 1;
        n.uCallbackMessage = trayEvent;
        n.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
        const auto color = trayColor(stats, blink);
        n.hIcon = color == TrayColor::Orange && orange ? orange : color != TrayColor::Normal ? live : normal;
        auto tip = L"Slate VNC · " + status() + (running() ? L" · " + endpoint() : L"") +
                   (running() && prefs.settings.encrypted ? L" · Encrypted" : L"");
        if (stats.webViewers) tip += L" · Browser " + std::to_wstring(stats.webViewers);
        lstrcpynW(n.szTip, tip.c_str(), 128);
        if (remove) {
            Shell_NotifyIconW(NIM_DELETE, &n);
            trayAdded = false;
            return;
        }
        const Rect area = stats.viewers ? trayIconArea(hwnd, n.uID) : Rect{};
        capture.ignore(area);
        if (iconArea != area) client.icon(iconArea = area);
        // Explorer can lose the icon or still have it after a taskbar reset.
        trayAdded = Shell_NotifyIconW(trayAdded ? NIM_MODIFY : NIM_ADD, &n) ||
                    Shell_NotifyIconW(trayAdded ? NIM_ADD : NIM_MODIFY, &n);
        if (trayAdded && hideWhenTrayReady) {
            hideWhenTrayReady = false;
            if (IsIconic(hwnd)) ShowWindow(hwnd, SW_HIDE);
        } else if (!trayAdded && initialized && !IsWindowVisible(hwnd) && !signingIn()) {
            ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
            hideWhenTrayReady = true;
        }
    }
    // The service starts the app before Windows shows the taskbar.
    bool signingIn() const { return managed && launch.atLogon && ticks < 120; }
    void hideToTray() {
        maskPassword();
        // Verify the icon before taking away the taskbar button.
        notification();
        ShowWindow(hwnd, trayAdded ? SW_HIDE : SW_MINIMIZE);
        hideWhenTrayReady = !trayAdded;
    }
    void updateStats() {
        if (!managed) sampled = GetTickCount64();
        auto now = managed ? remote.stats : server.stats();
        if (now.viewers) maskPassword();
        if (stats.viewers != now.viewers || stats.webViewers != now.webViewers) {
            const bool turn = !stats.viewers != !now.viewers;
            stats = now;
            if (turn) editState();
            blink = stats.viewers != 0;
            notification();
            redraw();
        } else
            stats = now;
    }
    void tick() {
        ++ticks;
        updateStats();
        if (stats.viewers) {
            blink = !blink;
            notification();
        } else if (!trayAdded)
            notification();
        if (!(ticks % 2)) {
            if (stats.viewers) {
                wchar_t txt[100]{};
                const double seconds = std::max(500.0, double(sampled - measured)) / 1000;
                auto diff = double(stats.bytes - std::min(previous.bytes, stats.bytes)) / seconds;
                auto frames =
                    std::lround(double(stats.updates - std::min(previous.updates, stats.updates)) / seconds);
                // Repainting this text can be the only update. Counting it would
                // change the text again every second on a still desktop.
                auto count = frames > 1 ? std::to_wstring(frames) + L" updates/s" : Text(L"≤1 update/s");
                swprintf(txt, 100, L"%ls  ·  %.2f MB/s", count.c_str(), diff / 1e6);
                if (rate != txt) {
                    rate = txt;
                    redraw();
                }
            } else if (!rate.empty()) {
                rate.clear();
                redraw();
            }
            previous = stats;
            measured = sampled;
        }
        if (!(ticks % 6)) scan(false);
#ifndef SLATE_UI_TEST
        if (managed ? !client.connected() : !(ticks % 6)) followService();
#endif
    }
    void show() {
        reveal(hwnd, IsIconic(hwnd) ? SW_RESTORE : SW_SHOW, [&] { present(); });
        SetForegroundWindow(hwnd);
    }
    void trayMenu() {
        HMENU m = CreatePopupMenu();
        AppendMenuW(m, MF_STRING, 1, L"Open Slate VNC");
        SetMenuDefaultItem(m, 1, FALSE);
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING | (mayToggle() ? 0 : MF_GRAYED), 2,
                    serverEnabled() ? L"Stop server" : L"Start server");
        AppendMenuW(m, MF_STRING | (stats.viewers ? 0 : MF_GRAYED), 3, L"Disconnect all viewers");
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, 4, L"Exit");
        POINT pt;
        GetCursorPos(&pt);
        SetForegroundWindow(hwnd);
        int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
        DestroyMenu(m);
        PostMessageW(hwnd, WM_NULL, 0, 0);
        if (cmd == 1) show();
        if (cmd == 2) {
            bool starting = !serverEnabled();
            action(Toggle);
            if (starting && !serverEnabled()) show();
        }
        if (cmd == 3) action(Disconnect);
        if (cmd == 4) {
            client.send(service::FromApp::Exit);
            DestroyWindow(hwnd);
        }
    }

    void theme() {
        BOOL enabled = night;
        if (FAILED(DwmSetWindowAttribute(hwnd, 20, &enabled, sizeof(enabled))))
            DwmSetWindowAttribute(hwnd, 19, &enabled, sizeof(enabled));
        Color border = palette().edge;
        DwmSetWindowAttribute(hwnd, 34, &border, sizeof(border));
        if (fieldBrush) DeleteObject(fieldBrush);
        fieldBrush = CreateSolidBrush(palette().base);
        present();
    }
    void scaling(int dpi) {
        fonts.reset(dpi);
        for (auto h : edits)
            SendMessageW(h, WM_SETFONT, (WPARAM)fonts.font[Field], FALSE);
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    }
    void editState() {
        for (auto h : edits)
            SendMessageW(h, EM_SETREADONLY, !editable(), 0);
    }
    void activateLayout() {
        selected = selectDisplays(active, prefs.selected);
        if (server.running()) {
            capture.configure(locked ? Layout{} : selected, prefs.acceleration, prefs.fps, passwordVisible);
            input.clear();
        }
        notification();
        redraw();
    }
    void maskPassword() {
        if (!passwordVisible) return;
        passwordVisible = false;
        KillTimer(hwnd, passwordTimer);
        ShowWindow(edits[2], SW_SHOWNA);
        // A viewer may have authenticated while the preview was open.
        // Repaint the masked field before allowing the first capture.
        RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
        if (running()) {
            GdiFlush();
            DwmFlush();
        }
        client.send(service::FromApp::Hold, false);
        if (server.running()) activateLayout();
    }
    void togglePassword() {
        if (passwordVisible) return maskPassword();
        if (locked || !mayChange() || (!GetWindowTextLengthW(edits[2]) && !prefs.settings.password.valid()))
            return;
        if (viewers() || !SetTimer(hwnd, passwordTimer, 10000, nullptr)) return;
        passwordVisible = true;
        client.send(service::FromApp::Hold, true);
        if (server.running()) activateLayout();
        ShowWindow(edits[2], SW_HIDE);
        redraw();
    }
    void drawPassword(Draw& g, Rect r) {
        // Never put a saved secret in the editable text, selection or undo buffer.
        wchar_t value[65]{};
        int length = GetWindowTextW(edits[2], value, 65);
        if (!length && prefs.settings.password.valid())
            for (auto c : prefs.settings.password.value)
                value[length++] = wchar_t(c);
        RECT area{px(r.x + 10), px(r.y), px(r.right() - 35), px(r.bottom())};
        SelectObject(g.dc, fonts.font[Mono]);
        SetTextColor(g.dc, g.t.text);
        DrawTextW(g.dc, value, length, &area, DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SecureZeroMemory(value, sizeof(value));
    }
    void scan(bool force) {
#ifdef SLATE_UI_TEST
        auto fresh = active;
#else
        // In a remote session, choose among the displays that the service sees.
        const bool elsewhere = managed && !remote.view.displays.empty() && !atConsole();
        auto fresh = elsewhere ? remote.view.displays : displays();
#endif
        bool difference = active != fresh;
        if (!force && !difference) return;
        active = std::move(fresh);
        if (difference) {
            if (pressed >= Share) pressed = 0;
            if (focus >= Share) focus = 0;
        }
        firstRow = 0;
        if (difference || !server.running()) activateLayout();
        if (difference)
            record(selected.valid() ? L"Display layout changed. Shared view is " + dimensions(selected.bounds)
                                    : L"Waiting for a selected display");
        else if (force)
            record(L"Display list refreshed");
    }
    void init() {
        for (int i = 0; i < 4; ++i) {
            DWORD style = WS_VISIBLE | WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL | (i == 2 ? ES_PASSWORD : 0) |
                          (i == 1 || i == 3 ? ES_NUMBER : 0);
            edits[i] = CreateWindowExW(0, L"EDIT", L"", style, 0, 0, 1, 1, hwnd,
                                       (HMENU)(INT_PTR)(Address + i), GetModuleHandleW(nullptr), nullptr);
            SendMessageW(edits[i], EM_SETLIMITTEXT, i == 0 ? 45 : i == 2 ? 64 : 5, 0);
        }
        normal = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101), IMAGE_ICON, 0, 0,
                                   LR_DEFAULTSIZE);
        live = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(102), IMAGE_ICON, 0, 0,
                                 LR_DEFAULTSIZE);
        orange = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(103), IMAGE_ICON, 0, 0,
                                   LR_DEFAULTSIZE);
        taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)normal);
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)normal);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        scaling(fitDpi(dpiFor(hwnd), mi.rcWork));
#ifdef SLATE_UI_TEST
        bool loaded = false;
        active = {{L"one", L"Studio Display", L"1", {0, 0, 2560, 1440}, true},
                  {L"two", L"Wide Display", L"2", {2560, 0, 1920, 1080}, false},
                  { L"three",
                    L"Portrait Display",
                    L"3",
                    {-1080, -240, 1080, 1920},
                    false }};
        prefs.selected.insert(L"two");
        night = wcsstr(GetCommandLineW(), L"--dark") != nullptr;
#else
        night = darkTheme();
        startup = autoStart();
        bool loaded = load(prefs);
        prefs.settings.encrypted = encryption();
        active = displays();
#endif
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (!loaded)
            for (auto& d : active)
                if (d.primary && !d.id.empty()) prefs.selected.insert(d.id);
        SetWindowTextW(edits[0], widen(prefs.settings.address).c_str());
        SetWindowTextW(edits[1], std::to_wstring(prefs.settings.port).c_str());
        SetWindowTextW(edits[3],
                       std::to_wstring(prefs.settings.webPort ? prefs.settings.webPort : 5800).c_str());
        theme();
        activateLayout();
        record(L"Slate VNC " SLATE_VERSION L"  ·  " + std::to_wstring(active.size()) +
               (active.size() == 1 ? L" display detected" : L" displays detected"));
        if (selected.valid())
            record(L"Shared view  ·  " + dimensions(selected.bounds) + L"  ·  Lossless color");
        initialized = true;
        WTSRegisterSessionNotification(hwnd, NOTIFY_FOR_THIS_SESSION);
        AddClipboardFormatListener(hwnd);
        SetTimer(hwnd, 1, 500, nullptr);
        checkForUpdates = !updates.init(hwnd, launch.updated) && !launch.restored;
#ifdef SLATE_UI_TEST
        show();
#else
        followService();
        if (!managed) {
            if (loaded && prefs.serverEnabled && (!launch.atLogon || startup)) start(true);
            checkNow();
        }
        if (launch.visible)
            restoreWindow();
        else if (!trayAdded && !signingIn())
            show();
#endif
        SetTimer(hwnd, 4, 60 * 60 * 1000, nullptr);
    }
    void restoreWindow() {
        const UINT state = launch.place.showCmd;
        launch.place.showCmd = SW_HIDE;
        SetWindowPlacement(hwnd, &launch.place);
        if (state == SW_SHOWMINIMIZED) {
            ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
            return;
        }
        reveal(hwnd,
               state == SW_SHOWMAXIMIZED ? SW_SHOWMAXIMIZED
               : launch.focused          ? SW_SHOW
                                         : SW_SHOWNOACTIVATE,
               [&] { present(); });
        if (launch.focused) SetForegroundWindow(hwnd);
    }
    void checkNow() {
        if (std::exchange(checkForUpdates, false)) updates.hourly();
    }

    void shutdown() {
        initialized = false;
        KillTimer(hwnd, 1);
        KillTimer(hwnd, 4);
        KillTimer(hwnd, 2);
        cancelRetry();
        WTSUnRegisterSessionNotification(hwnd);
        RemoveClipboardFormatListener(hwnd);
        // Exiting tears down the listener without changing the saved Start/Stop choice.
        client.close();
        server.stop();
        capture.configure({}, false, 60);
        updates.shutdown();
        notification(true);
        if (normal) DestroyIcon(normal);
        if (live) DestroyIcon(live);
        if (orange) DestroyIcon(orange);
        if (fieldBrush) DeleteObject(fieldBrush);
    }

    // Reads the fields. Says what is wrong if they are not complete.
    bool read(Settings& s) {
        auto refuse = [&](const wchar_t* reason) {
            message(reason, true);
            return false;
        };
        const auto ip = field(edits[0]), port = field(edits[1]);
        if (ip.empty() || ip.find_first_not_of(L"0123456789ABCDEFabcdef.:") != Text::npos)
            return refuse(L"Choose an adapter or enter a numeric IPv4 or IPv6 address.");
        s.address.assign(ip.begin(), ip.end());
        s.port = _wtoi(port.c_str());
        if (port.empty() || s.port < 1 || s.port > 65535) return refuse(L"Enter a port between 1 and 65535.");
        if (s.webPort && !readBrowserPort(s)) return false;
        if (GetWindowTextLengthW(edits[2])) {
            wchar_t value[65]{};
            bool ok = GetWindowTextW(edits[2], value, 65) == 8;
            for (int i = 0; i < 8; ++i) {
                if (value[i] < 32 || value[i] > 126) ok = false;
                s.password.value[i] = Byte(value[i]);
            }
            SecureZeroMemory(value, sizeof(value));
            if (!ok) return refuse(L"Use exactly eight printable ASCII characters for the VNC password.");
        }
        return s.password.valid() || refuse(L"Enter an eight-character VNC password.");
    }
    bool readBrowserPort(Settings& s) {
        const auto port = field(edits[3]);
        s.webPort = _wtoi(port.c_str());
        const bool ok = port.find_first_not_of(L"0123456789") == Text::npos && s.webPort >= 1 &&
                        s.webPort <= 65535 && s.webPort != s.port;
        if (!ok) message(L"Choose a separate browser port between 1 and 65535.", true);
        return ok;
    }
    // Asks before the network can reach the server in a new way.
    bool confirmed(const Settings& s) {
        if (loopback(s)) return true;
        const Text warning =
            s.encrypted ? L"Encryption protects the connection, but anyone who can reach the server can "
                          L"still try to guess the eight-character VNC password."
                        : L"Encryption is off. Others on the network could read screen, keyboard and "
                          L"clipboard data or tamper with an HTTP viewer.";
        return MessageBoxW(hwnd,
                           (warning + L"\n\nUse a trusted private network or VPN. Never forward these ports "
                                      L"to the internet.\n\nStart listening on the selected address?")
                               .c_str(),
                           L"Network access", MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) == IDYES;
    }
    void createKey(Settings& s) {
        if (!s.encrypted || !s.identity.key.empty() || (managed && keyed) || load(s.identity)) return;
        s.identity = createIdentity();
        if (!save(s.identity))
            throw std::runtime_error("Windows could not protect and save the encryption key");
        record(L"Created an encryption key for this PC");
    }
    // Gives a running server new settings. It keeps the old ones if that fails.
    bool apply(Preferences next) {
#ifdef SLATE_UI_TEST
        prefs = std::move(next);
        return true;
#else
        const auto before = prefs.settings;
        auto& s = next.settings;
        const bool exposed = s.address != before.address || (before.encrypted && !s.encrypted) ||
                             (s.webPort && !before.webPort);
        if (exposed && !confirmed(s)) return false;
        // Someone may have connected or stopped the server while the question was open.
        updateStats();
        if (!running() || !editable()) {
            message(L"The settings have not changed. Try again.", true);
            return false;
        }
        const bool switches = s.encrypted != before.encrypted;
        try {
            createKey(s);
            if (switches && !encryption(s.encrypted))
                throw std::runtime_error(
                    "Windows could not save the encryption setting. It has not changed.");
            if (managed) {
                if (!store(next, true))
                    throw std::runtime_error("The Slate VNC service did not answer. Try again.");
                remote.problem.clear(); // The service reports if it cannot use them.
            } else if (!sameListener(before, s) && !server.change(s))
                throw std::runtime_error(service::viewersRemain);
        } catch (const std::exception& e) {
            if (switches) encryption(before.encrypted);
            editState();
            notification();
            const bool port = dynamic_cast<const BindError*>(&e) != nullptr;
            message(widen(e.what()) + (!port       ? L""
                                       : running() ? L" Nothing has changed."
                                                   : L" The server has stopped."),
                    true);
            return false;
        }
        const bool saved = managed || save(next);
        prefs = std::move(next);
        changes = !saved || unapplied();
        quiet();
        editState();
        activateLayout();
        if (!managed) // The service says so itself.
            for (auto& line : announcement(before, prefs.settings))
                record(line);
        if (!saved) message(L"Changed for this session only. Windows could not save the settings.", true);
        return true;
#endif
    }
    // Uses what someone has typed while the server runs.
    void applyFields() {
        auto next = prefs;
        if (!editable() || !unapplied() || !read(next.settings) || !apply(std::move(next))) return;
        const bool saved = !changes;
        showSettings();
        changes = !saved;
        if (focus == Apply) focus = 0;
    }
    // Stopped, the server uses a changed option when it starts.
    template <typename Change> bool option(Change change) {
        if (!editable()) return false;
        if (serverEnabled()) {
            auto next = prefs;
            change(next);
            return apply(std::move(next));
        }
        change(prefs);
        changed();
        return true;
    }
    void start(bool resume = false) {
        maskPassword();
#ifdef SLATE_UI_TEST
        (void)resume;
        return;
#else
        if (running() || !mayChange()) return;
        Preferences next = prefs;
        auto& s = next.settings;
        if (!read(s)) return;
        if (!selected.valid() && (!resume || prefs.selected.empty())) {
            if (retries) {
                cancelRetry();
                editState();
                notification();
            }
            return message(L"Select at least one display and keep the shared view under 40 megapixels.",
                           true);
        }
        if (!resume && (changes || !prefs.settings.password.valid()) && !confirmed(s)) return;
        try {
            // Check authentication before opening the listener.
            response(challenge(), s.password);
            createKey(s);
            if (managed) {
                next.serverEnabled = true;
                if (!store(next, true))
                    return message(L"The Slate VNC service did not answer. Try again.", true);
                // The service reports how it went.
                remote.phase = Phase::Starting;
                remote.problem.clear();
                starting = true;
                return applied(next);
            }
            try {
                server.start(s, Server::Start::AfterLayout);
            } catch (const BindError&) {
                // Windows can need a moment to release a port that was just in use.
                const bool recent = browserStopped && GetTickCount64() - browserStopped < 120000 &&
                                    s.webPort && s.webPort == prefs.settings.webPort &&
                                    s.address == prefs.settings.address && s.port == prefs.settings.port;
                if ((!resume && !recent) || retries >= 26 ||
                    !SetTimer(hwnd, 3, retries < 2 ? 1000 : 5000, nullptr))
                    throw;
                if (++retries == 1) editState();
                if (retries == 3) message(L"Waiting for the address and ports. Retrying for two minutes.");
                notification();
                return;
            }
            cancelRetry();
            next.serverEnabled = true;
            if (!save(next)) {
                server.stop();
                editState();
                notification();
                if (resume) show();
                return message(L"Windows could not protect and save the profile. Server stopped.", true);
            }
            applied(next);
            for (auto& line : announcement(s))
                record(line);
        } catch (const std::exception& e) {
            cancelRetry();
            server.stop();
            editState();
            notification();
            message(widen(e.what()), true);
            if (resume) show();
        }
#endif
    }
    // The password field holds only one that is not in use yet.
    void applied(const Preferences& next) {
        prefs = next;
        settingFields = true;
        SetWindowTextW(edits[2], L"");
        SendMessageW(edits[2], EM_EMPTYUNDOBUFFER, 0, 0);
        settingFields = false;
        changes = false;
        quiet();
        editState();
        activateLayout();
        previous = {};
    }
    // Keeps settings for the next time. The service has its own copy.
    bool store(const Preferences& next, bool starting = false) {
        const bool saved = save(next);
        if (!managed) return saved;
        keyed |= !next.settings.identity.key.empty();
        return client.configure(next, starting);
    }
    void silence() {
        cancelRetry();
        server.stop();
        capture.configure({}, false, 60);
        stats = {};
        rate.clear();
        quiet();
    }
    void stop() {
        if (server.running() && prefs.settings.webPort) browserStopped = GetTickCount64();
        silence();
        prefs.serverEnabled = starting = false;
        const bool stored = store(prefs);
        if (!managed) record(L"Server stopped"); // The service says so itself.
        remote.phase = Phase::Stopped;
        remote.stats = {};
        editState();
        notification();
        if (!stored) {
            message(L"Stopped, but Windows could not save this change. The server may restart next time.",
                    true);
            show();
        }
    }

    // The service can come and go at any time, for instance for an update.
    void followService() {
        if (approval.valid()) return; // Wait for the result.
        const auto service = setup::find();
        if (service.presence == setup::Presence::Absent) {
            if (managed) leaveService();
            return;
        }
        if (!managed) enterService();
        // It also stops for a moment while it updates.
        const bool gone = ++missed > 6 && service.presence == setup::Presence::Stopped;
        if (gone != stopped) {
            stopped = gone;
            if (gone) quiet(); // Say how to repair it instead.
            notification();
            redraw();
        }
        if (updates.installing() && missed > 180) updates.undone(update::cannotStartService);
        if (!client.connect(hwnd, service.process)) return;
        introduced = stopped = false;
        missed = 0;
        iconArea = {};
        notification();
    }
    void enterService() {
        maskPassword();
        silence();
        managed = true;
        controller = false;
        remote = {};
        editState();
        notification();
        redraw();
    }
    void leaveService() {
        const bool mine = controller, wanted = switching || atConsole();
        client.close();
        managed = controller = stopped = starting = false;
        switching.reset();
        remote = {};
        silence();
        // The service ran a copy of its own. Keep that one from now on.
        if (startsAtSignIn()) startup = autoStart(true);
        if (mine) {
            save(prefs);
            encryption(prefs.settings.encrypted);
            editState(); // Leave what someone has typed in the fields.
        } else {
            load(prefs);
            prefs.settings.encrypted = encryption();
            showSettings();
        }
        activateLayout();
        scan(false);
        if (mine && wanted && prefs.serverEnabled) start(true);
        notification();
    }
    void showSettings() {
        settingFields = true;
        SetWindowTextW(edits[0], widen(prefs.settings.address).c_str());
        SetWindowTextW(edits[1], std::to_wstring(prefs.settings.port).c_str());
        SetWindowTextW(edits[3],
                       std::to_wstring(prefs.settings.webPort ? prefs.settings.webPort : 5800).c_str());
        SetWindowTextW(edits[2], L"");
        SendMessageW(edits[2], EM_EMPTYUNDOBUFFER, 0, 0);
        settingFields = false;
        changes = false;
        editState();
        activateLayout();
    }
    void readService() {
        while (auto received = client.next()) {
            bool open = !received->empty();
            if (open) {
                try {
                    Reader m(*received);
                    receive(service::ToApp(m.u8()), m);
                } catch (const std::exception&) {
                    open = false; // It does not follow the protocol.
                }
                service::wipe(*received);
            }
            if (open) continue;
            client.close();
            remote = {};
            quiet();
            updateStats();
            editState();
            notification();
            redraw();
            return;
        }
    }
    void receive(service::ToApp kind, Reader& m) {
        using service::ToApp;
        switch (kind) {
        case ToApp::Profile:
            meet(m);
            break;
        case ToApp::State:
            follow(service::readState(m));
            break;
        case ToApp::Log: {
            const auto time = m.u64();
            const FILETIME stamp{DWORD(time), DWORD(time >> 32)};
            SYSTEMTIME utc{}, local{};
            FileTimeToSystemTime(&stamp, &utc);
            SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local);
            record(local, m.wide());
            break;
        }
        case ToApp::Paste:
            pasted(m.text());
            break;
        case ToApp::Failed:
            updates.undone(m.u32());
            break;
        case ToApp::Removed:
            leaveService();
            message(off);
            break;
        }
    }
    static constexpr wchar_t off[] = L"Access at the sign-in screen is off. Slate VNC runs in your account.";
    void meet(Reader& m) {
        const bool first = !std::exchange(introduced, true);
        // An update has arrived. Leave the screen to the new version.
        if ((m.wide() != SLATE_VERSION || updates.installing()) && replace()) return;
        controller = m.flag();
        keyed = m.flag();
        if (first) history.clear(); // The service sends its own.
        auto theirs = prefs;
        if (service::readPreferences(m, theirs)) {
            theirs.settings.identity = {};
            prefs = std::move(theirs);
            showSettings();
        } else if (controller) {
            // A new service continues with the settings used so far.
            if (!prefs.settings.password.valid())
                client.send(service::FromApp::Encrypt, prefs.settings.encrypted);
            else {
                if (!keyed) load(prefs.settings.identity);
                store(prefs);
                prefs.settings.identity = {};
            }
        }
        editState();
        if (controller) checkNow();
        notification();
        redraw();
    }
    void follow(service::State next) {
        const bool visible = remote.phase != next.phase || remote.view != next.view,
                   news = !next.problem.empty() && remote.problem != next.problem,
                   counted = remote.stats != next.stats;
        if (next.problem.empty() && !remote.problem.empty()) quiet();
        remote = std::move(next);
        if (counted) sampled = GetTickCount64();
        if (switching == true) { // The log of the service is complete by now.
            switching.reset();
            message(L"Access at the sign-in screen is on. Slate VNC runs as a Windows service.");
        }
        if (news) {
            hint = widen(remote.problem);
            blamed = hot;
            const bool gone = remote.phase == Phase::Stopped;
            failed = gone || remote.phase == Phase::Listening; // Otherwise it tries again.
            if (gone && starting) show();
        }
        if (remote.phase == Phase::Stopped || remote.phase == Phase::Listening) starting = false;
        updateStats();
        if (!visible && !news) return;
        editState();
        scan(false);
        notification();
        redraw();
    }
    // Starts the version that the service runs. It asks this one to close.
    bool replace() {
        const auto program = setup::program();
        if (replaced || (update::readVersion(program) == update::current && !updates.installing()))
            return false;
        HANDLE process = update::startProcess(program, L"--replace");
        if (process) CloseHandle(process);
        return replaced = process != nullptr;
    }
    update::InstallPlan access() const override {
        if (!managed) return update::checkInstallation();
        return {!client.connected() ? DWORD(update::serviceUnavailable)
                : controller        ? DWORD(ERROR_SUCCESS)
                                    : DWORD(update::otherOwner),
                update::InstallMode::Service};
    }
    DWORD install(HWND dialog, const update::Bytes& package, bool reopen) override {
        if (!managed) return update::install(dialog, package, reopen);
        return client.update(package) ? DWORD(ERROR_IO_PENDING) : DWORD(update::serviceUnavailable);
    }

    // Turns the service on or off, which takes an administrator's approval.
    void allowSignIn(bool on) {
        if (approval.valid()) return;
        if (!on && mayChange()) {
            switching = false;
            client.send(service::FromApp::Remove); // It may do that itself.
            return;
        }
        if (on && viewers() &&
            MessageBoxW(hwnd,
                        L"Windows asks for administrator approval on a screen that viewers cannot see yet. "
                        L"Someone has to approve it at this PC or in a Remote Desktop session.\n\n"
                        L"Viewers are disconnected when the change takes effect. Continue?",
                        L"Access at the sign-in screen", MB_ICONINFORMATION | MB_OKCANCEL) != IDOK)
            return;
        switching = on;
        approval = std::async(std::launch::async, [window = hwnd, on] {
            PostMessageW(window, approvalEvent, setup::withApproval(window, on), on);
        });
        message(L"Waiting for administrator approval in Windows.");
    }
    void approved(DWORD error, bool on) {
        approval.get();
        hint.clear();
        redraw();
        if (error == ERROR_CANCELLED)
            message(L"Windows approval was cancelled. Nothing has changed.");
        else if (error) {
            const auto problem = update::installProblem(error);
            message(problem.title + L".", true);
            MessageBoxW(hwnd, (problem.reason + L"\n\n" + problem.action).c_str(), problem.title.c_str(),
                        MB_ICONWARNING);
        }
        if (error) switching.reset();
        missed = 0;
        followService();
        if (!error && !on && !managed) message(off);
    }
    bool mayToggle() const { return mayChange() || (stopped && !approval.valid()); }

    void popup(int action) {
        HMENU menu = CreatePopupMenu();
        auto ips = addresses();
        constexpr int limits[] = {30, 60, 90, 120, 144};
        if (action == Addresses) {
            for (int i = 0; i < int(ips.size()); ++i) {
                Text label = widen(ips[i]);
                if (i < 2) label += L"   ·   Local only";
                if (i == 2 || i == 3) label += L"   ·   All interfaces";
                AppendMenuW(menu, MF_STRING | (field(edits[0]) == widen(ips[i]) ? MF_CHECKED : 0), i + 1,
                            label.c_str());
            }
        } else
            for (int i = 0; i < 5; ++i)
                AppendMenuW(menu, MF_STRING | (prefs.fps == limits[i] ? MF_CHECKED : 0), i + 1,
                            (std::to_wstring(limits[i]) + L" fps").c_str());
        POINT pos{};
        for (auto& hit : hits)
            if (hit.id == action) pos = {px(hit.area.right()), px(hit.area.bottom() + 4)};
        ClientToScreen(hwnd, &pos);
        int result = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTALIGN, pos.x, pos.y, 0, hwnd, nullptr);
        DestroyMenu(menu);
        if (result) {
            if (action == Fps)
                option([&](Preferences& p) { p.fps = limits[result - 1]; });
            else if (editable()) // Changes the field, which counts as typing.
                SetWindowTextW(edits[0], widen(ips[result - 1]).c_str());
        }
    }

    void action(int id) {
        if (id != RevealPassword) maskPassword();
        if (id >= Share && id < Share + int(active.size())) {
            const auto& d = active[id - Share];
            if (d.id.empty() || !mayChange()) return;
            if (!prefs.selected.erase(d.id)) prefs.selected.insert(d.id);
            changed();
            activateLayout();
            record(d.name + (prefs.selected.count(d.id) ? L" added to the shared view"
                                                        : L" removed from the shared view"));
            if (serverEnabled()) {
                const bool stored = store(prefs);
                changes = !stored || unapplied();
                if (!stored)
                    message(L"Selection changed for this session only. Windows could not save it.", true);
            }
            return;
        }
        if (id >= Address && id <= WebPort) {
            SetFocus(edits[id - Address]);
            return;
        }
        switch (id) {
        case RevealPassword:
            togglePassword();
            break;
        case MinButton:
            ShowWindow(hwnd, SW_MINIMIZE);
            break;
        case MaxButton:
            ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
            break;
        case CloseButton:
            SendMessageW(hwnd, WM_CLOSE, 0, 0);
            break;
        case AppUpdates:
            updates.click();
            break;
        case Identify:
            identify(active, px(132));
            break;
        case ThemeButton:
            night = !night;
#ifndef SLATE_UI_TEST
            setDark(night);
#endif
            theme();
            break;
        case HelpButton:
            MessageBoxW(
                hwnd,
                L"Choose displays, then set an eight-character VNC password and start the server. "
                L"Settings are saved when you start. While the server runs, display changes apply at once. "
                L"Other settings can change while nobody is connected. After typing an address, port or "
                L"password, press Enter or click Apply.\n\n"
                L"Connect your viewer to the bind address and port. For all interfaces, use this PC’s "
                L"network address. "
                L"Use a VPN or SSH tunnel on untrusted networks.\n\n"
                L"Encryption protects the connection with TLS and admits only viewers that support it, such "
                L"as TigerVNC. The first time, compare the key your viewer shows with the one in "
                L"Activity. Browser adds a separate port. Turn on Encryption for HTTPS and compare "
                L"the certificate SHA-256 in your browser with Activity. Click Copy link after starting.\n\n"
                L"Click X to hide Slate VNC in the system tray. Click the icon to reopen it. A flashing red "
                L"icon means VNC, orange means browser, and both colors mean both. Right-click to exit. "
                L"Start server and Stop server also set the state for the next launch.\n\n"
                L"Turn off View only to allow remote input. Text clipboard shares new text with viewers. "
                L"Start at sign-in opens the app in the tray when you sign in to Windows.\n\n"
                L"Allow access at the sign-in screen runs Slate VNC as a Windows service. Viewers then also "
                L"reach the sign-in and lock screens and administrator prompts, even before anyone signs "
                L"in.\n\n"
                L"Tab moves between controls. Press Space to activate, F5 to rescan, and Esc to hide.",
                L"Slate VNC  " SLATE_VERSION, MB_ICONINFORMATION);
            break;
        case RefreshButton:
            scan(true);
            break;
        case ScrollUp:
            --firstRow;
            redraw();
            break;
        case ScrollDown:
            ++firstRow;
            redraw();
            break;
        case Forget:
            std::erase_if(prefs.selected, [&](auto& key) {
                return std::none_of(active.begin(), active.end(), [&](auto& d) { return d.id == key; });
            });
            changed();
            if (serverEnabled()) {
                const bool stored = store(prefs);
                changes = !stored || unapplied();
                if (!stored) message(L"Could not save the selection.", true);
            }
            break;
        case Addresses:
        case Fps:
            if (editable()) popup(id);
            break;
        case Browser:
            // The field can be wrong while the server is stopped. Starting checks it.
            if (auto s = prefs.settings; !s.webPort && editable() && serverEnabled() && !readBrowserPort(s))
                break;
            option([&](Preferences& p) {
                p.settings.webPort = p.settings.webPort ? 0 : std::max(1, _wtoi(field(edits[3]).c_str()));
            });
            InvalidateRect(edits[3], nullptr, FALSE);
            break;
        case Apply:
            applyFields();
            break;
        case CopyUrl:
            if (running() && prefs.settings.webPort) {
                if (setText(hwnd, browserUrl(prefs.settings)))
                    message(L"Copied " + browserUrl(prefs.settings));
                else
                    message(L"Could not copy the browser link.", true);
            }
            break;
        case Encryption: {
            bool& on = prefs.settings.encrypted;
            if (editable() && serverEnabled()) {
                if (!option([](Preferences& p) { p.settings.encrypted = !p.settings.encrypted; })) break;
            } else if (editable()) {
#ifndef SLATE_UI_TEST
                if (!encryption(!on)) {
                    message(L"Windows could not save the encryption setting. It has not changed.", true);
                    break;
                }
#endif
                on = !on;
                client.send(service::FromApp::Encrypt, on);
                if (!on) changed(); // Ask again before an open connection reaches the network.
            } else
                break;
            message(on ? L"Encryption is on. Only viewers that support TLS can connect."
                       : L"Encryption is off. Viewers connect without protection.");
            break;
        }
        case ViewOnly:
            option([](Preferences& p) { p.settings.viewOnly = !p.settings.viewOnly; });
            break;
        case Clipboard:
            option([](Preferences& p) { p.settings.clipboard = !p.settings.clipboard; });
            break;
        case GPU:
            option([](Preferences& p) { p.acceleration = !p.acceleration; });
            break;
        case Startup:
#ifndef SLATE_UI_TEST
            if (managed) break; // The service does it for everyone.
            if (!autoStart(!startup))
                message(L"Could not update the Windows sign-in setting.", true);
            else {
                startup = !startup;
                message(startup
                            ? L"Slate VNC will start in the tray at sign-in and remember the server state."
                            : L"Start at sign-in disabled.");
            }
#endif
            break;
        case SignIn:
#ifndef SLATE_UI_TEST
            allowSignIn(!managed);
#endif
            break;
        case CopyLog: {
            Text combined;
            for (auto& row : history)
                combined += row.first + L"  " + row.second + L"\r\n";
            setText(hwnd, combined);
            break;
        }
        case ClearLog:
            history.clear();
            client.send(service::FromApp::ClearLog);
            logOffset = 0;
            redraw();
            break;
        case Disconnect:
            server.disconnect();
            client.send(service::FromApp::Disconnect);
            break;
        case Toggle:
            if (!mayToggle()) break;
            if (serverEnabled())
                stop();
            else if (mayChange())
                start();
            else
                allowSignIn(true); // Repairs a service that does not run.
            break;
        }
    }

    int displayRows() const { return std::min(maxRows, std::max(1, int(active.size()))); }
    Rect fieldArea(int index) const {
        // The browser port and Copy link continue the columns of the VNC port and the password.
        int mid = width * 54 / 100, port = mid - 275, y = 100 + 68 * displayRows() + 60 + 62;
        return index == 0   ? Rect{37, y, port - 47, 33}
               : index == 1 ? Rect{port, y, 80, 33}
               : index == 3 ? Rect{port, y + 46, 80, 33}
                            : Rect{mid - 185, y, 161, 33};
    }
    // Follow the window size and the number of displays. The caller repaints.
    bool placeFields() {
        bool moved = false;
        for (int i = 0; i < 4; ++i) {
            Rect r = fieldArea(i);
            int x = px(r.x + 10), y = px(r.y + 8), w = px(r.w - (i == 1 || i == 3 ? 19 : 45)), h = px(19);
            RECT now{};
            GetWindowRect(edits[i], &now);
            MapWindowPoints(nullptr, hwnd, reinterpret_cast<POINT*>(&now), 2);
            if (now.left == x && now.top == y && now.right == x + w && now.bottom == y + h) continue;
            SetWindowPos(edits[i], nullptr, x, y, w, h,
                         SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW | SWP_NOCOPYBITS);
            moved = true;
        }
        return moved;
    }

    void displayMap(Draw& g, int top, int left, int right) const {
        Rect desktop{};
        for (const auto& d : active)
            desktop = unite(desktop, d.bounds);
        if (desktop.empty() || active.size() < 2 || right <= left) return;

        Text caption = L"Windows layout";
        int labelWidth = g.width(caption, Small) + 12;
        if (right - left < labelWidth + 120) labelWidth = 0;
        int limit = right - left - labelWidth;
        double scale = std::min(double(limit) / desktop.w, 36.0 / desktop.h);
        auto scaled = [scale](int v) { return int(v * scale + 0.5); };
        std::vector<Rect> cells;
        int mapWidth = scaled(desktop.w), mapHeight = scaled(desktop.h);
        // Even when the list is scrolled, use the numbering from Identify.
        // Round both edges in desktop coordinates so neighbors stay aligned.
        int minWidth = g.width(std::to_wstring(active.size()), Medium) + 8;
        for (const auto& d : active) {
            int dx = scaled(d.bounds.x - desktop.x), dy = scaled(d.bounds.y - desktop.y);
            Rect cell{dx, dy, scaled(d.bounds.right() - desktop.x) - dx,
                      scaled(d.bounds.bottom() - desktop.y) - dy};
            if (cell.w < minWidth || cell.h < 16) break;
            cells.push_back(cell);
        }
        // A very tall or dense desktop may leave no room for legible
        // numbers. Use a labeled list rather than imply a false layout.
        if (cells.size() != active.size()) {
            caption = L"Displays";
            labelWidth = g.width(caption, Small) + 12;
            int step = std::min(40, (right - left - labelWidth) / int(active.size()));
            if (step < minWidth) return;
            mapWidth = step * int(active.size());
            mapHeight = 28;
            cells.clear();
            for (int i = 0; i < int(active.size()); ++i)
                cells.push_back({i * step, 0, step, mapHeight});
        }
        int group = labelWidth + mapWidth;
        int x = std::clamp((width - group) / 2, left, right - group);
        int y = top + (48 - mapHeight) / 2;
        if (labelWidth) g.label({x, top, labelWidth, 46}, caption, Small, g.t.subtle);
        x += labelWidth;
        for (int i = 0; i < int(active.size()); ++i) {
            auto cell = cells[i];
            cell.x += x;
            cell.y += y;
            g.monitor(cell, i + 1, prefs.selected.count(active[i].id) != 0);
        }
    }

    // Draws the server state and its address in the middle of the title bar.
    // Returns whether the address had to be shortened.
    bool paintStatus(Draw& g, int room) const {
        const auto& t = g.t;
        const Text state = status();
        Text detail;
        if (serverEnabled())
            detail = endpoint();
        else if (!managed || client.connected())
            detail = L"Not sharing";
        const bool lock = serverEnabled() && prefs.settings.encrypted;
        const int stateWidth = g.width(state, Medium) + 1, full = g.width(detail, Mono) + 1;
        const int divider = detail.empty() ? 0 : 25;
        const int fixed = 15 + stateWidth + divider + (lock ? 22 : 0);
        const int area = std::min(room, std::max(280, fixed + full + 32));
        const int shown = std::clamp(area - fixed - 32, 0, full);
        g.box({(width - area) / 2, 8, area, 28}, 14, t.panel, t.line);
        int x = (width - fixed - shown) / 2;
        g.dot(x, 8, 28, Medium,
              stats.webViewers && stats.webViewers == stats.viewers ? RGB(244, 125, 25)
              : stats.viewers                                       ? t.red
              : !running()                                          ? t.muted
              : sharing()                                           ? t.green
                                                                    : t.amber);
        x += 15;
        g.label({x, 8, stateWidth, 28}, state, Medium, t.text);
        x += stateWidth;
        if (divider) g.rule(x + 12, 15, 14, t.edge);
        x += divider;
        g.label({x, 8, shown, 28}, detail, Mono, t.subtle);
        if (lock) g.icon(Lock, x + shown + 8, 15, 14, t.green);
        return shown < full;
    }
    // The footer explains buttons without a label.
    Text explanation(int id) const {
        switch (id) {
        case AppUpdates:
            return updates.checking() ? L"App updates  ·  Stop the check" : L"App updates";
        case Identify:
            return L"Identify  ·  Show each display’s number on its screen";
        case RefreshButton:
            return L"Rescan displays  ·  F5";
        case HelpButton:
            return L"Help";
        case ThemeButton:
            return night ? L"Switch to the light theme" : L"Switch to the dark theme";
        case CopyLog:
            return L"Copy the activity log";
        case ClearLog:
            return L"Clear the activity log";
        case Apply:
            return L"Use the new settings now. The server keeps running.";
        default:
            return {};
        }
    }

    void paint(Draw& g) {
        const auto& t = g.t;
        auto num = [](int n) { return std::to_wstring(n); };
        hits.clear();
        auto hit = [&](Rect r, int id) { hits.push_back({r, id}); };
        // The version opens App updates. A check takes its place without moving the icon.
        const bool versionShown = updates.label().empty();
        const Text updateText = versionShown ? SLATE_VERSION : updates.label();
        auto button = [&](int id, Rect r, Icon ico, const Text& text = L"", bool border = false,
                          bool primary = false, bool enabled = true) {
            bool over = enabled && (hot == id || pressed == id),
                 activeFocus = focus == id && GetFocus() == hwnd;
            Color fill = primary ? t.button : over ? t.hover : border ? t.base : CLR_INVALID;
            const Font font = id == AppUpdates && versionShown ? Tag : Medium;
            Color ink = enabled ? (primary ? t.onButton : font == Tag ? t.subtle : t.text) : t.muted;
            if (id == AppUpdates && updates.checking()) ink = t.red;
            if (id == CloseButton && over) {
                fill = RGB(202, 40, 44);
                ink = RGB(255, 255, 255);
            } else if (pressed == id && over)
                fill = primary ? t.subtle : t.edge;
            else if (primary && over)
                fill = night ? RGB(217, 217, 222) : RGB(56, 56, 62);
            if (fill != CLR_INVALID || activeFocus)
                g.box(r, id >= MinButton && id <= CloseButton ? 0 : 7, fill == CLR_INVALID ? t.base : fill,
                      activeFocus          ? t.focus
                      : border && !primary ? t.edge
                                           : CLR_INVALID);
            int size = primary ? 17 : 16, gap = text.empty() ? 0 : 7;
            int left = r.x + (id == AppUpdates ? 9 : (r.w - size - gap - g.width(text, font)) / 2);
            g.icon(ico, left, r.y + (r.h - size) / 2, size, ink);
            if (!text.empty())
                g.label({left + size + gap, r.y, r.right() - left - size - gap, r.h}, text, font, ink);
            if (enabled) hit(r, id);
        };
        auto check = [&](int id, int x, int y, int w, const Text& label, bool on, bool enabled) {
            Color ink = enabled ? t.text : t.muted;
            Color edge = focus == id || hot == id ? t.focus : on ? ink : t.edge;
            g.box({x, y + 4, 16, 16}, 4, on ? ink : t.base, edge);
            if (on) g.icon(Check, x + 1, y + 5, 14, t.base);
            g.label({x + 24, y, w - 24, 24}, label, Small, ink);
            if (enabled) hit({x, y, w, 24}, id);
        };
        int w = width, h = height;
        DrawIconEx(g.dc, px(14), px(13), fonts.icon, px(18), px(18), 0, nullptr, DI_NORMAL);
        g.label({42, 0, 85, 44}, L"Slate VNC", Strong, t.text);
        const int updateLeft = 50 + g.width(L"Slate VNC", Strong);
        const int updateWidth = 41 + g.width(L"Checking 100%", Medium);
        button(AppUpdates, {updateLeft, 9, versionShown ? 41 + g.width(updateText, Tag) : updateWidth, 26},
               updates.checking() ? Stop : Download, updateText, true);
        // The status stays centered and keeps its size, whatever a check shows beside it.
        const int identifyLeft = w - 304;
        const bool shortened =
            paintStatus(g, 2 * std::min(w / 2 - updateLeft - updateWidth, identifyLeft - w / 2) - 16);
        button(Identify, {identifyLeft, 6, 32, 32}, Number, L"", false, false,
               !active.empty() && (!managed || atConsole()));
        button(RefreshButton, {w - 270, 6, 32, 32}, Refresh);
        g.rule(w - 230, 13, 18, t.edge);
        button(HelpButton, {w - 221, 6, 32, 32}, Help);
        button(ThemeButton, {w - 187, 6, 32, 32}, night ? Moon : Sun);
        g.rule(w - 147, 13, 18, t.edge);
        button(MinButton, {w - 138, 0, 46, 43}, Minimize);
        button(MaxButton, {w - 92, 0, 46, 43}, IsZoomed(hwnd) ? Restore : Maximize);
        button(CloseButton, {w - 46, 0, 46, 43}, Close);
        g.line(0, 43, w, t.line);

        int count = int(active.size()), rows = displayRows();
        firstRow = std::clamp(firstRow, 0, std::max(0, count - rows));
        int bottom = 100 + 68 * rows;
        int col2 = w * 31 / 100, col3 = w * 51 / 100, col4 = w * 68 / 100;
        g.box({20, 62, w - 40, bottom + 46 - 62}, 10, t.panel, t.line);
        g.label({37, 62, 200, 38}, L"Display", Small, t.muted);
        g.label({col2, 62, 160, 38}, L"Resolution", Small, t.muted);
        g.label({col3, 62, 128, 38}, L"Position", Small, t.muted);
        g.label({col4, 62, 118, 38}, L"Sharing", Small, t.muted);
        if (count > rows) {
            g.label({w - 217, 62, 108, 38},
                    num(firstRow + 1) + L"–" + num(firstRow + rows) + L" of " + num(count), Small, t.subtle,
                    DT_RIGHT);
            button(ScrollUp, {w - 98, 66, 30, 30}, Up, L"", false, false, firstRow > 0);
            button(ScrollDown, {w - 64, 66, 30, 30}, Down, L"", false, false, firstRow + rows < count);
        }
        g.box({21, 100, w - 42, 68 * rows}, 0, t.base);
        if (!count)
            g.label({40, 100, w - 80, 68}, L"Waiting for Windows to report a display", Body, t.subtle,
                    DT_CENTER);
        for (int j = 0; j < rows && j < count; ++j) {
            int idx = firstRow + j, y = 100 + 68 * j;
            const auto& d = active[idx];
            bool shared = prefs.selected.count(d.id) != 0;
            g.line(21, y, w - 42, t.line);
            g.box({37, y + 16, 36, 36}, 8, t.base, t.line);
            g.icon(Monitor, 46, y + 25, 18, t.text);
            g.label({85, y + 11, col2 - 100, 23}, d.name, Strong, t.text);
            Text label = L"Display " + num(idx + 1) + (d.primary ? L" · Primary" : L" · Extended");
            g.label({85, y + 34, col2 - 100, 22}, label, Small, t.muted);
            g.label({col2, y, col3 - col2 - 8, 68}, dimensions(d.bounds), Heading, t.text);
            g.label({col3, y, col4 - col3 - 8, 68}, num(d.bounds.x) + L", " + num(d.bounds.y), Mono,
                    t.subtle);
            g.dot(col4, y, 68, Medium, shared ? t.green : t.muted);
            g.label({col4 + 15, y, 100, 68},
                    d.id.empty() ? L"No ID"
                    : shared     ? L"Included"
                                 : L"Private",
                    Medium, t.text);
            button(Share + idx, {w - 143, y + 19, 106, 30}, shared ? Hide : Monitor,
                   shared ? L"Hide" : L"Share", true, false, !d.id.empty() && mayChange());
        }
        g.line(21, bottom, w - 42, t.line);
        g.icon(LayoutIcon, 37, bottom + 14, 18, t.subtle);
        g.label({64, bottom, 104, 46}, L"Shared view", Medium, t.text);
        auto summary = selected.valid()            ? dimensions(selected.bounds)
                       : selected.displays.empty() ? L"No displays"
                                                   : L"Size limit exceeded";
        g.label({161, bottom, 167, 46}, summary, Mono, t.subtle);
        int included = int(selected.displays.size());
        int unavailable = int(prefs.selected.size()) - included;
        int right = w - 37;
        if (unavailable > 0) {
            Text offline = num(unavailable) + L" remembered offline";
            right = w - 228 - g.width(offline, Small);
            g.label({right, bottom, w - 228 - right, 46}, offline, Small, t.amber);
            button(Forget, {w - 211, bottom + 8, 174, 30}, Trash, L"Forget unavailable", true, false,
                   mayChange());
        } else if (count) {
            auto legend = [&](int n, const Text& status, Color color) {
                Text text = num(n);
                if (n == count) text += n == 1 ? L" display" : L" displays";
                text += L" " + status;
                int size = g.width(text, Small) + 2;
                right -= size + 15;
                g.dot(right, bottom, 46, Small, color);
                g.label({right + 15, bottom, size, 46}, text, Small, t.subtle);
                right -= 18;
            };
            if (count > included) legend(count - included, L"private", t.muted);
            if (included) legend(included, L"included", t.green);
        }
        displayMap(g, bottom, 161 + g.width(summary, Mono) + 24, right - 16);

        int y = bottom + 60, mid = w * 54 / 100;
        g.box({20, y, mid - 27, 154}, 10, t.base, t.line);
        g.box({mid + 7, y, w - mid - 27, 154}, 10, t.base, t.line);
        g.label({37, y + 9, 159, 28}, L"Connection", Strong, t.text);
        bool onEye = hot == RevealPassword || (focus == RevealPassword && GetFocus() == hwnd);
        const bool typed = unapplied(), applies = typed && editable();
        g.label({mid - 238, y + 9, applies ? 132 : 214, 28},
                passwordVisible          ? L"Password hides after 10 seconds"
                : onEye && stats.viewers ? L"Disconnect viewers to reveal"
                : onEye                  ? L"Show password"
                : !mayChange()           ? L"Read only"
                : editable()             ? L""
                : running()              ? L"Disconnect viewers to edit"
                                         : L"Stop the server to edit",
                Small, t.muted, DT_RIGHT);
        auto edit = [&](int index, const Text& title) {
            HWND e = edits[index];
            Rect r = fieldArea(index);
            if (index != 3) g.label({r.x, y + 39, r.w, 20}, title, Small, t.subtle);
            g.box(r, 7, t.base, GetFocus() == e ? t.focus : t.edge);
            if (editable()) hit(r, Address + index);
            if (index == 0)
                button(Addresses, {r.right() - 32, r.y + 2, 29, 29}, Chevron, L"", false, false, editable());
            if (index == 2) {
                if (passwordVisible) drawPassword(g, r);
                button(RevealPassword, {r.right() - 32, r.y + 2, 29, 29}, passwordVisible ? Hide : Eye, L"",
                       false, false,
                       !locked && mayChange() &&
                           (prefs.settings.password.valid() || GetWindowTextLengthW(e)));
            }
        };
        edit(0, L"Bind address");
        edit(1, L"VNC port");
        edit(2, !prefs.settings.password.valid() ? L"Password  ·  8 characters"
                : GetWindowTextLengthW(edits[2]) ? L"Password  ·  new"
                                                 : L"Password  ·  saved");
        const bool encrypted = prefs.settings.encrypted;
        const int encryptionWidth = 24 + g.width(L"Encryption", Small) + 8;
        check(Encryption, 37, y + 113, encryptionWidth, L"Encryption", encrypted, editable());
        const bool web = prefs.settings.webPort != 0;
        // The check box belongs to the port beside it. A small window has no room for the scheme.
        const int room = fieldArea(3).x - 8 - (37 + encryptionWidth + 6);
        Text browser = encrypted ? L"Browser · HTTPS" : L"Browser · HTTP";
        if (24 + g.width(browser, Small) + 4 > room) browser = L"Browser";
        const int browserWidth = 24 + g.width(browser, Small) + 4;
        check(Browser, fieldArea(3).x - 8 - browserWidth, y + 113, browserWidth, browser, web, editable());
        edit(3, L"");
        button(CopyUrl, {mid - 185, y + 108, 161, 33}, Copy, L"Copy link", true, false, web && running());
        if (applies) button(Apply, {mid - 100, y + 9, 76, 28}, Check, L"Apply", true, true);
        int rx = mid + 24, dx = rx + (w - mid - 54) / 2;
        g.label({rx, y + 9, 70, 28}, L"Session", Strong, t.text);
        g.label({rx + 70, y + 9, w - 161 - rx - 70, 28},
                prefs.settings.viewOnly ? L"Viewers can only watch" : L"Viewers can control this PC", Small,
                prefs.settings.viewOnly ? t.muted : t.amber, DT_RIGHT);
        button(Fps, {w - 149, y + 9, 112, 28}, Speed, num(prefs.fps) + L" fps", true, false, editable());
        check(ViewOnly, rx, y + 45, dx - rx - 4, L"View only", prefs.settings.viewOnly, editable());
        check(Clipboard, dx, y + 45, w - dx - 29, L"Text clipboard", prefs.settings.clipboard, editable());
        check(GPU, rx, y + 79, dx - rx - 4, L"GPU capture", prefs.acceleration, editable());
        check(Startup, dx, y + 79, w - dx - 29, L"Start at sign-in", startup || managed, !managed);
        const Text signIn = L"Allow access at the sign-in screen";
        const int signInWidth = 24 + g.width(signIn, Small) + 8;
        check(SignIn, rx, y + 113, signInWidth, signIn, managed, !approval.valid());
        g.label({rx + signInWidth, y + 113, w - 37 - rx - signInWidth, 24},
                approval.valid() ? L"Waiting for approval"
                : managed        ? L"Windows service"
                                 : L"",
                Small, approval.valid() ? t.amber : t.muted, DT_RIGHT);

        y += 168;
        int logHeight = h - 80 - y;
        g.box({20, y, w - 40, logHeight}, 10, t.panel, t.line);
        g.box({21, y + 1, w - 42, 40}, 9, t.base);
        g.box({21, y + 22, w - 42, 19}, 0, t.base);
        g.label({37, y, 76, 41}, L"Activity", Strong, t.text);
        Text backend = L"Idle";
        if (running()) {
            int n = capture.accelerated;
            if (managed) n = remote.view.accelerated;
            backend = n < 0                                ? L"On demand"
                      : n == 0                             ? L"GDI"
                      : n == int(selected.displays.size()) ? L"DXGI"
                                                           : L"DXGI + GDI";
        }
        g.label({120, y, w - 236, 41}, (rate.empty() ? L"" : rate + L"  ·  ") + backend + L"  ·  Lossless",
                Mono, t.muted, DT_RIGHT);
        g.rule(w - 104, y + 12, 18, t.edge);
        button(CopyLog, {w - 95, y + 5, 32, 31}, Copy, L"", false, false, !history.empty());
        button(ClearLog, {w - 61, y + 5, 32, 31}, Trash, L"", false, false, !history.empty());
        g.line(21, y + 41, w - 42, t.line);
        // Split the space left over by whole rows evenly above and below them.
        const int rowHeight = 19, logSpace = logHeight - 43;
        logRows = std::max(1, (logSpace - 12) / rowHeight);
        int logTop = y + 42 + (logSpace - rowHeight * logRows) / 2;
        int logText = 37 + g.width(L"0000-00-00 00:00:00", Mono) + 18;
        logOffset = std::clamp(logOffset, 0, std::max(0, int(history.size()) - logRows));
        int start = std::max(0, int(history.size()) - logOffset - logRows);
        for (int i = 0; i < logRows && start + i < int(history.size()); ++i) {
            auto& row = history[start + i];
            Rect line{37, logTop + rowHeight * i, logText - 37, rowHeight};
            g.label(line, row.first, Mono, t.muted);
            g.label({logText, line.y, w - 37 - logText, rowHeight}, row.second, Mono, t.subtle);
        }
        g.line(0, h - 62, w, t.line);
        Text note;
        // An error stays until the pointer moves to another control with a hint.
        if (!failed || (hot && hot != blamed)) {
            const HWND field = GetFocus();
            note = explanation(hot ? hot : field == hwnd && hint.empty() ? focus : 0);
            if (web && running() && (hot == CopyUrl || (!failed && focus == CopyUrl)))
                note = browserUrl(prefs.settings);
            else if (editable() && (hot == Browser || (!failed && (focus == Browser || field == edits[3]))))
                note = encrypted ? L"HTTPS uses its own port and the same VNC password."
                                 : L"HTTP is unencrypted. Turn on Encryption to use HTTPS.";
        }
        const bool error = failed && note.empty();
        if (note.empty()) note = hint;
        if (note.empty()) {
            if (managed && !client.connected())
                note = stopped ? L"The Slate VNC service is not running. Click Start server to repair it."
                               : L"Connecting to the Slate VNC service";
            else if (phase() == Phase::Starting)
                note = L"Starting the server";
            else if (phase() == Phase::Waiting)
                note = L"Waiting for the address and ports.";
            else if (typed)
                note = applies ? L"Press Enter or click Apply to use the new settings."
                               : L"Disconnect viewers to apply the new settings.";
            else if (running())
                note = locked && !managed ? L"Session locked"
                       : !sharing()
                           ? L"Waiting for a selected display"
                           : (shortened ? endpoint() + L"  ·  " : L"") +
                                 (prefs.settings.viewOnly ? L"View only" : L"Remote control") +
                                 (prefs.settings.encrypted ? L"  ·  Encrypted" : L"");
            else if (!mayChange())
                note = L"Another account on this PC manages these settings.";
            else if (!prefs.settings.password.valid() && !GetWindowTextLengthW(edits[2]))
                note = L"Set a VNC password to start sharing.";
            else
                note = changes ? L"Starting the server saves these settings."
                               : L"Ready to start  ·  " + endpoint();
        }
        g.icon(Info, 21, h - 39, 16, error ? t.red : t.muted);
        g.label({46, h - 62, w - 380, 62}, note, Small, error ? t.red : t.subtle);
        if (running())
            button(Disconnect, {w - 321, h - 48, 151, 34}, Unplug, L"Disconnect all", true, false,
                   stats.viewers > 0);
        button(Toggle, {w - 158, h - 48, 138, 34}, serverEnabled() ? Stop : Start,
               serverEnabled() ? L"Stop server" : L"Start server", true, mayToggle(), mayToggle());
    }
    // Reads the window size and returns whether anything can be drawn.
    bool measure(RECT& client) {
        GetClientRect(hwnd, &client);
        if (!initialized || !client.right || !client.bottom) return false;
        width = dip(client.right);
        height = dip(client.bottom);
        maxRows = std::max(1, (height - 508) / 68);
        return true;
    }
    // Repaints everything at once after a change that affects the text fields.
    void present() {
        RECT client{};
        if (!IsWindowVisible(hwnd) || !measure(client)) return;
        placeFields();
        HWND field = GetFocus();
        HideCaret(field);
        compose(hwnd, client.right, client.bottom, [&](HDC dc) {
            FillRect(dc, &client, fieldBrush);
            Draw draw{dc, fonts, palette()};
            paint(draw);
            for (auto h : edits) {
                if (!IsWindowVisible(h)) continue;
                POINT origin{};
                MapWindowPoints(h, hwnd, &origin, 1);
                int saved = SaveDC(dc);
                SetViewportOrgEx(dc, origin.x, origin.y, nullptr);
                SendMessageW(h, WM_PRINTCLIENT, (WPARAM)dc, PRF_CLIENT);
                RestoreDC(dc, saved);
            }
        });
        // The fields also track what they painted themselves.
        for (auto h : edits)
            RedrawWindow(h, nullptr, nullptr, RDW_INVALIDATE | RDW_NOERASE | RDW_UPDATENOW);
        ShowCaret(field);
    }
    void render() {
        RECT client{};
        const bool visible = measure(client), moved = visible && placeFields();
        PAINTSTRUCT ps{};
        HDC front = BeginPaint(hwnd, &ps);
        if (visible && !moved) {
            HDC dc = CreateCompatibleDC(front);
            HBITMAP buf = CreateCompatibleBitmap(front, client.right, client.bottom);
            auto old = SelectObject(dc, buf);
            SetBkMode(dc, TRANSPARENT);
            FillRect(dc, &client, fieldBrush);
            Draw draw{dc, fonts, palette()};
            paint(draw);
            BitBlt(front, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
            SelectObject(dc, old);
            DeleteObject(buf);
            DeleteDC(dc);
        }
        EndPaint(hwnd, &ps);
        if (moved) present();
    }
    int at(int x, int y) const {
        for (auto it = hits.rbegin(); it != hits.rend(); ++it)
            if (it->area.contains(dip(x), dip(y))) return it->id;
        return Idle;
    }
    void tab(bool previous) {
        maskPassword();
        std::vector<int> order;
        for (auto& h : hits)
            if (h.id < MinButton || h.id > CloseButton) order.push_back(h.id);
        if (order.empty()) return;
        int current = focus;
        for (int i = 0; i < 4; ++i)
            if (GetFocus() == edits[i]) current = Address + i;
        auto it = std::find(order.begin(), order.end(), current);
        int index = it == order.end() ? (previous ? int(order.size()) - 1 : 0)
                                      : (int(it - order.begin()) + (previous ? -1 : 1) + int(order.size())) %
                                            int(order.size());
        focus = order[index];
        if (focus >= Address && focus <= WebPort)
            action(focus);
        else
            SetFocus(hwnd);
        redraw();
    }
    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == taskbarCreated && taskbarCreated) {
            trayAdded = false;
            notification();
            return 0;
        }
        switch (msg) {
        case WM_NCCALCSIZE: {
            auto* r = wp ? &reinterpret_cast<NCCALCSIZE_PARAMS*>(lp)->rgrc[0] : reinterpret_cast<RECT*>(lp);
            RECT original = *r;
            auto result = DefWindowProcW(hwnd, msg, wp, lp);
            r->top = original.top + (IsZoomed(hwnd) ? r->left - original.left : 0);
            return result;
        }
        case WM_NCHITTEST: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &pt);
            RECT r{};
            GetClientRect(hwnd, &r);
            if (!PtInRect(&r, pt)) break;
            if (!IsZoomed(hwnd) && pt.y < px(4))
                return pt.x < px(9) ? HTTOPLEFT : pt.x >= r.right - px(9) ? HTTOPRIGHT : HTTOP;
            if (pt.y < px(44) && !at(pt.x, pt.y)) return HTCAPTION;
            return HTCLIENT;
        }
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
            mm->ptMinTrackSize = {px(930), px(590)};
            return 0;
        }
        case WM_DPICHANGED: {
            auto* rect = reinterpret_cast<RECT*>(lp);
            MONITORINFO mi{};
            mi.cbSize = sizeof(mi);
            GetMonitorInfoW(MonitorFromRect(rect, MONITOR_DEFAULTTONEAREST), &mi);
            if (initialized) scaling(fitDpi(HIWORD(wp), mi.rcWork));
            SetWindowPos(hwnd, nullptr, rect->left, rect->top, rect->right - rect->left,
                         rect->bottom - rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE) maskPassword();
            break;
        case WM_SIZE:
            if (wp == SIZE_MINIMIZED) maskPassword();
            if (wp != SIZE_MINIMIZED) hideWhenTrayReady = false;
            // Paint now, before Windows shows the new size with the old contents.
            if (wp != SIZE_MINIMIZED) present();
            return 0;
        case WM_PAINT:
            render();
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORSTATIC:
            SetTextColor((HDC)wp,
                         (HWND)lp == edits[3] && !prefs.settings.webPort ? palette().muted : palette().text);
            SetBkColor((HDC)wp, palette().base);
            return (LRESULT)fieldBrush;
        case WM_COMMAND:
            if (HIWORD(wp) == EN_SETFOCUS) maskPassword();
            if (HIWORD(wp) == EN_CHANGE && initialized && !settingFields) changed();
            if (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS) redraw();
            break;
        case WM_MOUSEMOVE: {
            int id = at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (id != hot) {
                hot = id;
                redraw();
            }
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&track);
            return 0;
        }
        case WM_MOUSELEAVE:
            hot = 0;
            redraw();
            return 0;
        case WM_LBUTTONDOWN:
            SetFocus(hwnd);
            focus = 0;
            pressed = at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            if (pressed != RevealPassword) maskPassword();
            if (pressed) SetCapture(hwnd);
            redraw();
            return 0;
        case WM_CAPTURECHANGED:
            pressed = 0;
            redraw();
            return 0;
        case WM_LBUTTONUP: {
            int id = pressed;
            pressed = 0;
            ReleaseCapture();
            redraw();
            if (id && id == at(GET_X_LPARAM(lp), GET_Y_LPARAM(lp))) action(id);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &pt);
            int delta = GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1 : -1;
            if (dip(pt.y) < 146 + std::min(maxRows, int(active.size())) * 68)
                firstRow -= delta;
            else
                logOffset += 3 * delta;
            redraw();
            return 0;
        }
        case WM_DISPLAYCHANGE:
        case WM_DEVICECHANGE:
            if (initialized) {
                maskPassword();
                if (server.running()) {
                    capture.pause();
                    input.clear();
                }
                SetTimer(hwnd, 2, 220, nullptr);
            }
            return msg == WM_DEVICECHANGE ? TRUE : 0;
        case WM_WTSSESSION_CHANGE:
            if (wp == WTS_SESSION_LOCK || wp == WTS_CONSOLE_DISCONNECT || wp == WTS_REMOTE_DISCONNECT) {
                locked = true;
                maskPassword();
                activateLayout();
            } else if (wp == WTS_SESSION_UNLOCK || wp == WTS_CONSOLE_CONNECT || wp == WTS_REMOTE_CONNECT) {
                locked = false;
                scan(false);
                activateLayout();
            }
            return 0;
        case WM_TIMER:
            if (wp == passwordTimer) maskPassword();
            if (wp == 1 && initialized) {
                tick();
                updates.poll();
            }
            if (wp == 4 && initialized && mayChange()) updates.hourly();
            if (wp == 3 && retries) {
                KillTimer(hwnd, 3);
                start(true);
            }
            if (wp == 2) {
                KillTimer(hwnd, 2);
                auto before = active;
                scan(false);
                if (before == active) activateLayout();
            }
            return 0;
        case WM_CLIPBOARDUPDATE:
            if (running() && !locked && prefs.settings.clipboard && viewers())
                if (auto clip = clipboardText(hwnd)) {
                    if (managed)
                        client.copy(*clip);
                    else
                        server.copy(std::move(*clip));
                }
            return 0;
        case serviceEvent:
            if (initialized) readService();
            return 0;
        case approvalEvent:
            if (initialized) approved(DWORD(wp), lp != 0);
            return 0;
        case leaveEvent:
            updates.leave();
            return 0;
        case pendingEvent:
            drain();
            return 0;
        case trayEvent:
            if (updates.handle()) {
                SetForegroundWindow(updates.handle());
                return 0;
            }
            if (lp == WM_LBUTTONUP) show();
            if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) trayMenu();
            return 0;
        case WM_ENDSESSION:
            if (wp) {
                client.send(service::FromApp::Leave);
                DestroyWindow(hwnd);
            }
            return 0;
        case WM_CLOSE:
            hideToTray();
            return 0;
        case WM_DESTROY:
            shutdown();
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    static LRESULT CALLBACK window(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        auto app = reinterpret_cast<App*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            app = static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            app->hwnd = h;
            SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)app);
        }
        return app ? app->handle(msg, wp, lp) : DefWindowProcW(h, msg, wp, lp);
    }
    int run(HINSTANCE mod) {
        WNDCLASSW cls{};
        cls.lpfnWndProc = window;
        cls.hInstance = mod;
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.lpszClassName = windowClass;
        cls.hIcon = LoadIconW(mod, MAKEINTRESOURCEW(101));
        if (!RegisterClassW(&cls)) return 1;
        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        fonts.dpi = fitDpi(dpiFor(GetDesktopWindow()), work);
        int w = std::min(int(work.right - work.left), px(1096));
        int h = std::min(int(work.bottom - work.top), px(732));
        int x = work.left + (work.right - work.left - w) / 2, y = work.top + (work.bottom - work.top - h) / 2;
        if (!CreateWindowExW(0, windowClass, L"Slate VNC", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, w, h,
                             nullptr, nullptr, mod, this))
            return 1;
        init();
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == WM_KEYDOWN) {
                if (msg.wParam == 'A' && GetKeyState(VK_CONTROL) < 0 && GetFocus() != hwnd) {
                    SendMessageW(GetFocus(), EM_SETSEL, 0, -1);
                    continue;
                }
                if (msg.wParam == VK_TAB) {
                    tab(GetKeyState(VK_SHIFT) < 0);
                    continue;
                }
                if (msg.wParam == VK_F5) {
                    scan(true);
                    continue;
                }
                if (msg.wParam == VK_ESCAPE) {
                    SendMessageW(hwnd, WM_CLOSE, 0, 0);
                    continue;
                }
                if (msg.wParam == VK_RETURN || (msg.wParam == VK_SPACE && GetFocus() == hwnd)) {
                    if (!(msg.lParam & (1L << 30))) {
                        if (GetFocus() == hwnd && focus)
                            action(focus);
                        else if (msg.wParam == VK_RETURN && serverEnabled())
                            applyFields();
                        else if (msg.wParam == VK_RETURN && editable())
                            start();
                    }
                    continue;
                }
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        return int(msg.wParam);
    }
};
// The service and the app belong together. Another copy of the app leaves the
// stage to the installed one, after updating it if that is older.
bool deferToService(const Text& line) {
    const auto program = setup::program();
    if (setup::find().presence == setup::Presence::Absent || program.empty() ||
        update::same(update::module(), program) || line.rfind(L"--update-", 0) == 0)
        return false;
    const auto installed = update::readVersion(program);
    if (installed && *installed < update::current && line.empty() &&
        MessageBoxW(nullptr,
                    (L"Slate VNC " + installed->text() +
                     L" is installed on this PC as a Windows service. "
                     L"Update it to " SLATE_VERSION L"?")
                        .c_str(),
                    L"Slate VNC", MB_ICONQUESTION | MB_YESNO) == IDYES)
        if (const auto error = setup::withApproval(nullptr, true); error && error != ERROR_CANCELLED) {
            const auto problem = update::installProblem(error);
            MessageBoxW(nullptr, (problem.reason + L"\n\n" + problem.action).c_str(), problem.title.c_str(),
                        MB_ICONWARNING);
        }
    HANDLE process = update::startProcess(program, line);
    if (!process) return false;
    CloseHandle(process);
    return true;
}
// Closes the version that this one replaces, and looks where its window is.
bool takeOver(HWND window, Launch& launch) {
    DWORD id{};
    GetWindowThreadProcessId(window, &id);
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, id);
    launch.place.length = sizeof(launch.place);
    launch.visible = IsWindowVisible(window) && GetWindowPlacement(window, &launch.place);
    launch.focused = GetForegroundWindow() == window || GetWindow(GetForegroundWindow(), GW_OWNER) == window;
    PostMessageW(window, leaveEvent, 0, 0);
    const bool closed = process && WaitForSingleObject(process, 15000) == WAIT_OBJECT_0;
    if (process) CloseHandle(process);
    return closed;
}
} // namespace
} // namespace slate
int WINAPI wWinMain(HINSTANCE mod, HINSTANCE, LPWSTR cmd, int) {
    using namespace slate;
    Launch launch{!wcscmp(cmd, L"--startup"), !wcscmp(cmd, L"--update-restored"), !wcscmp(cmd, L"--replace")};
#ifndef SLATE_UI_TEST
    DWORD code = 0;
    try {
        if (update::command(cmd, code) || service::command(cmd, code)) return int(code);
    } catch (const std::exception&) {
        return ERROR_INVALID_DATA;
    }
    if (deferToService(cmd)) return 0;
#endif
    HANDLE instance = CreateMutexW(nullptr, FALSE, L"Local\\SlateVNC.UI");
    const bool another = instance && GetLastError() == ERROR_ALREADY_EXISTS;
    HWND window = another ? FindWindowW(windowClass, nullptr) : nullptr;
    if (another && !(launch.updated && window && takeOver(window, launch))) {
        if (HWND h = launch.atLogon || launch.updated ? nullptr : window) {
            // Open it like a click on its tray icon.
            DWORD process = 0;
            GetWindowThreadProcessId(h, &process);
            AllowSetForegroundWindow(process);
            if (!PostMessageW(h, trayEvent, 0, WM_LBUTTONUP)) {
                ShowWindow(h, SW_RESTORE);
                SetForegroundWindow(h);
            }
        }
        CloseHandle(instance);
        return 0;
    }
    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR token{};
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) return 1;
    int result = 1;
    try {
        App app(launch);
        result = app.run(mod);
    } catch (const std::exception& e) {
        MessageBoxA(nullptr, e.what(), "Slate VNC", MB_ICONERROR);
    }
    Gdiplus::GdiplusShutdown(token);
    if (instance) CloseHandle(instance);
    return result;
}
