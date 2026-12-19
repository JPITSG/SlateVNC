#include "windows/update.hpp"
#include <sddl.h>
#include <winhttp.h>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace slate::update;
#define CHECK(test)                                                                                          \
    do {                                                                                                     \
        if (!(test)) {                                                                                       \
            std::cerr << "Failure at " << __LINE__ << " - " #test "\n";                                      \
            return 1;                                                                                        \
        }                                                                                                    \
    } while (0)

Bytes readFile(const char* path) {
    std::ifstream f(path, std::ios::binary);
    return Bytes(std::istreambuf_iterator<char>(f), {});
}

const std::wstring protectedItem = L"O:BAG:BAD:(A;;FRFX;;;WD)";

InstallPlan plan(const std::wstring& folder, const std::wstring& file, HANDLE user = nullptr,
                 bool managed = true, PSID administrator = nullptr) {
    PSECURITY_DESCRIPTOR dir{}, image{};
    InstallPlan result{ERROR_INVALID_SECURITY_DESCR};
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(folder.c_str(), SDDL_REVISION_1, &dir,
                                                             nullptr) &&
        ConvertStringSecurityDescriptorToSecurityDescriptorW(file.c_str(), SDDL_REVISION_1, &image, nullptr))
        result = checkAccess(dir, image, managed, user, administrator);
    LocalFree(dir);
    LocalFree(image);
    return result;
}

DWORD permissions(const wchar_t* rules, bool folder) {
    return (folder ? plan(rules, protectedItem) : plan(protectedItem, rules)).error;
}

int accessTests() {
    // Use real AccessCheck decisions without changing the machine's Program Files permissions.
    HANDLE token{}, user{};
    CHECK(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &token));
    CHECK(DuplicateToken(token, SecurityImpersonation, &user));
    CloseHandle(token);
    alignas(TOKEN_USER) BYTE identity[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    DWORD size{};
    CHECK(GetTokenInformation(user, TokenUser, identity, sizeof(identity), &size));
    LPWSTR text{};
    auto account = reinterpret_cast<TOKEN_USER*>(identity)->User.Sid;
    CHECK(ConvertSidToStringSidW(account, &text));
    const std::wstring sid(text);
    LocalFree(text);

    auto owner = L"O:" + sid + L"G:BAD:";
    auto grant = L"(A;;FA;;;" + sid + L")";
    auto mine = owner + grant;
    auto delegated = protectedItem + grant;
    auto shared = mine + L"(A;;FW;;;WD)";
    auto noDelete = owner + L"(A;;FRFWFX;;;" + sid + L")";
    auto denied = owner + L"(D;;0x2;;;WD)" + grant; // Everyone denied FILE_ADD_FILE.
    auto normal = plan(mine, mine, user);
    CHECK(!normal.error && normal.mode == InstallMode::User);
    auto personal = plan(delegated, mine, user);
    CHECK(!personal.error && personal.mode == InstallMode::User);
    CHECK(plan(mine, mine).error == unsafeFolderOwner);
    CHECK(plan(protectedItem, mine).error == unsafeFileOwner);
    CHECK(plan(delegated, delegated).error == unsafeFolderPermissions);
    CHECK(plan(shared, mine, user).error == unsafeFolderPermissions);
    CHECK(plan(mine, shared, user).error == unsafeFilePermissions);
    auto blocked = plan(protectedItem, mine, user);
    CHECK(blocked.error == unsafeFileOwner && blocked.userError == folderNotWritable);
    CHECK(plan(denied, mine, user).error == unsafeFolderOwner);
    blocked = plan(noDelete, noDelete, user);
    CHECK(blocked.error == unsafeFolderOwner && blocked.userError == fileNotReplaceable);
    auto parentDelete = plan(mine, noDelete, user);
    CHECK(!parentDelete.error && parentDelete.mode == InstallMode::User);
    auto admin = plan(protectedItem, protectedItem, user);
    CHECK(!admin.error && admin.mode == InstallMode::Administrator);
    CHECK(plan(protectedItem, protectedItem).mode == InstallMode::Administrator);
    // Test the same ACLs with and without evidence of a linked administrator.
    // The launcher has an impersonation token, the elevated helper has none.
    auto personalOwner = owner + L"(A;;FRFX;;;WD)";
    auto otherOwner = L"O:BUG:BAD:(A;;FRFX;;;BU)";
    CHECK(plan(protectedItem, personalOwner, user).error == unsafeFileOwner);
    CHECK(plan(personalOwner, protectedItem, user).error == unsafeFolderOwner);
    for (HANDLE caller : {user, HANDLE{}}) {
        auto file = plan(protectedItem, mine, caller, true, account);
        auto folder = plan(personalOwner, protectedItem, caller, true, account);
        auto both = plan(personalOwner, personalOwner, caller, true, account);
        for (auto allowed : {file, folder, both})
            CHECK(!allowed.error && allowed.mode == InstallMode::PersonalAdministrator);
        CHECK(plan(protectedItem, protectedItem, caller, true, account).mode == InstallMode::Administrator);
        CHECK(plan(protectedItem, shared, caller, true, account).error == unsafeFilePermissions);
        CHECK(plan(shared, protectedItem, caller, true, account).error == unsafeFolderPermissions);
        CHECK(plan(protectedItem, otherOwner, caller, true, account).error == unsafeFileOwner);
        CHECK(plan(otherOwner, protectedItem, caller, true, account).error == unsafeFolderOwner);
    }
    CHECK(plan(mine, mine, user, true, account).mode == InstallMode::User);
    CHECK(plan(protectedItem, mine, user, false, account).error == folderNotWritable);
    CHECK(plan(mine, mine, nullptr, false, account).error == portableAdmin);
    BYTE unrelated[SECURITY_MAX_SID_SIZE]{};
    DWORD length = sizeof(unrelated);
    CHECK(CreateWellKnownSid(WinBuiltinGuestsSid, nullptr, unrelated, &length));
    CHECK(plan(protectedItem, mine, user, true, unrelated).error == wrongAdministrator);
    CHECK(plan(protectedItem, mine, nullptr, true, unrelated).error == unsafeFileOwner);
    CHECK(plan(mine, mine, nullptr, false).error == portableAdmin);
    auto portable = plan(mine, mine, user, false);
    CHECK(!portable.error && portable.mode == InstallMode::User);
    CHECK(plan(protectedItem, mine, user, false).error == folderNotWritable);
    CHECK(plan(mine, protectedItem, user, false).error == fileNotReplaceable);
    CHECK(plan(noDelete, noDelete, user, false).error == fileNotReplaceable);
    CHECK(plan(denied, mine, user, false).error == folderNotWritable);
    CHECK(checkAccess(nullptr, nullptr, true, user).error == cannotInspectFolder);
    CHECK(plan(mine, mine, INVALID_HANDLE_VALUE).error == cannotCheckAccess);
    CloseHandle(user);
    return 0;
}

// Wine accepts launches that Windows refuses, so run this on Windows too. It
// starts this test again with the same token and launch code as the updater.
constexpr DWORD restarted = 37;
int restartTest() {
    HANDLE original{};
    TOKEN_ELEVATION elevation{};
    DWORD size{}, code{};
    CHECK(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &original));
    CHECK(GetTokenInformation(original, TokenElevation, &elevation, sizeof(elevation), &size));
    if (!elevation.TokenIsElevated) {
        std::cout << "Skipped the restart after approval. Run this test as administrator to include it\n";
        CloseHandle(original);
        return 0;
    }
    HANDLE token = restartToken(original);
    CHECK(token);
    wchar_t path[32768];
    size = GetModuleFileNameW(nullptr, path, 32768);
    CHECK(size && size < 32768);
    HANDLE child = startProcess(path, L"--restarted", token);
    if (!child) std::cerr << "Windows error " << GetLastError() << '\n';
    CHECK(child);
    CHECK(WaitForSingleObject(child, 30000) == WAIT_OBJECT_0);
    CHECK(GetExitCodeProcess(child, &code) && code == restarted);
    for (HANDLE handle : {child, token, original})
        CloseHandle(handle);
    std::cout << "Restart after administrator approval passed\n";
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--restarted") return restarted;
    CHECK(argc == 3);
    CHECK(restartTest() == 0);
    // Include inherited Program Files grants without depending on account name resolution.
    CHECK(permissions(L"O:BAD:(A;;FA;;;SY)(A;;FA;;;BA)(A;;FRFX;;;BU)(A;OICIIO;GA;;;CO)"
                      L"(A;ID;FA;;;S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464)",
                      true) == 0);
    CHECK(permissions(L"O:SYD:(A;;FA;;;BA)(A;;FRFX;;;BU)", false) == 0);
    CHECK(permissions(L"O:BUD:(A;;FRFX;;;BU)", true) == unsafeFolderOwner);
    CHECK(permissions(L"O:BUD:(A;;FRFX;;;BU)", false) == unsafeFileOwner);
    CHECK(permissions(L"O:BAD:(A;;FW;;;BU)", true) == unsafeFolderPermissions);
    CHECK(permissions(L"O:BAD:(A;;WD;;;WD)", false) == unsafeFilePermissions);
    CHECK(permissions(L"O:BAD:(A;;FA;;;S-1-5-80-0)", false) == unsafeFilePermissions);
    CHECK(accessTests() == 0);
    CHECK(!installProblem(ERROR_SUCCESS));
    auto fileOwner = installProblem(permissions(L"O:BUD:(A;;FRFX;;;BU)", false));
    CHECK(fileOwner.title.find(filename) != std::wstring::npos);
    CHECK(fileOwner.reason.find(L"TrustedInstaller") != std::wstring::npos);
    CHECK(fileOwner.action.find(L"Administrators") != std::wstring::npos);
    CHECK(fileOwner.action != installProblem(unsafeFolderOwner).action);
    CHECK(fileOwner.title != installProblem(approvalDenied).title);
    CHECK(installProblem(unsafeFilePermissions).title != installProblem(unsafeFolderPermissions).title);
    CHECK(installProblem(ERROR_DISK_FULL).title != installProblem(ERROR_ACCESS_DENIED).title);
    CHECK(installProblem(wrongVersion).reason != installProblem(stageMismatch).reason);
    for (DWORD code = portableAdmin; code <= wrongAdministrator; ++code) {
        auto problem = installProblem(code);
        CHECK(problem && !problem.reason.empty() && !problem.action.empty());
        CHECK(problem.title != installProblem(99999).title);
    }
    CHECK(installProblem(99999).reason.find(L"99999") != std::wstring::npos);
    CHECK(networkProblem(false, 0, 404).reason.find(L"404") != std::wstring::npos);
    CHECK(networkProblem(true, 0, 503).title.find(filename) != std::wstring::npos);
    CHECK(networkProblem(true, 0, 429).action != networkProblem(true, 0, 404).action);
    auto timeout = networkProblem(true, ERROR_WINHTTP_TIMEOUT);
    CHECK(timeout.reason.find(std::to_wstring(ERROR_WINHTTP_TIMEOUT)) != std::wstring::npos);
    CHECK(timeout.reason != networkProblem(true, ERROR_WINHTTP_SECURE_FAILURE).reason);
    CHECK(checkInstallation().error == ERROR_BAD_PATHNAME); // The test executable is not SlateVNC.exe.
    auto ticket = readFile(argv[1]), image = readFile(argv[2]);
    Release release{};
    CHECK(ticket.size() == ticketSize);
    CHECK(readRelease(ticket, release));
    CHECK(release.version == current);
    CHECK(verifyImage(release, image));
    const auto path = std::filesystem::path(argv[2]).wstring();
    CHECK(versionMatches(path, release));
    auto wrong = release;
    wrong.version.patch ^= 1;
    CHECK(!versionMatches(path, wrong));
    CHECK(!readRelease(Buffer(ticket).first(ticketSize - 1), release));
    for (auto index : {0, 8, 16, 32, 63, 64, 319}) {
        ticket[index] ^= 1;
        CHECK(!readRelease(ticket, release));
        ticket[index] ^= 1;
    }
    Bytes package = ticket;
    package.insert(package.end(), image.begin(), image.end());
    CHECK(verifyPackage(package, release));
    package.back() ^= 1;
    CHECK(!verifyPackage(package, release));
    CHECK(install(nullptr, package, false) == ERROR_INVALID_DATA);
    package.pop_back();
    CHECK(!verifyPackage(package, release));
    CHECK(!verifyPackage({}, release));

    Version older{1, 0, 9}, newer{1, 0, 10};
    CHECK(shouldDownload(older, newer, true, L"1.0.9"));
    CHECK(!shouldDownload(older, newer, true, L"1.0.10"));
    CHECK(shouldDownload(older, newer, false, L"1.0.10"));
    CHECK(shouldDownload(newer, newer, false, L""));
    CHECK(!shouldDownload(newer, newer, true, L""));
    CHECK(!shouldDownload(newer, older, false, L""));
    CHECK(!shouldDownload(newer, older, true, L""));
    DWORD status{};
    for (auto line : {L"--update-apply", L"--update-prepare 5 ../",
                      L"--update-prepare 4294967296 0123456789abcdef0123456789abcdef",
                      L"--update-finish 0 0123456789abcdef0123456789abcdef",
                      L"--update-clean 1 ffffffffffffffffffffffffffffffff extra"})
        CHECK(command(line, status) && status == ERROR_INVALID_PARAMETER);
    CHECK(!command(L"--startup", status));
    std::cout << "Signed release, image verification, update policy and helper arguments passed\n";
}
