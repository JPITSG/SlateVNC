#pragma once
#include "handle.hpp"
#include "update.hpp"

// Files and permissions of an installation, for the updater and the service setup.
namespace slate::update {
std::wstring module(); // The path of this program.
bool same(const std::wstring& a, const std::wstring& b);
std::wstring folderOf(const std::wstring& path);
std::wstring programFolder(); // Where a protected installation belongs.
bool regular(const std::wstring& path);
std::wstring randomId(); // 32 hexadecimal digits, or empty if Windows provides no random data.
bool validId(const std::wstring&);

struct Security {
    PSECURITY_DESCRIPTOR descriptor{};
    Security() = default;
    Security(const Security&) = delete;
    Security& operator=(const Security&) = delete;
    ~Security() { LocalFree(descriptor); }
    bool read(std::wstring path);
};
// Accepts only administrators, Windows itself and optionally one person as
// owner and writers. The result is an InstallError.
DWORD checkPermissions(PSECURITY_DESCRIPTOR, bool folder, PSID user = nullptr);

// A new executable next to the one it replaces. Deleted again unless it moves on.
struct Staged {
    std::wstring path;
    bool created = false;
    ~Staged() {
        if (created) DeleteFileW(path.c_str());
    }
    DWORD write(const Bytes& package, const Release&);
};

// Asks an administrator for approval. Hold the file open until this returns.
DWORD elevate(HWND window, const std::wstring& file, const std::wstring& args, Handle& process);
} // namespace slate::update
