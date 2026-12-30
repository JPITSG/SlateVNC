#pragma once
#include "pipe.hpp"
#include "platform.hpp"
#include "../message.hpp"

// Slate VNC as a Windows service, for access at the sign-in screen. The service
// itself never talks to viewers. It starts and watches these processes:
//   network  receives viewers, with very few rights on this PC
//   desktop  captures the screen of whoever is at the PC and sends them input
//   app      the usual tray icon and window, for everyone who signs in
namespace slate::service {
inline constexpr wchar_t pipeName[] = L"\\\\.\\pipe\\SlateVNC";
enum class ToNetwork : Byte { Serve, Desktop, Copy, Disconnect };
enum class FromNetwork : Byte { Listening, Refused, Stats, Log, Paste };
enum class ToDesktop : Byte { Connect, Show };
enum class FromDesktop : Byte { View, Attention };
enum class ToApp : Byte { Profile, State, Log, Paste, Failed, Removed };
enum class FromApp : Byte {
    Hello,
    Configure,
    Encrypt,
    Disconnect,
    Hold,
    Icon,
    Copy,
    ClearLog,
    Update,
    Remove,
    Exit,
    Leave
};
// The first messages are Hello and Profile. Different versions meet during an
// update, so Hello has to stay the same and a Profile starts with the version.

// What the desktop process captures at the moment.
struct View {
    bool available = false;
    int accelerated = -1; // The number of displays read through DXGI, if any are read.
    std::vector<Display> displays;
    bool operator==(const View&) const = default;
};
enum class Phase : Byte { Stopped, Starting, Waiting, Listening };
struct State {
    Phase phase{};
    Stats stats;
    View view;
    std::string problem; // Why the server did not start or did not take new settings.
    bool operator==(const State&) const = default;
};

inline constexpr char viewersRemain[] = "Someone is connected. Disconnect viewers first.";

template <typename Buffer> void wipe(Buffer& buffer) {
    SecureZeroMemory(buffer.data(), buffer.size() * sizeof(*buffer.data()));
}
void put(Message&, const std::string&);
void put(Message&, const View&);
void put(Message&, const State&);
// Includes the password and the encryption key, so wipe the message afterwards.
void put(Message&, const Preferences&);
View readView(Reader&);
State readState(Reader&);
// Returns whether the settings are complete. A new service knows only whether to use encryption.
bool readPreferences(Reader&, Preferences&);

int runService();
int runNetwork(const Text& pipe);
int runDesktop(const Text& pipe);
// Handles the command lines above. Returns false for the app's own.
bool command(const Text& line, DWORD& result);
} // namespace slate::service
