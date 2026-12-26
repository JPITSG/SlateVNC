#include "platform.hpp"
#include "cadence.hpp"
#include "duplication.hpp"
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <mmsystem.h>
#include <chrono>
#include <future>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace slate {
using Microsoft::WRL::ComPtr;
using namespace std::chrono_literals;
namespace {
using Clock = std::chrono::steady_clock;
// Let a new configuration interrupt a delay even without a high-resolution timer.
void waitFor(HANDLE cancel, std::chrono::milliseconds delay) {
    if (!cancel || WaitForSingleObject(cancel, DWORD(delay.count())) == WAIT_FAILED)
        std::this_thread::sleep_for(delay);
}

struct CaptureTimer {
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_MODIFY_STATE | SYNCHRONIZE);
    bool period = !timer && timeBeginPeriod(1) == TIMERR_NOERROR;
    ~CaptureTimer() {
        if (timer) CloseHandle(timer);
        if (period) timeEndPeriod(1);
    }
    // Return true only if a viewer's input interrupted the wait.
    bool waitUntil(Clock::time_point deadline, HANDLE cancel, HANDLE input = nullptr) {
        using Tick = std::chrono::duration<LONGLONG, std::ratio<1, 10000000>>;
        auto remaining = std::chrono::ceil<Tick>(deadline - Clock::now());
        if (remaining <= Tick::zero()) return false;
        HANDLE handles[]{timer, cancel, input};
        DWORD count = !cancel ? 0 : input ? 2 : 1;
        if (timer) {
            LARGE_INTEGER due{};
            due.QuadPart = -remaining.count();
            if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
                auto result = WaitForMultipleObjects(count + 1, handles, FALSE, INFINITE);
                if (result != WAIT_FAILED) return result == WAIT_OBJECT_0 + 2;
            }
            CloseHandle(timer);
            timer = nullptr;
            period = timeBeginPeriod(1) == TIMERR_NOERROR;
        }
        const auto delay = std::chrono::ceil<std::chrono::milliseconds>(remaining);
        if (count) {
            auto result = WaitForMultipleObjects(count, handles + 1, FALSE, DWORD(delay.count()));
            if (result != WAIT_FAILED) return result == WAIT_OBJECT_0 + 1;
        }
        std::this_thread::sleep_for(delay);
        return false;
    }
};

struct Bitmap {
    HDC dc{};
    HBITMAP image{};
    HGDIOBJ old{};
    Pixel* pixels{};
    bool allocate(int w, int h) {
        BITMAPINFO info{};
        auto& b = info.bmiHeader;
        b.biSize = sizeof(b);
        b.biWidth = w;
        b.biHeight = -h;
        b.biPlanes = 1;
        b.biBitCount = 32;
        b.biCompression = BI_RGB;
        image =
            CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels), nullptr, 0);
        return image != nullptr;
    }
    bool create(HDC compatible, int w, int h) {
        dc = CreateCompatibleDC(compatible);
        if (!dc || (!image && !allocate(w, h))) return false;
        old = SelectObject(dc, image);
        return old != nullptr;
    }
    ~Bitmap() {
        if (old) SelectObject(dc, old);
        if (image) DeleteObject(image);
        if (dc) DeleteDC(dc);
    }
};

struct Source {
    const Display& display;
    Rect target;
    Source(const Display& d, const Layout& l) : display(d), target(l.local(d.bounds)) {}
};
struct Gdi final : Source {
    HDC dc{};
    Bitmap surface;
    bool valid = false;
    using Source::Source;
    ~Gdi() {
        if (dc) DeleteDC(dc);
    }
    bool open() {
        dc = CreateDCW(display.device.c_str(), display.device.c_str(), nullptr, nullptr);
        return dc && GetDeviceCaps(dc, HORZRES) == target.w && GetDeviceCaps(dc, VERTRES) == target.h &&
               surface.create(dc, target.w, target.h);
    }
    void prepare() {
        bool copied = BitBlt(surface.dc, 0, 0, target.w, target.h, dc, 0, 0, SRCCOPY | CAPTUREBLT);
        valid = GdiFlush() && copied;
    }
    bool grab(Composer& out) {
        if (!valid) return false;
        out.blit(target, surface.pixels, target.w * 4);
        return true;
    }
};
// A single factory gives stable adapter indices for this layout. Outputs
// on the same adapter can reuse its device and immediate context.
struct Adapters {
    ComPtr<IDXGIFactory1> factory;
    std::map<UINT, ComPtr<ID3D11Device>> devices;
};
struct Duplication final : Source {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> duplicator;
    ComPtr<ID3D11Texture2D> staging;
    std::vector<Rect> regions;
    std::vector<RECT> dirty;
    std::vector<DXGI_OUTDUPL_MOVE_RECT> moves;
    bool acquired = false, valid = false, ready = false, overlay = true;
    using Source::Source;
    ~Duplication() {
        if (acquired) duplicator->ReleaseFrame();
    }

    bool open(Adapters& adapters) {
        auto& factory = adapters.factory;
        if (!factory && FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) return false;
        for (UINT ai = 0;; ++ai) {
            ComPtr<IDXGIAdapter1> adapter;
            if (FAILED(factory->EnumAdapters1(ai, adapter.GetAddressOf()))) return false;
            for (UINT oi = 0;; ++oi) {
                ComPtr<IDXGIOutput> output;
                if (FAILED(adapter->EnumOutputs(oi, output.GetAddressOf()))) break;
                DXGI_OUTPUT_DESC d{};
                if (FAILED(output->GetDesc(&d)) || !d.AttachedToDesktop || display.device != d.DeviceName)
                    continue;
                auto r = d.DesktopCoordinates;
                if (d.Rotation != DXGI_MODE_ROTATION_IDENTITY || r.left != display.bounds.x ||
                    r.top != display.bounds.y || r.right - r.left != target.w || r.bottom - r.top != target.h)
                    return false;
                ComPtr<IDXGIOutput1> output1;
                if (FAILED(output.As(&output1))) return false;
                auto& cached = adapters.devices[ai];
                if (!cached &&
                    FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                                             D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                             cached.GetAddressOf(), nullptr, nullptr)))
                    return false;
                device = cached;
                device->GetImmediateContext(context.GetAddressOf());
                return SUCCEEDED(output1->DuplicateOutput(device.Get(), duplicator.GetAddressOf()));
            }
        }
    }

    bool damage(UINT bytes) {
        UINT used = 0;
        moves.resize(bytes / sizeof(DXGI_OUTDUPL_MOVE_RECT) + 1);
        if (FAILED(duplicator->GetFrameMoveRects(bytes, moves.data(), &used))) return false;
        auto add = [&](RECT r) {
            Rect area = intersect({int(r.left), int(r.top), int(r.right - r.left), int(r.bottom - r.top)},
                                  {0, 0, target.w, target.h});
            if (!area.empty()) regions.push_back(area);
        };
        // The acquired texture already contains the result of every move.
        for (UINT i = 0; i < used / sizeof(DXGI_OUTDUPL_MOVE_RECT); ++i)
            add(moves[i].DestinationRect);
        dirty.resize(bytes / sizeof(RECT) + 1);
        if (FAILED(duplicator->GetFrameDirtyRects(bytes, dirty.data(), &used))) return false;
        for (UINT i = 0; i < used / sizeof(RECT); ++i)
            add(dirty[i]);
        return !regions.empty() && regions.size() <= 192;
    }

    void prepare(UINT timeout) { valid = queueCopies(timeout); }
    bool queueCopies(UINT timeout) {
        regions.clear();
        if (acquired) {
            acquired = false;
            if (FAILED(duplicator->ReleaseFrame())) return false;
        }
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource> resource;
        HRESULT hr = duplicator->AcquireNextFrame(timeout, &info, resource.GetAddressOf());
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) return true;
        if (FAILED(hr)) return false;
        acquired = true;
        if (info.LastMouseUpdateTime.QuadPart) overlay = info.PointerPosition.Visible != 0;
        auto copy = desktopCopy(ready, info.LastPresentTime.QuadPart, info.TotalMetadataBufferSize);
        if (copy == DesktopCopy::Skip) return true;
        ComPtr<ID3D11Texture2D> texture;
        if (FAILED(resource.As(&texture))) return false;
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        if (int(desc.Width) != target.w || int(desc.Height) != target.h ||
            desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM)
            return false;
        if (!staging) {
            desc.Usage = D3D11_USAGE_STAGING;
            desc.BindFlags = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            desc.MiscFlags = 0;
            if (FAILED(device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf()))) return false;
        }
        if (copy == DesktopCopy::Full || !damage(info.TotalMetadataBufferSize))
            regions = {{0, 0, target.w, target.h}};
        for (auto r : regions) {
            D3D11_BOX box{UINT(r.x), UINT(r.y), 0, UINT(r.right()), UINT(r.bottom()), 1};
            context->CopySubresourceRegion(staging.Get(), 0, r.x, r.y, 0, texture.Get(), 0, &box);
        }
        return true;
    }
    bool grab(Composer& out) {
        if (!valid) return false;
        if (regions.empty()) return true;
        D3D11_MAPPED_SUBRESOURCE map{};
        if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map))) return false;
        for (auto r : regions) {
            auto src = static_cast<Byte*>(map.pData) + r.y * map.RowPitch + r.x * 4;
            out.blit({target.x + r.x, target.y + r.y, r.w, r.h}, src, int(map.RowPitch));
        }
        context->Unmap(staging.Get(), 0);
        ready = true;
        return true;
    }
};

// Retain the GDI surface until this output supplies a complete DXGI frame.
// Each display makes the transition independently, including mixed setups.
struct Output {
    const Display& display;
    std::unique_ptr<Gdi> gdi;
    std::unique_ptr<Duplication> gpu;
    bool accelerated() const { return gpu && gpu->ready; }
    void prime(const Layout& l) {
        gdi = std::make_unique<Gdi>(display, l);
        auto& surface = gdi->surface;
        if (surface.allocate(display.bounds.w, display.bounds.h))
            std::fill_n(surface.pixels, display.bounds.w * display.bounds.h, 0u);
    }
    void openGdi(const Layout& l) {
        if (!gdi) gdi = std::make_unique<Gdi>(display, l);
        if (!gdi->open()) gdi.reset();
    }
};

// Windows shows each thread only the desktop it is attached to.
std::unique_ptr<InputDesktop> attach(bool follow) {
    return follow ? std::make_unique<InputDesktop>() : nullptr;
}

// Read two GDI displays at a time during startup. Each has its own DC
// and bitmap. Flush before handing them over and join before composition.
void startupRead(std::vector<Output>& outputs, bool follow) {
    auto read = [&](size_t i, size_t step) {
        for (; i < outputs.size(); i += step)
            if (outputs[i].gdi) outputs[i].gdi->prepare();
    };
    std::jthread helper;
    if (outputs.size() > 1 && GdiFlush()) {
        try {
            helper = std::jthread([&] {
                const auto desktop = attach(follow);
                read(1, 2);
            });
        } catch (const std::system_error&) {
            // A single thread can still capture all displays.
        }
    }
    read(0, helper.joinable() ? 2 : 1);
}

struct Pointer {
    HCURSOR cached{};
    std::shared_ptr<CursorShape> shape;
    void read(HCURSOR cursor) {
        ICONINFO ii{};
        if (!GetIconInfo(cursor, &ii)) return;
        BITMAP bits{};
        GetObjectW(ii.hbmColor ? ii.hbmColor : ii.hbmMask, sizeof(bits), &bits);
        int w = bits.bmWidth, h = bits.bmHeight / (ii.hbmColor ? 1 : 2);
        if (ii.hbmColor) DeleteObject(ii.hbmColor);
        if (ii.hbmMask) DeleteObject(ii.hbmMask);
        if (w <= 0 || h <= 0 || w > 256 || h > 256) return;
        // Render over black and white to recover transparency for color and mask cursors.
        Bitmap black, white;
        if (!black.create(nullptr, w, h) || !white.create(nullptr, w, h)) return;
        std::fill_n(black.pixels, w * h, 0u);
        std::fill_n(white.pixels, w * h, 0xffffffu);
        if (!DrawIconEx(black.dc, 0, 0, cursor, w, h, 0, nullptr, DI_NORMAL) ||
            !DrawIconEx(white.dc, 0, 0, cursor, w, h, 0, nullptr, DI_NORMAL))
            return;
        GdiFlush();
        auto s = std::make_shared<CursorShape>();
        s->w = w;
        s->h = h;
        s->hotX = int(ii.xHotspot);
        s->hotY = int(ii.yHotspot);
        for (int i = 0; i < w * h; ++i) {
            Pixel k = black.pixels[i], v = white.pixels[i];
            unsigned a = std::min(255u, 255u + (k & 255) - (v & 255));
            Pixel p = a << 24;
            if (a)
                for (int b : {0, 8, 16})
                    p |= std::min(255u, ((k >> b) & 255) * 255 / a) << b;
            s->pixels.push_back(p);
        }
        cached = cursor;
        shape = std::move(s);
    }
    Cursor get(const Layout& l, const std::vector<Output>& outputs) {
        CURSORINFO ci{};
        ci.cbSize = sizeof(ci);
        if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING)) return {};
        int x = ci.ptScreenPos.x, y = ci.ptScreenPos.y;
        for (auto& output : outputs)
            if (output.display.bounds.contains(x, y) && (!output.accelerated() || output.gpu->overlay)) {
                if (cached != ci.hCursor) {
                    shape.reset();
                    read(ci.hCursor);
                }
                return {x - l.bounds.x, y - l.bounds.y, shape};
            }
        return {};
    }
};
} // namespace
Capture::~Capture() {
    worker.request_stop();
    if (worker.joinable()) worker.join();
}
void Capture::wake() {
    std::lock_guard lock(idle);
    arrival.notify_all();
}
void Capture::afterInput() {
    // The input thread may hold the server lock. Never wait for capture here.
    if (listening.exchange(false)) SetEvent(inputEvent.value);
}
void Capture::ignore(Rect desktop) {
    std::lock_guard lock(idle);
    quiet = desktop;
}
void Capture::pause() {
    worker.request_stop();
    server.layout({}, ++epoch, true);
}
void Capture::configure(const Layout& l, bool hardware, int fps, bool hold) {
    worker.request_stop();
    server.layout(l, ++epoch, follow);
    if (worker.joinable()) worker.join();
    accelerated = -1;
    // Keep the listener and negotiated geometry available during a local
    // password preview, but never start a pixel source until it is hidden.
    if (!hold && server.running() && l.valid()) {
        worker = std::jthread([this, l, hardware, fps, id = epoch](std::stop_token stop) {
            try {
                loop(stop, l, id, hardware, fps);
            } catch (...) {
                events.log("Capture unavailable. Restart the server to retry.");
                server.disconnect();
            }
        });
    }
}
void Capture::loop(std::stop_token stop, Layout l, std::uint64_t id, bool hardware, int fps) {
    // Stop can arrive in the middle of a frame interval or while
    // waiting to retry on a new desktop.
    Handle cancel(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    std::stop_callback interrupt(stop, [&] {
        if (cancel) SetEvent(cancel.value);
    });
    Selection ids;
    for (auto& d : l.displays)
        ids.insert(d.id);
    const auto desktop = attach(follow);
    // Without the service, only the desktop of an unlocked session is visible.
    auto interactive = [&] { return desktop ? desktop->current() : personal(inputDesktop()); };
    auto current = [&] {
        return !stop.stop_requested() && interactive() &&
               l.sameSources(selectDisplays(displays(DisplayQuery::Capture), ids));
    };
    while (!stop.stop_requested()) {
        // Fault in fresh, empty destination pages while waiting. Bound idle
        // storage to 32 MiB and never retain an image from a prior session.
        int budget = 32 * 1024 * 1024 / sizeof(Pixel);
        std::vector<Output> outputs;
        for (auto& d : l.displays) {
            outputs.push_back({d, {}, {}});
            int pixels = d.bounds.w * d.bounds.h;
            if (pixels <= budget && !stop.stop_requested() && !server.viewers()) {
                outputs.back().prime(l);
                budget -= pixels;
            }
        }
        if (stop.stop_requested()) return;
        Composer canvas(l, id, server.viewers() ? 0 : budget * sizeof(Pixel));
        {
            std::unique_lock lock(idle);
            if (!arrival.wait(lock, stop, [&] { return server.viewers() > 0; })) return;
        }
        if (!current()) {
            if (stop.stop_requested()) return;
            if (!follow) server.disconnect();
            waitFor(cancel.value, 50ms);
            continue;
        }
        CaptureTimer timer;
        Pointer pointer;
        for (auto& output : outputs)
            output.openGdi(l);
        Cadence cadence(fps, Clock::now());
        std::optional<Clock::time_point> retry;
        bool lateInput = false;
        UINT acquireWait = 0;
        Clock::time_point gpuDeadline{};
        using Sources = std::vector<std::unique_ptr<Duplication>>;
        std::future<Sources> starting;
        bool failed = false, first = true, validate = true, ready = true, paused = false;
        while (!stop.stop_requested() && server.viewers()) {
            const auto begin = Clock::now();
            if (!interactive()) {
                failed = true;
                break;
            }
            // A connected viewer can stop asking for updates, for instance while
            // it is hidden. Read nothing from the desktop until one asks again,
            // but keep watching for the lock screen. Any DXGI frame stays held,
            // so Windows collects later changes without copying them.
            if (paused && !server.waiting()) {
                std::unique_lock lock(idle);
                arrival.wait_for(lock, stop, 250ms, [&] { return server.waiting(); });
                continue;
            }
            if (paused) {
                validate = true;
                // Give Windows time to hand over what it collected.
                acquireWait = 20;
            }
            // Keep GDI live during device creation. Only a missing display
            // needs to wait for setup. get() transfers exclusive ownership
            // of the devices and contexts before any acquisition or copy.
            if (starting.valid() && (!ready || starting.wait_for(0ms) != std::future_status::timeout)) {
                auto sources = starting.get();
                if (!current()) {
                    failed = true;
                    break;
                }
                for (size_t i = 0; i < outputs.size(); ++i)
                    outputs[i].gpu = std::move(sources[i]);
                gpuDeadline = Clock::now() + 800ms;
                validate = true;
            }
            bool startup = first || starting.valid();
            if (startup) startupRead(outputs, follow);
            // Issue all GPU copies before the first blocking staging map.
            for (auto& output : outputs)
                if (output.gpu) output.gpu->prepare(acquireWait);
            if (acquireWait) cadence = Cadence(fps, Clock::now());
            ready = true;
            int gpu = 0;
            for (auto& output : outputs) {
                auto& dxgi = output.gpu;
                if (dxgi) {
                    bool switching = !dxgi->ready;
                    if (!dxgi->grab(canvas) || (!dxgi->ready && Clock::now() >= gpuDeadline)) {
                        dxgi.reset();
                        // A device name can be reused after a topology change.
                        if (!current()) {
                            failed = true;
                            break;
                        }
                        if (!output.gdi) output.openGdi(l);
                        validate = true;
                    } else if (dxgi->ready) {
                        if (switching) {
                            output.gdi.reset();
                            validate = true;
                        }
                        ++gpu;
                        continue;
                    }
                }
                if (!startup && output.gdi) output.gdi->prepare();
                if (!output.gdi || !output.gdi->grab(canvas)) {
                    output.gdi.reset();
                    ready = false;
                    // If GDI is unavailable, wait for DXGI as before. Never
                    // publish an incomplete desktop.
                    if (!dxgi && !(startup && hardware)) {
                        failed = true;
                        break;
                    }
                }
            }
            if (failed || stop.stop_requested()) break;
            if ((validate || startup) && !current()) {
                failed = true;
                break;
            }
            validate = false;
            accelerated = gpu;
            bool idleGpu = gpu == int(outputs.size());
            bool published = false;
            if (ready) {
                {
                    std::lock_guard lock(idle);
                    canvas.ignore(l.local(quiet));
                }
                auto f = canvas.publish(pointer.get(l, outputs));
                if (f) {
                    idleGpu = false;
                    published = true;
                    server.publish(std::move(f));
                }
                if (paused) server.resume();
                paused = false;
            }
            // The initializer owns its sources until completion. The future
            // joins before this session's layout can go out of scope.
            if (first && hardware) {
                starting = std::async([this, &l, stop] {
                    const auto desktop = attach(follow);
                    Sources sources(l.displays.size());
                    Adapters adapters;
                    for (size_t i = 0; i < sources.size(); ++i) {
                        if (stop.stop_requested() || !server.viewers()) break;
                        auto src = std::make_unique<Duplication>(l.displays[i], l);
                        if (src->open(adapters)) sources[i] = std::move(src);
                    }
                    return sources;
                });
            }
            first = false;
            // Let DXGI finish taking over from GDI before pausing.
            if (ready && !starting.valid() &&
                std::none_of(outputs.begin(), outputs.end(),
                             [](const Output& output) { return output.gpu && !output.gpu->ready; }) &&
                server.pause(2s)) {
                paused = true;
                retry.reset();
                lateInput = false;
                acquireWait = 0;
                continue;
            }
            // After a quiet poll, one DXGI output can wake on the next
            // presentation. Never let a quiet display delay another one.
            acquireWait = idleGpu && outputs.size() == 1 ? UINT(Cadence::idleInterval.count()) : 0;
            if (acquireWait) continue;
            // Keep the original deadline if the program hasn't repainted yet.
            auto regular = std::exchange(retry, std::nullopt);
            if (regular && !published) {
                cadence = Cadence(fps, *regular);
                timer.waitUntil(*regular, cancel.value);
                continue;
            }
            auto now = Clock::now();
            const auto cost = now - begin;
            const auto deadline = cadence.next(now, idleGpu);
            // A quiet GDI read leaves room for an early check. Keep a
            // late input pending through a missed early check, but only
            // follow it up once and only if the regular read is quiet too.
            const bool followUp = std::exchange(lateInput, false);
            auto early = cadence.midpoint(now, cost);
            const bool listen = !regular && !published && !gpu && ready && !startup && cancel && inputEvent &&
                                early < deadline;
            if (!listen || !followUp) {
                if (listen) listening = true;
                const bool input =
                    timer.waitUntil(deadline, cancel.value, listen ? inputEvent.value : nullptr);
                if (listen) listening = false;
                if (!input || stop.stop_requested()) continue;
                const auto stamp = Clock::now();
                early = cadence.afterInput(stamp, cost);
                lateInput = cadence.mayMissPaint(stamp);
            }
            if (early < deadline) {
                retry = deadline;
                cadence = Cadence(fps, early);
            }
            timer.waitUntil(early, cancel.value);
        }
        if (failed && follow)
            waitFor(cancel.value, 100ms); // Keep the viewers for the next desktop.
        else if (failed && !stop.stop_requested()) {
            events.log("Desktop unavailable or locked. Viewers disconnected.");
            server.disconnect();
        }
        accelerated = -1;
        if (!stop.stop_requested()) server.publish(nullptr);
    }
}
} // namespace slate
