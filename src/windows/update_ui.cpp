// Adapted from K1 Max Manager, copyright (c) 2026 JP IT. See licenses/keyboard.txt.
#include "update_ui.hpp"
#include <windowsx.h>

namespace slate::update {
namespace {
constexpr wchar_t key[] = L"Software\\SlateVNC";
enum { CheckNow = 500, Automatic, Reopen, Ignore, Apply, Exit };
constexpr int width = 584, footer = 268, height = footer + 60;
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
    tone = style;
    refresh();
}

void Dialog::hourly() {
#ifndef SLATE_UI_TEST
    if (automatic && !window && !pending && !checking()) start(true);
#endif
}

void Dialog::start(bool automaticCheck) {
    if (checking() || applying) return;
    ready = newer = reopen = false;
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
        status(L"Could not start the update check", L"Try again in a moment.", Tone::Error);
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

void Dialog::poll() {
    if (checking()) {
        if (worker.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            int progress = request->progress;
            if (progress >= 0 && !request->cancel) {
                Text label = L"Checking (" + std::to_wstring(progress) + L"%)…";
                if (caption != label) {
                    caption = label;
                    status(caption, L"Downloading Slate VNC and checking it against the signed release.");
                }
            }
            return;
        }
        worker.get();
        caption = L"App updates";
        if (request->cancel)
            status(L"Check cancelled", L"The download was discarded.");
        else if (!request->error.empty())
            status(L"Could not check for updates", request->error, Tone::Error);
        else {
            auto version = request->available.version;
            available = version.text();
            newer = version > current;
            ready = !request->package.empty();
            pending = ready && request->automatic;
            if (ready)
                status(newer ? L"A Slate VNC update is ready" : L"Slate VNC is up to date",
                       L"Slate VNC will restart with sharing stopped. Your saved settings will be kept. "
                       L"Windows may ask for approval.",
                       newer ? Tone::Normal : Tone::Success);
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
    if (!pending) start(false);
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
    ready = newer = false;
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
    } else if (id == Automatic) {
        DWORD value = !automatic;
#ifndef SLATE_UI_TEST
        if (RegSetKeyValueW(HKEY_CURRENT_USER, key, L"AutoCheckForUpdates", REG_DWORD, &value,
                            sizeof(value)) != ERROR_SUCCESS)
            return status(L"Could not save your preference", L"Check your Windows account permissions.",
                          Tone::Error);
#endif
        automatic = value != 0;
        refresh();
    } else if (id == Reopen && ready) {
        reopen = !reopen;
        refresh();
    } else if (id == Ignore && ready && newer) {
#ifndef SLATE_UI_TEST
        if (RegSetKeyValueW(HKEY_CURRENT_USER, key, L"IgnoredUpdateVersion", REG_SZ, available.c_str(),
                            DWORD((available.size() + 1) * sizeof(wchar_t))) != ERROR_SUCCESS)
            return status(L"Could not save your preference", L"This release may appear again.", Tone::Error);
#endif
        ignored = available;
        EndDialog(window, Ignore);
    } else if (id == Apply && ready && request && !checking()) {
#ifndef SLATE_UI_TEST
        if (locked || server.stats().viewers)
            return status(L"Sharing is active",
                          L"Unlock the desktop and disconnect viewers before installing.", Tone::Error);
        applying = true;
        status(L"Preparing restart…", L"Checking the downloaded file before replacing Slate VNC.");
        UpdateWindow(window);
        auto result = install(window, request->package, reopen);
        if (!result) {
            EndDialog(window, Apply);
            return;
        }
        applying = false;
        switch (result) {
        case portableAdmin:
            return status(L"Portable copy running as administrator",
                          L"Exit from the tray. Open SlateVNC.exe normally in a folder you can write to, "
                          L"then try again.",
                          Tone::Error);
        case unsafeFolderOwner:
        case unsafeFileOwner:
            return status(result == unsafeFolderOwner ? L"Untrusted owner of the SlateVNC folder"
                                                      : L"Untrusted owner of SlateVNC.exe",
                          L"Ask an administrator to reinstall in a fresh SlateVNC folder under Program Files "
                          L"or run a portable copy in your own folder.",
                          Tone::Error);
        case unsafeFolderPermissions:
        case unsafeFilePermissions:
            return status(result == unsafeFolderPermissions ? L"Unsafe permissions on the SlateVNC folder"
                                                            : L"Unsafe permissions on SlateVNC.exe",
                          L"Ask an administrator to restore Program Files permissions. Only administrators "
                          L"and trusted system accounts should have write access.",
                          Tone::Error);
        case cannotInspectInstall:
            return status(L"Could not verify the installation",
                          L"Check that the SlateVNC folder in Program Files is not a link and that you can "
                          L"read its permissions.",
                          Tone::Error);
        case ERROR_BAD_PATHNAME:
            return status(L"Unexpected application path",
                          L"Use the name SlateVNC.exe and run the actual file instead of a symbolic link.",
                          Tone::Error);
        case ERROR_CANCELLED:
            return status(L"Update cancelled",
                          L"Windows approval was cancelled. Your current copy is unchanged.");
        case approvalDenied:
        case ERROR_ELEVATION_REQUIRED:
            return status(
                L"Windows blocked administrator approval",
                L"Ask your administrator to check the elevation policy or install the update manually.",
                Tone::Error);
        case cannotVerifyParent:
        case cannotRestartAsUser:
            return status(result == cannotVerifyParent ? L"Could not verify the running copy"
                                                       : L"Could not prepare a restart as your account",
                          L"Exit from the tray and reopen Slate VNC normally. If this keeps happening, "
                          L"install the update manually.",
                          Tone::Error);
        default:
            return status(L"Could not prepare the update",
                          L"Windows error " + std::to_wstring(result) +
                              L". Check folder permissions and try again.",
                          Tone::Error);
        }
#endif
    }
}

void Dialog::layout() {
    auto move = [&](int id, int x, int y, int w, int h = 32) {
        MoveWindow(GetDlgItem(window, id), fonts->px(x), fonts->px(y), fonts->px(w), fonts->px(h), TRUE);
    };
    move(Exit, width - 47, 1, 46, 42);
    move(Automatic, 22, 191, 460);
    move(Reopen, 22, 223, 445);
    move(CheckNow, 20, footer + 14, 122);
    move(Ignore, 147, footer + 14, 124);
    move(IDCANCEL, ready ? 276 : 464, footer + 14, 100);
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
    ShowWindow(button(Reopen), ready ? SW_SHOWNA : SW_HIDE);
    ShowWindow(button(Apply), ready ? SW_SHOWNA : SW_HIDE);
    ShowWindow(button(Ignore), ready && newer ? SW_SHOWNA : SW_HIDE);
    layout();
    RedrawWindow(window, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

void Dialog::paint() {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(window, &ps);
    SetBkMode(dc, TRANSPARENT);
    const auto& t = palette();
    Draw g{dc, *fonts, t};
    g.box({0, 0, width, height}, 0, t.base, t.edge);
    g.label({24, 9, 465, 28}, L"App updates", Heading, t.text);
    g.line(1, 43, width - 2, t.line);
    g.label({24, 62, 220, 18}, L"Installed Slate VNC", Small, t.subtle);
    g.label({300, 62, 240, 18}, L"Available on GitHub", Small, t.subtle);
    g.label({24, 83, 220, 28}, current.text(), Heading, t.text);
    g.label({300, 83, 240, 28}, available.empty() ? L"—" : available, Heading, t.text);
    g.label({24, 122, 536, 21}, heading, Strong,
            tone == Tone::Error     ? t.red
            : tone == Tone::Success ? t.green
                                    : t.text);
    RECT paragraph{g.px(24), g.px(147), g.px(560), g.px(190)};
    SelectObject(dc, fonts->font[Body]);
    SetTextColor(dc, t.subtle);
    DrawTextW(dc, message.c_str(), -1, &paragraph, DT_WORDBREAK | DT_NOPREFIX);
    g.box({1, footer, width - 2, height - footer - 1}, 0, t.panel);
    g.line(1, footer, width - 2, t.line);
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
        auto icon = primary ? Download : id == CheckNow ? (stop ? Stop : Refresh) : None;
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
        self->fonts = std::make_unique<Fonts>();
        SetWindowTextW(hwnd, L"Slate VNC · App updates");
        RECT ownerRect{};
        GetWindowRect(self->owner, &ownerRect);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(MonitorFromWindow(self->owner, MONITOR_DEFAULTTONEAREST), &mi);
        auto area = mi.rcWork;
        if (IsIconic(self->owner)) ownerRect = area;
        auto& fonts = *self->fonts;
        int dpi = dpiFor(self->owner);
        fonts.reset(std::min(
            {dpi, int(area.right - area.left) * 96 / width, int(area.bottom - area.top) * 96 / height}));
        int w = fonts.px(width), h = fonts.px(height);
        auto x = std::clamp((ownerRect.left + ownerRect.right - w) / 2, area.left, area.right - w);
        auto y = std::clamp((ownerRect.top + ownerRect.bottom - h) / 2, area.top, area.bottom - h);
        SetWindowPos(hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        auto button = [&](int id, const wchar_t* name) {
            CreateWindowExW(0, L"BUTTON", name,
                            WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | (id == Exit ? 0 : WS_TABSTOP), 0, 0, 0, 0,
                            hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
        };
        button(Exit, L"Close");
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
