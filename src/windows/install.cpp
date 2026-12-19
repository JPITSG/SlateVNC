// Adapted from K1 Max Manager, copyright (c) 2026 JP IT. See licenses/keyboard.txt.
#include "update.hpp"
#include <aclapi.h>
#include <bcrypt.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <userenv.h>
#include <cstring>
#include <cwchar>

namespace slate::update {
namespace {
using std::wstring;
struct Handle {
    HANDLE value;
    explicit Handle(HANDLE h = nullptr) : value(h) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { reset(); }
    explicit operator bool() const { return value && value != INVALID_HANDLE_VALUE; }
    void reset(HANDLE h = nullptr) {
        if (*this) CloseHandle(value);
        value = h;
    }
};

wstring module() {
    wchar_t path[32768];
    DWORD size = GetModuleFileNameW(nullptr, path, 32768);
    return size && size < 32768 ? wstring(path, size) : L"";
}
bool same(const wstring& a, const wstring& b) {
    return !_wcsicmp(a.c_str(), b.c_str());
}
wstring programFolder() {
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, KF_FLAG_DEFAULT_PATH, nullptr, &path))) return {};
    wstring dir = wstring(path) + L"\\SlateVNC";
    CoTaskMemFree(path);
    return dir;
}
bool trustedOwner(PSID sid) {
    if (IsWellKnownSid(sid, WinBuiltinAdministratorsSid) || IsWellKnownSid(sid, WinLocalSystemSid))
        return true;
    // Compare the Windows Modules Installer service SID directly. A name lookup
    // can fail even when the inherited Program Files permissions are correct.
    PSID installer = nullptr;
    if (!ConvertStringSidToSidW(L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464",
                                &installer))
        return false;
    bool sameSid = EqualSid(sid, installer);
    LocalFree(installer);
    return sameSid;
}

struct Security {
    PSECURITY_DESCRIPTOR descriptor{};
    ~Security() { LocalFree(descriptor); }
    bool read(wstring path) {
        constexpr DWORD fields =
            OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
        return GetNamedSecurityInfoW(path.data(), SE_FILE_OBJECT, fields, nullptr, nullptr, nullptr, nullptr,
                                     &descriptor) == ERROR_SUCCESS;
    }
};

// The current user's SID is allowed only for a non-elevated update. An elevated
// helper must never trust an executable or directory controlled by that user.
DWORD checkPermissions(PSECURITY_DESCRIPTOR sd, bool folder, PSID user) {
    const DWORD unreadable = folder ? cannotInspectFolder : cannotInspectFile;
    PSID owner{};
    PACL acl{};
    BOOL present{}, inherited{};
    if (!sd || !GetSecurityDescriptorOwner(sd, &owner, &inherited) || !owner || !IsValidSid(owner) ||
        !GetSecurityDescriptorDacl(sd, &present, &acl, &inherited))
        return unreadable;
    auto trusted = [user](PSID sid) { return trustedOwner(sid) || (user && EqualSid(user, sid)); };
    if (!trusted(owner)) return folder ? unsafeFolderOwner : unsafeFileOwner;
    if (!present || !acl) return folder ? unsafeFolderPermissions : unsafeFilePermissions;
    if (!IsValidAcl(acl)) return unreadable;
    // Inspect every grant, including grants to individual user accounts.
    constexpr DWORD modify = GENERIC_ALL | GENERIC_WRITE | FILE_WRITE_DATA | FILE_APPEND_DATA |
                             FILE_DELETE_CHILD | FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES | DELETE | WRITE_DAC |
                             WRITE_OWNER;
    for (DWORD i = 0; i < acl->AceCount; ++i) {
        void* entry = nullptr;
        if (!GetAce(acl, i, &entry)) return unreadable;
        auto ace = static_cast<ACCESS_ALLOWED_ACE*>(entry);
        if (ace->Header.AceFlags & INHERIT_ONLY_ACE || ace->Header.AceType == ACCESS_DENIED_ACE_TYPE)
            continue;
        if (ace->Header.AceType != ACCESS_ALLOWED_ACE_TYPE) return unreadable;
        if ((ace->Mask & modify) && !trusted(&ace->SidStart))
            return folder ? unsafeFolderPermissions : unsafeFilePermissions;
    }
    return ERROR_SUCCESS;
}

// Opening the running executable for writing can fail because it is mapped.
// Check its ACL against the real token without creating or changing any files.
bool effectiveAccess(PSECURITY_DESCRIPTOR sd, HANDLE token, DWORD& rights) {
    GENERIC_MAPPING mapping{FILE_GENERIC_READ, FILE_GENERIC_WRITE, FILE_GENERIC_EXECUTE, FILE_ALL_ACCESS};
    PRIVILEGE_SET privileges{};
    DWORD size = sizeof(privileges);
    BOOL allowed{};
    if (!AccessCheck(sd, token, MAXIMUM_ALLOWED, &mapping, &privileges, &size, &rights, &allowed))
        return false;
    if (!allowed) rights = 0;
    return true;
}
} // namespace

InstallPlan checkAccess(PSECURITY_DESCRIPTOR folder, PSECURITY_DESCRIPTOR file, bool managed,
                        HANDLE standardUser) {
    if (!managed && !standardUser) return {portableAdmin};
    if (!folder) return {cannotInspectFolder};
    if (!file) return {cannotInspectFile};

    InstallPlan plan;
    PSID user = nullptr;
    alignas(TOKEN_USER) BYTE identity[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    if (standardUser) {
        DWORD dirRights{}, fileRights{};
        if (!effectiveAccess(folder, standardUser, dirRights) ||
            !effectiveAccess(file, standardUser, fileRights))
            return {cannotCheckAccess};
        // Create the helper, staged image and backup, then replace the old
        // image. Windows permits deletion via the file or its parent.
        constexpr DWORD access = FILE_GENERIC_READ | FILE_WRITE_DATA;
        bool create = dirRights & FILE_ADD_FILE;
        bool replace =
            (fileRights & access) == access && ((fileRights & DELETE) || (dirRights & FILE_DELETE_CHILD));
        if (create && replace) {
            if (!managed) return {};
            DWORD size{};
            if (!GetTokenInformation(standardUser, TokenUser, identity, sizeof(identity), &size))
                return {cannotCheckAccess};
            user = reinterpret_cast<TOKEN_USER*>(identity)->User.Sid;
        } else {
            plan.userError = create ? fileNotReplaceable : folderNotWritable;
            if (!managed) return {plan.userError};
        }
    }
    plan.error = checkPermissions(folder, true, user);
    if (!plan.error) plan.error = checkPermissions(file, false, user);
    if (!plan.error && !user) plan.mode = InstallMode::Administrator;
    return plan;
}

namespace {
bool regular(const wstring& path) {
    auto attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES &&
           !(attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY));
}
bool sourceProcess(HANDLE process, const wstring& path) {
    wchar_t file[32768];
    DWORD n = 32768;
    return QueryFullProcessImageNameW(process, 0, file, &n) && same(path, file);
}
wstring targetPath(const wstring& file) {
    return file.substr(0, file.find_last_of(L'\\') + 1) + filename;
}
InstallPlan checkLocation(const wstring& file, bool helper = false) {
    auto attr = GetFileAttributesW(file.c_str());
    if (!same(file, targetPath(file)) || attr == INVALID_FILE_ATTRIBUTES ||
        (attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)))
        return {ERROR_BAD_PATHNAME};
    if (attr & FILE_ATTRIBUTE_READONLY) return {fileReadOnly};
    auto dir = programFolder();
    const bool managed = !dir.empty() && same(file, dir + L"\\" + filename);
    if (managed) {
        DWORD attrs = GetFileAttributesW(dir.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
            (attrs & FILE_ATTRIBUTE_REPARSE_POINT))
            return {cannotInspectInstall};
    } else
        dir = file.substr(0, file.find_last_of(L'\\') + 1);

    Handle token, user;
    TOKEN_ELEVATION elevation{};
    DWORD size{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY | TOKEN_DUPLICATE, &token.value) ||
        !GetTokenInformation(token.value, TokenElevation, &elevation, sizeof(elevation), &size))
        return {cannotCheckAccess};
    const bool admin = IsUserAnAdmin();
    if (!elevation.TokenIsElevated && !admin) {
        if (!DuplicateToken(token.value, SecurityImpersonation, &user.value)) return {cannotCheckAccess};
    } else if (!managed)
        return {portableAdmin};
    else if (!admin)
        return {cannotCheckAccess};

    Security folder, image;
    if (!folder.read(dir)) return {cannotInspectFolder};
    if (!image.read(file)) return {cannotInspectFile};
    auto plan = checkAccess(folder.descriptor, image.descriptor, managed, user.value);
    // Only the interactive installer can request elevation. Helpers must
    // independently authorize their actual token and never switch modes.
    if (!plan.error && helper && user && plan.mode == InstallMode::Administrator) return {accessChanged};
    return plan;
}

struct Handoff {
    wstring id, target, helper, base;
    Handoff(const wstring& file, const wstring& nonce) : id(nonce) {
        target = targetPath(file);
        helper = target + L"." + id + L".apply.exe";
        base = L"Local\\SlateVNC." + id;
    }
    wstring name(const wchar_t* suffix) const { return base + suffix; }
    wstring args(const wchar_t* step, DWORD pid) const {
        return L"--update-" + wstring(step) + L" " + std::to_wstring(pid) + L" " + id;
    }
};
struct View {
    void* p;
    ~View() {
        if (p) UnmapViewOfFile(p);
    }
};

bool launch(const wstring& path, const wstring& args, Handle& process, HANDLE token = nullptr) {
    wstring line = L"\"" + path + L"\" " + args;
    wstring dir = path.substr(0, path.find_last_of(L'\\'));
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    BOOL ok;
    if (token) {
        void* env = nullptr;
        if (!CreateEnvironmentBlock(&env, token, FALSE)) return false;
        ok = CreateProcessWithTokenW(token, 0, path.c_str(), line.data(), CREATE_UNICODE_ENVIRONMENT, env,
                                     dir.c_str(), &si, &pi);
        DWORD error = ok ? ERROR_SUCCESS : GetLastError();
        DestroyEnvironmentBlock(env);
        if (!ok) SetLastError(error);
    } else {
        ok = CreateProcessW(path.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si,
                            &pi);
    }
    if (!ok) return false;
    CloseHandle(pi.hThread);
    process.reset(pi.hProcess);
    return true;
}

// Copy from the original user's shared memory into private memory before
// checking the signature. Never accept a path or a digest from the caller.
DWORD unpack(const Handoff& h, Bytes& data, Release& r) {
    Handle map(OpenFileMappingW(FILE_MAP_READ, FALSE, h.name(L".data").c_str()));
    if (!map) return ERROR_INVALID_HANDLE;
    View header{MapViewOfFile(map.value, FILE_MAP_READ, 0, 0, ticketSize)};
    if (!header.p) return ERROR_INVALID_HANDLE;
    uint8_t record[ticketSize];
    memcpy(record, header.p, sizeof(record));
    if (!readRelease(record, r)) return ERROR_INVALID_DATA;
    data.resize(sizeof(record) + r.size);
    View all{MapViewOfFile(map.value, FILE_MAP_READ, 0, 0, data.size())};
    if (!all.p) return ERROR_INVALID_HANDLE;
    memcpy(data.data(), all.p, data.size());
    // The complete copy may differ from the first view. Authenticate that exact copy.
    return verifyPackage(data, r) ? ERROR_SUCCESS : ERROR_INVALID_DATA;
}

// Preserve actionable Windows errors across the helper process boundary.
DWORD fileError(DWORD fallback) {
    DWORD code = GetLastError();
    switch (code) {
    case ERROR_ACCESS_DENIED:
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
        return code;
    default:
        return fallback;
    }
}

struct Staged {
    wstring path;
    bool created = false;
    ~Staged() {
        if (created) DeleteFileW(path.c_str());
    }
    DWORD write(const Bytes& data, const Release& r) {
        Handle file(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!file) return fileError(cannotCreateStage);
        created = true;
        DWORD n = 0;
        if (!WriteFile(file.value, data.data() + ticketSize, r.size, &n, nullptr) ||
            !FlushFileBuffers(file.value))
            return fileError(cannotWriteStage);
        if (n != r.size) return cannotWriteStage;
        if (SetFilePointer(file.value, 0, nullptr, FILE_BEGIN) != 0) return cannotReadStage;
        Bytes verify(r.size);
        if (!ReadFile(file.value, verify.data(), r.size, &n, nullptr)) return fileError(cannotReadStage);
        if (n != r.size) return cannotReadStage;
        if (!verifyImage(r, verify)) return stageMismatch;
        file.reset();
        return versionMatches(path, r) ? ERROR_SUCCESS : DWORD(wrongVersion);
    }
};

// The installed copy is the only program given to runas. It creates its
// own short-lived helper beside itself, outside user-writable temp folders.
DWORD prepare(const Handoff& h, DWORD pid, bool reopen) {
    Handle ready(OpenEventW(SYNCHRONIZE, FALSE, h.name(L".ready").c_str()));
    Handle worker;
    if (!ready) return ERROR_INVALID_HANDLE;
    if (!CopyFileW(h.target.c_str(), h.helper.c_str(), TRUE)) return fileError(ERROR_CANNOT_MAKE);
    if (!launch(h.helper, h.args(reopen ? L"apply-open" : L"apply", pid), worker)) {
        DeleteFileW(h.helper.c_str());
        return ERROR_PROCESS_ABORTED;
    }
    HANDLE wait[] = {worker.value, ready.value};
    DWORD status = WaitForMultipleObjects(2, wait, FALSE, 20000);
    if (status == WAIT_OBJECT_0 + 1) return 0;
    if (status == WAIT_OBJECT_0) {
        DWORD code{};
        DeleteFileW(h.helper.c_str());
        if (GetExitCodeProcess(worker.value, &code) && code) return code;
    }
    return status == WAIT_TIMEOUT ? ERROR_TIMEOUT : ERROR_INVALID_HANDLE;
}

void notice(const wstring& message) {
    MessageBoxW(nullptr, message.c_str(), L"Slate VNC update", MB_OK | MB_ICONERROR);
}

DWORD apply(const Handoff& h, HANDLE parent, bool reopen, InstallMode mode) {
    Handle ready(OpenEventW(EVENT_MODIFY_STATE, FALSE, h.name(L".ready").c_str()));
    Handle started(OpenEventW(SYNCHRONIZE, FALSE, h.name(L".started").c_str()));
    Handle approved(OpenEventW(SYNCHRONIZE, FALSE, h.name(L".approved").c_str()));
    if (!ready || !started || !approved) return ERROR_INVALID_HANDLE;
    // Keep the original desktop user, even for an over-the-shoulder UAC
    // approval. Never fall back to launching the UI as administrator.
    Handle original, token;
    if (mode == InstallMode::Administrator &&
        (!OpenProcessToken(parent, TOKEN_QUERY | TOKEN_DUPLICATE, &original.value) ||
         !DuplicateTokenEx(original.value, TOKEN_QUERY | TOKEN_DUPLICATE | TOKEN_ASSIGN_PRIMARY, nullptr,
                           SecurityImpersonation, TokenPrimary, &token.value)))
        return cannotRestartAsUser;
    Bytes data;
    Release release{};
    Staged stage{h.target + L"." + h.id + L".new"};
    wstring backup = h.target + L"." + h.id + L".bak";
    if (auto status = unpack(h, data, release)) return status;
    if (auto status = stage.write(data, release)) return status;
    if (GetFileAttributesW(backup.c_str()) != INVALID_FILE_ATTRIBUTES) return backupExists;
    auto stillAuthorized = [&] {
        const auto plan = checkLocation(h.target, true);
        return !plan.error && plan.mode == mode;
    };
    if (!stillAuthorized()) return accessChanged;
    // A slow helper must never replace a file after the UI has already reported a timeout.
    if (!SetEvent(ready.value) || WaitForSingleObject(approved.value, 30000) != WAIT_OBJECT_0)
        return ERROR_TIMEOUT;
    if (WaitForSingleObject(parent, 120000) != WAIT_OBJECT_0) {
        notice(L"Slate VNC did not finish closing. The installed file is unchanged. Exit from the tray and "
               L"try again.");
        return ERROR_TIMEOUT;
    }
    if (!stillAuthorized()) {
        notice(L"Installation access changed while Slate VNC was closing. The update was stopped. "
               L"Reopen Slate VNC and click Check installation.");
        return accessChanged;
    }
    Handle app;
    wstring reason;
    if (ReplaceFileW(h.target.c_str(), stage.path.c_str(), backup.c_str(), 0, nullptr, nullptr)) {
        stage.created = false;
        if (launch(h.target, h.args(reopen ? L"finish-open" : L"finish", GetCurrentProcessId()), app,
                   token.value)) {
            HANDLE wait[] = {started.value, app.value};
            DWORD status = WaitForMultipleObjects(2, wait, FALSE, 30000);
            if (status == WAIT_OBJECT_0) {
                DeleteFileW(backup.c_str());
                return 0;
            }
            if (status != WAIT_OBJECT_0 + 1) {
                notice(L"The new version did not confirm startup. Keep the .bak file in the SlateVNC folder "
                       L"until you verify that the app works.");
                return ERROR_TIMEOUT;
            }
            reason = L"The new version closed before it confirmed startup.";
        } else
            reason =
                L"Windows could not start the new version (error " + std::to_wstring(GetLastError()) + L").";
        if (!ReplaceFileW(h.target.c_str(), backup.c_str(), nullptr, 0, nullptr, nullptr)) {
            notice(reason + L"\n\nWindows could not restore the previous version (error " +
                   std::to_wstring(GetLastError()) + L"). Keep the .bak file in the SlateVNC folder.");
            return ERROR_GEN_FAILURE;
        }
    } else {
        DWORD error = GetLastError();
        reason = L"Windows could not replace SlateVNC.exe (error " + std::to_wstring(error) + L").";
        if (error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION)
            reason += L" Close other programs using the file before retrying.";
        if (!regular(h.target) && !MoveFileW(backup.c_str(), h.target.c_str())) {
            notice(reason + L"\n\nWindows could not restore the original file. Keep any .bak file in the "
                            L"SlateVNC folder.");
            return ERROR_GEN_FAILURE;
        }
    }
    if (launch(h.target, L"--update-restored", app, token.value))
        notice(reason + L"\n\nThe previous version has been restarted.");
    else
        notice(reason + L"\n\nWindows could not restart the previous version. Open SlateVNC.exe manually.");
    return ERROR_GEN_FAILURE;
}

wstring finishId;
bool openAfter = false;
} // namespace

InstallPlan checkInstallation() {
    return checkLocation(module());
}

DWORD install(HWND owner, const Bytes& package, bool reopen) {
    Release r{};
    if (!verifyPackage(package, r)) return ERROR_INVALID_DATA;
    uint8_t bytes[16];
    wchar_t id[32];
    if (BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return cannotCreateId;
    constexpr wchar_t hex[] = L"0123456789abcdef";
    for (size_t i = 0; i < sizeof(bytes); ++i) {
        id[2 * i] = hex[bytes[i] >> 4];
        id[2 * i + 1] = hex[bytes[i] & 15];
    }
    wstring file = module();
    Handoff h(file, wstring(id, id + 32));
    const auto plan = checkLocation(file);
    if (plan.error) return plan.error;
    Handle map(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, (DWORD)package.size(),
                                  h.name(L".data").c_str()));
    if (!map || GetLastError() == ERROR_ALREADY_EXISTS) return ERROR_INVALID_HANDLE;
    View view{MapViewOfFile(map.value, FILE_MAP_WRITE, 0, 0, package.size())};
    if (!view.p) return ERROR_INVALID_HANDLE;
    memcpy(view.p, package.data(), package.size());
    Handle ready(CreateEventW(nullptr, TRUE, FALSE, h.name(L".ready").c_str()));
    if (!ready || GetLastError() == ERROR_ALREADY_EXISTS) return ERROR_INVALID_HANDLE;
    Handle approved(CreateEventW(nullptr, TRUE, FALSE, h.name(L".approved").c_str()));
    if (!approved || GetLastError() == ERROR_ALREADY_EXISTS) return ERROR_INVALID_HANDLE;
    Handle started(CreateEventW(nullptr, TRUE, FALSE, h.name(L".started").c_str()));
    if (!started || GetLastError() == ERROR_ALREADY_EXISTS) return ERROR_INVALID_HANDLE;
    wstring args = h.args(reopen ? L"prepare-open" : L"prepare", GetCurrentProcessId());
    Handle child;
    if (plan.mode == InstallMode::Administrator) {
        SHELLEXECUTEINFOW exec{};
        exec.cbSize = sizeof(exec);
        exec.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
        exec.hwnd = owner;
        exec.lpVerb = L"runas";
        exec.lpFile = file.c_str();
        exec.lpParameters = args.c_str();
        const auto dir = programFolder();
        exec.lpDirectory = dir.c_str();
        exec.nShow = SW_HIDE;
        HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        DWORD error = ShellExecuteExW(&exec) ? ERROR_SUCCESS : GetLastError();
        if (SUCCEEDED(com)) CoUninitialize();
        if (error == ERROR_ACCESS_DENIED) return approvalDenied;
        if (error) return error;
        child.reset(exec.hProcess);
    } else if (!launch(file, args, child))
        return ERROR_PROCESS_ABORTED;
    DWORD status = 0;
    if (!child || WaitForSingleObject(child.value, 30000) != WAIT_OBJECT_0 ||
        !GetExitCodeProcess(child.value, &status))
        return ERROR_TIMEOUT;
    if (status) return status;
    return WaitForSingleObject(ready.value, 0) == WAIT_OBJECT_0 && SetEvent(approved.value)
               ? 0
               : ERROR_INVALID_HANDLE;
}

// No caller-supplied paths. Only replace SlateVNC.exe in this program's
// own directory. Elevated operations are restricted to the managed install.
bool command(const wchar_t* line, DWORD& result) {
    if (!line || wcsncmp(line, L"--update-", 9)) return false;
    result = ERROR_INVALID_PARAMETER;
    if (!wcscmp(line, L"--update-restored")) return false;
    int count = 0;
    auto argv = CommandLineToArgvW(line, &count);
    if (!argv) return true;
    wstring action = count == 3 ? argv[0] : L"", arg = count == 3 ? argv[1] : L"",
            id = count == 3 ? argv[2] : L"";
    LocalFree(argv);
    if (id.size() != 32 || id.find_first_not_of(L"0123456789abcdef") != wstring::npos || arg.empty() ||
        arg.size() > 10 || arg.find_first_not_of(L"0123456789") != wstring::npos)
        return true;
    auto parsed = std::wcstoull(arg.c_str(), nullptr, 10);
    if (!parsed || parsed > UINT32_MAX) return true;
    auto pid = static_cast<DWORD>(parsed);
    const auto file = module();
    Handoff h(file, id);
    bool worker = action == L"--update-apply" || action == L"--update-apply-open";
    if (!same(file, worker ? h.helper : h.target)) return true;
    if (action == L"--update-finish" || action == L"--update-finish-open") {
        finishId = id;
        openAfter = action == L"--update-finish-open";
        return false;
    }
    result = ERROR_BAD_PATHNAME;
    if (!regular(file)) return true;
    const auto plan = checkLocation(h.target, true);
    result = plan.error;
    if (result) return true;
    result = cannotVerifyParent;
    Handle old(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (action == L"--update-clean") {
        if (old &&
            (!sourceProcess(old.value, h.helper) || WaitForSingleObject(old.value, 10000) != WAIT_OBJECT_0))
            return true;
        if (regular(h.helper) && DeleteFileW(h.helper.c_str())) result = 0;
        return true;
    }
    if (!old || !sourceProcess(old.value, h.target) || pid == GetCurrentProcessId()) return true;
    if (action == L"--update-prepare" || action == L"--update-prepare-open")
        result = prepare(h, pid, action == L"--update-prepare-open");
    if (worker) {
        result = apply(h, old.value, action == L"--update-apply-open", plan.mode);
        const auto after = checkLocation(h.target, true);
        if (after.error || after.mode != plan.mode) return true;
        Handle cleanup;
        if (!launch(h.target, h.args(L"clean", GetCurrentProcessId()), cleanup) &&
            plan.mode == InstallMode::Administrator)
            MoveFileExW(h.helper.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    }
    return true;
}

bool finish(bool& reopen) {
    if (finishId.empty()) return false;
    wstring event = L"Local\\SlateVNC." + finishId + L".started";
    Handle started(OpenEventW(EVENT_MODIFY_STATE, FALSE, event.c_str()));
    if (!started || !SetEvent(started.value)) return false;
    reopen = openAfter;
    return true;
}
} // namespace slate::update
