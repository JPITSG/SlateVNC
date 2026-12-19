#pragma once
#include "server.hpp"
#include <string_view>

namespace slate {
struct Preferences {
    Settings settings;
    Selection selected;
    bool acceleration = true;
    int fps = 60;
    bool serverEnabled = false;
};

// The caller protects the complete profile with DPAPI and wipes this buffer.
inline std::wstring profileText(const Preferences& p) {
    std::wstring plain = L"2\n" + std::wstring(p.settings.address.begin(), p.settings.address.end()) + L"\n" +
                         std::to_wstring(p.settings.port) + L"\n" + std::to_wstring(p.fps) + L"\n" +
                         (p.acceleration ? L"1" : L"0") + (p.settings.viewOnly ? L"1" : L"0") +
                         (p.settings.clipboard ? L"1" : L"0") + (p.serverEnabled ? L"1\n" : L"0\n");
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
        if (version != L"1" && version != L"2") return false;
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
        p.serverEnabled = version == L"2" && flags[3] == '1';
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
} // namespace slate
