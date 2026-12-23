#include "platform.hpp"
#include <iphlpapi.h>
#include <shellapi.h>
#include <wincrypt.h>
#include <wtsapi32.h>
#include <cstring>
#include <array>
#include <stdexcept>
#include <vector>

namespace slate {
namespace {
constexpr auto keyPath = L"Software\\SlateVNC";
constexpr auto runKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
struct Registry {
    HKEY key = nullptr;
    explicit Registry(const wchar_t* path) {
        RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr);
    }
    ~Registry() {
        if (key) RegCloseKey(key);
    }
};
struct Secret {
    DATA_BLOB blob{};
    ~Secret() {
        if (blob.pbData) {
            SecureZeroMemory(blob.pbData, blob.cbData);
            LocalFree(blob.pbData);
        }
    }
};
// Keep each value in one DPAPI blob for this Windows account, so a failure
// cannot leave it partially updated. Wipes the data it was given.
bool protect(const wchar_t* name, void* data, size_t size) {
    Registry r(keyPath);
    DATA_BLOB plain{DWORD(size), static_cast<BYTE*>(data)};
    Secret secret;
    bool encrypted = CryptProtectData(&plain, L"Slate VNC", nullptr, nullptr, nullptr,
                                      CRYPTPROTECT_UI_FORBIDDEN, &secret.blob);
    SecureZeroMemory(data, size);
    return r.key && encrypted &&
           RegSetValueExW(r.key, name, 0, REG_BINARY, secret.blob.pbData, secret.blob.cbData) ==
               ERROR_SUCCESS;
}
bool unprotect(const wchar_t* name, Secret& secret) {
    Bytes raw(65536);
    DWORD size = DWORD(raw.size());
    if (RegGetValueW(HKEY_CURRENT_USER, keyPath, name, RRF_RT_REG_BINARY, nullptr, raw.data(), &size) !=
        ERROR_SUCCESS)
        return false;
    DATA_BLOB data{size, raw.data()};
    return CryptUnprotectData(&data, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN,
                              &secret.blob);
}
Text startupCommand() {
    wchar_t path[32768]{};
    DWORD n = GetModuleFileNameW(nullptr, path, 32768);
    if (!n || n >= 32768) return {};
    return L"\"" + Text(path) + L"\" --startup";
}
Text startupEntry() {
    wchar_t cmd[32768]{};
    DWORD len = sizeof(cmd);
    return RegGetValueW(HKEY_CURRENT_USER, runKey, L"SlateVNC", RRF_RT_REG_SZ, nullptr, cmd, &len) ==
                   ERROR_SUCCESS
               ? cmd
               : L"";
}
} // namespace

bool startsAtSignIn() {
    return !startupEntry().empty();
}
bool autoStart() {
    const auto entry = startupEntry();
    return !entry.empty() && entry == startupCommand();
}
bool autoStart(bool enabled) {
    Registry r(runKey);
    if (!r.key) return false;
    if (!enabled) {
        auto rc = RegDeleteValueW(r.key, L"SlateVNC");
        return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND;
    }
    Text cmd = startupCommand();
    return !cmd.empty() && cmd.size() <= 260 &&
           RegSetValueExW(r.key, L"SlateVNC", 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                          DWORD((cmd.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

bool darkTheme() {
    DWORD value = 0, size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, keyPath, L"Dark", RRF_RT_REG_DWORD, nullptr, &value, &size) ==
        ERROR_SUCCESS)
        return value != 0;
    return RegGetValueW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size) == ERROR_SUCCESS &&
           !value;
}
void setDark(bool dark) {
    Registry r(keyPath);
    DWORD v = dark;
    if (r.key) RegSetValueExW(r.key, L"Dark", 0, REG_DWORD, reinterpret_cast<BYTE*>(&v), sizeof(v));
}

bool encryption() {
    DWORD value = 0, size = sizeof(value);
    auto rc =
        RegGetValueW(HKEY_CURRENT_USER, keyPath, L"Encryption", RRF_RT_REG_DWORD, nullptr, &value, &size);
    // A choice that exists but cannot be read must not expose the desktop.
    return rc == ERROR_SUCCESS ? value != 0 : rc != ERROR_FILE_NOT_FOUND;
}
bool encryption(bool enabled) {
    Registry r(keyPath);
    DWORD v = enabled;
    return r.key && RegSetValueExW(r.key, L"Encryption", 0, REG_DWORD, reinterpret_cast<BYTE*>(&v),
                                   sizeof(v)) == ERROR_SUCCESS;
}

bool save(const Preferences& p) {
    if (!p.settings.password.valid()) return false;
    Text plain = profileText(p);
    return protect(L"Profile", plain.data(), plain.size() * sizeof(wchar_t));
}
bool saved() {
    return RegGetValueW(HKEY_CURRENT_USER, keyPath, L"Profile", RRF_RT_REG_BINARY, nullptr, nullptr,
                        nullptr) == ERROR_SUCCESS;
}
bool load(Preferences& target) {
    Secret s;
    if (!unprotect(L"Profile", s) || s.blob.cbData % sizeof(wchar_t)) return false;
    std::wstring_view rest(reinterpret_cast<wchar_t*>(s.blob.pbData), s.blob.cbData / sizeof(wchar_t));
    return parseProfile(rest, target);
}
bool save(const Identity& identity) {
    Bytes plain = identityBytes(identity);
    return protect(L"Identity", plain.data(), plain.size());
}
bool load(Identity& target) {
    Secret s;
    return unprotect(L"Identity", s) && parseIdentity({s.blob.pbData, s.blob.cbData}, target);
}
std::vector<std::string> addresses() {
    std::vector<std::string> ip = {"127.0.0.1", "::1", "0.0.0.0", "::"};
    ULONG len = 16384;
    Bytes buf(len);
    for (int tries = 0; tries < 3; ++tries) {
        auto list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        ULONG rc = GetAdaptersAddresses(
            AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
            list, &len);
        if (rc == ERROR_BUFFER_OVERFLOW) {
            buf.resize(len);
            continue;
        }
        if (rc != NO_ERROR) break;
        for (auto a = list; a; a = a->Next)
            if (a->OperStatus == IfOperStatusUp) {
                for (auto u = a->FirstUnicastAddress; u; u = u->Next) {
                    auto p = u->Address.lpSockaddr;
                    auto v6 = reinterpret_cast<sockaddr_in6*>(p);
                    if (p->sa_family == AF_INET6 && v6->sin6_scope_id) continue;
                    char name[INET6_ADDRSTRLEN]{};
                    void* v = p->sa_family == AF_INET ? (void*)&reinterpret_cast<sockaddr_in*>(p)->sin_addr
                                                      : (void*)&v6->sin6_addr;
                    if (inet_ntop(p->sa_family, v, name, sizeof(name)) &&
                        std::find(ip.begin(), ip.end(), name) == ip.end())
                        ip.emplace_back(name);
                }
            }
        break;
    }
    return ip;
}

std::vector<Display> displays(DisplayQuery query) {
    std::vector<Display> list;
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR mon, HDC, LPRECT, LPARAM ctx) -> BOOL {
            MONITORINFOEXW info{};
            info.cbSize = sizeof(info);
            if (!GetMonitorInfoW(mon, &info)) return TRUE;
            auto r = info.rcMonitor;
            Display d;
            d.device = info.szDevice;
            d.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
            d.bounds = {int(r.left), int(r.top), int(r.right - r.left), int(r.bottom - r.top)};
            // A cloned desktop is a single view. Remember the entire set of targets.
            std::set<Text> ids;
            for (DWORD i = 0;; ++i) {
                DISPLAY_DEVICEW dd{};
                dd.cb = sizeof(dd);
                if (!EnumDisplayDevicesW(info.szDevice, i, &dd, EDD_GET_DEVICE_INTERFACE_NAME)) break;
                if ((dd.StateFlags & DISPLAY_DEVICE_ACTIVE) && *dd.DeviceID) {
                    ids.insert(dd.DeviceID);
                    if (d.name.empty()) d.name = dd.DeviceString;
                }
            }
            for (const auto& id : ids)
                d.id += id + L"|";
            if (d.name.empty()) d.name = L"Display";
            reinterpret_cast<std::vector<Display>*>(ctx)->push_back(std::move(d));
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&list));
    std::sort(list.begin(), list.end(), [](auto& a, auto& b) { return a.device < b.device; });
    // Capture needs the display configuration APIs only for fallback IDs.
    if (query == DisplayQuery::Capture &&
        std::all_of(list.begin(), list.end(), [](const Display& d) { return !d.id.empty(); }))
        return list;
    // Resolve the friendly EDID name using the source's GDI device name.
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) == ERROR_SUCCESS && np && nm) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) ==
            ERROR_SUCCESS)
            for (unsigned i = 0; i < np; ++i) {
                auto& p = paths[i];
                DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
                source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
                                 p.sourceInfo.adapterId, p.sourceInfo.id};
                DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
                target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(target),
                                 p.targetInfo.adapterId, p.targetInfo.id};
                if (!DisplayConfigGetDeviceInfo(&source.header) &&
                    !DisplayConfigGetDeviceInfo(&target.header))
                    for (auto& d : list)
                        if (d.device == source.viewGdiDeviceName) {
                            if (*target.monitorFriendlyDeviceName) d.name = target.monitorFriendlyDeviceName;
                            if (d.id.empty() && *target.monitorDevicePath) d.id = target.monitorDevicePath;
                        }
            }
    }
    return list;
}
Rect trayIconArea(HWND owner, UINT id) {
    NOTIFYICONIDENTIFIER icon{};
    icon.cbSize = sizeof(icon);
    icon.hWnd = owner;
    icon.uID = id;
    RECT r{};
    if (Shell_NotifyIconGetRect(&icon, &r) != S_OK || r.right - r.left > 128 || r.bottom - r.top > 128)
        return {};
    // Never hold back changes in a window that covers the taskbar.
    HWND top = GetAncestor(WindowFromPoint({r.left + (r.right - r.left) / 2, r.top + (r.bottom - r.top) / 2}),
                           GA_ROOT);
    wchar_t name[64]{};
    if (!top || !GetClassNameW(top, name, 64)) return {};
    for (auto* taskbar : {L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"NotifyIconOverflowWindow",
                          L"TopLevelWindowForOverflowXamlIsland"})
        if (!lstrcmpW(name, taskbar)) return {r.left, r.top, r.right - r.left, r.bottom - r.top};
    return {};
}
bool setText(HWND owner, const Text& value) {
    if (!OpenClipboard(owner)) return false;
    bool copied = false;
    size_t size = (value.size() + 1) * sizeof(wchar_t);
    HGLOBAL data = GlobalAlloc(GMEM_MOVEABLE, size);
    if (data) {
        if (auto p = GlobalLock(data)) {
            std::memcpy(p, value.c_str(), size);
            GlobalUnlock(data);
            copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, data);
        }
        if (!copied) GlobalFree(data);
    }
    CloseClipboard();
    return copied;
}
std::optional<std::string> clipboardText(HWND owner) {
    if (GetClipboardOwner() == owner || !IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(owner))
        return {};
    std::optional<std::string> result;
    auto data = GetClipboardData(CF_UNICODETEXT);
    if (data && GlobalSize(data) <= 2 * (1024 * 1024 + 1)) {
        auto p = static_cast<const wchar_t*>(GlobalLock(data));
        if (p) {
            std::string out;
            for (size_t i = 0; i < GlobalSize(data) / 2 && p[i]; ++i)
                if (p[i] != '\r') out.push_back(p[i] > 255 ? '?' : char(p[i]));
            result = std::move(out);
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
    return result;
}

namespace {
Text desktopName(HDESK desktop) {
    wchar_t name[64]{};
    DWORD size = 0;
    return desktop && GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), &size) ? name : L"";
}
} // namespace
Text inputDesktop() {
    HDESK desktop = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    auto name = desktopName(desktop);
    if (desktop) CloseDesktop(desktop);
    return name;
}
bool sessionLocked() {
    WTSINFOEXW* info{};
    DWORD size{};
    if (!WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, WTSSessionInfoEx,
                                     reinterpret_cast<LPWSTR*>(&info), &size))
        return false;
    const bool locked = info->Level == 1 && info->Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_LOCK;
    WTSFreeMemory(info);
    return locked;
}
InputDesktop::InputDesktop() : opened(OpenInputDesktop(0, FALSE, GENERIC_ALL)) {
    if (opened && SetThreadDesktop(opened)) name = desktopName(opened);
}
InputDesktop::~InputDesktop() {
    // Windows refuses to close a desktop that a thread still uses.
    SetThreadDesktop(previous);
    if (opened) CloseDesktop(opened);
}

namespace {
WORD virtualKey(std::uint32_t sym) {
    if (sym >= 0xffbe && sym <= 0xffd5) return WORD(VK_F1 + sym - 0xffbe);
    if (sym >= 0xffb0 && sym <= 0xffb9) return WORD(VK_NUMPAD0 + sym - 0xffb0);
    switch (sym) {
    case 0xff08:
        return VK_BACK;
    case 0xff09:
    case 0xfe20:
        return VK_TAB;
    case 0xff0d:
    case 0xff8d:
        return VK_RETURN;
    case 0xff13:
        return VK_PAUSE;
    case 0xff14:
        return VK_SCROLL;
    case 0xff1b:
        return VK_ESCAPE;
    case 0xff50:
    case 0xff95:
        return VK_HOME;
    case 0xff51:
    case 0xff96:
        return VK_LEFT;
    case 0xff52:
    case 0xff97:
        return VK_UP;
    case 0xff53:
    case 0xff98:
        return VK_RIGHT;
    case 0xff54:
    case 0xff99:
        return VK_DOWN;
    case 0xff55:
    case 0xff9a:
        return VK_PRIOR;
    case 0xff56:
    case 0xff9b:
        return VK_NEXT;
    case 0xff57:
    case 0xff9c:
        return VK_END;
    case 0xff61:
        return VK_SNAPSHOT;
    case 0xff63:
    case 0xff9e:
        return VK_INSERT;
    case 0xff67:
        return VK_APPS;
    case 0xff7f:
        return VK_NUMLOCK;
    case 0xffaa:
        return VK_MULTIPLY;
    case 0xffab:
        return VK_ADD;
    case 0xffad:
        return VK_SUBTRACT;
    case 0xffae:
        return VK_DECIMAL;
    case 0xffaf:
        return VK_DIVIDE;
    case 0xffe1:
        return VK_LSHIFT;
    case 0xffe2:
        return VK_RSHIFT;
    case 0xffe3:
        return VK_LCONTROL;
    case 0xffe4:
        return VK_RCONTROL;
    case 0xffe5:
        return VK_CAPITAL;
    case 0xffe7:
    case 0xffeb:
        return VK_LWIN;
    case 0xffe8:
    case 0xffec:
        return VK_RWIN;
    case 0xffe9:
        return VK_LMENU;
    case 0xfe03:
    case 0xffea:
        return VK_RMENU;
    case 0xffff:
    case 0xff9f:
        return VK_DELETE;
    default:
        return 0;
    }
}
void injectKey(WORD vk, bool down, bool keypad = false) {
    INPUT i{};
    i.type = INPUT_KEYBOARD;
    i.ki.wVk = vk;
    i.ki.wScan = WORD(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    bool ext = keypad || (vk >= VK_PRIOR && vk <= VK_DOWN) || vk == VK_RCONTROL || vk == VK_RMENU ||
               vk == VK_INSERT || vk == VK_DELETE || vk == VK_DIVIDE || vk == VK_LWIN || vk == VK_RWIN ||
               vk == VK_APPS;
    i.ki.dwFlags = (down ? 0 : KEYEVENTF_KEYUP) | (ext ? KEYEVENTF_EXTENDEDKEY : 0);
    SendInput(1, &i, sizeof(i));
}
void unicode(std::uint32_t ch) {
    if (ch > 0x10ffff || (ch >= 0xd800 && ch <= 0xdfff) || ch < 32) return;
    INPUT input[4]{};
    int count = 0;
    auto add = [&](WORD w) {
        for (int n = 0; n < 2; ++n) {
            auto& i = input[count++];
            i.type = INPUT_KEYBOARD;
            i.ki.wScan = w;
            i.ki.dwFlags = KEYEVENTF_UNICODE | (n ? KEYEVENTF_KEYUP : 0);
        }
    };
    if (ch <= 0xffff)
        add(WORD(ch));
    else {
        ch -= 0x10000;
        add(WORD(0xd800 + (ch >> 10)));
        add(WORD(0xdc00 + (ch & 1023)));
    }
    SendInput(count, input, sizeof(INPUT));
}
// Types a character with the keys that the keyboard layout has for it, whatever
// Shift and Caps Lock are at the moment. Returns false if there are none.
bool strike(wchar_t c, SHORT key, HKL layout, const std::map<std::uint32_t, WORD>& held) {
    std::vector<WORD> shifts;
    for (auto [unused, k] : held)
        if (k == VK_LSHIFT || k == VK_RSHIFT) shifts.push_back(k);
    const bool holding = !shifts.empty();
    if (!holding) shifts = {VK_LSHIFT};
    const WORD vk = LOBYTE(key);
    BYTE state[256]{};
    state[VK_CAPITAL] = BYTE(GetKeyState(VK_CAPITAL) & 1);
    for (const int reversed : {0, 1}) { // Caps Lock can do that to Shift.
        const int modifiers = HIBYTE(key) ^ reversed;
        const bool shift = modifiers & 1, control = modifiers & 2, alt = modifiers & 4;
        state[VK_SHIFT] = shift ? 0x80 : 0;
        state[VK_CONTROL] = control ? 0x80 : 0;
        state[VK_MENU] = alt ? 0x80 : 0;
        wchar_t text[8]{};
        constexpr UINT keepState = 4;
        const int count =
            ToUnicodeEx(vk, MapVirtualKeyExW(vk, MAPVK_VK_TO_VSC, layout), state, text, 8, keepState, layout);
        if (!count || text[0] != c) continue;
        auto changeShift = [&](bool down) {
            if (shift != holding)
                for (WORD k : shifts)
                    injectKey(k, down);
        };
        auto tap = [](WORD k) {
            injectKey(k, true);
            injectKey(k, false);
        };
        changeShift(shift);
        if (control) injectKey(VK_LCONTROL, true);
        if (alt) injectKey(VK_RMENU, true);
        tap(vk);
        if (alt) injectKey(VK_RMENU, false);
        if (control) injectKey(VK_LCONTROL, false);
        changeShift(!shift);
        if (count < 0) tap(VK_SPACE); // An accent waits for a letter. This makes it stand alone.
        return true;
    }
    return false;
}
void buttonsChanged(Byte before, Byte after) {
    constexpr DWORD down[] = {MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_RIGHTDOWN};
    constexpr DWORD up[] = {MOUSEEVENTF_LEFTUP, MOUSEEVENTF_MIDDLEUP, MOUSEEVENTF_RIGHTUP};
    for (int b = 0; b < 7; ++b) {
        int mask = 1 << b;
        if (!((before ^ after) & mask)) continue;
        INPUT i{};
        i.type = INPUT_MOUSE;
        if (b < 3)
            i.mi.dwFlags = (after & mask) ? down[b] : up[b];
        else if (after & mask) {
            i.mi.dwFlags = b < 5 ? MOUSEEVENTF_WHEEL : MOUSEEVENTF_HWHEEL;
            i.mi.mouseData = (b == 3 || b == 6) ? WHEEL_DELTA : DWORD(-WHEEL_DELTA);
        } else
            continue;
        SendInput(1, &i, sizeof(i));
    }
}
} // namespace
void Input::key(ClientId id, bool down, std::uint32_t sym, bool secure) {
    std::lock_guard lock(guard);
    auto& held = clients[id].down;
    if (!down) {
        auto p = held.find(sym);
        if (p != held.end()) {
            injectKey(p->second, false, sym == 0xff8d);
            held.erase(p);
        }
        return;
    }
    WORD vk = virtualKey(sym);
    if (!vk) {
        auto c = (sym & 0xff000000) == 0x01000000 ? sym & 0xffffff : sym <= 255 ? sym : 0;
        if (!c) return;
        bool shortcut = false, shift = false;
        for (auto [unused, k] : held) {
            shortcut |= k == VK_LCONTROL || k == VK_RCONTROL || k == VK_LMENU || k == VK_RMENU ||
                        k == VK_LWIN || k == VK_RWIN;
            shift |= k == VK_LSHIFT || k == VK_RSHIFT;
        }
        const HKL layout = GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(), nullptr));
        const SHORT key = c < 65536 ? VkKeyScanExW(wchar_t(c), layout) : -1;
        if (secure && !shortcut && key != -1 && strike(wchar_t(c), key, layout, held)) return;
        if (key == -1 || (!shortcut && (HIBYTE(key) != int(shift) || (GetKeyState(VK_CAPITAL) & 1)))) {
            unicode(c);
            return;
        }
        vk = LOBYTE(key);
    }
    if (held.size() >= 256 && !held.count(sym)) return;
    held[sym] = vk;
    injectKey(vk, true, sym == 0xff8d);
}
bool Input::attention(ClientId id, std::uint32_t sym) {
    if (sym != 0xffff && sym != 0xff9f) return false;
    std::lock_guard lock(guard);
    bool control = false, alt = false;
    for (auto [unused, key] : clients[id].down) {
        control |= key == VK_LCONTROL || key == VK_RCONTROL;
        alt |= key == VK_LMENU || key == VK_RMENU;
    }
    return control && alt;
}
bool Input::pointer(ClientId id, Byte buttons, int x, int y, const Display& target) {
    std::lock_guard lock(guard);
    // Check the live Windows target too. Another application can constrain
    // SetCursorPos to a different display, even for an in-bounds request.
    POINT point{x, y};
    RECT clip{};
    if (!target.bounds.contains(x, y) || !GetClipCursor(&clip) || !PtInRect(&clip, point)) return false;
    HMONITOR monitor = MonitorFromPoint(point, MONITOR_DEFAULTTONULL);
    MONITORINFOEXW info{};
    info.cbSize = sizeof(info);
    if (!monitor || !GetMonitorInfoW(monitor, &info) || target.device != info.szDevice) return false;
    auto r = info.rcMonitor;
    if (r.left != target.bounds.x || r.top != target.bounds.y || r.right != target.bounds.right() ||
        r.bottom != target.bounds.bottom() || bool(info.dwFlags & MONITORINFOF_PRIMARY) != target.primary)
        return false;
    if (!SetCursorPos(x, y)) return false;
    auto& old = clients[id].buttons;
    if (old != buttons) {
        POINT actual{};
        if (!GetCursorPos(&actual) || actual.x != x || actual.y != y) return false;
        buttonsChanged(old, buttons);
        old = buttons;
    }
    return true;
}
void Input::release(ClientId id) {
    std::lock_guard lock(guard);
    auto it = clients.find(id);
    if (it == clients.end()) return;
    for (auto [sym, k] : it->second.down)
        injectKey(k, false, sym == 0xff8d);
    buttonsChanged(it->second.buttons, 0);
    clients.erase(it);
}
void Input::clear() {
    std::lock_guard lock(guard);
    for (auto& item : clients) {
        for (auto [sym, k] : item.second.down)
            injectKey(k, false, sym == 0xff8d);
        buttonsChanged(item.second.buttons, 0);
    }
    clients.clear();
}
} // namespace slate
