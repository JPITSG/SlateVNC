# <img src="assets/slate.svg" width="36" alt=""> Slate VNC

**Share just the monitors you choose.** Slate VNC is a portable VNC server for Windows 10 and 11 (x64). It combines selected displays into one desktop, keeps their Windows layout, and lets you change the selection while viewers are connected. Connect with a VNC client or the [built-in web viewer](#connect-from-a-browser). It runs under your Windows account without an installer or administrator privileges. An optional Windows service adds [access at the sign-in screen](#access-at-the-sign-in-screen).

**[Download SlateVNC.exe](https://github.com/JPITSG/SlateVNC/raw/refs/heads/main/dist/SlateVNC.exe)** · [Current version](dist/VERSION) · [Previous builds](dist/) · [SHA-256 checksums](dist/SHA256SUMS)

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/dark.png">
  <img src="docs/light.png" alt="Slate VNC with two landscape monitors included in a 4480 × 1440 desktop and a portrait monitor kept private">
</picture>

[Light theme](docs/light.png) · [Dark theme](docs/dark.png) · [Connected viewer](docs/connected.png) · [Browser sign-in](docs/browser.png)

## Quick start

> [!WARNING]
> Use a VPN or SSH tunnel for remote access. Slate VNC always requires a password, but [classic VNC authentication](https://www.rfc-editor.org/rfc/rfc6143.html#section-7.2.2) leaves screen, input, and clipboard traffic unencrypted unless you turn on [Encryption](#encrypted-connections). Never expose the listening port directly to the internet, even with encryption.

1. Run `SlateVNC.exe`, then click its icon in the Windows system tray. Check the hidden icons if needed. On first launch, only the primary display is selected and sharing is off.
2. Click **Identify**, the numbered monitor in the title bar, to number your screens. Pointing at an icon explains it at the bottom of the window. Choose **Share** or **Hide** for each one. The **Shared view** diagram uses the same numbers, with green monitors for included displays and gray monitors for private ones.
3. For a test on the same PC, keep **Bind address** at `127.0.0.1` and **VNC port** at `5900`. For a VPN connection, choose the PC’s VPN adapter address. Slate VNC changes no firewall rules while it runs in your account.
4. Set a unique password of exactly eight printable ASCII characters. Leave **View only** enabled for screen sharing. Turn it off only if you trust the viewer to control the signed-in desktop.
5. Click **Start server**. Connect with a viewer that supports VNC password authentication. For a local test with TigerVNC Viewer, enter `127.0.0.1::5900`.

Slate VNC remembers whether the server was on or off. **Exit** closes the app and keeps that choice for the next launch. Choose **Stop server** before exiting to keep sharing off next time. **Start at sign-in** launches the app in the tray with the same saved state.

Upgrading from 1.0.17 or earlier? Those versions saved your profile without the server state. Click **Start server** once to enable automatic resumption. Leave the password field empty to reuse your saved password.

Click the eye in **Password · saved** to check your password. Click it again to hide it. The preview closes after 10 seconds or when you leave the window. If you type a replacement, the eye shows the new entry. Disconnect viewers before revealing a password.

## Connect from a browser

1. Choose a separate port beside **Browser** in **Connection** and check the box. The default port is `5800`. Browser access is off until you enable it.
2. Check **Encryption** for HTTPS. With encryption off the viewer uses plain HTTP, which leaves the page and session open to interception or changes. Use HTTP only for local testing or through a trusted tunnel.
3. Click **Start server** if it is not running, then **Copy link**. Open the link in a current desktop or mobile browser. For example, on the same PC use `https://127.0.0.1:5800/` with encryption on. For another device, bind to the PC’s VPN address first. When listening on all interfaces the link uses loopback, so replace the address with the PC’s reachable address.
4. For HTTPS, the browser will warn about a self-signed certificate. Compare its SHA-256 fingerprint with **Certificate SHA-256** in **Activity** on the sharing PC. Continue only if they match. If your browser blocks self-signed certificates, use a client that can verify the key.
5. Type the same eight-character VNC password and press **Enter** or select **Connect**. The password field takes focus when the page opens if the browser allows it. **View only** in the browser can restrict this tab further. The host always decides whether control is allowed.

The viewer loads directly from the executable. It needs no separate server, browser extension or internet connection. Use the toolbar to switch between fit and actual size, enter full screen, save a PNG, send special keys, exchange text or disconnect. On touchscreens, drag to pan at actual size. Text transfer requires **Text clipboard** and remote control. The password stays out of the link. Reconnecting requires entering it again.

**Focus on one monitor.** Each connection opens on the full shared desktop. When the PC shares multiple monitors, choose **All displays** in the top toolbar (the overlapping screens icon on phones). Click a numbered screen on the map or pick one by resolution. Use the same button to switch directly to another monitor or return to **All displays**. Screenshots follow your selection. This changes only your tab, and the full share continues to stream.

<details>
<summary>Preview the browser viewer</summary>

![Slate VNC web viewer with an HTTPS address, password field, View only and Fit to window options](docs/browser.png)

</details>

## While sharing

| Task | What to do |
| --- | --- |
| Change the shared area | Click **Share** or **Hide** while connected. Gaps between shared monitors appear black. Remote pointer input is limited to shared screens. Some viewers need to reconnect after a resize. |
| Check connections | Look at the viewer count and **Activity** log. The tray icon flashes **red** for VNC and **orange** for HTTP or HTTPS. It alternates red and orange when both are connected. Opening the login page alone does not count. |
| Disconnect viewers | Click **Disconnect all** to leave the server listening, or **Stop server** to stop accepting connections. |
| Change settings | While no viewer is connected, checkboxes and the frame rate limit take effect at once. For the address, ports and password, press **Enter** or click **Apply**. The server keeps running. If someone is connected, disconnect them first. |
| Run in the background | Click **X** or press **Esc** to minimize to the system tray. Viewers stay connected. Click the tray icon to reopen the window, or right-click it and choose **Exit** to quit. |
| Adjust performance | Try **GPU capture** and the frame rate limit in **Session**. Start with the default 60 fps and use full-color Tight in the viewer. Enable CopyRect if the viewer offers it. |

<details>
<summary>See an active encrypted, view-only session</summary>

![Slate VNC reporting one encrypted local viewer, the encryption key, GDI capture, and the Disconnect all and Stop server controls](docs/connected.png)

This screenshot shows a browser connected over HTTPS on loopback to the release executable. The screenshots above use sample displays. All three Windows screenshots were captured under Wine.

</details>

## Encrypted connections

Tick **Encryption** in the **Connection** panel to protect the screen, input, clipboard, and sign-in with TLS. If viewers are connected, disconnect them first. Slate VNC saves the choice as soon as you make it and keeps it across restarts. It is off by default.

While encryption is on, every viewer must use it. A native VNC viewer needs to support VeNCrypt with X.509 certificates and VNC passwords (**X509Vnc**) and let you accept a self-signed certificate. [TigerVNC Viewer](https://tigervnc.org/) works. Native clients without this support cannot connect until you turn encryption off, and **Activity** shows when one tries.

The built-in browser viewer uses HTTPS and secure WebSockets instead. See [Connect from a browser](#connect-from-a-browser) for its certificate check.

The first time you connect, TigerVNC warns that the certificate comes from an unknown authority and does not match the host name. Both are expected. Compare the `pin-sha256` value in the warning with **Encryption key pin-sha256** in **Activity** on the sharing PC. If they match, choose **Yes**. Current versions remember the key and warn you if it ever changes.

## Access at the sign-in screen

Tick **Allow access at the sign-in screen** in the **Session** panel to reach the PC after a restart, while it is locked or when nobody is signed in. Viewers also see administrator prompts, which stay hidden from them otherwise. It is off by default and takes one administrator approval.

Slate VNC then runs as a Windows service with the settings you already use. Viewers stay connected while people sign in, lock the PC and sign out. The window and the tray icon work as before, and updates still come from **App updates**. Clear the checkbox to run Slate VNC in your account again.

- Turn it on at the PC or in a Remote Desktop session, because viewers cannot see the approval prompt yet.
- To sign in remotely, turn off **View only**. Press a key or send Ctrl+Alt+Del from your viewer to get from the lock screen to the password.
- The sign-in screen itself does not show that someone is watching. The tray icon does as soon as somebody signs in.
- Anyone who knows the VNC password can now reach the sign-in screen at any time. Use a private network or VPN.

See [how the service works](docs/reference.md#access-at-the-sign-in-screen) for what it installs, who can change it and how to remove it.

## Privacy

An unfamiliar monitor stays private. If the last selected monitor disappears or Windows locks the session, Slate VNC disconnects viewers. With access at the sign-in screen, they stay connected and see the lock screen. Monitor selection limits capture and pointer targets. Keyboard focus and the clipboard still belong to the whole Windows session. **Text clipboard** is off by default.

## App updates

Click the version number in the title bar to open **App updates** and compare your version with the latest signed build on GitHub. By default, Slate VNC checks at startup and every hour. It downloads an update in the background and waits until the desktop is unlocked and viewers have disconnected before offering it. Installation always requires your approval.

- **Install and restart** replaces the executable and restarts Slate VNC in the tray with your saved settings and server state. Select **Reopen App updates after restart** to see the result. Slate VNC remembers this choice.
- **Ignore this version** skips automatic offers for that version. A manual check still offers it and can **Reinstall and restart** the current version. Slate VNC refuses downgrades.
- **Stop check** cancels a download. You can also click the red progress that replaces the version number in the title bar. Clear **Check automatically at startup and every hour** for manual checks only.
- **Check installation** checks the running copy without installing anything. If a check fails, the dialog explains why and shows **What to do**. Use **Copy details** to share the versions and the explanation. If an automatic download fails, click **Check failed** in the title bar to see the reason.

Keep the filename `SlateVNC.exe` and launch it normally. Slate VNC updates under your account when you can safely replace the file. Only `Program Files\SlateVNC` installations can request Windows administrator approval. If your own administrator account owns the folder or executable, approve the update with that same account. With access at the sign-in screen, the service installs updates without asking for approval in Windows. **Check installation** tells you which permissions are needed. See [update verification and recovery](docs/reference.md#update-verification-and-recovery).

## Capture and compatibility

- **Lossless updates.** Full-color mode preserves captured RGB values. Slate VNC can send a change as small as one pixel and compresses large Tight, ZRLE and Zlib updates on up to four threads.
- **Scrolling and panning.** Viewers that support CopyRect can reuse pixels when content moves vertically, sideways or diagonally. Slate VNC checks the moved pixels and sends newly exposed areas and edits separately.
- **GPU capture.** Slate VNC can keep sending desktop changes with GDI while GPU capture starts. Each compatible display switches to DXGI Desktop Duplication when its first full image is ready. Rotated or unsupported displays stay on GDI. Frame rate limits range from 30 to 144 fps.
- **Standard VNC.** The server supports RFB 3.3, 3.7, and 3.8 over TCP, optional VeNCrypt TLS encryption, and Raw, Hextile, Zlib, ZRLE, lossless Tight, CopyRect and solid RRE fills.

See the [reference](docs/reference.md) for monitor behavior, settings storage, and protocol extensions. The [testing guide](docs/testing.md) includes compatibility results, benchmarks, and a latency probe.

## Build from source

Use CMake 3.24 or newer and Node.js 22 with npm on the build machine. On Windows, install Visual Studio 2022 with **Desktop development with C++**. On Linux, put Ninja and a C++20-capable x86-64 MinGW-w64 POSIX toolchain on your `PATH`. The first build downloads Mbed TLS and zlib-ng and checks their pinned SHA-256 hashes. The viewer build uses `npm ci` in the build tree with [locked versions](web/package-lock.json) of noVNC and esbuild. The Windows application needs no Node.js runtime.

Run this command from the repository root.

```sh
cmake -P build.cmake
```

The build reads [VERSION](VERSION) and writes the Windows x64 release to `dist/SlateVNC.exe`. It keeps the two preceding releases as `SlateVNC-<version>.exe` and refreshes `dist/VERSION` and `dist/SHA256SUMS`. Rebuilding the same version replaces that copy. Debug builds and the screenshot fixture leave `dist/` alone. Local builds require no signing key. See [publishing updates](docs/testing.md#publishing-updates) for the separate release procedure.

## License

Slate VNC is available under the [MIT License](LICENSE). The executable embeds the project license and notices for Mbed TLS (Apache 2.0), zlib-ng, and the bundled [Inter](assets/fonts/Inter-OFL.txt) and [Cascadia Code](assets/fonts/CascadiaCode-OFL.txt) font subsets. The MinGW builds also include the [winpthreads notices](licenses/winpthreads.txt).

The web viewer bundles the [noVNC 1.7.0 client](https://github.com/novnc/noVNC/tree/v1.7.0) under MPL 2.0. **Open source notices** in the viewer includes the license, source archive link and third-party notices.

The update flow adapts code from [K1 Max Manager](https://github.com/JPITSG/K1MaxManager) under its [MIT license](licenses/keyboard.txt).
