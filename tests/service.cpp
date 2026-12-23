// Talks to the Slate VNC service like the app does. Reads one command per line
// and prints what the service reports.
#include "windows/client.hpp"
#include "windows/install.hpp"
#include "windows/setup.hpp"
#include <shellapi.h>
#include <tlhelp32.h>
#include <winsafer.h>
#include <wtsapi32.h>
#include <iostream>
#include <sstream>

using namespace slate;
namespace {
constexpr UINT arrived = WM_APP + 1, typed = WM_APP + 2;
std::string plain(const std::wstring& text) {
    std::string out;
    for (wchar_t c : text)
        out += c < 128 ? char(c) : '?';
    return out;
}
void print(const std::string& line) {
    std::cout << line << std::endl;
}
void show(Reader& m) {
    using service::ToApp;
    std::ostringstream out;
    switch (ToApp(m.u8())) {
    case ToApp::Profile: {
        Preferences p;
        out << "profile " << plain(m.wide());
        out << " control=" << m.flag();
        out << " key=" << m.flag();
        out << " complete=" << service::readPreferences(m, p);
        out << " enabled=" << p.serverEnabled << " encrypted=" << p.settings.encrypted;
        out << " password="
            << std::string(p.settings.password.value.begin(), p.settings.password.value.end());
        break;
    }
    case ToApp::State: {
        const auto s = service::readState(m);
        out << "state phase=" << int(s.phase) << " viewers=" << s.stats.viewers
            << " available=" << s.view.available << " accelerated=" << s.view.accelerated
            << " displays=" << s.view.displays.size() << " problem=" << s.problem;
        break;
    }
    case ToApp::Log:
        m.u64();
        out << "log " << plain(m.wide());
        break;
    case ToApp::Paste:
        out << "paste " << m.text();
        break;
    case ToApp::Failed:
        out << "failed " << m.u32();
        break;
    case ToApp::Removed:
        out << "removed";
        break;
    }
    print(out.str());
}
Preferences preferences(std::istringstream& in) {
    Preferences p;
    std::string password, options;
    in >> p.settings.address >> p.settings.port >> password >> options;
    std::copy_n(password.begin(), 8, p.settings.password.value.begin());
    auto on = [&](char c) { return options.find(c) != options.npos; };
    p.serverEnabled = on('s');
    p.settings.viewOnly = on('v');
    p.settings.clipboard = on('c');
    p.settings.encrypted = on('e');
    p.acceleration = on('g');
    if (on('e')) p.settings.identity = createIdentity();
    for (auto& d : displays())
        p.selected.insert(on('o') ? L"some other display" : d.id);
    return p;
}
// Every process of Slate VNC with its session, account and integrity level.
void processes() {
    HANDLE list = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Process32FirstW(list, &entry); more; more = Process32NextW(list, &entry)) {
        if (_wcsicmp(entry.szExeFile, update::filename)) continue;
        Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID)), token;
        DWORD session{}, size{};
        ProcessIdToSessionId(entry.th32ProcessID, &session);
        OpenProcessToken(process.value, TOKEN_QUERY, &token.value);
        alignas(TOKEN_MANDATORY_LABEL) BYTE label[sizeof(TOKEN_MANDATORY_LABEL) + SECURITY_MAX_SID_SIZE]{};
        DWORD level = 0;
        if (GetTokenInformation(token.value, TokenIntegrityLevel, label, sizeof(label), &size))
            level = *GetSidSubAuthority(reinterpret_cast<TOKEN_MANDATORY_LABEL*>(label)->Label.Sid, 0);
        std::ostringstream out;
        out << "process " << entry.th32ProcessID << " session=" << session
            << " account=" << plain(setup::account(token.value)) << " integrity=" << level;
        print(out.str());
    }
    CloseHandle(list);
    print("processes done");
}
// Runs this program again the way Windows starts apps, without administrator rights.
int withoutRights() {
    SAFER_LEVEL_HANDLE normal{};
    Handle token;
    TOKEN_MANDATORY_LABEL medium{};
    medium.Label.Attributes = SE_GROUP_INTEGRITY;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    auto line = L"\"" + update::module() + L"\"";
    DWORD code{};
    if (!SaferCreateLevel(SAFER_SCOPEID_USER, SAFER_LEVELID_NORMALUSER, SAFER_LEVEL_OPEN, &normal, nullptr) ||
        !SaferComputeTokenFromLevel(normal, nullptr, &token.value, 0, nullptr) ||
        !ConvertStringSidToSidW(L"S-1-16-8192", &medium.Label.Sid) ||
        !SetTokenInformation(token.value, TokenIntegrityLevel, &medium,
                             sizeof(medium) + GetLengthSid(medium.Label.Sid)) ||
        !CreateProcessAsUserW(token.value, nullptr, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr,
                              &si, &pi)) {
        code = GetLastError();
        print("no process without rights " + std::to_string(code));
        return int(code);
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    return int(code);
}
// The session of this program, the one at the PC, and whether this one is locked.
void sessions() {
    DWORD own{}, size{};
    WTSINFOEXW* info{};
    std::string locked = "?";
    ProcessIdToSessionId(GetCurrentProcessId(), &own);
    if (WTSQuerySessionInformationW(WTS_CURRENT_SERVER_HANDLE, own, WTSSessionInfoEx,
                                    reinterpret_cast<LPWSTR*>(&info), &size)) {
        if (info->Level == 1)
            locked = std::to_string(info->Data.WTSInfoExLevel1.SessionFlags == WTS_SESSIONSTATE_LOCK);
        WTSFreeMemory(info);
    }
    print("session " + std::to_string(own) + " of " + std::to_string(WTSGetActiveConsoleSessionId()) +
          " locked=" + locked);
}
// Whether Windows shows the icon of the app next to the clock.
void tray() {
    NOTIFYICONIDENTIFIER icon{};
    icon.cbSize = sizeof(icon);
    icon.hWnd = FindWindowW(L"SlateVNC.Main", nullptr);
    icon.uID = 1;
    RECT area{};
    const bool shown = Shell_NotifyIconGetRect(&icon, &area) == S_OK;
    print(std::string("tray taskbar=") + (FindWindowW(L"Shell_TrayWnd", nullptr) ? "1" : "0") +
          " app=" + (icon.hWnd ? "1" : "0") + " icon=" + (shown ? "1" : "0"));
}
// Stops a process whose own rules forbid it, as debuggers can.
bool kill(DWORD id) {
    Handle token;
    TOKEN_PRIVILEGES change{1, {{{}, SE_PRIVILEGE_ENABLED}}};
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token.value) &&
        LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &change.Privileges[0].Luid))
        AdjustTokenPrivileges(token.value, FALSE, &change, 0, nullptr, nullptr);
    Handle process(OpenProcess(PROCESS_TERMINATE, FALSE, id));
    return TerminateProcess(process.value, 1);
}
} // namespace

int main(int argc, char**) {
    if (argc > 1) return withoutRights();
    HWND window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    print("account " + plain(setup::account()));
    std::thread([window] {
        std::string line;
        while (std::getline(std::cin, line))
            PostMessageW(window, typed, 0, reinterpret_cast<LPARAM>(new std::string(line)));
        PostMessageW(window, typed, 0, 0);
    }).detach();
    service::Client client(arrived);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == arrived) {
            while (auto message = client.next()) {
                if (message->empty()) {
                    print("lost");
                    client.close();
                    break;
                }
                Reader m(*message);
                show(m);
            }
            continue;
        }
        if (msg.message != typed) {
            DispatchMessageW(&msg);
            continue;
        }
        if (!msg.lParam) break;
        std::unique_ptr<std::string> line(reinterpret_cast<std::string*>(msg.lParam));
        std::istringstream in(*line);
        std::string word, rest;
        in >> word;
        using service::FromApp;
        if (word == "connect") {
            const auto found = setup::find();
            print(client.connect(window, found.process) ? "connected"
                                                        : "refused " + std::to_string(int(found.presence)));
        } else if (word == "configure")
            print(client.configure(preferences(in), true) ? "configured" : "failed to configure");
        else if (word == "copy") {
            in >> rest;
            client.copy(rest);
        } else if (word == "update") {
            // A signed release as one file, with its ticket in front.
            in >> rest;
            Handle file(
                CreateFileA(rest.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr));
            Bytes package(GetFileSize(file.value, nullptr));
            DWORD size{};
            print(ReadFile(file.value, package.data(), DWORD(package.size()), &size, nullptr) &&
                          client.update(package)
                      ? "sent"
                      : "failed to send");
        } else if (word == "processes")
            processes();
        else if (word == "kill") {
            DWORD id{};
            in >> id;
            print(kill(id) ? "killed" : "failed to kill");
        } else if (word == "cursor") {
            POINT p{};
            GetCursorPos(&p);
            print("cursor " + std::to_string(p.x) + " " + std::to_string(p.y));
        } else if (word == "tray")
            tray();
        else if (word == "displays") {
            for (auto& d : displays())
                print("display " + plain(d.device) + " id=" + plain(d.id));
        } else if (word == "session")
            sessions();
        else if (word == "lock")
            print(LockWorkStation() ? "locked" : "failed to lock");
        else if (word == "switch") // Leaves this session running and lets somebody else sign in.
            print(WTSDisconnectSession(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, FALSE)
                      ? "switched"
                      : "failed to switch");
        else if (word == "close")
            client.close();
        else {
            const std::pair<const char*, FromApp> others[] = {{"disconnect", FromApp::Disconnect},
                                                              {"clear", FromApp::ClearLog},
                                                              {"remove", FromApp::Remove},
                                                              {"exit", FromApp::Exit},
                                                              {"leave", FromApp::Leave}};
            for (auto& [name, kind] : others)
                if (word == name) client.send(kind);
        }
    }
    client.close();
}
