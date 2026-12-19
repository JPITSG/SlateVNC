# Slate VNC reference

[Quick start](../README.md#quick-start) · [Testing and benchmarks](testing.md)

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

## Update verification and recovery

Slate VNC fetches [a signed release record](../updater/slate.ticket) over HTTPS from the public GitHub repository. The check sends no display identifiers, VNC credentials, settings, or activity logs. Only newer, unignored releases trigger automatic downloads. The app stores the automatic check preference and the version to skip as `AutoCheckForUpdates` and `IgnoredUpdateVersion` under `HKCU\Software\SlateVNC`.

The app verifies the record with its embedded RSA public key, then checks the executable's length, SHA-256 digest and x64 image type. The installer repeats those checks and verifies the staged file's Windows version and original filename before closing the current copy. If the repository changes between requests, a mismatched download is rejected. Check again in a moment.

For `Program Files\SlateVNC`, Slate VNC checks the folder and executable **before** requesting administrator approval. Both must be owned by Administrators, SYSTEM or TrustedInstaller. Other accounts must not have write or delete access or permission to change ownership or permissions. The elevated helper checks again, replaces only `SlateVNC.exe` in the same folder and starts it under the original user account. If the new app fails to launch or exits before confirming startup, the helper attempts to restore the previous version. If startup stalls, it leaves a `.bak` file beside the executable. Keep that file until you confirm the new version works.

### If an update is blocked

Versions 1.0.3 and 1.0.4 could show **Windows denied the update** even when Slate VNC stopped the update before requesting approval. Version 1.0.5 distinguishes the following cases.

- **Portable copy running as administrator.** Exit Slate VNC from the tray. Open `SlateVNC.exe` normally from a writable folder in your profile, such as `%LOCALAPPDATA%\Programs\SlateVNC`. Avoid **Run as administrator**.
- **Untrusted owner or unsafe permissions.** Have an administrator check **Properties → Security → Advanced** on both the application and its folder. If necessary, have them create a fresh SlateVNC folder under Program Files and copy the verified executable into it. Keep the inherited permissions. Do not give Users write access to Program Files.
- **Windows blocked administrator approval.** Ask an administrator to review the elevation policy or install the verified release manually.

If the old updater cannot install the fix, exit from the tray and use the [latest executable](../dist/SlateVNC.exe) after checking its [SHA-256 checksum](../dist/SHA256SUMS). Keep the name `SlateVNC.exe`. The same Windows account retains its saved profile. If you change folders, update **Start at sign-in** too.

## Performance

- **GPU capture** uses [DXGI Desktop Duplication](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/desktop-dup-api) on compatible outputs. Displays on the same adapter share a Direct3D device. The server [queues copies](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11devicecontext-copysubresourceregion) for all selected outputs before waiting for pixels. Rotated outputs and unavailable duplication paths use per-display GDI capture. The activity header shows which path is in use.
- The default limit is 60 fps. Available limits are 30, 60, 90, 120 and 144 fps. Capture follows a steady schedule using a [high-resolution timer](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createwaitabletimerexw) when available. With a viewer connected and all outputs using DXGI, an idle desktop is checked again after 4 ms to catch the next change. Capture sleeps without viewers. Monitor refresh, CPU, bandwidth and the viewer affect delivery.
- The server compares 64 × 64 tiles exactly. For a viewer that has the preceding tile, the server can send just the changed bounds, down to one pixel. A viewer that falls behind receives the latest requested tile contents. Input reception runs independently of compression and TCP writes.
- Full-color output preserves captured 8-bit RGB values. There is no JPEG or automatic quality reduction. Use true color in the viewer. A client requesting fewer color bits receives its chosen precision. HDR and protected video are subject to Windows capture limitations.
- Start with **Tight** and full color. Large updates use up to four compression streams, overlapping encoding with socket writes. The server separates detailed panels from flat areas when possible. For samples that show no compression benefit, it uses lossless stored DEFLATE blocks. This saves CPU time and can increase traffic if the sample is unrepresentative. Small updates run on the sending thread.
- Use the [latency probe](testing.md#measuring-a-running-server) to compare Tight, Raw, ZRLE and Zlib on your own link. The activity header counts aggregate updates and traffic across viewers.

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

Maximum canvas size is 40 million pixels including gaps, with each dimension limited to 65,535 pixels. The server implements standard TCP RFB. It does not provide a WebSocket gateway, VeNCrypt, proprietary authentication, file transfer or vendor-specific extensions. Compatibility depends on what the viewer requires. See the [RFB protocol specification](https://github.com/rfbproto/rfbproto/blob/master/rfbproto.rst) and [validation notes](testing.md).
