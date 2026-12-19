// Adapted from K1 Max Manager, copyright (c) 2026 JP IT. See licenses/keyboard.txt.
#include "update_ui.hpp"
#include <windowsx.h>

namespace slate::update {
namespace {
constexpr wchar_t key[] = L"Software\\SlateVNC";
enum { CheckNow = 500, Automatic, Reopen, Ignore, Apply, Exit, Inspect, CopyDetails };
constexpr int width = 584, normalFooter = 268, maxHeight = 440, footerHeight = 60;
constexpr Rect statusHeading{24, 122, 536, 21};
constexpr int messageBottom = 190;
} // namespace

void Dialog::init(HWND parent, bool restored) {
    owner = parent;
#ifdef SLATE_UI_TEST
    (void)restored;
#else
    DWORD value = 1, size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, key, L"AutoCheckForUpdates", RRF_RT_REG_DWORD, nullptr, &value,
                     &size) == ERROR_SUCCESS)
        automatic = value != 0;
    wchar_t buffer[32]{};
    size = sizeof(buffer);
    if (RegGetValueW(HKEY_CURRENT_USER, key, L"IgnoredUpdateVersion", RRF_RT_REG_SZ, nullptr, buffer,
                     &size) == ERROR_SUCCESS)
        ignored = buffer;
    bool open = false;
    if (finish(open)) {
        if (open) {
            available = current.text();
            status(L"Slate VNC was updated", L"The new version started successfully. Sharing is stopped.",
                   Tone::Success);
            pending = true;
        }
    } else if (!restored)
        hourly();
#endif
}

void Dialog::shutdown() {
    if (window) EndDialog(window, IDCANCEL);
    if (checking()) {
        request->cancel = true;
        worker.get();
    }
    request.reset();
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
    const auto plan = checkInstallation();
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
                            : L"Installing an update requires Windows administrator approval.";
    if (manual)
        status(L"Local installation checks passed",
               access + (ready ? L" The download is ready." : L" Click Check now to check GitHub."),
               Tone::Success);
    else
        status(newer ? L"A Slate VNC update is ready" : L"Slate VNC is up to date",
               access + L" Sharing will stop on restart. Your settings will be kept.",
               newer ? Tone::Normal : Tone::Success);
}

void Dialog::hourly() {
#ifndef SLATE_UI_TEST
    if (automatic && !window && !pending && !checking()) start(true);
#endif
}

void Dialog::start(bool automaticCheck) {
    if (checking() || applying) return;
    ready = newer = reopen = blocked = unreadFailure = false;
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
        caption = automaticCheck ? L"Check failed" : L"App updates";
        fail({L"Could not start the update check", L"Slate VNC could not start the background download task.",
              L"Wait a moment and click Check now. If the problem persists, restart Slate VNC."});
        return;
    }
    caption = L"Checking…";
    status(L"Checking GitHub…", L"Looking for a signed Slate VNC release.");
}

void Dialog::cancel() {
    if (!checking() || request->cancel.exchange(true)) return;
    caption = L"Stopping…";
    status(caption, L"Discarding the download.");
}

void Dialog::progress(int percent) {
    Text label = L"Checking (" + std::to_wstring(percent) + L"%)…";
    if (caption == label) return;
    caption = std::move(label);
    InvalidateRect(owner, nullptr, FALSE);
    if (!window) return;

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
        caption = L"App updates";
        if (request->cancel)
            status(L"Check cancelled", L"The download was discarded.");
        else if (request->error) {
            if (request->available.size) available = request->available.version.text();
            unreadFailure = request->automatic;
            if (unreadFailure) caption = L"Check failed";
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
    if (pending && !window && !locked && IsWindowEnabled(owner) && !server.stats().viewers) show();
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
        caption = L"App updates";
    } else if (!pending)
        start(false);
    show();
}

void Dialog::show() {
    pending = false;
    reopen = false;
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
        SetWindowTextW(GetDlgItem(window, CopyDetails), setText(owner, details) ? L"Copied" : L"Retry copy");
    } else if (id == Automatic) {
        DWORD value = !automatic;
#ifndef SLATE_UI_TEST
        if (RegSetKeyValueW(HKEY_CURRENT_USER, key, L"AutoCheckForUpdates", REG_DWORD, &value,
                            sizeof(value)) != ERROR_SUCCESS)
            return fail({L"Could not save automatic update settings",
                         L"Windows could not save the setting for this account.",
                         L"Check your account permissions. You can still check for updates manually."});
#endif
        automatic = value != 0;
        refresh();
    } else if (id == Reopen && ready && !blocked) {
        reopen = !reopen;
        refresh();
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
        if (server.stats().viewers)
            return fail({L"Viewers are still connected",
                         L"Restarting Slate VNC would disconnect active viewers.",
                         L"Wait for viewers to leave or disconnect them before installing."});
        applying = true;
        status(L"Preparing restart…", L"Checking the downloaded file before replacing Slate VNC.");
        UpdateWindow(window);
        auto result = install(window, request->package, reopen);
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

void Dialog::layout() {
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
        auto y =
            std::clamp((anchor.top + anchor.bottom - h) / 2, area.top, std::max(area.top, area.bottom - h));
        footer = nextFooter;
        SetWindowPos(window, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    auto move = [&](int id, int x, int y, int w, int h = 32) {
        MoveWindow(GetDlgItem(window, id), fonts->px(x), fonts->px(y), fonts->px(w), fonts->px(h), TRUE);
    };
    move(Exit, width - 47, 1, 46, 42);
    move(Inspect, 416, 68, 144);
    const int optionsTop = advice.empty() ? 191 : footer - optionsHeight;
    move(CopyDetails, 432, optionsTop, 128);
    move(Automatic, 22, optionsTop, 396);
    move(Reopen, 22, optionsTop + 32, 445);
    move(CheckNow, 20, footer + 14, 122);
    move(Ignore, 147, footer + 14, 124);
    move(IDCANCEL, ready && !blocked ? 276 : 464, footer + 14, 100);
    move(Apply, 384, footer + 14, 180);
}

void Dialog::refresh() {
    InvalidateRect(owner, nullptr, FALSE);
    if (!window) return;
    auto button = [&](int id) { return GetDlgItem(window, id); };
    SetWindowTextW(button(CheckNow),
                   checking() ? (request->cancel ? L"Stopping…" : L"Stop check") : L"Check now");
    SetWindowTextW(button(Apply), newer ? L"Install and restart" : L"Reinstall and restart");
    for (int id : {Automatic, Reopen, Ignore, Apply, Exit})
        EnableWindow(button(id), !applying);
    EnableWindow(button(IDCANCEL), !applying);
    EnableWindow(button(CheckNow), !applying && !(checking() && request->cancel));
    EnableWindow(button(Inspect), !applying && !checking());
    SetWindowTextW(button(CopyDetails), L"Copy details");
    ShowWindow(button(CopyDetails), advice.empty() ? SW_HIDE : SW_SHOWNA);
    ShowWindow(button(Reopen), ready && !blocked ? SW_SHOWNA : SW_HIDE);
    ShowWindow(button(Apply), ready && !blocked ? SW_SHOWNA : SW_HIDE);
    ShowWindow(button(Ignore), ready && newer ? SW_SHOWNA : SW_HIDE);
    layout();
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void Dialog::paint() {
    PAINTSTRUCT ps{};
    HDC front = BeginPaint(window, &ps);
    // Present the background and new text together, even for a single changing line.
    const auto& r = ps.rcPaint;
    int w = r.right - r.left, h = r.bottom - r.top;
    HDC buffer = CreateCompatibleDC(front);
    HBITMAP image = CreateCompatibleBitmap(front, w, h);
    auto old = buffer && image ? SelectObject(buffer, image) : nullptr;
    HDC dc = old ? buffer : front;
    if (old) SetViewportOrgEx(dc, -r.left, -r.top, nullptr);
    SetBkMode(dc, TRANSPARENT);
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
    if (old) {
        SetViewportOrgEx(dc, 0, 0, nullptr);
        BitBlt(front, r.left, r.top, w, h, dc, 0, 0, SRCCOPY);
        SelectObject(dc, old);
    }
    if (image) DeleteObject(image);
    if (buffer) DeleteDC(buffer);
    EndPaint(window, &ps);
}

void Dialog::drawButton(DRAWITEMSTRUCT& item) {
    auto id = item.CtlID;
    const auto& t = palette();
    bool down = item.itemState & ODS_SELECTED, focus = item.itemState & ODS_FOCUS,
         disabled = item.itemState & ODS_DISABLED;
    bool checkbox = id == Automatic || id == Reopen;
    bool primary = id == Apply, stop = id == CheckNow && checking();
    int w = fonts->dip(item.rcItem.right), h = fonts->dip(item.rcItem.bottom);
    Draw g{item.hDC, *fonts, t};
    SetBkMode(g.dc, TRANSPARENT);
    auto fg = disabled ? t.muted : primary ? t.onButton : stop ? t.red : t.text;
    auto bg = checkbox || id == Exit ? t.base : t.panel;
    g.box({0, 0, w, h}, 0, bg);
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
        if (focus) g.line(26, 25, g.width(text, Small), t.focus);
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
    case WM_PAINT:
        self->paint();
        return TRUE;
    case WM_DRAWITEM:
        self->drawButton(*reinterpret_cast<DRAWITEMSTRUCT*>(lp));
        return TRUE;
    case WM_DESTROY:
        self->window = nullptr;
        return TRUE;
    }
    return FALSE;
}
} // namespace slate::update
