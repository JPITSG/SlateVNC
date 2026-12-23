#pragma once
#include "update.hpp"

// Slate VNC in Program Files, running from there as a Windows service.
namespace slate::setup {
inline constexpr wchar_t serviceName[] = L"SlateVNC";
enum class Presence { Absent, Stopped, Running };
struct Service {
    Presence presence{};
    DWORD process{}; // Only once it has started.
};
Service find();
std::wstring program(); // The path of the copy that the service runs.
// Who may change the service's settings without being an administrator.
std::wstring owner();
std::wstring account(HANDLE token); // A person as a SID in its string form.
std::wstring account();             // Whoever runs this process.

// These need administrator rights. Installing again repairs the service.
DWORD install(const std::wstring& owner);
DWORD remove();
// Runs one of them with approval and waits for its result.
DWORD withApproval(HWND window, bool installing);

// For the service. It cannot replace itself, so another process does that.
DWORD stage(const update::Bytes& package);
DWORD replace(const std::wstring& id);
void forget();       // Deletes the service once it has stopped.
void cleanUp();      // Removes what earlier updates left behind.
DWORD updateError(); // Why the last update was undone, once.
// Remembers that a Windows policy has to be restored. False if nothing changed.
bool markPolicy(bool);

// Lets other PCs connect to this program. Windows never asks on behalf of a service.
bool allowConnections(const std::wstring& program);
} // namespace slate::setup
