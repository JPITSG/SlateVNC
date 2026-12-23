#pragma once
#include <windows.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace slate::update {
using Bytes = std::vector<std::uint8_t>;
using Buffer = std::span<const std::uint8_t>;
struct Version {
    std::uint16_t major, minor, patch;
    auto operator<=>(const Version&) const = default;
    std::wstring text() const {
        return std::to_wstring(major) + L"." + std::to_wstring(minor) + L"." + std::to_wstring(patch);
    }
};
inline constexpr Version current{SLATE_VERSION_NUMBERS};
inline constexpr size_t ticketSize = 320;
inline constexpr wchar_t filename[] = L"SlateVNC.exe";
struct Release {
    Version version;
    std::uint32_t size;
    std::array<std::uint8_t, 32> digest;
};

bool readRelease(Buffer ticket, Release& release);
bool verifyImage(const Release& release, Buffer image);
bool verifyPackage(Buffer data, Release& release);
std::optional<Version> readVersion(const std::wstring& path); // Empty for other programs.
bool versionMatches(const std::wstring& path, const Release& release);
inline bool shouldDownload(Version installed, Version available, bool automatic,
                           const std::wstring& ignored) {
    if (!automatic) return available >= installed;
    return available > installed && available.text() != ignored;
}
struct Problem {
    std::wstring title, reason, action;
    explicit operator bool() const { return !title.empty(); }
};
struct Request {
    bool automatic{};
    std::wstring ignored;
    std::atomic<bool> cancel{};
    std::atomic<int> progress{-1};
    // Access the result only after joining the worker.
    Problem error;
    Release available{};
    Bytes package;
};

void check(Request& request);
Problem networkProblem(bool image, DWORD error, DWORD httpStatus = 0);
// Application errors survive the helper process exit code without colliding with Win32 errors.
enum InstallError : DWORD {
    portableAdmin = APPLICATION_ERROR_MASK + 1,
    unsafeFolderOwner,
    unsafeFileOwner,
    unsafeFolderPermissions,
    unsafeFilePermissions,
    cannotInspectInstall,
    approvalDenied,
    cannotVerifyParent,
    cannotRestartAsUser,
    cannotInspectFolder,
    cannotInspectFile,
    cannotCreateStage,
    cannotWriteStage,
    cannotReadStage,
    stageMismatch,
    wrongVersion,
    cannotCreateId,
    backupExists,
    cannotCheckAccess,
    folderNotWritable,
    fileNotReplaceable,
    fileReadOnly,
    accessChanged,
    wrongAdministrator,
    otherFiles,
    cannotSecureFolder,
    cannotCreateService,
    cannotStartService,
    cannotStopService,
    viewersConnected,
    serviceUnavailable,
    otherOwner
};
Problem installProblem(DWORD status);
enum class InstallMode { User, Administrator, PersonalAdministrator, Service };
struct InstallPlan {
    DWORD error{};
    InstallMode mode = InstallMode::User;
    DWORD userError{}; // Explain both routes when administrator approval is also unsafe.
};
// The optional administrator SID must come from the process's own Windows
// token. It is never supplied by the UI, the command line or the download.
InstallPlan checkAccess(PSECURITY_DESCRIPTOR folder, PSECURITY_DESCRIPTOR file, bool managed,
                        HANDLE standardUser, PSID administrator = nullptr);
// An elevated helper reopens the app with the token of the process that
// requested the update. Both return null and set the last error on failure.
HANDLE restartToken(HANDLE original);
HANDLE startProcess(const std::wstring& path, const std::wstring& args, HANDLE token = nullptr);
InstallPlan checkInstallation();
DWORD install(HWND owner, const Bytes& package, bool reopen);
bool command(const wchar_t* line, DWORD& result);
bool finish(bool& reopen);
} // namespace slate::update
