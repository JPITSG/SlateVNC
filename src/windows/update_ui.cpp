// Adapted from K1 Max Manager, copyright (c) 2026 JP IT. See licenses/keyboard.txt.
#include "update_ui.hpp"
#include <windowsx.h>

namespace slate::update {
namespace {
constexpr wchar_t key[] = L"Software\\SlateVNC";
constexpr wchar_t automaticValue[] = L"AutoCheckForUpdates", reopenValue[] = L"ReopenAfterUpdate";
enum { CheckNow = 500, Automatic, Reopen, Ignore, Apply, Exit, Inspect, CopyDetails };
constexpr int width = 584, normalFooter = 268, maxHeight = 440, footerHeight = 60;
constexpr Rect statusHeading{24, 122, 536, 21};
constexpr int messageBottom = 190;

// Owner-drawn buttons receive separate paint requests for focus, press and
// release. Present each complete control in one copy, just like the dialog.
void buffered(HDC front, const RECT& r, auto draw) {
    int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;
    HDC buffer = CreateCompatibleDC(front);
    HBITMAP image = CreateCompatibleBitmap(front, w, h);
    auto old = buffer && image ? SelectObject(buffer, image) : nullptr;
    HDC dc = old ? buffer : front;
    int saved = old ? 0 : SaveDC(front);
    if (old) SetViewportOrgEx(dc, -r.left, -r.top, nullptr);
    SetBkMode(dc, TRANSPARENT);
    draw(dc);
    if (old) {
        SetViewportOrgEx(dc, 0, 0, nullptr);
        BitBlt(front, r.left, r.top, w, h, dc, 0, 0, SRCCOPY);
        SelectObject(dc, old);
    } else if (saved)
        RestoreDC(front, saved);
    if (image) DeleteObject(image);
    if (buffer) DeleteDC(buffer);
}

void buttonText(HWND button, const wchar_t* text) {
    wchar_t currentText[100]{};
    GetWindowTextW(button, currentText, 100);
    if (wcscmp(currentText, text)) SetWindowTextW(button, text);
}

#ifndef SLATE_UI_TEST
bool option(const wchar_t* name, bool fallback) {
    DWORD value = 0, size = sizeof(value);
    return RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &value, &size) ==
                   ERROR_SUCCESS
               ? value != 0
               : fallback;
}
bool saveOption(const wchar_t* name, bool on) {
    DWORD value = on;
    return RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_DWORD, &value, sizeof(value)) == ERROR_SUCCESS;
}
#endif
} // namespace

bool Dialog::init(HWND parent, bool updated) {
    owner = parent;
#ifndef SLATE_UI_TEST
    automatic = option(automaticValue, true);
    reopen = option(reopenValue, false);
    wchar_t buffer[32]{};
    DWORD size = sizeof(buffer);
    if (RegGetValueW(HKEY_CURRENT_USER, key, L"IgnoredUpdateVersion", RRF_RT_REG_SZ, nullptr, buffer,
                     &size) == ERROR_SUCCESS)
        ignored = buffer;
    bool open = updated && reopen;
    updated |= finish(open);
    if (open) {
        available = current.text();
        status(L"Slate VNC was updated", L"The new version started successfully.", Tone::Success);
        pending = true;
    }
#endif
    return updated;
}
void Dialog::undone(DWORD error) {
    if (!applying) return;
    applying = false;
    fail(installProblem(error));
}
void Dialog::leave() {
    if (window)
        EndDialog(window, Apply);
    else
        DestroyWindow(owner);
}

void Dialog::shutdown() {
    if (window) EndDialog(window, IDCANCEL);
    if (checking()) {
        request->cancel = true;
        worker.get();
    }
    request.reset();
}

bool Dialog::setCaption(Text label) {
    if (caption == label) return false;
    caption = std::move(label);
    InvalidateRect(owner, nullptr, FALSE);
    return true;
}

void Dialog::status(Text title, Text detail, Tone style) {
    heading = std::move(title);
    message = std::move(detail);
    advice.clear();
    tone = style;
    refresh();
}

void Dialog::fail(Problem problem) {
    heading = std::move(problem.title);
    message = std::move(problem.reason);
    advice = std::move(problem.action);
    tone = Tone::Error;
    refresh();
}

// Read-only. The installer and its helpers repeat the checks.
void Dialog::inspect(bool manual) {
    const auto plan = host.access();
    blocked = plan.error != ERROR_SUCCESS;
    if (blocked) {
        auto problem = installProblem(plan.error);
        if (plan.userError) problem.reason = installProblem(plan.userError).reason + L" " + problem.reason;
        return fail(std::move(problem));
    }
    const Text access = plan.mode == InstallMode::User
                            ? L"Slate VNC can update under your account without administrator approval."
                        : plan.mode == InstallMode::PersonalAdministrator
                            ? L"Approve the update in Windows with this same administrator account."
                        : plan.mode == InstallMode::Service
                            ? L"The Slate VNC service installs updates without asking for approval."
                            : L"Installing an update requires Windows administrator approval.";
    if (manual)
        status(L"Local installation checks passed",
               access + (ready ? L" The download is ready." : L" Click Check now to check GitHub."),
               Tone::Success);
    else
        status(newer ? L"A Slate VNC update is ready" : L"Slate VNC is up to date",
               access + L" Restarting keeps your settings and the server’s on/off state.",
               newer ? Tone::Normal : Tone::Success);
}

void Dialog::hourly() {
#ifndef SLATE_UI_TEST
    if (automatic && !window && !pending && !checking()) start(true);
#endif
}

void Dialog::start(bool automaticCheck) {
    if (checking() || applying) return;
    ready = newer = blocked = unreadFailure = false;
    available.clear();
#ifdef SLATE_UI_TEST
    status(L"Preview mode", L"App updates are disabled in this preview.");
    return;
#endif
    request = std::make_unique<Request>();
    request->automatic = automaticCheck;
    request->ignored = ignored;
    try {
        worker = std::async(std::launch::async, check, std::ref(*request));
    } catch (const std::exception&) {
        request.reset();
        unreadFailure = automaticCheck;
        setCaption(automaticCheck ? L"Check failed" : L"App updates");
        fail({L"Could not start the update check", L"Slate VNC could not start the background download task.",
              L"Wait a moment and click Check now. If the problem persists, restart Slate VNC."});
        return;
    }
    setCaption(L"Checking…");
    status(L"Checking GitHub…", L"Looking for a signed Slate VNC release.");
}

void Dialog::cancel() {
    if (!checking() || request->cancel.exchange(true)) return;
    setCaption(L"Stopping…");
    status(caption, L"Discarding the download.");
}

void Dialog::progress(int percent) {
    if (!setCaption(L"Checking (" + std::to_wstring(percent) + L"%)…") || !window) return;

    // The controls and layout stay fixed throughout a download.
    constexpr wchar_t detail[] = L"Downloading Slate VNC and checking it against the signed release.";
    if (tone != Tone::Normal) return status(caption, detail);
    heading = caption;
    int bottom = statusHeading.bottom();
    if (message != detail) {
        message = detail;
        bottom = messageBottom;
    }
    RECT dirty{fonts->px(statusHeading.x), fonts->px(statusHeading.y), fonts->px(statusHeading.right()),
               fonts->px(bottom)};
    InvalidateRect(window, &dirty, FALSE);
}

void Dialog::poll() {
    if (checking()) {
        if (worker.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            int percent = request->progress;
            if (percent >= 0 && !request->cancel) progress(percent);
            return;
        }
        worker.get();
        setCaption(L"App updates");
        if (request->cancel)
            status(L"Check cancelled", L"The download was discarded.");
        else if (request->error) {
            if (request->available.size) available = request->available.version.text();
            unreadFailure = request->automatic;
            if (unreadFailure) setCaption(L"Check failed");
            fail(std::move(request->error));
        } else {
            auto version = request->available.version;
            available = version.text();
            newer = version > current;
            ready = !request->package.empty();
            pending = ready && request->automatic;
            if (ready)
                inspect(false);
            else if (!request->automatic)
                status(L"This copy is newer", L"Slate VNC cannot install an older release.");
            else
                refresh();
        }
        if (!ready) request.reset();
    }
    if (pending && !window && !locked && IsWindowEnabled(owner) && !host.viewers()) show();
}

void Dialog::click() {
    if (window) {
        SetForegroundWindow(window);
        return;
    }
    if (checking()) {
        cancel();
        return;
    }
    if (unreadFailure) {
        unreadFailure = false;
        setCaption(L"App updates");
    } else if (!pending)
        start(false);
    show();
}

void Dialog::show() {
    pending = false;
    struct alignas(DWORD) {
        DLGTEMPLATE header;
        WORD menu, cls, title;
    } layout{};
    layout.header.style = WS_POPUP | WS_CLIPCHILDREN | WS_SYSMENU;
    auto result =
        DialogBoxIndirectParamW(GetModuleHandleW(nullptr), &layout.header, owner, procedure, LPARAM(this));
    fonts.reset();
    if (result == Apply) {
        DestroyWindow(owner);
        return;
    }
    if (checking())
        cancel();
    else
        request.reset();
    ready = newer = blocked = false;
}

void Dialog::action(int id) {
    if (applying) return;
    if (id == Exit || id == IDCANCEL) {
        EndDialog(window, IDCANCEL);
        return;
    }
    if (id == CheckNow) {
        if (checking())
            cancel();
        else
            start(false);
    } else if (id == Inspect && !checking()) {
#ifndef SLATE_UI_TEST
        inspect(true);
#endif
    } else if (id == CopyDetails && !advice.empty()) {
        // Use the main window as clipboard owner so this text isn't forwarded to viewers.
        Text details = L"Slate VNC " + current.text();
        if (!available.empty()) details += L" (available " + available + L")";
        details += L"\r\n" + heading + L"\r\n" + message + L"\r\n" + advice;
        buttonText(GetDlgItem(window, CopyDetails), setText(owner, details) ? L"Copied" : L"Retry copy");
    } else if (id == Automatic) {
#ifndef SLATE_UI_TEST
        if (!saveOption(automaticValue, !automatic))
            return fail({L"Could not save automatic update settings",
                         L"Windows could not save the setting for this account.",
                         L"Check your account permissions. You can still check for updates manually."});
#endif
        automatic = !automatic;
        InvalidateRect(GetDlgItem(window, id), nullptr, FALSE);
    } else if (id == Reopen && ready && !blocked) {
#ifndef SLATE_UI_TEST
        if (!saveOption(reopenValue, !reopen))
            return fail({L"Could not save the reopen setting",
                         L"Windows could not save the setting for this account.",
                         L"Check your account permissions. You can still install the update."});
#endif
        reopen = !reopen;
        InvalidateRect(GetDlgItem(window, id), nullptr, FALSE);
    } else if (id == Ignore && ready && newer) {
#ifndef SLATE_UI_TEST
        if (RegSetKeyValueW(HKEY_CURRENT_USER, key, L"IgnoredUpdateVersion", REG_SZ, available.c_str(),
                            DWORD((available.size() + 1) * sizeof(wchar_t))) != ERROR_SUCCESS)
            return fail({L"Could not ignore this release",
                         L"Windows could not save your preference for this account.",
                         L"Check your account permissions. This release may appear again."});
#endif
        ignored = available;
        EndDialog(window, Ignore);
    } else if (id == Apply && ready && !blocked && request && !checking()) {
#ifndef SLATE_UI_TEST
        if (locked)
            return fail({L"The desktop is locked", L"Slate VNC only installs updates on an unlocked desktop.",
                         L"Unlock Windows and try again."});
        if (host.viewers()) return fail(installProblem(viewersConnected));
        applying = true;
        status(L"Preparing restart…", L"Checking the downloaded file before replacing Slate VNC.");
        UpdateWindow(window);
        auto result = host.install(window, request->package, reopen);
        if (result == ERROR_IO_PENDING)
            return status(L"Restarting Slate VNC…", L"The service is installing the update.");
        if (!result) {
            EndDialog(window, Apply);
            return;
        }
        applying = false;
        if (result == ERROR_CANCELLED)
            return status(L"Update cancelled",
                          L"Windows approval was cancelled. Your current copy is unchanged.");
        fail(installProblem(result));
#endif
    }
}

// Places the controls and returns the bounds the window needs for them.
RECT Dialog::layout() {
    const int optionsHeight = ready && !blocked ? 77 : 55;
    int nextFooter = normalFooter;
    if (!advice.empty()) {
        // Use the same font and line wrapping as paint(), including at fractional DPI.
        HDC dc = GetDC(window);
        auto old = SelectObject(dc, fonts->font[Body]);
        auto lines = [&](const Text& text) {
            RECT r{0, 0, fonts->px(560) - fonts->px(24), 0};
            DrawTextW(dc, text.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
            return fonts->dip(r.bottom);
        };
        actionTop = 147 + lines(message) + 16;
        nextFooter = actionTop + 25 + lines(advice) + 20 + optionsHeight;
        SelectObject(dc, old);
        ReleaseDC(window, dc);
    }
    RECT bounds{};
    GetWindowRect(window, &bounds);
    if (footer != nextFooter) {
        HWND anchorWindow = footer ? window : owner;
        RECT anchor{};
        GetWindowRect(anchorWindow, &anchor);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(MonitorFromWindow(anchorWindow, MONITOR_DEFAULTTONEAREST), &mi);
        auto area = mi.rcWork;
        if (!footer && IsIconic(owner)) anchor = area;
        int w = fonts->px(width), h = fonts->px(nextFooter + footerHeight);
        auto x =
            std::clamp((anchor.left + anchor.right - w) / 2, area.left, std::max(area.left, area.right - w));
        // Center it once, then keep the top in place when the height changes.
        auto y = std::clamp(footer ? anchor.top : (anchor.top + anchor.bottom - h) / 2, area.top,
                            std::max(area.top, area.bottom - h));
        footer = nextFooter;
        bounds = {x, y, x + w, y + h};
    }
    // Move or show controls only when their bounds or visibility change.
    auto place = [&](int id, Rect r, bool visible = true) {
        HWND child = GetDlgItem(window, id);
        bool shown = (GetWindowLongW(child, GWL_STYLE) & WS_VISIBLE) != 0;
        if (!visible && !shown) return;
        int x = fonts->px(r.x), y = fonts->px(r.y), w = fonts->px(r.w), h = fonts->px(r.h);
        RECT bounds{};
        GetWindowRect(child, &bounds);
        MapWindowPoints(nullptr, window, reinterpret_cast<POINT*>(&bounds), 2);
        if (shown == visible && bounds.left == x && bounds.top == y && bounds.right == x + w &&
            bounds.bottom == y + h)
            return;
        SetWindowPos(child, nullptr, x, y, w, h,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOREDRAW |
                         (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    };
    const bool canInstall = ready && !blocked;
    const int optionsTop = advice.empty() ? 191 : footer - optionsHeight;
    place(Exit, {width - 47, 1, 46, 42});
    place(Inspect, {416, 68, 144, 32});
    place(CopyDetails, {432, optionsTop, 128, 32}, !advice.empty());
    place(Automatic, {22, optionsTop, 396, 32});
    place(Reopen, {22, optionsTop + 32, 445, 32}, canInstall);
    place(CheckNow, {20, footer + 14, 122, 32});
    place(Ignore, {147, footer + 14, 124, 32}, canInstall && newer);
    place(IDCANCEL, {canInstall ? 276 : 464, footer + 14, 100, 32});
    place(Apply, {384, footer + 14, 180, 32}, canInstall);
    return bounds;
}

void Dialog::present(const RECT& bounds) {
    compose(
        window, bounds.right - bounds.left, bounds.bottom - bounds.top,
        [&](HDC dc) {
            paint(dc);
            for (HWND child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
                if (!(GetWindowLongW(child, GWL_STYLE) & WS_VISIBLE)) continue;
                DRAWITEMSTRUCT item{};
                item.CtlID = UINT(GetDlgCtrlID(child));
                item.hwndItem = child;
                if (!IsWindowEnabled(child)) item.itemState |= ODS_DISABLED;
                if (GetFocus() == child) item.itemState |= ODS_FOCUS;
                if (SendMessageW(child, BM_GETSTATE, 0, 0) & BST_PUSHED) item.itemState |= ODS_SELECTED;
                GetClientRect(child, &item.rcItem);
                POINT origin{};
                MapWindowPoints(child, window, &origin, 1);
                SetViewportOrgEx(dc, origin.x, origin.y, nullptr);
                drawButton(dc, item);
                SetViewportOrgEx(dc, 0, 0, nullptr);
            }
        },
        [&] {
            RECT now{};
            GetWindowRect(window, &now);
            if (!EqualRect(&now, &bounds))
                SetWindowPos(window, nullptr, bounds.left, bounds.top, bounds.right - bounds.left,
                             bounds.bottom - bounds.top, SWP_NOZORDER | SWP_NOACTIVATE);
        });
}

void Dialog::refresh() {
    if (!window) return;
    // Buttons repaint themselves for each change. Show the finished result instead.
    composing = true;
    auto button = [&](int id) { return GetDlgItem(window, id); };
    auto enable = [&](int id, bool enabled) {
        HWND child = button(id);
        if (bool(IsWindowEnabled(child)) != enabled) EnableWindow(child, enabled);
    };
    buttonText(button(CheckNow),
               checking() ? (request->cancel ? L"Stopping…" : L"Stop check") : L"Check now");
    buttonText(button(Apply), newer ? L"Install and restart" : L"Reinstall and restart");
    buttonText(button(CopyDetails), L"Copy details");
    for (int id : {Automatic, Reopen, Ignore, Apply, Exit})
        enable(id, !applying);
    enable(IDCANCEL, !applying);
    enable(CheckNow, !applying && !(checking() && request->cancel));
    enable(Inspect, !applying && !checking());
    const RECT bounds = layout();
    composing = false;
    present(bounds);
}

void Dialog::paint(HDC dc) {
    const auto& t = palette();
    Draw g{dc, *fonts, t};
    g.box({0, 0, width, footer + footerHeight}, 0, t.base, t.edge);
    g.label({24, 9, 465, 28}, L"App updates", Heading, t.text);
    g.line(1, 43, width - 2, t.line);
    g.label({24, 62, 176, 18}, L"Installed Slate VNC", Small, t.subtle);
    g.label({214, 62, 188, 18}, L"Available on GitHub", Small, t.subtle);
    g.label({24, 83, 176, 28}, current.text(), Heading, t.text);
    g.label({214, 83, 188, 28}, available.empty() ? L"—" : available, Heading, t.text);
    g.label(statusHeading, heading, Strong,
            tone == Tone::Error     ? t.red
            : tone == Tone::Success ? t.green
                                    : t.text);
    auto paragraph = [&](int top, int bottom, const Text& text) {
        RECT area{g.px(24), g.px(top), g.px(560), g.px(bottom)};
        SelectObject(dc, fonts->font[Body]);
        SetTextColor(dc, t.subtle);
        DrawTextW(dc, text.c_str(), -1, &area, DT_WORDBREAK | DT_NOPREFIX);
    };
    paragraph(147, advice.empty() ? messageBottom : actionTop, message);
    if (!advice.empty()) {
        g.label({24, actionTop, 536, 21}, L"What to do", Strong, t.text);
        paragraph(actionTop + 25, footer - 54, advice);
    }
    g.box({1, footer, width - 2, footerHeight - 1}, 0, t.panel);
    g.line(1, footer, width - 2, t.line);
}

void Dialog::drawButton(HDC dc, const DRAWITEMSTRUCT& item) {
    auto id = item.CtlID;
    const auto& t = palette();
    bool down = item.itemState & ODS_SELECTED, focus = item.itemState & ODS_FOCUS,
         disabled = item.itemState & ODS_DISABLED;
    bool checkbox = id == Automatic || id == Reopen;
    bool primary = id == Apply, stop = id == CheckNow && checking();
    int w = fonts->dip(item.rcItem.right), h = fonts->dip(item.rcItem.bottom);
    Draw g{dc, *fonts, t};
    auto fg = disabled ? t.muted : primary ? t.onButton : stop ? t.red : t.text;
    auto bg = checkbox || id == Exit ? t.base : t.panel;
    SetDCBrushColor(dc, bg);
    FillRect(dc, &item.rcItem, (HBRUSH)GetStockObject(DC_BRUSH));
    wchar_t text[100]{};
    GetWindowTextW(item.hwndItem, text, 100);
    if (id == Exit) {
        if (down) g.box({0, 0, w, h}, 0, t.red);
        g.icon(Close, (w - 16) / 2, (h - 16) / 2, 16, down ? RGB(255, 255, 255) : fg);
    } else if (checkbox) {
        bool on = id == Automatic ? automatic : reopen;
        g.box({2, 8, 16, 16}, 4, on ? fg : t.base, focus ? t.focus : on ? fg : t.edge);
        if (on) g.icon(Check, 3, 9, 14, t.base);
        g.label({26, 0, w - 26, h}, text, Small, fg);
    } else {
        auto fill = primary ? (down ? t.subtle : t.button) : (down ? t.hover : t.base);
        g.box({0, 0, w, h}, 7, fill, focus ? t.focus : primary ? fill : t.edge);
        auto icon = primary             ? Download
                    : id == CheckNow    ? (stop ? Stop : Refresh)
                    : id == CopyDetails ? Copy
                                        : None;
        if (icon != None) {
            int x = (w - g.width(text, Medium) - 22) / 2;
            g.icon(icon, x, (h - 16) / 2, 16, fg);
            g.label({x + 22, 0, w - x - 22, h}, text, Medium, fg);
        } else
            g.label({0, 0, w, h}, text, Medium, fg, DT_CENTER);
    }
}

INT_PTR CALLBACK Dialog::procedure(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<Dialog*>(GetWindowLongPtrW(hwnd, DWLP_USER));
    if (msg == WM_INITDIALOG) {
        self = reinterpret_cast<Dialog*>(lp);
        SetWindowLongPtrW(hwnd, DWLP_USER, lp);
        self->window = hwnd;
        self->footer = 0;
        self->fonts = std::make_unique<Fonts>();
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(MonitorFromWindow(self->owner, MONITOR_DEFAULTTONEAREST), &mi);
        const auto area = mi.rcWork;
        self->fonts->reset(std::min({dpiFor(self->owner), int(area.right - area.left) * 96 / width,
                                     int(area.bottom - area.top) * 96 / maxHeight}));
        SetWindowTextW(hwnd, L"Slate VNC · App updates");
        auto button = [&](int id, const wchar_t* name) {
            CreateWindowExW(0, L"BUTTON", name,
                            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | (id == Exit ? 0 : WS_TABSTOP), 0, 0, 0, 0,
                            hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
        };
        button(Exit, L"Close");
        button(Inspect, L"Check installation");
        button(CopyDetails, L"Copy details");
        button(Automatic, L"Check automatically at startup and every hour");
        button(Reopen, L"Reopen App updates after restart");
        button(CheckNow, L"Check now");
        button(Ignore, L"Ignore this version");
        button(IDCANCEL, L"Close");
        button(Apply, L"Install and restart");
        self->refresh();
        SendMessageW(hwnd, DM_SETDEFID, IDCANCEL, 0);
        SetFocus(GetDlgItem(hwnd, IDCANCEL));
        reveal(hwnd, SW_SHOWNORMAL, [&] { self->refresh(); });
        return FALSE;
    }
    if (!self) return FALSE;
    switch (msg) {
    case WM_NCHITTEST: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd, &p);
        if (p.y < self->fonts->px(44) && p.x < self->fonts->px(width - 47)) {
            SetWindowLongPtrW(hwnd, DWLP_MSGRESULT, HTCAPTION);
            return TRUE;
        }
        break;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == IDCANCEL ||
            (HIWORD(wp) == BN_CLICKED && lp && HWND(lp) == GetDlgItem(hwnd, id) && IsWindowEnabled(HWND(lp))))
            self->action(id);
        return TRUE;
    }
    case WM_CLOSE:
        self->action(IDCANCEL);
        return TRUE;
    case WM_ERASEBKGND:
        return TRUE;
    case WM_CTLCOLORBTN:
        // The buffered button paints its entire background, including the corners.
        return reinterpret_cast<INT_PTR>(GetStockObject(NULL_BRUSH));
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC front = BeginPaint(hwnd, &ps);
        buffered(front, ps.rcPaint, [&](HDC dc) { self->paint(dc); });
        EndPaint(hwnd, &ps);
        return TRUE;
    }
    case WM_DRAWITEM: {
        if (self->composing) return TRUE;
        const auto& item = *reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
        buffered(item.hDC, item.rcItem, [&](HDC dc) { self->drawButton(dc, item); });
        return TRUE;
    }
    case WM_DESTROY:
        self->window = nullptr;
        return TRUE;
    }
    return FALSE;
}
} // namespace slate::update
