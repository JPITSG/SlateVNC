# Validation

## Automated tests

Install Python 3 and PyCryptodome in the environment CMake will discover. The Python harness implements an independent client on loopback. It uses a fixed synthetic password and desktop. No real user settings, monitor data or clipboard are read by the fixture.

```sh
python -m pip install pycryptodome
cmake -S . -B build/test -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build/test --config Release --parallel
ctest --test-dir build/test -C Release --output-on-failure
```

Check that CTest runs both **unit** and **wire**. A Windows build runs the native Winsock and Windows random-number paths. Linux builds the same server and encoders with POSIX sockets. It does not build the Windows GUI.

- Unit tests cover a VNC challenge test vector, monitor identity, duplicates, disconnection, negative origins, black gaps, damage and snapshot isolation, cursor blending and invalid formats.
- Wire tests exercise 3.3, 3.7 and 3.8, good and bad passwords, rejection of unauthenticated access, throttling, all five encodings, repeated compressed streams, endian conversion, indexed color, regions and cursor updates. They also cover input, clipboard, view-only restrictions, malformed messages, resize, exclusive and shared connections, suspension, continuous updates, fences, two 4K updates and a stalled reader.
- The optional UI fixture is built separately with `-DSLATE_UI_TEST=ON`. It shows three invented monitors, never starts a listener and accepts `--dark`. The two screenshots in this folder were taken using that build under Wine at 200% scale.

## Independent clients

To check a local installation of LibVNCClient on Linux, first build the test targets above. Run `build/test/slate_fixture 15999` and leave its standard input open. The fixture binds only to loopback. Run the following in a second shell.

```sh
cc tests/libvncclient.c $(pkg-config --cflags --libs libvncclient) -o build/clientcheck
for encoding in raw hextile tight zrle zlib
do
  build/clientcheck 15999 "$encoding" || exit 1
done
```

The client verifies every pixel. Alternatively, open the fixture using a viewer at `127.0.0.1::15999` with the test-only string `Test123!`. Type `change`, `cursor`, `resize` or `large` in the fixture terminal to modify the synthetic screen. Use `quit` to exit.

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
```

With a multi-configuration generator, run the executable from the Release subdirectory. This measures repeated encoding of a patterned 1920 × 1080 desktop and a 64 × 64 update. The output callback counts bytes and records the first write. Each case has two warmups and 30 measured samples.

One run of the Windows x64 benchmark under Wine gave the following medians. These timings depend on CPU load and image content. They exclude capture, desktop change detection, network, viewer decode and display latency.

| Encoding | Full frame | First write | 64 × 64 region | Mean full-frame bytes |
| --- | ---: | ---: | ---: | ---: |
| Raw | 2.279 ms | 0.137 ms | 0.001 ms | 8,294,608 |
| Hextile | 3.737 ms | 0.220 ms | 0.003 ms | 8,302,768 |
| Zlib | 6.526 ms | 0.829 ms | 0.012 ms | 146,402 |
| Tight | 10.409 ms | 1.563 ms | 0.028 ms | 228,249 |
| ZRLE | 15.302 ms | 1.791 ms | 0.028 ms | 148,198 |

## Remaining native Windows checks

The compatibility runs do not establish native driver behavior, end-to-end latency or support for every viewer. The following checks require Windows 10 and 11 hardware.

1. Verify DXGI on integrated and discrete GPUs. Compare the same motion and text with GPU capture off, including a rotated display and mixed-DPI layouts.
2. Share only the outer two of three displays. Confirm black gaps, correct pointer mapping, input restrictions and no capture of the middle monitor. Unplug, reattach and rearrange displays. Check that removing the last selected monitor disconnects all viewers.
3. Exercise local and remote pointer shapes, keyboard layouts, modifier release on disconnect, clipboard direction and secure desktop transitions.
4. Sign out and back in with startup enabled and disabled. Check tray overflow and Explorer restarts. Confirm protected settings survive a reboot and binding respects the selected adapter.
5. For latency measurements, record a local visual response to input and its corresponding viewer frame with a high-speed camera. Report the client, encoding, resolution, refresh rates, link conditions and median and tail delay.
