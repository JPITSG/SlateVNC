#pragma once
#include "server.hpp"
#include <algorithm>
#include <stdexcept>
#include <string_view>

namespace slate {
struct Preferences {
    Settings settings;
    Selection selected;
    bool acceleration = true;
    int fps = 60;
    bool serverEnabled = false;
};

inline std::wstring endpoint(const Settings& s) {
    const std::wstring address(s.address.begin(), s.address.end());
    return (address.find(L':') == address.npos ? address : L"[" + address + L"]") + L":" +
           std::to_wstring(s.port);
}
inline std::wstring browserUrl(const Settings& s) {
    auto host = s.address;
    if (host == "0.0.0.0") host = "127.0.0.1";
    if (host == "::") host = "::1";
    std::wstring address(host.begin(), host.end());
    if (address.find(L':') != address.npos) address = L"[" + address + L"]";
    return (s.encrypted ? L"https://" : L"http://") + address + L":" + std::to_wstring(s.webPort) + L"/";
}

enum class TrayColor { Normal, Red, Orange };
inline TrayColor trayColor(const Stats& stats, bool blink) {
    if (!stats.viewers) return TrayColor::Normal;
    if (stats.webViewers && stats.webViewers < stats.viewers)
        return blink ? TrayColor::Orange : TrayColor::Red;
    if (!blink) return TrayColor::Normal;
    return stats.webViewers ? TrayColor::Orange : TrayColor::Red;
}

// Whether both serve viewers in the same way.
inline bool sameListener(const Settings& a, const Settings& b) {
    return a.address == b.address && a.port == b.port && a.webPort == b.webPort &&
           a.password.value == b.password.value && a.viewOnly == b.viewOnly && a.clipboard == b.clipboard &&
           a.encrypted == b.encrypted && a.identity.key == b.identity.key;
}
inline bool loopback(const Settings& s) {
    return s.address == "::1" || s.address.rfind("127.", 0) == 0;
}
// What the activity log says once the server accepts viewers.
inline std::vector<std::wstring> announcement(const Settings& s) {
    std::vector<std::wstring> lines{L"Listening on " + endpoint(s) +
                                    (s.viewOnly ? L"  ·  View only" : L"  ·  Remote control enabled") +
                                    (s.encrypted ? L"  ·  Encrypted" : L"")};
    if (s.webPort) {
        lines.push_back(L"Browser  ·  " + browserUrl(s));
        if (s.encrypted) {
            auto fingerprint = certificateHash(s.identity);
            lines.push_back(L"Certificate SHA-256  ·  " +
                            std::wstring(fingerprint.begin(), fingerprint.end()));
        }
    }
    if (s.encrypted) {
        const auto pin = keyPin(s.identity);
        lines.push_back(L"Encryption key pin-sha256  ·  " + std::wstring(pin.begin(), pin.end()));
    }
    return lines;
}
// What the activity log says after a change while the server runs.
inline std::vector<std::wstring> announcement(const Settings& before, const Settings& now) {
    auto lines = announcement(now);
    const auto known = announcement(before);
    std::erase_if(lines, [&](auto& line) { return std::count(known.begin(), known.end(), line) != 0; });
    if (before.webPort && !now.webPort) lines.push_back(L"Browser access is off");
    if (before.password.value != now.password.value) lines.push_back(L"The VNC password has changed");
    return lines;
}

// The caller protects the complete profile with DPAPI and wipes this buffer.
// The encryption choice and key are separate values, saved without a profile.
inline std::wstring profileText(const Preferences& p) {
    std::wstring plain = L"2\n" + std::wstring(p.settings.address.begin(), p.settings.address.end()) + L"\n" +
                         std::to_wstring(p.settings.port) + L"\n" + std::to_wstring(p.fps) + L"\n" +
                         (p.acceleration ? L"1" : L"0") + (p.settings.viewOnly ? L"1" : L"0") +
                         (p.settings.clipboard ? L"1" : L"0") + (p.serverEnabled ? L"1\n" : L"0\n");
    if (p.settings.webPort) {
        plain[0] = L'3';
        plain += std::to_wstring(p.settings.webPort) + L"\n";
    }
    for (auto& id : p.selected)
        plain += id + L"\n";
    plain.reserve(plain.size() + 8);
    for (Byte b : p.settings.password.value)
        plain.push_back(b);
    return plain;
}

inline bool parseProfile(std::wstring_view rest, Preferences& target) {
    auto line = [&] {
        auto i = rest.find(L'\n');
        if (i == rest.npos) throw std::invalid_argument("Missing field");
        std::wstring result(rest.substr(0, i));
        rest.remove_prefix(i + 1);
        return result;
    };
    try {
        Preferences p;
        const auto version = line();
        if (version != L"1" && version != L"2" && version != L"3") return false;
        auto addr = line();
        p.settings.address.assign(addr.begin(), addr.end());
        p.settings.port = std::stoi(line());
        p.fps = std::stoi(line());
        if (p.fps != 30 && p.fps != 60 && p.fps != 90 && p.fps != 120 && p.fps != 144) return false;
        auto flags = line();
        if (flags.size() != (version == L"1" ? 3u : 4u) ||
            flags.find_first_not_of(L"01") != std::wstring::npos)
            return false;
        p.acceleration = flags[0] == '1';
        p.settings.viewOnly = flags[1] == '1';
        p.settings.clipboard = flags[2] == '1';
        // Older profiles never recorded whether the user had stopped the server.
        p.serverEnabled = version != L"1" && flags[3] == '1';
        if (version == L"3") {
            auto port = line();
            if (port.size() > 5 || port.find_first_not_of(L"0123456789") != port.npos) return false;
            p.settings.webPort = std::stoi(port);
            if (p.settings.webPort < 1 || p.settings.webPort > 65535 || p.settings.webPort == p.settings.port)
                return false;
        }
        while (rest.size() > 8) {
            auto id = line();
            if (id.empty()) return false;
            p.selected.insert(id);
        }
        if (rest.size() != 8) return false;
        for (int i = 0; i < 8; ++i)
            p.settings.password.value[i] = Byte(rest[i]);
        if (!p.settings.password.valid()) return false;
        target = p;
        return true;
    } catch (...) {
        return false;
    }
}

// The length of the private key in two bytes, the key, then the certificate.
inline Bytes identityBytes(const Identity& identity) {
    const auto &key = identity.key, &certificate = identity.certificate;
    Bytes out{Byte(key.size() >> 8), Byte(key.size())};
    out.reserve(2 + key.size() + certificate.size());
    out.insert(out.end(), key.begin(), key.end());
    out.insert(out.end(), certificate.begin(), certificate.end());
    return out;
}
inline bool parseIdentity(View data, Identity& target) {
    if (data.size() < 2) return false;
    size_t size = data[0] << 8 | data[1];
    data = data.subspan(2);
    if (size > data.size()) return false;
    try {
        Identity result;
        result.key.assign(data.begin(), data.begin() + size);
        result.certificate.assign(data.begin() + size, data.end());
        TlsServer test(result);
        target = result;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}
} // namespace slate
