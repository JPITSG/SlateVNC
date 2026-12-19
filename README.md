# Slate VNC

A native, per-user VNC server for 64-bit Windows 10 and 11. Share selected displays as one desktop, keep their physical layout and change the selection while viewers are connected. The portable Windows executable needs no installer, service or administrator privileges.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/dark.png">
  <img src="docs/light.png" alt="Slate VNC with two displays included and a portrait display kept private">
</picture>

## Start sharing

1. Put `SlateVNC.exe` somewhere permanent and open it. The first launch selects the primary display and leaves the server stopped.
2. Click **Identify** to show the app’s display numbers on the screens. Choose **Share** or **Hide** for each display. The filled shapes in the diagram show the selected displays.
3. Choose a **Bind address** from the adapter menu or type a numeric IPv4 or IPv6 address. The default `127.0.0.1` accepts connections on this PC only. The default TCP port is `5900`. The wildcard addresses `0.0.0.0` and `::` listen on all IPv4 or IPv6 interfaces respectively. Use this PC’s reachable address in the viewer.
4. Set a unique password of exactly eight printable ASCII characters. Leave the password field empty on subsequent starts to reuse the saved password. **View only** starts enabled. Turn it off to allow keyboard and mouse control.
5. Click **Start server** to save the profile and listen. Use a viewer supporting standard VNC password authentication. For a local test with TigerVNC, use `127.0.0.1::5900`. Stop the server to change connection, input, clipboard or capture settings.

**Use a VPN or SSH tunnel for remote access.** Classic VNC authentication is weak and the RFB session is unencrypted. Anyone able to observe the connection can see desktop and input traffic. Never expose the listener directly to the internet. The app does not open firewall ports. [RFC 6143 describes the limits of VNC authentication](https://www.rfc-editor.org/rfc/rfc6143.html#section-7.2.2).

## Displays and privacy

- The shared view spans the selected monitors in Windows desktop coordinates. Only selected outputs are captured. Holes, including a private display between two shared ones, stay black. Remote pointer events in a hole are rejected.
- Selection follows Windows monitor interface IDs. Moving a cable to another port, installing a driver or changing a mirror group can change an ID. Check the selection after changing hardware. An unrecognized monitor stays private. A mirrored desktop represents one view.
- A disconnected selection is remembered until it returns or you click **Forget unavailable**. When the last selected screen disappears, the server disconnects viewers and suspends access. Reconnect after a selected screen returns. A client without a resize extension needs to reconnect when the view changes size.
- Changing the display list while the server is running applies and saves it immediately. While stopped, start the server to save changes. Use F5 to rescan. The wheel scrolls long display lists and the activity log.
- **View only** prevents remote input. When remote control is enabled, it controls the signed-in desktop. Monitor selection restricts capture and pointer targets. It cannot isolate keyboard focus, applications or the system clipboard. Only give control to a trusted person.
- **Text clipboard** is off by default. It shares new local text with viewers, and accepts incoming text when remote control is allowed. Classic CutText uses Latin-1. Unsupported outgoing characters become question marks. Messages are limited to 1 MiB.
- The server disconnects viewers on session lock or loss of the interactive desktop. It cannot operate at the sign-in screen or through a secure UAC prompt. Windows may block input to elevated processes under [User Interface Privilege Isolation](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-sendinput).

## Tray and storage

Close the window or press Esc to keep the app in the system tray. A viewer count appears in the window. The tray icon alternates between graphite and red every half second while a viewer is connected. Windows may place it in the tray overflow. Left-click to reopen and right-click to start, stop, disconnect all viewers or exit.

**Start at sign-in** registers the current executable in the current user’s Run key. It starts the last saved profile in the tray, retrying an unavailable address or port every five seconds for up to two minutes. Turning it off removes the entry. Moving the executable requires updating this setting. Stopping the server leaves the sign-in preference unchanged.

The profile is protected with [Windows DPAPI](https://learn.microsoft.com/en-us/windows/win32/api/dpapi/nf-dpapi-cryptprotectdata) under `HKCU\Software\SlateVNC`. The theme preference is stored separately there. Activity retains up to 256 entries in memory, including viewer addresses. **Copy log** copies them to the clipboard. Review the text before sharing. To uninstall, disable sign-in startup, exit from the tray, remove the executable and optionally delete this registry key.

## Performance

- **GPU capture** uses [DXGI Desktop Duplication](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/desktop-dup-api) on compatible outputs. Displays on the same adapter share a Direct3D device. The server [queues copies](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11devicecontext-copysubresourceregion) for all selected outputs before waiting for pixels. Rotated outputs and unavailable duplication paths use per-display GDI capture. The activity header shows which path is in use.
- The default limit is 60 fps. Available limits are 30, 60, 90, 120 and 144 fps. Capture follows a steady schedule using a [high-resolution timer](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createwaitabletimerexw) when available. With a viewer connected and all outputs using DXGI, an idle desktop is checked again after 4 ms to catch the next change. Capture sleeps without viewers. Monitor refresh, CPU, bandwidth and the viewer affect delivery.
- The server compares 64 × 64 tiles exactly. For a viewer that has the preceding tile, the server can send just the changed bounds, down to one pixel. A viewer that falls behind receives the latest requested tile contents. Input reception runs independently of compression and TCP writes.
- Full-color output preserves captured 8-bit RGB values. There is no JPEG or automatic quality reduction. Use true color in the viewer. A client requesting fewer color bits receives its chosen precision. HDR and protected video are subject to Windows capture limitations.
- Start with **Tight** and full color. Large updates use up to four compression streams, overlapping encoding with socket writes. The server separates detailed panels from flat areas when possible. For samples that show no compression benefit, it uses lossless stored DEFLATE blocks. This saves CPU time and can increase traffic if the sample is unrepresentative. Small updates run on the sending thread.
- Use the [latency probe](docs/testing.md#measuring-a-running-server) to compare Tight, Raw, ZRLE and Zlib on your own link. The activity header counts aggregate updates and traffic across viewers.

## Protocol coverage

The server implements RFB directly over TCP. It accepts up to six concurrent connections including handshakes and throttles repeated unsuccessful connections by source address. An authenticated viewer requesting exclusive access disconnects other viewers.

| Area | Support |
| --- | --- |
| Versions and security | RFB 3.3, 3.7 and 3.8, VNC Authentication type 2 required |
| Encodings | Raw, Hextile, Zlib, lossless Tight and ZRLE |
| Pixel formats | 8, 16 and 32 bits per pixel, both byte orders, true color and a server-supplied 256-entry palette |
| Updates | Full and incremental regions, ContinuousUpdates, Fence, RichCursor and PointerPos |
| Size | DesktopSize and ExtendedDesktopSize with one logical screen. Client resize requests are declined |
| Input | Standard keysyms, Unicode keysyms, mouse buttons, vertical and horizontal wheel, classic text clipboard |

Maximum canvas size is 40 million pixels including gaps, with each dimension limited to 65,535 pixels. The server implements standard TCP RFB. It does not provide a WebSocket gateway, VeNCrypt, proprietary authentication, file transfer or vendor-specific extensions. Compatibility depends on what the viewer requires. See the [RFB protocol specification](https://github.com/rfbproto/rfbproto/blob/master/rfbproto.rst) and [validation notes](docs/testing.md).

## Build

Use a C++20 compiler and CMake 3.24 or newer. The first configure downloads SHA-256-pinned source archives for Mbed TLS and zlib-ng. The fonts and icons are embedded. No runtime download is required.

With Visual Studio 2022 and the Desktop development with C++ workload, run these commands from the repository root.

```powershell
cmake -S . -B build -A x64 -DBUILD_TESTING=OFF
cmake --build build --config Release --target SlateVNC
```

The executable is `build\Release\SlateVNC.exe`. To cross-compile from Linux, put a recent MinGW-w64 POSIX-threaded x86-64 toolchain on PATH and use Ninja.

```sh
cmake -S . -B build/win -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw64.cmake -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF
cmake --build build/win --target SlateVNC
```

The cross-built executable is `build/win/SlateVNC.exe`. The version comes from `VERSION`. See [testing](docs/testing.md) for the loopback tests, benchmark and UI fixture.

## Third-party components

Mbed TLS 3.6.8 provides DES for the VNC challenge and its memory cleanup helper under Apache-2.0. Only those sources are compiled. The build uses zlib-ng 2.3.3 for compression with runtime CPU feature detection. Their license texts are embedded as resources 207 and 208. The bundled Slate Sans and Slate Mono subsets derive from [Inter](assets/fonts/Inter-OFL.txt) and [Cascadia Code](assets/fonts/CascadiaCode-OFL.txt) under the SIL Open Font License. Font licenses are also embedded as resources 205 and 206. The window icons use original vector paths. The executable and tray artwork are generated from [slate.svg](assets/slate.svg).
