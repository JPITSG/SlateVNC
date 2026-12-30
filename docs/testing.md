# Validation

## Automated tests

Install Node.js 22 with npm for the viewer build. Install Python 3 and PyCryptodome in the environment CMake will discover. The Python harness implements an independent client on loopback. It uses a fixed synthetic password and desktop. No real user settings, monitor data or clipboard are read by the fixture.

```sh
python -m pip install pycryptodome pefile
python tools/release.py
cmake -S . -B build/test -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DSLATE_STAGE_RELEASE=OFF
cmake --build build/test --config Release --parallel
ctest --test-dir build/test -C Release --output-on-failure
```

Check that CTest runs **unit**, **distribution**, **monitors**, **browser**, **browser_encrypted**, **wire**, **wire_encrypted**, **wire_split** and **wire_split_encrypted**. A Windows build also runs **updates** and uses the native Winsock, random-number and AES-GCM paths. The [service test](#service-test) is separate because it changes the PC. Linux builds the same server and encoders with POSIX sockets. It does not build the Windows GUI.

GitHub runs all of them on Windows and Linux for every push. The page of each run lists the results and the last output of every failed test.

- Unit tests cover a VNC challenge test vector, monitor identity, duplicates, disconnection, negative origins, black gaps, padded capture rows, overlapping writes, damage and snapshot isolation, cursor blending and invalid formats. They simulate late timer wakeups and the time available for a repaint after input at all five frame rates and compare both the captured desktop and a reconstructed viewer against reference pixels over 500 randomized steps including skipped frames, partial requests and joined changes.
- The stream test decodes 144 random updates over 12 simulated connections. It switches between Raw, Hextile, Tight, Zlib, ZRLE and the canvas viewer path, mixing flat, text-like, grainy and random content in large areas and scattered patches. Each viewer keeps the same decompressors for its whole connection and must match every pixel after every update. Connections start on a flat or random desktop to check that a stream's header arrives with its first compressed block.
- Palette tests alternate 2 to 16 colors with ordinary pixels on the same connection. Tight tests also cover 17, 255, 256 and 257 colors, including a return to ordinary pixels and colors that coincide after conversion to RGB565. They check odd widths, row padding, channel order, cursor blending and the decoded colors. The loopback client also compares Hextile, Tight, Zlib and ZRLE against Raw in both byte orders of RGB565, checks all 256 intensities of each channel and exercises indexed and true-color 8-bit output.
- Profile tests round-trip the enabled and stopped states with saved settings and selected monitor IDs. They check that older profiles load stopped and reject malformed flags and truncated passwords.
- **browser** and **browser_encrypted** use an independent HTTP and WebSocket client. They check static assets, origin rejection, masking, fragmentation, ping, password failures, shared throttling, mixed viewer counts, pixel values, input, clipboard, host view-only enforcement, resize, suspension, disconnect and restart with a stalled browser. The encrypted case uses the split service fixture and rejects clear HTTP.
- Both browser tests also change the settings of a running server. With a viewer connected nothing may change. Without one, they change the password, move and swap ports, switch to another loopback address, turn **Browser** and **Encryption** off and on and try ports that are taken. The earlier listeners must stay when a change fails, and ports that remain in use must accept connections throughout. A peer that is still signing in must be disconnected.
- Both browser tests switch from a single screen to two offset screens around a private gap without changing the outer dimensions. They verify the ExtendedDesktopSize records and pixels for two web viewers and a concurrent native client, reject pointer input in the gap and check the transition back to a single screen.
- **monitors** runs the viewer’s display code with the pinned noVNC library in Node.js. It exercises fragmented screen records, coordinate conversion, repeated layouts, panning limits, screen rotation, switching back to all displays and falling back to the full view on invalid geometry.
- Wire tests exercise 3.3, 3.7 and 3.8, good and bad passwords, rejection of unauthenticated access, throttling, all five encodings, repeated compressed streams, endian conversion, indexed color, regions and cursor updates. They also cover input, clipboard, view-only restrictions, malformed messages, resize, exclusive and shared connections, suspension, continuous updates, fences, two 4K updates and a stalled reader.
- **wire_encrypted** runs the wire tests again over TLS, with OpenSSL as the viewer. It also checks that a viewer asking for an open connection, RFB 3.3, another VeNCrypt version or subtype, TLS 1.1 or a cipher without AES-GCM never reaches the password. It compares the certificate's key with the one the server reports, delivers a handshake one byte at a time and splits messages across records. A changed byte must end the session without its input taking effect. Another test sends 4,320 key events while three 4K updates arrive, then checks every pixel and the order of every event.
- Encryption key tests save and reload a key, reject damaged and mismatched ones and confirm that the server refuses to start encrypted without one.
- The held connection test fills all six slots with viewers that never close their side. Some are idle, some stop reading during a 4K update and some never finish signing in. **Disconnect all** must free every slot within two seconds, and the server must stop while a second set of six is still open. Version 1.0.26 fails this test under Wine.
- The slow log test closes six viewers together and delays each departure report by 325 ms. A new viewer must be able to connect and request pixels while the reports are pending.
- The restart test reuses a server after an idle stop, with three unresponsive viewers and after **Disconnect all** with the connections still open on the viewer side. It verifies the first pixel for three new viewers and checks that another listener can bind the same port after stopping.
- **wire_split** runs the wire tests again with the desktop and the server connected only by the link that the Windows service uses between its processes. It also replaces the desktop while viewers are connected. They must stay, receive nothing until the new desktop has delivered a complete image, and then match every pixel. Viewers that connect in the meantime must wait for the same image, and those that give up must make room for five immediate replacements. A separate check stops a repaint after the first rows have arrived, sends input and replaces the layout. No viewer may see the incomplete repaint.
- **wire_split_encrypted** exercises the same service link with TLS, including input sent immediately after the first pixels arrive.
- Link tests check the messages between those processes. Input for an earlier layout or outside the shared displays must have no effect, an answer to an old question must not count, and nothing may wait for a process that has gone. Each end must survive 1,500 rounds of damaged messages.
- The paused capture test lets a viewer stop requesting updates, pauses capture and checks that the next request wakes it. The viewer must receive nothing until a fresh image is confirmed, then the current pixels. The test also covers a second viewer connecting during a pause, a viewer leaving and a new layout.
- Canvas viewer tests join neighboring changes in 200 random sets and check that no changed pixel is lost and that both ends of a pointer move stay separate. A flashing icon on the simulated desktop must send nothing by itself and appear once its area is no longer ignored.
- Startup tests connect before the local app confirms the display selection. The viewer must wait for the new layout and receive nothing if the selection is unavailable. Other tests hold back ClientInit to check when capture wakes, change or remove the selected display during initialization and exercise the six-connection limit. They bound the size of the first strip, decode strips in arrival order, check each row arrives exactly once and compare every pixel of the initial and second refresh for all five encodings.
- The first input test sends keys and clicks before the first image, after an empty update and immediately after receiving a single pixel. Only the last group should arrive. A separate 4K test checks that input stays blocked during a stalled first update and arrives after its last strip.
- Viewer startup tests count the probe's socket writes with both matching and different pixel formats. Loopback tests send a combined setup, separate messages and fragments across message boundaries. They also withhold the last byte of a message while waiting for the preceding palette or extension reply.
- Capture tests cover pointer-only DXGI events before and after the first desktop image, changes to pixel padding and a real transition to black. A Tight viewer on loopback requests an incremental update while the fixture repaints a tile with identical RGB and changes one pixel elsewhere. Only that pixel should arrive.
- The fragmented update test makes 128 separate changes and compares every pixel received by a Tight viewer with a second viewer using Raw. It alternates incremental updates with forced partial refreshes to check that the server remembers the unchanged parts of each tile.
- An RGBX viewer advertises ZRLE, Hextile, Zlib, RRE, CopyRect, Raw, DesktopSize and LastRect. It checks every pixel against Raw through upward and downward scrolls, a one-pixel edit, a translucent pointer, separate panels, changes of format and compression, bursts of 35 separate rectangles and 128 neighboring changes that must arrive in at most eight. The same Zlib decoder handles both serial and parallel batches.
- CopyRect tests include sideways and diagonal moves, edits within shifted areas, overlapping sources, a skipped frame, a gap between shared displays and changes of monitor identity and layout generation. The probe test repeats a pan with CopyRect disabled and enabled. The startup test sends a second full request while the first frame is blocked on the socket, then checks with a Fence that a later refresh still receives its own response.
- Pointer tests switch to a layout with the same outer bounds, a hidden middle screen and an offset right screen. They check stale input, negative coordinates, edges, clicks and scrolling in gaps, and a held button crossing a gap. A software cursor extending past a shared edge must leave the gap black.
- The distribution test stages four versions in a temporary directory, including a change from patch 9 to 10. It checks which files survive, verifies the hashes, and ensures that rebuilding and switching to Debug leave the two older releases intact.
- On Windows, the **updates** test checks the published executable with the same Windows verification code as the app. It tests changed signatures, truncation, corrupted images, version mismatches, ignored releases, reinstall and downgrade decisions, and malformed helper arguments. It also checks synthetic Program Files permissions, including inherited TrustedInstaller access, untrusted owners and unsafe write grants. It verifies distinct explanations for file and folder ownership, administrator approval, disk errors, HTTP responses and WinHTTP failures. Disabling staging keeps the published executable intact while building the test targets.
- The optional UI fixture is built separately with `-DSLATE_UI_TEST=ON`. It shows three invented monitors, never starts a listener and accepts `--dark`. The light and dark screenshots use that build. The connected screenshot shows the release executable with a local viewer on a virtual display. All three were taken under Wine at 200% scale.
- In the UI fixture, check that **Windows layout** shows monitors 3, 1 and 2 from left to right. The portrait monitor on the left should be gray. Hiding display 2 should leave only display 1 green. Sharing display 2 again should restore the 4480 × 1440 summary. Check both themes and narrow the window to verify that the numbers still match **Identify** when the table scrolls.

## Service test

This test installs the Slate VNC service, uses it like the app and a viewer do, updates it to the signed release in `dist` and removes it again. It changes Windows services, Program Files and the firewall, and it locks the screen. Only run it as administrator on a Windows PC that you can reset, such as a virtual machine. GitHub's temporary Windows machines run it for every push.

```sh
cmake -S . -B build/test -DSLATE_STAGE_RELEASE=OFF -DSLATE_SERVICE_TEST=ON
cmake --build build/test --config Release --parallel
ctest --test-dir build/test -C Release -R service --verbose
```

- It checks the account, session and integrity level of each process and that the one viewers reach runs with the fewest rights. The test's own connection to the service has no administrator rights, like the app on a normal PC.
- A viewer moves the pointer and exchanges clipboard text. Then the test ends the process that captures the desktop, which must come back while the viewer stays connected, the one that serves viewers, and the service itself, which Windows must start again.
- Listening on the PC's network address must create one firewall rule for the installed program, and no second one the next time.
- Settings must stay as they are while a viewer is connected and when a new port is taken. Otherwise they must take effect without restarting any process.
- **View only**, **Stop server**, **Start server** and **Exit** must each take effect at once.
- Without a selected display, a viewer must receive nothing and be disconnected after 15 seconds. One that is still waiting when a display is selected must get its picture.
- The service must open the app for whoever is signed in, with its icon next to the clock. When the service is removed, the app must serve viewers on the same port with the same settings. When it is installed again, it must continue with them.
- On the lock screen, a connected viewer must see a new picture and reach the password with Ctrl+Alt+Del. The Windows policy that allows this must return to what it was. On GitHub's machines the test then gives the account a new password and types it with Caps Lock on, which must unlock the session.
- There the test also has Windows show its sign-in screen in another session, where nobody has signed in. The viewer must follow, sign in and see the desktop again. Then it signs in with a new account. The service must open the app there, with its icon next to the clock although Windows shows the taskbar later. When that account signs out, the viewer must see the sign-in screen again.

If a step fails, the log ends with small pictures of what the viewer saw, as text. Open one like an address in a browser.

The `emulated` argument to `tests/service.py` skips native Windows checks. Wine lacks a separate sign-in desktop, integrity levels and protected folders. On Wine 5.0.2 both 1.0.37 and 1.0.38 stop at the installation folder permission check. Use a disposable Windows machine to test the release as shipped.

These checks need a real PC. Use a loopback or VPN address.

1. Start the server with a viewer connected, then tick **Allow access at the sign-in screen**. Cancel the Windows approval and check that nothing changes. Tick it again and approve. The viewer should be able to reconnect within a few seconds, and an encrypted one should still recognize the key.
2. Lock the PC, sign out, sign in and restart it, each with a viewer connected or reconnecting. Sign in through the viewer with a password that contains capital letters and symbols. Check that the tray icon appears once someone signs in and flashes. Then leave the PC locked until its displays turn off and connect again.
3. Open an administrator prompt and answer it from the viewer.
4. Sign in with another account that is not an administrator. The window should show the settings without letting it change them. **Exit** should stop sharing until that account signs out.
5. Run another copy of `SlateVNC.exe`. The window of the installed one should open.
6. Install an update from **App updates**. It should ask for no Windows approval, keep the settings and the server state, and open the window of the new version where the old one was.
7. Clear the checkbox. The server should continue in your account with the same settings, and the service should be gone from **Services**.

## Tray startup and window controls

Use an isolated Windows account and a loopback address. Run the following checks with the tray icon available.

1. Launch with a fresh profile. Verify the main window stays hidden and the tray reports **Stopped**. Click the icon to open the window, hide it, then run the executable again. The existing window should open.
2. Select a display, set a password and start the server. Choose **Exit** in the tray and relaunch. Check that the window stays hidden and a viewer can authenticate and receive pixels with the saved settings.
3. Choose **Stop server** in the tray. Check that the window stays hidden and the port closes. Exit, relaunch and confirm the server stays off. Repeat using the window's stop button.
4. With **Start at sign-in** checked, repeat both states across sign-out and sign-in. Reserve the saved port during a launch with the server enabled. Check that releasing it lets the server start, then repeat and choose **Stop server** while waiting. The next retry and the next launch should both leave the port closed.
5. Launch with a profile saved by 1.0.17. Check that the server stays off, the existing password and display choices work on manual start, and the next launch resumes sharing.
6. With a viewer connected, click the main window's **X**. Verify that its taskbar button disappears, the tray icon continues flashing and the same connection receives another frame. Reopen from the tray and repeat with **Esc** and **Alt+F4**. Check that the **–** button still minimizes to the taskbar.
7. Simulate an unavailable tray and click **X**. Check that the window stays accessible on the taskbar and hides once the icon returns. Repeat, restoring the window before the tray recovers, and verify it stays open. Use the tray's **Exit** command to confirm the listener closes.

## Browser and tray checks

1. Start with **Browser** off. Check that the VNC port works and there is no browser listener. Try using the same port twice, then an occupied browser port. Check that neither listener stays up after a failed start.
2. Start the server without viewers. Toggle each checkbox in **Connection** and **Session** and check that it takes effect while the server keeps listening. Type a new port, press **Enter**, then type a password and use **Apply**. The bottom of the window should say what to do while a change waits, and **Activity** should list each change once. Enter a port that is in use and check that the earlier one still accepts viewers. Connect a viewer and check that the settings are locked until it leaves, and that text typed before stays in its field. Use a VPN or loopback address, then select another network address and check that Slate VNC asks before it uses it. Repeat with [access at the sign-in screen](#service-test) on.
3. Enable **Browser** on loopback. Open **Copy link** in a browser with and without **Encryption**. Verify the SHA-256 fingerprint against Activity before trusting HTTPS. The plain HTTP URL must fail on the encrypted server.
4. Open the login page in a desktop browser. Without clicking or pressing Tab, type an incorrect eight-character password and press Enter. Check for no viewer or tray activity. Verify that focus returns to the password field, then type the correct password and press Enter. Confirm orange flashing, then add a native viewer and confirm alternating red and orange. Disconnect the browser and check for red flashing. Use **Disconnect all** and verify that both sessions end.
5. Test desktop and phone layouts, theme switching, fit, actual size, full screen and screenshot saving. Exercise keys and bidirectional clipboard text with control enabled. Check the browser’s local view-only switch and the host’s enforced view-only mode separately. Remove the last shared monitor and verify that the viewer clears the screen.
6. Share two offset displays. Check that the browser starts on **All displays**, select a numbered tile, return to **All displays**, then choose the other display by resolution. Verify pointer positions, fit and actual size, touch panning, full-resolution PNG bounds and keyboard navigation. Leave a second browser and a native client connected and check their views stay unchanged. Change the layout while the picker is open, share just one display, then reconnect with both shared. Check for a fresh full view each time. The loopback fixture accepts `monitors` for a blue landscape and orange portrait display, `split` for two small displays with a private gap, and `resize` for one.
7. Repeat with the service installed on a disposable Windows machine. Check that the browser port, encryption choice and tray colors survive desktop handoff.

## Publishing updates

Use the signed build only on the release machine. The signing key lives outside the repository in `~/.config/slatevnc/release-signing.pem` with owner-only permissions. Keep a private backup. Existing installations trust the matching [public key](../updater/public_key.hpp).

1. Update `VERSION`, then build with `cmake -DRELEASE=ON -P build.cmake`. The release step requires Python 3, PyCryptodome and pefile. It checks the Windows executable and signs its version, length and SHA-256 digest.
2. Verify the pair with `python3 tools/release.py` and run the tests above. A normal build can change `dist/SlateVNC.exe` without regenerating the ticket. Run the signed build last.
3. Review the release files and commit the source, version, `dist/` changes and `updater/slate.ticket` together. Pushing that commit to `main` publishes the update.

To test, run the preceding release in a separate folder as `SlateVNC.exe`. Check cancellation, ignoring a release, a manual check and **Install and restart** with the reopen option selected. Confirm the new version and the saved server state. Upgrades from 1.0.17 and earlier start stopped. Repeat with a protected Program Files installation and check that cancelling Windows approval leaves the old copy unchanged.

The Windows **updates** test uses synthetic folder and file permissions with the current account's token. It covers personal ownership, explicit grants and denials, deletion through the parent folder, shared writers, portable copies and protected installations. For an interactive check, launch 1.0.8 or later normally and use **Check installation**. Confirm that a personal writable copy can reinstall without a Windows approval prompt. A protected copy should require approval. Verify that making the test executable read-only blocks replacement and that restoring access allows a fresh check.

When run as administrator, the **updates** test also starts a second copy of itself with the token and launch code used to reopen Slate VNC after approval. It reports a skip otherwise. Run it on Windows because Wine accepts launches that Windows refuses. The GitHub Windows check runs it on every push.

On a Windows test machine with UAC enabled, start 1.0.12 or later normally from `Program Files\SlateVNC` as a member of Administrators. Test with the personal account owning just the file, just the folder and then both, with inherited permissions that require elevation to replace the app. **Check installation** should identify the need for same-account approval. Cancel the prompt first, then approve with the original account. Verify that the app restarts without elevation and the temporary helper disappears. Check that another personal owner or a Users write grant still blocks installation.

On a slow connection, open **App updates** and watch the percentage change in both themes. The progress should replace the version number without moving its icon, the server status or the other icons as a check starts, progresses, stops or fails. Repeat with the narrowest window. The status should stay centered, and an address that no longer fits should be shortened there and shown in full at the bottom of the window. Point at each icon in the title bar and in **Activity**, then reach them with Tab, and check that the bottom of the window explains each one. Once the download starts, only the progress heading should change inside the dialog. Check that the buttons stay still, keyboard focus stays visible and the text never flashes or leaves old digits behind. Try **Stop check**, then **Check now** and let the download finish.

With an update ready, toggle both checkboxes by mouse and with Tab and Space. Close and reopen the dialog, click **Check now** and restart the app. Both checkboxes should keep their state each time. Focus should highlight the checkbox border. The labels should stay unchanged with no underline. Click **Check installation** twice and confirm that the buttons stay in place. If an error appears, click **Copy details** and toggle automatic checks. The copy confirmation should stay visible. Repeat at 125% display scaling and restore your original settings.

## Independent clients

To check a local installation of LibVNCClient on Linux, first build the test targets above. Run `build/test/slate_fixture 15999` and leave its standard input open. The fixture binds only to loopback. Run the following in a second shell.

```sh
cc tests/libvncclient.c $(pkg-config --cflags --libs libvncclient) -o build/clientcheck
for encoding in raw hextile tight zrle zlib
do
  build/clientcheck 15999 "$encoding" || exit 1
done
```

The client verifies every pixel. Add `rgb565` after the encoding name to request 16-bit pixels. On the initial 131 × 75 desktop, type `colors` in the fixture terminal for a pattern with 2, 4 and 16 colors. Add `colors` to the client command to verify this pattern, for example `build/clientcheck 15999 zrle colors rgb565`.

Type `large` in the fixture terminal and repeat the original loop to check a 3840 × 2160 desktop, which large Tight, ZRLE and Zlib updates compress on several threads. Alternatively, open the fixture using a viewer at `127.0.0.1::15999` with the test-only string `Test123!`. Type `change`, `cursor`, `resize` or `large` in the fixture terminal to modify the synthetic screen. Use `quit` to exit.

To test encryption, run `build/test/slate_fixture 15999 view-only tls`. The second line of output is the `pin-sha256` value that a viewer should show. TigerVNC 1.7.0 and 1.16.2 on Linux connected to this fixture, and 1.16.2 displayed the same value. Version 1.16.2 asked twice on the first connection and not at all on the second. Version 1.7.0 asks about the host name every time.

For a scrolling test, type `page` before connecting. Then use `down`, `up` and `edit` to scroll the content inside fixed margins. The last command also edits one pixel inside the moved area. Follow with `pan` to move sideways, then `drag` for a diagonal shift with a small edit. On the initial 131 × 75 desktop, `shades` draws a grayscale ramp and `accent` adds a 257th color. Use `panels` to change the two sides while leaving the center of the desktop still, or `detail` for a high-detail image.

## Measuring a running server

Install Node.js 22 with npm for the viewer build. Install Python 3 and PyCryptodome on the measuring computer. Run the following in a terminal, replacing the loopback address and port with those of a Slate VNC server you have permission to test. Enter the password at the hidden prompt. Use a trusted network or tunnel. If the server requires encryption, the probe uses it and prints the key's `pin-sha256` for you to compare. It does not check the key itself.

```sh
python -m pip install pycryptodome
python tools/latency.py 127.0.0.1 --port 5900 --encoding tight --samples 10 --observe 5
```

The probe connects as a shared viewer. It sends no input or clipboard data. It discards pixel payloads and incoming clipboard messages. Full refreshes can use significant bandwidth, particularly with `--encoding raw`. The other choices are `tight`, `zlib`, `zrle` and `hextile`. Hextile needs a separate header check for each 16 × 16 tile, which can add noticeable time to the Python measurements. Add `--rgb565` to measure a viewer requesting 16-bit color. This changes only the probe connection.

- **From connection start** reports elapsed time to the successful authentication result, the first byte of the framebuffer update and the complete first frame. This includes address resolution, TCP setup, RFB negotiation and client processing. To measure capture startup, disconnect other viewers and let capture go idle first.
- **First refresh** starts when the probe sends its first request and encoding selection in one write immediately after ServerInit. This write also requests the selected pixel format if the server offered a different one. The default is 32-bit true color. Capture may already be underway. The probe negotiates Fence afterwards so its round trip is separate from startup.
- Forced requests cover a centered 64 × 64 square, a 512 × 512 square and the full desktop. Each size gets two warmups. The timer measures the request through receipt of the complete update, including protocol parsing. A forced refresh can reuse an existing snapshot.
- Optional observation sends incremental requests until the time limit. Intervals include waiting for the desktop to change. A static desktop may return no updates. The first-to-last-byte interval measures only the part after delivery begins. Add `--copyrect` with `--observe` to let the server reuse pixels and count how many it copies. To compare traffic, repeat the same scrolling or panning motion with and without `--copyrect`.
- These figures exclude viewer decoding, rendering and display scanout. They cannot establish input-to-display latency.

To measure the transition from the first frame to live updates, run this command while a shared display shows continuous motion.

```sh
python tools/latency.py 127.0.0.1 --startup --samples 10 --observe 1
```

In this mode each sample opens a new shared connection, with a half-second pause between connections. The probe skips forced refreshes and Fence. With `--observe` it requests one incremental update immediately after the first frame, using the specified socket timeout in seconds. The probe reports how many updates completed and the time from request to first byte for those samples. This includes the wait for a screen change. Omit `--observe` to stop each sample after the first frame.

## Browser viewer in 1.0.41

The eight CTest checks passed twice on Linux. The Windows x64 loopback fixture passed both browser tests under Wine 5.0.2. A Chromium browser connected to the Windows executable on a virtual desktop through HTTP and HTTPS. Checks included view-only enforcement, full screen, scaling, saving a PNG and **Disconnect all**. The browser also exchanged clipboard text and followed a resize against the synthetic desktop.

On the Wine taskbar, the login page left the icon idle. HTTP and HTTPS viewers flashed orange. With a native viewer present too, the icon alternated between orange and red, then returned to flashing red when the browser disconnected. In a separate restart check, Wine held the browser port after a page request. The app automatically resumed listening after 62 seconds. These results do not cover a native Windows taskbar, service installation or a physical mobile device.

## Responsiveness in 1.0.40

The Windows x64 release builds alternated on a shared host running Wine 5.0.2. The app captured a virtual display with GDI. A viewer connected over TCP loopback. Times are in milliseconds and exclude physical display latency. Use the [latency probe](#measuring-a-running-server) to check a particular PC and connection. Native Windows and GPU capture can give different results.

### Moving text

A 1728 × 912 pane of shaded text moved within a 1920 × 1080 desktop at the default 60 fps limit. The viewer used full-color Tight, CopyRect and TLS. The timer ran from the command to repaint until receipt of the last byte needed to reproduce the pane. The viewer decoded and checked every pixel. If capture caught a repaint partway through, the time includes the additional request to finish it.

Each cell gives the median for **1.0.39 → 1.0.40**. After warmups there were 48 trials per move and build on loopback, 36 with a simulated 25 Mbit/s link and 16 at 5 Mbit/s. The two limits applied in both directions with 30 and 80 ms added round trip respectively.

| Move | Loopback | 25 Mbit/s | 5 Mbit/s |
| --- | ---: | ---: | ---: |
| Scroll down | 20.8 → 16.1 | 49.4 → 48.4 | 146.5 → 136.8 |
| Scroll up | 15.1 → 17.1 | 57.5 → 54.6 | 185.7 → 173.4 |
| Scroll with a one-pixel edit | 17.9 → 13.7 | 107.4 → 47.7 | 420.8 → 136.4 |
| Pan sideways by 53 pixels | 27.1 → 16.1 | 179.6 → 41.1 | 802.7 → 100.7 |
| Move diagonally with an edit | 22.2 → 15.6 | 184.2 → 46.0 | 823.7 → 132.9 |

At 25 Mbit/s, the median horizontal update shrank from 445,996 to 7,018 bytes. Both versions already copied ordinary vertical scrolls. Gains there were smaller and timing varied. The 95th percentile for scrolling down at 25 Mbit/s rose from 58.1 to 63.1 ms.

For sustained motion, the pane moved one pixel at a time for eight seconds, reversing halfway through. A single pixel changed on the return trip. The application painted 30 times per second. The viewer requested its next update after decoding and checking the previous one. Only distinct images matching the entire pane counted. The rate includes the wait for the final image.

| Simulated link | Images/s 1.0.39 | Images/s 1.0.40 | Last repaint to decoded image 1.0.39 | Last repaint to decoded image 1.0.40 |
| --- | ---: | ---: | ---: | ---: |
| 25 Mbit/s, 30 ms round trip | 5.2 | 25.8 | 242 ms | 48 ms |
| 5 Mbit/s, 80 ms round trip | 1.2 | 11.0 | 1,099 ms | 130 ms |

Each figure is the median of four runs per build. With ContinuousUpdates enabled, the server could send changes as they arrived. The viewer received all 240 distinct positions in every 1.0.40 run at both link speeds. The median for 1.0.39 was 68 positions at 25 Mbit/s and 26 at 5 Mbit/s. These results depend on viewer buffering and the simulated link.

CopyRect makes a large difference here. Repeating the 53-pixel pan on 1.0.40 at 25 Mbit/s took a median of 151 ms with CopyRect disabled in the viewer and 42 ms with it enabled, over ten trials each.

### Input during motion

While the pane kept moving at 30 Hz, the viewer sent a key press or click immediately after decoding an update and continued requesting incremental updates. Each event switched an 84 × 47 block below the pane between black and white. The timer stopped when the viewer decoded the entire changed block.

| Simulated link | Events per build | Median 1.0.39 | Median 1.0.40 | 95th percentile 1.0.39 | 95th percentile 1.0.40 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 25 Mbit/s, 30 ms round trip | 64 | 378 | 70 | 393 | 78 |
| 5 Mbit/s, 80 ms round trip | 24 | 1,653 | 185 | 1,693 | 228 |

Most of the gain came from getting the updated screen back to the viewer. At 25 Mbit/s, the test window reported repainting after about 16 ms in both builds. The median amount of screen data received while waiting fell from 905 kB to 1.6 kB.

### Input on a quiet desktop

After a quiet interval, the viewer sent a key press or click and waited for a changed pixel. The test application delayed its repaint by 0 to 23 ms. Each row covers 1,056 events per build and includes that delay.

| Display and connection | Limit | Median 1.0.39 | Median 1.0.40 | 95th percentile 1.0.39 | 95th percentile 1.0.40 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1280 × 720, plain | 30 fps | 22.47 | 21.52 | 51.35 | 42.71 |
| 1280 × 720, plain | 60 fps | 19.51 | 17.54 | 37.71 | 37.00 |
| 1600 × 900, TLS | 30 fps | 28.09 | 24.60 | 54.59 | 47.57 |
| 1600 × 900, TLS | 60 fps | 22.49 | 20.37 | 40.29 | 40.78 |

The extra GDI reads cost about one percentage point of one CPU core at 60 fps. During these tests the app process used 11.5% → 12.5% at 1280 × 720 and 18.6% → 19.5% at 1600 × 900. These figures exclude the viewer and the Wine server.

The 90, 120 and 144 fps limits keep their existing capture schedule. Repeating both display tests at those limits with 264 events per build and setting gave median differences of up to 1.2 ms in either direction.

### First image on a limited link

The 1920 × 1080 text page used 228 shades of gray. A fresh viewer connected to the running app with TLS and full-color Tight after 340 ms without viewers. First image starts with RFB negotiation on an open TCP connection and includes authentication. Refresh starts with a full request on that connection. Both stop at the last byte received.

| Simulated link | Trials per build | First image 1.0.39 | First image 1.0.40 | Refresh 1.0.39 | Refresh 1.0.40 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 25 Mbit/s, 30 ms round trip | 10 | 479 | 391 | 209 | 123 |
| 5 Mbit/s, 80 ms round trip | 6 | 1,663 | 1,228 | 967 | 532 |

The median first image shrank from about 552 kB to 280 kB. Authentication time changed little. Savings depend on content. On a separate test server with 1,527 colors of text and background, the first image at 25 Mbit/s took 546 → 548 ms over eight trials per build.

On unrestricted loopback the effect was less clear. The first test alternated app launches, with 40 connections per launch across five encoding and color combinations. Host load varied substantially. Full-color Tight with TLS took 23.69 → 31.81 ms from connection start through first image. A repeat paired adjacent connections to the two builds, alternating which went first. The median was 17.30 → 15.99 ms and the 95th percentile was 23.88 → 27.75 ms. Each test included 48 connections per build for this combination. The paired test also measured 96 full refreshes per build at 4.63 → 3.63 ms.

### Full refreshes and multiple viewers

A Windows test server with the image already prepared sent full updates over plain TCP loopback. The viewer opened 25 connections and requested three additional refreshes on each. Median refresh times varied with the image and the requested encoding.

| Image | Encoding | 1.0.39 | 1.0.40 |
| --- | --- | ---: | ---: |
| 1920 × 1080 editor with an inset photo | Tight | 11.85 | 7.59 |
| Same editor | ZRLE | 14.67 | 9.61 |
| 2192 × 1464 app screenshot | Tight | 3.24 | 3.43 |
| 3840 × 1200 mixed desktop | Raw | 6.31 | 4.14 |
| Same desktop | Raw RGB565 | 5.58 | 2.93 |

Raw used the same number of bytes in both builds. With five viewers refreshing the mixed desktop and a sixth requesting a single pixel over TLS, neither build consistently finished the full batch faster. On the same Windows test server, all 2,016 key and pointer events arrived in order across both builds, including while viewers held up large Raw writes.

In a separate 27-minute run on 1.0.40, six encrypted viewers shared a 1024 × 768 desktop through the simulated service link. One supplied the Raw reference. The others skipped frames, switched pixel formats and encodings, requested partial regions and reconnected 208 times. All 16,716 decoded updates matched the reference at the requested precision, including 108,707 CopyRect rectangles. A separate Linux replay checked 10,500 randomized moves and edits with address and undefined behavior sanitizers.

## Responsiveness in 1.0.39

The Windows x64 builds ran under Wine 5.0.2 on a shared host. All comparisons below use 1.0.38 as the baseline. The timings are in milliseconds. Use the [latency probe](#measuring-a-running-server) for a particular PC and viewer connection.

### Input after connecting

A loopback viewer sent a key and a click immediately after receiving its first pixel. A clipboard message marked the end of the sequence. Each test also sent input before the first image, which the server must ignore. The test covered Linux and Windows under Wine, with and without TLS, both directly and through the service link. In 1.0.38, 264 of 2,400 sequences were incomplete. All 4,800 sequences arrived in order in 1.0.39.

A separate test ran the release executables with GDI on a 1280 × 720 virtual display. After a quiet interval, a key press or click triggered a repaint with a delay of 0 to 20 ms. The timer ran from sending input to receiving the changed pixel on loopback without TLS. Each build had 512 trials at each frame rate. The measurements include the artificial repaint delay and exclude physical display latency.

| Frame limit | Median 1.0.38 | Median 1.0.39 | 95th percentile 1.0.38 | 95th percentile 1.0.39 |
| --- | ---: | ---: | ---: | ---: |
| 30 fps | 30.53 | 24.86 | 50.58 | 51.63 |
| 60 fps | 22.15 | 21.71 | 38.33 | 37.19 |

In 1.0.39 only the 30 fps GDI path checked for an earlier repaint. The median improved there, though the 95th percentile rose by about 1 ms. The default 60 fps result changed little. The viewer also tried to connect as soon as the port opened. Four of eight launches needed a retry in 1.0.38. All eight connected on the first attempt in 1.0.39.

### Service and reconnects

A test process ran the Windows network and desktop workers on separate threads with their usual pipes on a 1280 × 720 virtual display. Each version had 40 trials per case. The median time for the service to report a viewer joining fell from 357 to 1.0 ms. For a viewer leaving it fell from 430 to 0.7 ms. These timings end at receipt of the status message, before the tray repaints.

For a viewer waiting for a display, the median time from selecting it to receiving a pixel fell from 34.8 to 9.0 ms. With the display already selected, connection through first pixel took 6.0 and 6.5 ms respectively.

During simulated desktop switches, one viewer stayed connected while groups of five left and reconnected. The 1.0.39 fixtures accepted 9,600 replacements on Windows under Wine and 27,200 on Linux. Half used TLS. The fixtures checked initialization of the last group after the desktop returned.

A separate 27-minute run put up to six encrypted viewers on a changing 1024 × 768 desktop. They switched encodings and pixel formats, skipped frames and reconnected. All 11,921 decoded updates matched the Raw reference at the requested color precision, including 17,705 CopyRect rectangles.

Across 47 trials per case, median time to stop an idle listener fell from 54.18 to 0.66 ms. With six viewers holding their sockets open, it fell from 246.31 to 102.64 ms. On Wine, an immediate restart after **Disconnect all** succeeded with viewers that left their sockets open. When a viewer answered a server-initiated close immediately, the port could still be busy on both versions. The listener keeps exclusive use of its port. Native Windows service transitions, GPU capture and physical monitor changes still need separate testing.

### First frame and refresh

The Python probe connected over TCP loopback without TLS to the mixed 3840 × 1200 `wide` fixture. The image was ready before connection. First frame includes connection setup and authentication through receipt of the complete image. Refresh measures a full request on an established connection. Both exclude viewer decoding and display. The builds alternated order. Each median covers 48 connections or 96 refreshes after warmups.

| Encoding | First frame 1.0.38 | First frame 1.0.39 | Refresh 1.0.38 | Refresh 1.0.39 |
| --- | ---: | ---: | ---: | ---: |
| Tight | 14.35 | 13.94 | 11.28 | 9.68 |
| ZRLE | 21.13 | 12.17 | 16.67 | 10.67 |
| Zlib | 30.74 | 26.39 | 26.47 | 24.69 |
| Raw | 12.49 | 13.45 | 10.23 | 10.92 |
| Tight RGB565 | 36.97 | 11.65 | 34.74 | 11.63 |
| ZRLE RGB565 | 39.10 | 12.47 | 35.08 | 8.43 |
| Zlib RGB565 | 39.16 | 13.46 | 36.50 | 10.78 |
| Raw RGB565 | 29.05 | 8.35 | 29.77 | 7.46 |

Load varied across runs. Full-color Raw sent the same number of bytes and was slightly slower in this comparison. The largest gains came from converting to 16-bit color when requested. The default remains full color.

An independent LibVNCClient 0.9.15 test included decoding and compared the first and last images against Raw. Over 21 measured refreshes after three warmups, median Hextile delivery on the wide desktop fell from 16.66 to 12.24 ms and traffic from 18.45 to 4.94 MB. On a synthetic editor window, Hextile traffic fell from 5.92 to 0.35 MB while median time rose from 8.01 to 8.56 ms.

### Limited bandwidth

A separate loopback relay paced traffic at 25 Mbit/s with 15 ms added each way. Both versions used the service link, TLS and full color. Each median covers eight connections after one warmup, from the start of RFB negotiation through the complete first image. The TCP connection was already open.

| Synthetic desktop | Tight 1.0.38 | Tight 1.0.39 | ZRLE 1.0.38 | ZRLE 1.0.39 |
| --- | ---: | ---: | ---: | ---: |
| Wide | 1,552 | 1,504 | 1,495 | 1,440 |
| Editor | 384 | 329 | 385 | 329 |
| Grid | 399 | 340 | 347 | 306 |

Smaller transfers accounted for most of the difference. Authentication took about 240 ms on both versions. A key event followed by a one-pixel reply took about 31 to 33 ms.

At 5 Mbit/s with 40 ms added each way, six measured connections per case showed a larger saving. The first Tight image of the editor fell from 1,211 to 917 ms. On the wide desktop, Tight fell from 7,021 to 6,766 ms and ZRLE from 6,752 to 6,445 ms. A key event with a one-pixel reply still took about 82 ms.

## Service and viewer latency in 1.0.38

The Windows x64 builds ran under Wine 5.0.2 on the same shared host. Four runs per build alternated order between pairs. All times are in milliseconds. These tests exclude the graphics driver, physical network, viewer decode and display.

The Linux tests also passed with AddressSanitizer and UndefinedBehaviorSanitizer. The Windows unit, update and loopback tests ran under Wine, including the service link together with TLS. A separate test build simulated folder permissions, account tokens and desktop attachment on one virtual display. It passed the emulated service checks, including pointer input, switching modes and recovering after a process ended. Native Windows installation and sign-in still need separate testing.

### Service handoff

The `slate_bench --link` benchmark measured the time from handing a finished snapshot to the service link through publication by the receiving thread. It used the same paired channel as the loopback tests, with shared pixels in memory. It excludes Windows pipe calls and viewer encoding. Each cell gives the median of four run medians, with two warmups and 30 measured transfers per run. Both builds used the 1.0.38 benchmark source.

| Shared image | 1.0.37 | 1.0.38 |
| --- | ---: | ---: |
| 1920 × 1080 first image | 2.39 | 1.21 |
| 1920 × 1080 full repaint | 2.59 | 1.28 |
| 3840 × 2160 first image | 9.70 | 4.25 |
| 3840 × 2160 full repaint | 10.70 | 5.35 |

### Viewer delivery

The `wide` fixture had a mixed 3840 × 1200 desktop ready before the viewer connected. The Python latency probe used TCP loopback without TLS. The first column pair measures from connection start through receipt of the complete first frame, including authentication. The second measures a full refresh on an established connection. Each value is the median of 48 connections or 64 refreshes after warmups.

| Encoding | First frame 1.0.37 | First frame 1.0.38 | Refresh 1.0.37 | Refresh 1.0.38 |
| --- | ---: | ---: | ---: | ---: |
| Tight | 6.74 | 6.14 | 4.08 | 4.02 |
| ZRLE | 8.66 | 6.62 | 7.03 | 4.67 |
| Zlib | 15.59 | 12.57 | 13.47 | 9.95 |
| Raw | 6.39 | 6.40 | 5.02 | 4.80 |

Authentication stayed around 0.5 ms and 64 × 64 refreshes around 0.03 ms. Tight and Raw results varied between runs. For example, the 95th percentile for the first Tight frame rose from 11.67 to 14.43 ms. The median full refresh size changed by less than 0.1% for each encoding. The two tables measure separate parts of delivery. Use the [startup probe](#measuring-a-running-server) to measure a particular PC and connection.

## Encrypted connections in 1.0.30

The Windows test server ran under Wine 5.0.2 with a Python client on the same busy shared host. Four alternating runs per mode requested full refreshes of a mixed 3840 × 1200 desktop. The table shows median times, including decryption by the client.

| Measurement | Open | Encrypted |
| --- | ---: | ---: |
| Connect and sign in | 0.7 ms | 7.7 ms |
| Fence round trip | 0.04 ms | 0.08 ms |
| 64 × 64 refresh, Tight | 0.05 ms | 0.10 ms |
| Full refresh, Tight, 3.9 MB | 22.4 ms | 21.8 ms |
| Full refresh, ZRLE, 3.7 MB | 28.2 ms | 29.1 ms |
| Full refresh, Raw, 18.4 MB | 13.8 ms | 24.7 ms |

A 3840 × 2160 Raw refresh arrived at about 1,000 MB/s with AES-GCM from Windows, which Wine supplies through GnuTLS. The Linux test server uses the version in Mbed TLS and reached about 260 MB/s. These figures say nothing about native Windows speed.

The live app kept the setting and the key when it was ended from outside and started again, with the server stopped or running. A damaged key was replaced and logged. An unreadable setting left encryption on.

## Window painting in 1.0.29

A recorder captured every distinct image of a 1280 × 800 virtual display under Wine 5.0.2, polling several hundred times per second, while a script operated the live app. The script opened and hid the window, changed the theme, typed, moved through the controls with Tab, resized, maximized, started and stopped the server, revealed the password, identified the display and went through a simulated update check that succeeded, failed and repeated.

| Check | 1.0.28 | 1.0.29 |
| --- | --- | --- |
| Text fields while resizing or maximizing | Repainted after the window, up to 14 ms apart | Same image as the window |
| Update dialog changing height | Moved up or down, with old buttons visible for up to 7 ms | Top stays in place, all controls change together |
| Header text during a download | Shifted by up to 34 pixels | Stays in place |
| Repaints in 6 seconds with a viewer and a still desktop | 6 | 0 |
| Space above and below the activity rows at 96 DPI, 11 window heights | 13 pixels above, 10–27 below | Equal within 1 pixel |

The space around the activity rows differed by at most 3 pixels at 200% scaling. New windows stay hidden from the desktop until they are painted. This uses a Windows compositor feature that Wine lacks, where a new dialog still appeared unpainted for about 5 ms.

## Idle and canvas viewers in 1.0.28

The live app shared a 1600 × 1000 virtual display under Wine 5.0.2 using GDI capture. A Python canvas client that waits for a still screen before it takes a picture ran against 1.0.27 and 1.0.28 on a busy shared host. The client stayed connected in every test.

| Measurement | 1.0.27 | 1.0.28 |
| --- | ---: | ---: |
| Server CPU with no request pending, share of one core | 26–40% | 1–2% |
| First picture after such a break, median of eight in each run | 2–4 ms | 24–46 ms |
| Outdated pictures after a break | 0 of 16 | 0 of 24 |

The first picture takes longer because the server reads the desktop again before answering. The slowest took 77 ms.

A second test repeated the client's waits while the tray icon flashed. Wine cannot report where a tray icon is, so 1.0.28 ran as a test build with that position filled in. The lookup itself still needs a check on Windows.

| Measurement | 1.0.27 | 1.0.28 test build |
| --- | ---: | ---: |
| Median time to confirm 400 ms of stillness | 543 ms | 401 ms |
| Median time to confirm 500 ms of stillness | 963 ms | 501 ms |
| Clicks without effect reported as a change | 6 of 6 | 0 of 6 |
| Changes one second after a click that were missed | 6 of 6 | 0 of 6 |

The third test replayed recorded 1920 × 1080 scenes to the same client over loopback, five times per build. Every final image matched its source outside the pointer. The table shows the median client CPU time and the rectangles received.

| Change | 1.0.27 | 1.0.28 | 1.0.27 rectangles | 1.0.28 rectangles | Size change |
| --- | ---: | ---: | ---: | ---: | ---: |
| Open a dialog | 3.88 ms | 3.43 ms | 18 | 10 | +0.5% |
| Scroll a page | 4.43 ms | 4.19 ms | 23 | 7 | +7.5% |
| Replace a screen of code | 3.73 ms | 3.53 ms | 48 | 11 | +2.5% |
| Load another page | 6.93 ms | 5.72 ms | 47 | 15 | +2.7% |
| Change two windows | 3.62 ms | 2.75 ms | 41 | 6 | +6.2% |

Changes that already fit one rectangle and full refreshes send the same data as before. Total time per change stayed within the variation between runs.

## Parallel ZRLE and Zlib in 1.0.26

Windows x64 builds of the same benchmark, linked to the 1.0.25 and 1.0.26 encoders, ran in alternating order under Wine 5.0.2 on a busy shared host. The table gives the median of three runs per build, each with two warmups and 30 samples per case. Times are in milliseconds and cover encoding only. Run `slate_bench --photo` and `slate_bench --wide` to repeat the test.

| Workload | Viewer | 1.0.25 | 1.0.26 | 1.0.25 first write | 1.0.26 first write | Size change |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Grainy photo, 1920 × 1080 | Tight | 96.0 | 33.0 | 19.88 | 5.23 | +1.0% |
| | ZRLE | 125.4 | 42.9 | 7.50 | 3.80 | +0.5% |
| | Zlib | 171.1 | 53.7 | 9.78 | 3.90 | −0.1% |
| | Canvas | 163.0 | 57.5 | 10.12 | 5.65 | +6.4% |
| Mixed desktop, 3840 × 1200 | Tight | 26.3 | 23.2 | 0.44 | 0.29 | 0.0% |
| | ZRLE | 80.9 | 30.4 | 0.57 | 0.38 | −1.2% |
| | Zlib | 101.6 | 54.1 | 1.32 | 0.63 | −18.2% |
| | Canvas | 34.4 | 24.7 | 1.13 | 0.37 | −8.4% |

Updates of 64 × 64 pixels took under 0.05 ms in both versions. A 512 × 512 canvas refresh inside the random panel rose from 0.5 to 0.8 ms because it now wakes the compression threads for pixels that are sent uncompressed.

A second test sent full refreshes of the mixed desktop over TCP loopback to a Python client. It pooled 56 requests per build and viewer from four alternating runs. The median time from request to complete receipt fell from 82.4 to 30.1 ms for ZRLE and from 105.2 to 55.2 ms for Zlib. Tight went from 30.3 to 23.1 ms and canvas from 39.5 to 38.0 ms, within the variation between runs on this host.

The live app under Wine served a 2560 × 1600 desktop to Tight, ZRLE and Zlib viewers. Every pixel in 12 refreshes matched a Raw capture taken just before or after it. LibVNCClient verified the 3840 × 2160 fixture in all five encodings on Linux.

## RGBX viewer latency in 1.0.23

The same Python canvas client decoded the 1.0.22 and 1.0.23 Windows x64 server libraries under Wine 5.0.2. It used the RGBX negotiation from the wire test above. A local TCP relay paced server traffic in chunks of up to 64 KiB to simulate two LAN speeds. Real links, graphics drivers and CPU loads can produce different timings.

The table gives median milliseconds over four alternating runs per build and speed. Each run used two warmups and 12 measured samples per workload. Full refreshes start when requesting an existing image. Incremental cases start when the test fixture is told to change its image, including the time to generate the change. All times end when the client has applied the update. They exclude screen capture, screenshot settling, PNG encoding and browser rendering.

| Workload | 1.0.22 at 2.5 Gbps | 1.0.23 at 2.5 Gbps | 1.0.22 at 10 Gbps | 1.0.23 at 10 Gbps |
| --- | ---: | ---: | ---: | ---: |
| 2192 × 1464 app screen | 31.2 | 12.2 | 31.2 | 11.5 |
| 3840 × 1200 mixed desktop | 51.2 | 23.4 | 50.9 | 22.5 |
| 128 separate changes | 12.1 | 9.2 | 12.2 | 8.8 |
| Scroll up 73 pixels | 24.5 | 10.9 | 24.9 | 11.4 |
| Scroll down 113 pixels | 25.6 | 10.8 | 27.2 | 10.8 |

The app screen used [the light theme screenshot at 1.0.23](https://github.com/JPITSG/SlateVNC/blob/bcead2dc31d08c87e3668716b59c6300dad5d40b/docs/light.png). The scrolling test shifted an 1849 × 1175 pane inside that image with a translucent pointer. The median upward scroll went from 145,708 to 11,595 bytes. The mixed desktop used the fixture's `wide` pattern. Its median refresh increased from 3.76 to 5.42 MB as the server sent detailed strips uncompressed.

Two other tests used the client's 400 ms quiet interval, once per run. At 2.5 Gbps the median time from connecting to a finished PNG fell from 484 to 439 ms. The client received one initial image instead of two. When two side panels changed ten times at 75 ms intervals, the client combined their many small updates into one bounding box on 1.0.22. That made a stationary central region look busy for 1,183 ms. With adjacent rows merged separately on each side, the same region settled in 400 ms on 1.0.23.

## Capture and Tight delivery in 1.0.22

The 1.0.21 and 1.0.22 capture loops ran in alternating order under Wine 5.0.2 with a single 3840 × 1200 virtual display. The first test measured the time from waking an idle capture thread to publishing the complete GDI snapshot. The second test changed one pixel when that snapshot arrived and simulated a driver that took 90 ms to report DXGI unavailable. It measured the time until the changed pixel reached the next published snapshot at a 60 fps limit.

| Capture interval | Pairs | 1.0.21 median | 1.0.22 median | 1.0.21 p95 | 1.0.22 p95 |
| --- | ---: | ---: | ---: | ---: | ---: |
| First snapshot | 100 | 15.71 ms | 12.57 ms | 22.07 ms | 17.22 ms |
| Change during simulated setup | 30 | 101.39 ms | 16.27 ms | 108.66 ms | 19.97 ms |

These are capture timings only. The simulated delay isolates the effect of running GDI during setup. Actual driver initialization and contention vary by hardware.

For the delivery test, both versions of the server library used the same Windows x64 loopback fixture under Wine. Four runs per build alternated order, with two warmups and 30 measured requests per case in each run. Each entry below measures a Tight request through receipt of the complete update, excluding capture and viewer rendering. The `grid` fixture command creates a 1024 × 512 desktop. Before each incremental request, `patches` changes 128 separate 60 × 60 regions. The forced requests used centered squares of the resulting image and the complete `wide` desktop.

| Tight update | 1.0.21 median | 1.0.22 median | 1.0.21 p95 | 1.0.22 p95 |
| --- | ---: | ---: | ---: | ---: |
| 128 separate changes | 9.53 ms | 3.24 ms | 12.71 ms | 4.36 ms |
| 64 × 64 | 0.04 ms | 0.04 ms | 0.08 ms | 0.07 ms |
| 256 × 256 | 1.21 ms | 0.53 ms | 1.82 ms | 0.66 ms |
| 512 × 512 | 1.76 ms | 1.52 ms | 2.39 ms | 2.17 ms |
| 3840 × 1200 | 4.51 ms | 4.47 ms | 6.61 ms | 5.76 ms |

The median fragmented update grew from 552,086 to 552,091 bytes. The wide refresh grew from 3,890,979 to 3,895,740 bytes. These small size differences come from how rectangles share compression streams. Link speed, CPU load and desktop content affect the results.

## Viewer startup in 1.0.17

The loopback fixture had a static frame ready. After ServerInit, a test viewer sent SetPixelFormat, SetEncodings and a 64 × 64 Tight request in three writes or a single write. It left TCP_NODELAY off to isolate the effect of batching. The probe in this repository enables TCP_NODELAY and already combined the last two messages in 1.0.16.

Each cell gives the median milliseconds from the first setup write to receipt of the first rectangle header over 60 connections after two warmups. The test checked the pixel payload separately. These times exclude authentication, capture and display.

| Server environment | 1.0.16 split | 1.0.16 batched | 1.0.17 split | 1.0.17 batched |
| --- | ---: | ---: | ---: | ---: |
| Linux | 43.603 | 0.041 | 0.033 | 0.035 |
| Windows x64 under Wine 5.0.2 | 43.947 | 0.201 | 43.878 | 0.188 |

With split writes on Linux, all 60 connections exceeded 20 ms before the server requested prompt acknowledgments and none did afterwards. Wine declined the Windows socket option. Repeat the split and batched cases on native Windows to measure the effect there.

## Capture initialization in 1.0.16

A Windows x64 test harness alternated the 1.0.15 and 1.0.16 capture loops in one process under Wine 5.0.2. Each run started with a fresh capture session and one static virtual display. Timing started at the simulated viewer wake-up and ended when the first complete GDI snapshot reached the publisher. It excludes preparation during idle time, authentication, encoding and network transfer.

Each row covers 100 pairs after eight warmup pairs, with the order reversed on alternating runs. All captured pixels matched. Times are in milliseconds.

| Virtual display | 1.0.15 median | 1.0.16 median | 1.0.15 p95 | 1.0.16 p95 |
| --- | ---: | ---: | ---: | ---: |
| 1920 × 1080 | 15.88 | 13.58 | 20.83 | 20.12 |
| 3840 × 1200 | 47.75 | 40.62 | 63.29 | 53.95 |

Separate tests checked pixel placement and black gaps with up to six synthetic GDI sources. Physical display drivers can affect the cost of capture and how much the reads overlap. Use the [latency probe](#measuring-a-running-server) on the target machine to measure delivery to a viewer.

## Startup results for 1.0.14

The two packaged Windows x64 builds ran under Wine 5.0.2 on the same host with one 1920 × 1080 virtual display. GPU capture was enabled and Wine fell back to GDI. A Python client used the probe's RFB 3.8 login and immediate full-color Tight request on TCP loopback. Each connection closed after the first frame, followed by a 250 ms pause. Each version had four runs of 20 measured connections, with two warmups per run. The order alternated between pairs of runs.

All times are in milliseconds from the start of the connection. Each column summarizes 80 connections.

| Milestone | 1.0.13 median | 1.0.14 median | 1.0.13 p95 | 1.0.14 p95 |
| --- | ---: | ---: | ---: | ---: |
| Authentication accepted | 0.72 | 0.47 | 2.44 | 2.85 |
| First framebuffer update byte | 108.98 | 10.50 | 136.27 | 20.86 |
| Complete first frame | 110.49 | 13.75 | 141.77 | 25.28 |

Median authentication was faster, though its 95th percentile increased by 0.41 ms. Most of the time saved came from sending the GDI snapshot before GPU setup finished. These measurements include Wine's driver setup overhead. Results on physical Windows displays and remote links will depend on the driver, desktop content, bandwidth and network round trips.

A separate loopback test used the Windows fixture with the 3840 × 1200 mixed image already captured. Over 200 fresh Tight connections per build, median authentication fell from 0.58 to 0.38 ms and its 95th percentile fell from 1.81 to 0.97 ms. The median first byte arrived in 0.72 ms, down from 2.41 ms. The complete frame took 6.2 ms, down from 6.7 ms.

The Windows app also showed the flashing tray status and closed the connection on **Disconnect all**. LibVNCClient 0.9.15 verified every pixel of the Windows fixture's 131 × 75 and 3840 × 2160 images in all five encodings. Linux tests passed in Release and with AddressSanitizer and UndefinedBehaviorSanitizer.

## Results for 1.0.2

The Windows x64 release was built with MinGW-w64 GCC 16.2. The unit and loopback tests passed on Linux and under Wine 5.0.2. A view-only client connected to the packaged executable on loopback, received GDI pixels and disconnected when **Disconnect all** was clicked. The tray icon alternated between its normal and red states during the connection.

The initial public `dist/` also includes rebuilds from the 1.0.0 and 1.0.1 source tags. All three use a static winpthreads build with relative source paths. Use [the current checksums](../dist/SHA256SUMS) to verify these executables.

## Results for 1.0.1

The Windows x64 release and test binaries were cross-built with MinGW-w64 GCC 16.2. The unit and loopback suites passed under Wine 5.0.2 and on Linux, including a Linux AddressSanitizer and UndefinedBehaviorSanitizer build. The mixed-image test compares every Tight pixel with Raw across stream reuse, compression level changes and transitions between parallel and synchronous updates. It also disconnects during a parallel write. LibVNCClient 0.9.15 verified all five encodings on the small Windows fixture. The app captured a synthetic Wine desktop using GDI, blinked its tray icon during the session and disconnected the viewer on request.

The comparison below used Windows x64 binaries under Wine on the same host, with the same Python client over TCP loopback. Both server libraries were linked to the 1.0.1 test fixture. To reproduce the workload, start the fixture as above and type `wide` before connecting. Run the probe with `--port 15999 --samples 30 --encoding tight`. The synthetic desktop mixes repeated UI elements with a high-detail panel at an offset from tile boundaries. The 512 × 512 request falls inside that panel.

Three runs per build gave 90 measured requests per size. The table shows pooled timings in milliseconds, from request to complete receipt.

| Region | 1.0.0 median | 1.0.1 median | 1.0.0 p95 | 1.0.1 p95 |
| --- | ---: | ---: | ---: | ---: |
| 64 × 64 | 0.40 | 0.29 | 3.56 | 2.02 |
| 512 × 512 | 9.95 | 1.38 | 16.10 | 6.51 |
| 3840 × 1200 | 43.50 | 15.55 | 52.71 | 25.42 |

Median full-refresh size changed from 4,016,935 to 3,890,979 bytes. The one-pixel Raw regression test now sends a 20-byte update including headers, down from 16,400 bytes. Timing and compression depend on the image and CPU load. The fixture bypasses Windows capture and physical network hardware.

## Results for 1.0.0

Release builds were made with MinGW-w64 GCC 16.2 for Windows x64 and GCC 12.4 for Linux. CTest passed on Linux, including an AddressSanitizer and UndefinedBehaviorSanitizer build. Both Windows test executables passed under Wine 5.0.2. The independent clients below connected to the Windows fixture on loopback.

| Client | Observed result |
| --- | --- |
| LibVNCClient 0.9.15 | Matched every RGB pixel using each of Raw, Hextile, Zlib, Tight and ZRLE |
| TigerVNC Viewer 1.7.0 | Negotiated Tight and continuous updates. Matched every RGB pixel at 131 × 75 and after resizing to 90 × 65 |
| vncdotool | Authenticated and captured a 131 × 75 image with the expected sample colors |

The Windows app was exercised on an isolated Wine desktop. Checks included setting the port and password, receiving GDI pixels, observing alternating tray colors, disconnecting the viewer and stopping. A separate sign-in launch test recovered from a temporarily occupied port and authenticated with the stored profile.

## Measuring the encoder

```sh
cmake --build build/test --config Release --target slate_bench
build/test/slate_bench
build/test/slate_bench --wide
build/test/slate_bench --wide --rgb565
build/test/slate_bench --photo
build/test/slate_bench --patches
build/test/slate_bench --motion
build/test/slate_bench --link
```

With a multi-configuration generator, run the executable from the Release subdirectory. The `--link` option measures the [service handoff](#service-handoff). The default run measures repeated encoding of a patterned 1920 × 1080 desktop, a 512 × 512 update and a 64 × 64 update. The **canvas** rows use the RGBX negotiation described above. The optional `--wide` run measures the compressed encodings on the mixed desktop described above, and `--photo` measures them on a smooth 1920 × 1080 image with grain in each channel. The `--patches` run measures 128 separate changes per update. Add `--rgb565` to any encoder run to request 16-bit pixels. This omits the canvas row, which requires RGBX. The benchmark generates each image and finds the changed regions before starting the timer. The output callback counts bytes and records the first write for these tests. Each case has two warmups and 30 measured samples.

Use `slate_bench --motion` to repeat the scrolling and panning workload with Tight and ZRLE. This test times the CopyRect search and encoding together, starting with the changed regions. It reports the mean bytes sent and pixels copied on the viewer for each step on a 1024 × 768 desktop. The sequence matches the fixture commands `down`, `up`, `edit`, `down`, `pan`, `drag`, `down` after `page`. The two later `down` steps are labeled `clear` and `return` to distinguish them from the first. Use `--motion --rgb565` for the same sequence in 16-bit color.

One run of the original 1.0.0 Windows x64 benchmark under Wine gave the following medians. These timings depend on CPU load and image content. They exclude capture, desktop change detection, network, viewer decode and display latency.

| Encoding | Full frame | First write | 64 × 64 region | Mean full-frame bytes |
| --- | ---: | ---: | ---: | ---: |
| Raw | 2.279 ms | 0.137 ms | 0.001 ms | 8,294,608 |
| Hextile | 3.737 ms | 0.220 ms | 0.003 ms | 8,302,768 |
| Zlib | 6.526 ms | 0.829 ms | 0.012 ms | 146,402 |
| Tight | 10.409 ms | 1.563 ms | 0.028 ms | 228,249 |
| ZRLE | 15.302 ms | 1.791 ms | 0.028 ms | 148,198 |

## Remaining native Windows checks

The compatibility runs do not establish native driver behavior, end-to-end latency or support for every viewer. The following checks require Windows 10 and 11 hardware.

1. Verify DXGI on integrated and discrete GPUs. After capture has gone idle, connect to a static desktop and request incremental updates immediately after the first image. Check that the GDI to DXGI switch produces no black flash or repeated full-screen image. Repeat while moving the cursor, then show an actual black screen and verify that it reaches the viewer. Compare with GPU capture off, including a rotated display and mixed-DPI layouts.
2. Share only the outer two of three displays. Confirm black gaps, correct pointer mapping, input restrictions and no capture of the middle monitor. Unplug, reattach and rearrange displays. Check that removing the last selected monitor disconnects all viewers.
3. Exercise local and remote pointer shapes, keyboard layouts, modifier release on disconnect, clipboard direction and secure desktop transitions.
4. Sign out and back in with startup enabled and disabled. Check tray overflow and Explorer restarts. Confirm protected settings survive a reboot and binding respects the selected adapter.
5. For latency measurements, record a local visual response to input and its corresponding viewer frame with a high-speed camera. Report the client, encoding, resolution, refresh rates, link conditions and median and tail delay.
6. With a test password, use the eye after saving and again after restarting. Check a pending replacement, clear it and confirm the saved value returns. Test Tab and Space, the 10-second timeout, switching windows and hiding to the tray. Connect during the preview and verify the first remote image is masked. Confirm the eye cannot reveal the password with a viewer connected.
7. Connect a viewer, then suspend its process so it cannot close the connection. **Disconnect all** and **Stop server** should each finish at once with the window still responding. Repeat with **Exit**. Starting again on the same port may be refused until Windows releases the old connection.
8. Connect a viewer that can stop requesting updates, such as a browser client in a hidden tab, and leave it for a minute with **GPU capture** on. CPU use should drop within a few seconds. Change the desktop and show the viewer again. Its first image must be current. Lock the session during another break and check that the viewer is disconnected.
9. With a viewer connected and the desktop still, the activity header should fall to **≤1 update/s** while the tray icon flashes, both on the taskbar and in the tray overflow. Open the clock or a menu over the icon and check that it reaches the viewer in full.
10. Open the window from the tray, by running the executable again and after a restart, in both themes. It should appear complete, with no blank or white frame. Repeat with **App updates** and **Identify**. Drag a window edge quickly and check that the text fields stay inside their borders and the caret leaves no trace.
11. Turn on **Encryption**, restart Windows and check that the setting and the `pin-sha256` value in **Activity** are unchanged. Connect with TigerVNC Viewer, compare the key and accept it. A second connection should not ask again. Confirm that a viewer without VeNCrypt is refused, then turn encryption off and connect with it. Compare CPU use and Raw refresh times in both states with the latency probe.
