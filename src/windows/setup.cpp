#include "setup.hpp"
#include "install.hpp"
#include <aclapi.h>
#include <shlobj.h>

namespace slate::setup {
using std::wstring;
using namespace update;
namespace {
constexpr wchar_t parameters[] = L"SYSTEM\\CurrentControlSet\\Services\\SlateVNC\\Parameters";
constexpr wchar_t settings[] = L".DEFAULT\\Software\\SlateVNC"; // Where Windows keeps the system's own.
constexpr wchar_t ownerValue[] = L"Owner", errorValue[] = L"UpdateError", policyValue[] = L"PolicyChanged";
// Windows runs these files with full rights, so only administrators may change them.
constexpr wchar_t folderRules[] = L"O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;0x1200a9;;;BU)";
constexpr wchar_t fileRules[] = L"O:BAG:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;0x1200a9;;;BU)";
constexpr DWORD patience = 30000;

struct Control {
    SC_HANDLE value;
    explicit Control(SC_HANDLE h = nullptr) : value(h) {}
    Control(const Control&) = delete;
    Control& operator=(const Control&) = delete;
    ~Control() { reset(); }
    void reset(SC_HANDLE h = nullptr) {
        if (value) CloseServiceHandle(value);
        value = h;
    }
};
SERVICE_STATUS_PROCESS query(SC_HANDLE service) {
    SERVICE_STATUS_PROCESS status{};
    DWORD size{};
    QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE*>(&status), sizeof(status),
                         &size);
    return status;
}
bool settle(SC_HANDLE service, DWORD state) {
    for (const auto end = GetTickCount64() + patience; GetTickCount64() < end; Sleep(50)) {
        const auto now = query(service).dwCurrentState;
        if (now == state) return true;
        if (now == SERVICE_STOPPED) return false; // It gave up while starting.
    }
    return false;
}
bool start(SC_HANDLE service) {
    return (StartServiceW(service, 0, nullptr) || GetLastError() == ERROR_SERVICE_ALREADY_RUNNING) &&
           settle(service, SERVICE_RUNNING);
}
bool stop(SC_HANDLE service) {
    SERVICE_STATUS status{};
    for (const auto end = GetTickCount64() + patience; GetTickCount64() < end; Sleep(50)) {
        if (ControlService(service, SERVICE_CONTROL_STOP, &status)) break;
        if (GetLastError() == ERROR_SERVICE_NOT_ACTIVE) return true;
    }
    return settle(service, SERVICE_STOPPED);
}
void enable(const wchar_t* privilege) {
    Handle token;
    TOKEN_PRIVILEGES change{1, {{{}, SE_PRIVILEGE_ENABLED}}};
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token.value) &&
        LookupPrivilegeValueW(nullptr, privilege, &change.Privileges[0].Luid))
        AdjustTokenPrivileges(token.value, FALSE, &change, 0, nullptr, nullptr);
}

template <typename Visit> void files(const wstring& folder, Visit visit) {
    WIN32_FIND_DATAW entry{};
    HANDLE search = FindFirstFileW((folder + L"\\*").c_str(), &entry);
    if (search == INVALID_HANDLE_VALUE) return;
    do {
        const wstring name = entry.cFileName;
        if (name != L"." && name != L"..") visit(name, entry.dwFileAttributes);
    } while (FindNextFileW(search, &entry));
    FindClose(search);
}
// What an update leaves next to the program while it runs or when it fails.
bool temporary(const wstring& name) {
    const size_t start = std::size(filename); // Includes the dot after the name.
    if (name.size() <= start + 32 || !same(name.substr(0, start), wstring(filename) + L".") ||
        !validId(name.substr(start, 32)))
        return false;
    const auto kind = name.substr(start + 32);
    return kind == L".new" || kind == L".bak" || kind == L".apply.exe";
}
// Windows looks for libraries here first, so nothing unknown may be present.
bool exclusive(const wstring& folder) {
    bool ok = true;
    files(folder, [&](const wstring& name, DWORD attributes) {
        ok = ok && !(attributes & FILE_ATTRIBUTE_DIRECTORY) && (same(name, filename) || temporary(name));
    });
    return ok;
}
DWORD secure(const wstring& folder) {
    AccessRules rules(folderRules);
    if (!CreateDirectoryW(folder.c_str(), &rules.attributes)) {
        const auto attributes = GetFileAttributesW(folder.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
            (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            return cannotInspectInstall;
        if (!exclusive(folder)) return otherFiles;
        PSID administrators{};
        PACL access{};
        BOOL present{}, inherited{};
        GetSecurityDescriptorOwner(rules.attributes.lpSecurityDescriptor, &administrators, &inherited);
        GetSecurityDescriptorDacl(rules.attributes.lpSecurityDescriptor, &present, &access, &inherited);
        enable(SE_TAKE_OWNERSHIP_NAME);
        enable(SE_RESTORE_NAME);
        auto path = folder;
        SetNamedSecurityInfoW(path.data(), SE_FILE_OBJECT,
                              OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION |
                                  PROTECTED_DACL_SECURITY_INFORMATION,
                              administrators, nullptr, access, nullptr);
    }
    Security result;
    if (!result.read(folder) || checkPermissions(result.descriptor, true)) return cannotSecureFolder;
    return exclusive(folder) ? ERROR_SUCCESS : DWORD(otherFiles);
}

bool read(const wstring& path, Bytes& image) {
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    LARGE_INTEGER size{};
    if (!file || !GetFileSizeEx(file.value, &size) || size.QuadPart <= 0 || size.QuadPart > 100 * 1024 * 1024)
        return false;
    image.resize(size_t(size.QuadPart));
    DWORD count{};
    return ReadFile(file.value, image.data(), DWORD(image.size()), &count, nullptr) && count == image.size();
}
// Windows allows a running program to be renamed, so its successor can take
// the name at once.
DWORD exchange(const wstring& staged, const wstring& target, const wstring& backup) {
    const bool exists = regular(target);
    if (exists && !MoveFileExW(target.c_str(), backup.c_str(), 0)) return GetLastError();
    if (MoveFileExW(staged.c_str(), target.c_str(), 0)) return ERROR_SUCCESS;
    const auto error = GetLastError();
    if (exists) MoveFileExW(backup.c_str(), target.c_str(), 0);
    return error;
}
void discard(const wstring& path) {
    if (!DeleteFileW(path.c_str())) MoveFileExW(path.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
}
// Copies this program to its place unless the same or a newer one is there.
DWORD place(const wstring& target) {
    Bytes mine, theirs;
    if (!read(module(), mine)) return cannotReadStage;
    Security access;
    if (regular(target) && access.read(target) && !checkPermissions(access.descriptor, false) &&
        read(target, theirs) && (mine == theirs || readVersion(target) > current))
        return ERROR_SUCCESS;
    const auto id = randomId();
    if (id.empty()) return cannotCreateId;
    const auto staged = target + L"." + id + L".new", backup = target + L"." + id + L".bak";
    AccessRules rules(fileRules);
    Handle file(CreateFileW(staged.c_str(), GENERIC_WRITE, 0, &rules.attributes, CREATE_NEW,
                            FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) return cannotCreateStage;
    DWORD count{};
    const bool written = WriteFile(file.value, mine.data(), DWORD(mine.size()), &count, nullptr) &&
                         FlushFileBuffers(file.value);
    file.reset();
    auto error = written && count == mine.size() ? exchange(staged, target, backup) : DWORD(cannotWriteStage);
    discard(error ? staged : backup);
    return error;
}

// Creates the service or corrects an existing one.
DWORD configure(SC_HANDLE manager, Control& service, bool& created) {
    const auto command = L"\"" + program() + L"\" --service";
    constexpr DWORD type = SERVICE_WIN32_OWN_PROCESS, errors = SERVICE_ERROR_NORMAL;
    for (const auto end = GetTickCount64() + patience;; Sleep(100)) {
        created = !service.value;
        if (created)
            service.reset(CreateServiceW(manager, serviceName, L"Slate VNC", SERVICE_ALL_ACCESS, type,
                                         SERVICE_AUTO_START, errors, command.c_str(), nullptr, nullptr,
                                         nullptr, nullptr, nullptr));
        if (service.value &&
            (created || ChangeServiceConfigW(service.value, type, SERVICE_AUTO_START, errors, command.c_str(),
                                             nullptr, nullptr, nullptr, L"LocalSystem", L"", L"Slate VNC")))
            break;
        const auto error = GetLastError();
        // A removed service stays until every program has let go of it.
        if (error != ERROR_SERVICE_MARKED_FOR_DELETE || GetTickCount64() > end) return error;
        service.reset(OpenServiceW(manager, serviceName, SERVICE_ALL_ACCESS));
    }
    wchar_t text[] = L"Lets viewers reach this PC at the Windows sign-in screen. Change this in Slate VNC.";
    SERVICE_DESCRIPTIONW description{text};
    ChangeServiceConfig2W(service.value, SERVICE_CONFIG_DESCRIPTION, &description);
    SC_ACTION again[]{{SC_ACTION_RESTART, 1000}, {SC_ACTION_RESTART, 5000}, {SC_ACTION_RESTART, 30000}};
    SERVICE_FAILURE_ACTIONSW failure{3600, nullptr, nullptr, DWORD(std::size(again)), again};
    ChangeServiceConfig2W(service.value, SERVICE_CONFIG_FAILURE_ACTIONS, &failure);
    SERVICE_FAILURE_ACTIONS_FLAG always{TRUE};
    ChangeServiceConfig2W(service.value, SERVICE_CONFIG_FAILURE_ACTIONS_FLAG, &always);
    return ERROR_SUCCESS;
}
} // namespace

Service find() {
    Control manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    Control service(manager.value ? OpenServiceW(manager.value, serviceName, SERVICE_QUERY_STATUS) : nullptr);
    if (!service.value) return {};
    const auto status = query(service.value);
    return {status.dwCurrentState == SERVICE_STOPPED ? Presence::Stopped : Presence::Running,
            status.dwCurrentState == SERVICE_RUNNING ? status.dwProcessId : 0};
}
wstring program() {
    const auto folder = programFolder();
    return folder.empty() ? folder : folder + L"\\" + filename;
}
wstring owner() {
    wchar_t sid[256]{};
    DWORD size = sizeof(sid);
    return RegGetValueW(HKEY_LOCAL_MACHINE, parameters, ownerValue, RRF_RT_REG_SZ, nullptr, sid, &size) ==
                   ERROR_SUCCESS
               ? sid
               : L"";
}
wstring account(HANDLE token) {
    alignas(TOKEN_USER) BYTE data[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE]{};
    DWORD size{};
    LPWSTR text{};
    if (!GetTokenInformation(token, TokenUser, data, sizeof(data), &size) ||
        !ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(data)->User.Sid, &text))
        return {};
    wstring sid = text;
    LocalFree(text);
    return sid;
}
wstring account() {
    Handle token;
    return OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token.value) ? account(token.value)
                                                                            : wstring();
}

DWORD install(const wstring& person) {
    PSID sid{};
    if (!ConvertStringSidToSidW(person.c_str(), &sid)) return ERROR_INVALID_PARAMETER;
    LocalFree(sid);
    if (!IsUserAnAdmin()) return ERROR_ELEVATION_REQUIRED;
    const auto target = program();
    if (target.empty()) return cannotInspectInstall;
    if (auto error = secure(folderOf(target))) return error;
    Control manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT | SC_MANAGER_CREATE_SERVICE));
    if (!manager.value) return cannotCreateService;
    Control service(OpenServiceW(manager.value, serviceName, SERVICE_ALL_ACCESS));
    if (service.value && !stop(service.value)) return cannotStopService;
    if (auto error = place(target)) return error;
    bool created = false;
    if (configure(manager.value, service, created)) return cannotCreateService;
    const bool saved = RegSetKeyValueW(HKEY_LOCAL_MACHINE, parameters, ownerValue, REG_SZ, person.c_str(),
                                       DWORD((person.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
    if (saved && start(service.value)) return ERROR_SUCCESS;
    stop(service.value);
    if (created) DeleteService(service.value);
    return cannotStartService;
}
DWORD remove() {
    if (!IsUserAnAdmin()) return ERROR_ELEVATION_REQUIRED;
    Control manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    Control service(OpenServiceW(manager.value, serviceName, SERVICE_ALL_ACCESS));
    if (!service.value)
        return GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST ? ERROR_SUCCESS : DWORD(cannotStopService);
    if (!stop(service.value)) return cannotStopService;
    forget();
    return ERROR_SUCCESS;
}
void forget() {
    Control manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    Control service(OpenServiceW(manager.value, serviceName, DELETE));
    DeleteService(service.value);
    RegDeleteTreeW(HKEY_USERS, settings);
}
DWORD withApproval(HWND window, bool installing) {
    const auto file = module();
    Handle guard(
        CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
    if (!guard) return GetLastError();
    Handle process;
    const auto args = installing ? L"--service-install " + account() : wstring(L"--service-remove");
    if (auto error = elevate(window, file, args, process)) return error;
    // Nobody can exchange a portable copy before the setup has read it. The
    // installed one is safe, but the setup may have to replace it.
    if (same(file, program())) guard.reset();
    DWORD code{};
    return process && WaitForSingleObject(process.value, 4 * patience) == WAIT_OBJECT_0 &&
                   GetExitCodeProcess(process.value, &code)
               ? code
               : DWORD(ERROR_TIMEOUT);
}

DWORD stage(const Bytes& package) {
    Release release{};
    if (!verifyPackage(package, release)) return ERROR_INVALID_DATA;
    const auto id = randomId();
    if (id.empty()) return cannotCreateId;
    Staged staged{program() + L"." + id + L".new"};
    if (auto error = staged.write(package, release)) return error;
    Handle process(startProcess(program(), L"--service-update " + id));
    if (!process) return ERROR_PROCESS_ABORTED;
    staged.created = false; // It belongs to that process now.
    return ERROR_SUCCESS;
}
DWORD replace(const wstring& id) {
    if (!validId(id)) return ERROR_INVALID_PARAMETER;
    const auto target = program(), staged = target + L"." + id + L".new",
               backup = target + L"." + id + L".bak";
    Control manager(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    Control service(OpenServiceW(manager.value, serviceName, SERVICE_ALL_ACCESS));
    if (!service.value || !regular(staged)) return ERROR_INVALID_PARAMETER;
    DWORD error = stop(service.value) ? exchange(staged, target, backup) : DWORD(cannotStopService);
    if (!error && !start(service.value)) {
        // Go back to the version that worked.
        error = cannotStartService;
        stop(service.value);
        if (auto failed = exchange(backup, target, staged)) error = failed;
    }
    if (error) RegSetKeyValueW(HKEY_LOCAL_MACHINE, parameters, errorValue, REG_DWORD, &error, sizeof(error));
    discard(error ? staged : backup);
    start(service.value);
    return error;
}
void cleanUp() {
    const auto folder = programFolder();
    files(folder, [&](const wstring& name, DWORD) {
        if (temporary(name)) DeleteFileW((folder + L"\\" + name).c_str());
    });
}
DWORD updateError() {
    DWORD error{}, size = sizeof(error);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, parameters, errorValue, RRF_RT_REG_DWORD, nullptr, &error, &size) ==
        ERROR_SUCCESS)
        RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, parameters, errorValue);
    return error;
}
bool markPolicy(bool changed) {
    const DWORD mark = 1;
    return changed ? RegSetKeyValueW(HKEY_LOCAL_MACHINE, parameters, policyValue, REG_DWORD, &mark,
                                     sizeof(mark)) == ERROR_SUCCESS
                   : RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, parameters, policyValue) == ERROR_SUCCESS;
}
} // namespace slate::setup
