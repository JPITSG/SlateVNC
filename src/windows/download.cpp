// Adapted from K1 Max Manager, copyright (c) 2026 JP IT. See licenses/keyboard.txt.
#include "update.hpp"
#include <bcrypt.h>
#include <winhttp.h>

namespace slate::update {
using std::wstring;
namespace {
struct Http {
    HINTERNET value;
    ~Http() {
        if (value) WinHttpCloseHandle(value);
    }
};

bool get(Request& work, HINTERNET connection, const wchar_t* file, size_t length, bool progress) {
    if (work.cancel) return false;
    DWORD nonce = 0;
    if (BCryptGenRandom(nullptr, (BYTE*)&nonce, sizeof(nonce), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return false;
    wstring path = L"/JPITSG/SlateVNC/main/" + wstring(file) + L"?v=" + std::to_wstring(nonce);
    Http request{WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                    WINHTTP_DEFAULT_ACCEPT_TYPES,
                                    WINHTTP_FLAG_SECURE | WINHTTP_FLAG_REFRESH)};
    DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    if (!request.value ||
        !WinHttpSetOption(request.value, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable)) ||
        !WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.value, nullptr))
        return false;
    DWORD status = 0, n = sizeof(status);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr,
                             &status, &n, nullptr) ||
        status != 200)
        return false;
    if (progress) work.progress = 0;
    const auto start = GetTickCount64();
    size_t received = 0;
    uint8_t bytes[32768];
    while (!work.cancel && GetTickCount64() - start < 120000) {
        DWORD count = 0;
        if (!WinHttpReadData(request.value, bytes, sizeof(bytes), &count) || count > length - received)
            return false;
        if (!count) return received == length;
        work.package.insert(work.package.end(), bytes, bytes + count);
        received += count;
        if (progress) work.progress = int(received * 100ULL / length);
    }
    return false;
}

void download(Request& w) {
    Http session{WinHttpOpen(L"SlateVNC", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0)};
    if (!session.value || !WinHttpSetTimeouts(session.value, 5000, 7000, 10000, 10000)) {
        w.error = L"Windows could not start the update check.";
        return;
    }
    Http connection{
        WinHttpConnect(session.value, L"raw.githubusercontent.com", INTERNET_DEFAULT_HTTPS_PORT, 0)};
    if (!connection.value || !get(w, connection.value, L"updater/slate.ticket", ticketSize, false)) {
        w.error = L"Could not read the release information from GitHub. Check your connection and try again.";
        return;
    }
    if (!readRelease(w.package, w.available)) {
        w.error = L"Invalid Slate VNC release signature. Installation blocked.";
        return;
    }
    if (!shouldDownload(current, w.available.version, w.automatic, w.ignored)) {
        w.package.clear();
        return;
    }
    if (!get(w, connection.value, L"dist/SlateVNC.exe", w.available.size, true) ||
        !verifyPackage(w.package, w.available))
        w.error = L"The download was interrupted or did not match the signed release. Try again later.";
}
} // namespace

void check(Request& work) {
    try {
        download(work);
    } catch (...) {
        work.error = L"Unable to finish the Slate VNC update check.";
    }
    if (work.cancel || !work.error.empty()) work.package.clear();
}
} // namespace slate::update
