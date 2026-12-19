// Adapted from K1 Max Manager, copyright (c) 2026 JP IT. See licenses/keyboard.txt.
#include "update.hpp"
#include <bcrypt.h>
#include <winhttp.h>
#include <utility>

namespace slate::update {
using std::wstring;
namespace {
struct Http {
    HINTERNET value;
    ~Http() {
        if (value) WinHttpCloseHandle(value);
    }
};

bool get(Request& work, HINTERNET connection, const wchar_t* file, size_t length, bool image) {
    if (work.cancel) return false;
    auto fail = [&](Problem problem) {
        work.error = std::move(problem);
        return false;
    };
    DWORD nonce = 0;
    if (BCryptGenRandom(nullptr, (BYTE*)&nonce, sizeof(nonce), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return fail(installProblem(cannotCreateId));
    wstring path = L"/JPITSG/SlateVNC/main/" + wstring(file) + L"?v=" + std::to_wstring(nonce);
    Http request{WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                    WINHTTP_DEFAULT_ACCEPT_TYPES,
                                    WINHTTP_FLAG_SECURE | WINHTTP_FLAG_REFRESH)};
    DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    if (!request.value ||
        !WinHttpSetOption(request.value, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable)) ||
        !WinHttpSendRequest(request.value, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.value, nullptr))
        return fail(networkProblem(image, GetLastError()));
    DWORD status = 0, n = sizeof(status);
    if (!WinHttpQueryHeaders(request.value, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr,
                             &status, &n, nullptr))
        return fail(networkProblem(image, GetLastError()));
    if (status != 200) return fail(networkProblem(image, 0, status));
    if (image) work.progress = 0;
    const auto start = GetTickCount64();
    size_t received = 0;
    uint8_t bytes[32768];
    while (!work.cancel && GetTickCount64() - start < 120000) {
        DWORD count = 0;
        if (!WinHttpReadData(request.value, bytes, sizeof(bytes), &count))
            return fail(networkProblem(image, GetLastError()));
        if (count > length - received || (!count && received != length))
            return fail(
                {image ? L"Unexpected size for SlateVNC.exe" : L"Unexpected size for the release record",
                 L"Expected " + std::to_wstring(length) + L" bytes and received " +
                     (count ? L"at least " : L"") + std::to_wstring(received + count) + L".",
                 L"The download may be incomplete or the release may have changed. Wait a moment and click "
                 L"Check now."});
        if (!count) return true;
        work.package.insert(work.package.end(), bytes, bytes + count);
        received += count;
        if (image) work.progress = int(received * 100ULL / length);
    }
    if (work.cancel) return false;
    return fail(networkProblem(image, ERROR_WINHTTP_TIMEOUT));
}

void download(Request& w) {
    Http session{WinHttpOpen(L"SlateVNC", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0)};
    if (!session.value || !WinHttpSetTimeouts(session.value, 5000, 7000, 10000, 10000)) {
        w.error = networkProblem(false, GetLastError());
        return;
    }
    Http connection{
        WinHttpConnect(session.value, L"raw.githubusercontent.com", INTERNET_DEFAULT_HTTPS_PORT, 0)};
    if (!connection.value) {
        w.error = networkProblem(false, GetLastError());
        return;
    }
    if (!get(w, connection.value, L"updater/slate.ticket", ticketSize, false)) return;
    if (!readRelease(w.package, w.available)) {
        w.error = {L"Could not verify the release information",
                   L"Slate VNC rejected the release record because its format or signature was invalid.",
                   L"Try again later. Do not install an unverified download."};
        return;
    }
    if (!shouldDownload(current, w.available.version, w.automatic, w.ignored)) {
        w.package.clear();
        return;
    }
    if (!get(w, connection.value, L"dist/SlateVNC.exe", w.available.size, true)) return;
    if (!verifyPackage(w.package, w.available))
        w.error = {L"SlateVNC.exe did not match the signed release",
                   L"The downloaded file failed verification and was discarded.",
                   L"The release may have changed during the download. Wait a moment and click Check now."};
}
} // namespace

void check(Request& work) {
    try {
        download(work);
    } catch (...) {
        work.error = {L"The update check stopped unexpectedly",
                      L"Slate VNC could not finish processing the download.",
                      L"Restart Slate VNC and try again."};
    }
    if (work.cancel || work.error) work.package.clear();
}
} // namespace slate::update
