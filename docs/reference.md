# Slate VNC reference

[Quick start](../README.md#quick-start) · [Testing and benchmarks](testing.md)

## Displays and privacy

- With multiple monitors, **Shared view** shows their numbers from **Identify**. Green indicates an included display and gray indicates a private one. **Windows layout** shows their relative positions. If the numbers would be too small to read, **Displays** lists them in the same order as the table. Use **Share** and **Hide** in the table to change the selection.
- The shared view spans the selected monitors in Windows desktop coordinates. Only selected outputs are captured. Holes, including a private display between two shared ones, stay black. Slate VNC rejects remote moves, clicks and scrolling in these areas. If a drag enters a gap, release the button before starting another drag.
- Before moving the Windows pointer, Slate VNC checks the target monitor and the current Windows cursor limits. A viewer can draw its own pointer over a black gap, but those coordinates cannot move the host pointer. The person at the PC can still use the local mouse on private displays.
- Selection follows Windows monitor interface IDs. Moving a cable to another port, installing a driver or changing a mirror group can change an ID. Check the selection after changing hardware. An unrecognized monitor stays private. A mirrored desktop represents one view.
- A disconnected selection is remembered until it returns or you click **Forget unavailable**. When the last selected screen disappears, the server disconnects viewers and suspends access. Reconnect after a selected screen returns. A client without a resize extension needs to reconnect when the view changes size.
- Changing the display list while the server is running applies and saves it immediately. While stopped, start the server to save changes. Use F5 to rescan. The wheel scrolls long display lists and the activity log.
- **View only** prevents remote input. When remote control is enabled, it controls the signed-in desktop. Monitor selection restricts capture and pointer targets. It cannot isolate keyboard focus, applications or the system clipboard. Only give control to a trusted person.
- **Text clipboard** is off by default. It shares new local text with viewers, and accepts incoming text when remote control is allowed. Classic CutText uses Latin-1. Unsupported outgoing characters become question marks. Messages are limited to 1 MiB.
- The server disconnects viewers on session lock or loss of the interactive desktop. It cannot operate at the sign-in screen or through a secure UAC prompt. Windows may block input to elevated processes under [User Interface Privilege Isolation](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-sendinput).

## Tray and storage

Use the eye inside **Password · saved** to preview the saved password without changing it. The preview works while stopped or listening with no viewers. The field stays empty for reuse of the saved password. If you type a replacement, the eye shows that entry and **Start server** saves it on success. Clear the entry to check the saved value again.

Click the eye again to hide the password. It also hides after 10 seconds, on focus loss, when the window is hidden or minimized, and on session lock. If a viewer connects during a preview, Slate VNC hides the password before starting capture. The preview is unavailable while a viewer is connected.

Slate VNC launches in the system tray. Click the icon or run the executable again to open the window. Click **X**, press **Esc** or use **Alt+F4** to hide the window in the tray. The server keeps its current state and viewers stay connected. The **–** button minimizes to the taskbar.

Windows may place the icon in the tray overflow. The icon alternates between graphite and red every half second while a viewer is connected. If the tray is unavailable at launch, Slate VNC opens its window. If you click **X** while the tray is unavailable, the window minimizes to the taskbar, then hides when the icon returns unless you have already restored the window.

Right-click the icon to start or stop the server, disconnect viewers or exit. A successful **Start server** saves the profile and enables sharing on subsequent launches. **Stop server** disables it until the next successful start. **Exit**, signing out and restarting after an update preserve that choice. Without a readable profile and a saved enabled state, the server stays off. Profiles from 1.0.17 and earlier retain their settings and need one manual start to record the enabled state.

**Start at sign-in** registers the current executable in the current user’s Run key. Turning it off removes the entry. Moving the executable requires updating this setting. This option controls when the app launches. The same saved server state applies at sign-in and on manual launches. When resuming, Slate VNC retries an unavailable address or port every five seconds for up to two minutes. **Stop server** cancels those retries.

The profile is protected with [Windows DPAPI](https://learn.microsoft.com/en-us/windows/win32/api/dpapi/nf-dpapi-cryptprotectdata) under `HKCU\Software\SlateVNC`. The theme preference is stored separately there. Activity retains up to 256 entries in memory, including viewer addresses. **Copy log** copies them to the clipboard. Review the text before sharing. To uninstall, disable sign-in startup, exit from the tray, remove the executable and optionally delete this registry key.

## Update verification and recovery

Slate VNC fetches [a signed release record](../updater/slate.ticket) over HTTPS from the public GitHub repository. The check sends no display identifiers, VNC credentials, settings, or activity logs. Only newer, unignored releases trigger automatic downloads. The app stores the automatic check preference and the version to skip as `AutoCheckForUpdates` and `IgnoredUpdateVersion` under `HKCU\Software\SlateVNC`.

The app verifies the record with its embedded RSA public key, then checks the executable's length, SHA-256 digest and x64 image type. The installer repeats those checks and verifies the staged file's Windows version and original filename before closing the current copy. If the repository changes between requests, a mismatched download is rejected. Check again in a moment.

Starting with 1.0.8, Slate VNC first checks whether your normal Windows account can create temporary files beside `SlateVNC.exe` and read, write and replace it. Owning the file alone does not guarantee these permissions. Slate VNC never changes permissions to make an update possible.

- **Your account** can update a writable portable copy without administrator approval. This also works in `Program Files\SlateVNC` if only your account, Administrators, SYSTEM and TrustedInstaller own or can modify the folder and executable. Write access granted to a shared group such as Users blocks this route in Program Files.
- **Administrator approval** is available only in `Program Files\SlateVNC`. For a protected installation, both items must be owned by Administrators, SYSTEM or TrustedInstaller. Only those accounts may have write or delete access or permission to change ownership or permissions. An administrator can approve this update for a standard user. Portable copies never request elevation.
- **Personal administrator accounts** are supported starting in 1.0.10. If Windows confirms that your own account is an administrator, the folder or executable may also be owned or writable by that account. Start Slate VNC normally and use the same account to approve the update. The helper checks the account again. An unrelated owner or write access for a shared group such as Users still blocks the update.

The version already running decides whether it can update. If an older copy blocks an upgrade because your administrator account owns the file, exit from the tray and replace it once with a verified copy of 1.0.12 or later. Then run **App updates → Check installation**.

Versions 1.0.3 through 1.0.11 cannot finish an update that needs administrator approval. Windows replaces the file but refuses to restart the app and reports **Windows could not start the new version (error 5)**. Slate VNC then puts the previous version back. Exit from the tray if the app is running and replace `SlateVNC.exe` once with a verified copy of 1.0.12 or later. Updates that run under your own account without approval are not affected.

The helper rechecks access before replacing `SlateVNC.exe` and restarts the app under the original user account. If the new app fails to launch or exits before confirming startup, the helper attempts to restore the previous version. If startup stalls, it leaves a `.bak` file beside the executable. Keep that file until you confirm the new version works.

### If an update is blocked

Open **App updates**. If the last automatic check failed, use **Check failed** in the title bar to read the error. **Check now** contacts GitHub again. **Check installation** reports whether the update can run under your account, needs administrator approval or is blocked. This local check writes no files and requests no elevation. File locks, security software or later permission changes can still prevent replacement.

Slate VNC runs those local checks before showing the installation button. After correcting a problem, click **Check installation** again. If a verified download is still available, the installation button will reappear. You must still click it to start the update.

Versions 1.0.3 and 1.0.4 could show **Windows denied the update** even when Slate VNC stopped the update before requesting approval. For a blocked update, follow the instructions under **What to do**.

- **Portable copy running as administrator.** Exit Slate VNC from the tray. Open `SlateVNC.exe` normally from a writable folder in your profile, such as `%LOCALAPPDATA%\Programs\SlateVNC`. Avoid **Run as administrator**.
- **Insufficient access or read-only file.** Check the file's **Properties** and the folder's **Security** tab. For a personal copy, use a writable folder in your profile. If access changed during the update, run **Check installation** again.
- **File ownership.** Check **Properties → Security → Advanced → Owner** on `SlateVNC.exe`. If you installed it with your own administrator account, use that account to start Slate VNC and approve the update. Otherwise, ask an administrator to install a verified file owned by Administrators. Keep inherited permissions.
- **Folder ownership or unsafe permissions.** Check the item named in the error. Have an administrator restore the protected Program Files permissions or create a fresh SlateVNC folder owned by Administrators and install a verified copy there. Do not give Users write access to Program Files.
- **Administrator approval was blocked.** Ask an administrator to review the elevation policy or install the verified release manually.
- **Download or verification failure.** Check the network advice and any HTTP or WinHTTP code. If a file differs from the signed release, wait a moment and retry. Slate VNC discards the rejected download.

**Copy details** places the installed version, available version if known, error and recovery steps on the clipboard. It omits local paths, account names, server settings and the activity log. Nothing is sent to support automatically.

If the old updater cannot install the fix, exit from the tray and use the [latest executable](../dist/SlateVNC.exe) after checking its [SHA-256 checksum](../dist/SHA256SUMS). Keep the name `SlateVNC.exe`. The same Windows account retains its saved profile. If you change folders, update **Start at sign-in** too.

## Performance

- While listening without viewers, Slate VNC can prepare up to 32 MiB of blank storage for GDI bitmaps and image tiles combined. It discards the previous session's capture buffers and waits for authentication before opening display contexts or reading screen pixels.
- After verifying the password, Slate VNC wakes capture while the viewer finishes initialization. It checks the selected monitor IDs, mirror groups, device names, geometry and primary display status before capture and again before publishing the first image. It skips friendly name lookups when Windows supplies all monitor IDs directly.
- During startup, GDI can read two selected displays at a time. The server waits for a complete image of every selected display and a viewer request before sending pixels.
- If you maintain a viewer, wait for [ServerInit](https://www.rfc-editor.org/rfc/rfc6143.html#section-7.3.2), then send any needed SetPixelFormat, SetEncodings and the first FramebufferUpdateRequest in one write. Omit SetPixelFormat when the server already offers the desired format. Enable TCP_NODELAY for small interactive messages.
- Slate VNC groups writer notifications for complete setup messages already in its receive buffer. A full initial update can satisfy duplicate full-screen requests queued for the same snapshot while it is still being sent. A new refresh after delivery gets its own response.
- Slate VNC sends the Fence and ContinuousUpdates announcements together when the viewer requests both. For viewers that split their writes, the server also requests prompt TCP acknowledgments. Windows applies the hint to the authenticated connection when supported. Linux uses a temporary hint after ServerInit. These settings leave system defaults unchanged.
- With **GPU capture** enabled, the server first tries GDI for the selected displays. It keeps capturing changes while a background thread starts DXGI. The server rechecks the display configuration during setup and at the handoff. Each display stays on GDI until DXGI supplies a complete desktop image. A [pointer-only update](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/ns-dxgi1_2-dxgi_outdupl_frame_info) leaves the desktop image intact. If GDI is unavailable for a display, the first update waits for DXGI. If neither works, the server disconnects viewers.
- **GPU capture** uses [DXGI Desktop Duplication](https://learn.microsoft.com/en-us/windows/win32/direct3ddxgi/desktop-dup-api) on compatible outputs. Displays on the same adapter share a Direct3D device. The server [queues copies](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11devicecontext-copysubresourceregion) for all selected outputs before waiting for pixels. Rotated outputs and unavailable duplication paths use per-display GDI capture. The activity header shows which path is in use.
- The default limit is 60 fps. Available limits are 30, 60, 90, 120 and 144 fps. Capture follows a steady schedule using a [high-resolution timer](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createwaitabletimerexw) when available. After a quiet frame on one DXGI display, the server [waits for the next presentation or pointer change](https://learn.microsoft.com/en-us/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgioutputduplication-acquirenextframe) with a 4 ms timeout. With several DXGI displays, it polls them together after 4 ms so an idle display cannot hold up another one. Capture sleeps without viewers. Monitor refresh, CPU, bandwidth and the viewer affect delivery.
- Capture writes directly into 64 × 64 tiles. The server compares RGB values exactly and ignores the unused fourth byte of desktop pixels. Switching capture sources with identical RGB values requires no desktop retransmission. Published tiles stay immutable while viewers read them. For a viewer that has the preceding tile, the server can send just the changed bounds, down to one pixel. A viewer that falls behind receives the latest requested tile contents. Input reception runs independently of compression and TCP writes.
- Full-color output preserves captured 8-bit RGB values. There is no JPEG or automatic quality reduction. Use true color in the viewer. A client requesting fewer color bits receives its chosen precision. HDR and protected video are subject to Windows capture limitations.
- Start with **Tight** and full color. For a large first update, the server sends a small rectangle before starting compression workers. It divides medium rectangles into strips and groups scattered changes by pixel count. Up to four streams compress these batches while the server sends completed data. The rectangles stay separate on the wire, so batching adds no pixels between them. Small updates run on the sending thread.
- The server separates detailed panels from flat areas when possible. It tests a small sample of each large detailed area before compressing it. If the sample shows no benefit, the server uses lossless stored DEFLATE blocks. Zlib viewers with 32-bit pixels still get variable-length codes in that case, which shrink the unused byte. If the savings come almost entirely from variable-length codes, as in grainy photos and video, it skips the search for repeated pixels. Both choices are lossless. They save CPU time and can increase traffic if the sample is unrepresentative.
- Large **ZRLE** and **Zlib** updates also use up to four threads. Each has a single stream per viewer, so every thread contributes self-contained blocks that any standard decoder can read in order. An update grows slightly where one thread's output follows another's. Updates below 131,072 pixels stay on the sending thread.
- **Canvas viewers.** When a viewer prefers ZRLE, also accepts Zlib and requests little-endian 32-bit RGBX at depth 24, Slate VNC can send Zlib strips in display order, Raw pixels for tiny or hard-to-compress areas, and solid RRE fills if offered. It interleaves strips from different panels so transmission and compression can overlap. Full refreshes and large batches of small changes use parallel compression while keeping one Zlib stream on the wire. This favors fast networks and can increase traffic. Request ZRLE alone to keep tiled compression.
- **Scrolling.** On full-screen incremental requests, a viewer that advertises [CopyRect](https://www.rfc-editor.org/rfc/rfc6143.html#section-7.7.2) can reuse a vertically shifted area from its previous image. Slate VNC verifies every copied RGB pixel inside a single shared display and excludes the old and new software cursor footprints. A partial request, new pixel format or changed layout invalidates the copy source. Forced refreshes always send pixels.
- Use the [latency probe](testing.md#measuring-a-running-server) to compare Tight, Raw, ZRLE and Zlib on your own link. The activity header counts aggregate updates and traffic across viewers.

## Protocol coverage

The server implements RFB directly over TCP. It accepts up to six concurrent connections including handshakes and throttles repeated unsuccessful connections by source address. An authenticated viewer requesting exclusive access disconnects other viewers. Stopping the server or disconnecting viewers does not wait for them to close their side. A viewer has 12 seconds to finish signing in. After that, the server drops it if it accepts no data for 8 seconds while an update is waiting.

| Area | Support |
| --- | --- |
| Versions and security | RFB 3.3, 3.7 and 3.8, VNC Authentication type 2 required |
| Encodings | Raw, Hextile, Zlib, lossless Tight, ZRLE, vertical CopyRect and solid RRE fills |
| Pixel formats | 8, 16 and 32 bits per pixel, both byte orders, true color and a server-supplied 256-entry palette |
| Updates | Full and incremental regions, ContinuousUpdates, Fence, RichCursor and PointerPos |
| Size | DesktopSize and ExtendedDesktopSize with one logical screen. Client resize requests are declined |
| Input | Standard keysyms, Unicode keysyms, mouse buttons, vertical and horizontal wheel, classic text clipboard |

Maximum canvas size is 40 million pixels including gaps, with each dimension limited to 65,535 pixels. The server implements standard TCP RFB. It does not provide a WebSocket gateway, VeNCrypt, proprietary authentication, file transfer or vendor-specific extensions. Compatibility depends on what the viewer requires. See the [RFB protocol specification](https://github.com/rfbproto/rfbproto/blob/master/rfbproto.rst) and [validation notes](testing.md).
