#include "service.hpp"

namespace slate::service {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr wchar_t windowClass[] = L"SlateVNC.Desktop";
// What the service wants to share.
struct Choice {
    Selection selected;
    int fps = 60;
    bool acceleration = true, viewOnly = true;
    bool hold = false; // The app shows a password at the moment.
    bool operator==(const Choice&) const = default;
};

// Shares the desktop that receives input in one Windows session. That can be a
// person's own, or the secure one where Windows asks people to sign in.
struct Desktop final : Events {
    Pipe& control;
    Pipe channel;
    ServerLink server{channel, *this};
    Input input;
    Handle refresh{CreateEventW(nullptr, FALSE, FALSE, nullptr)}; // Coalesce changes until show() runs.
    Capture capture{server, *this, true};
    std::atomic<bool> ending{};
    std::atomic<unsigned> generation{}; // Counts the desktops shown so far.
    std::atomic<bool> locked{};         // Even while the person's own desktop receives input.
    std::mutex guard;
    Choice choice;
    Rect quiet;
    // Only for the thread that receives input for this PC.
    std::unique_ptr<InputDesktop> attached;
    unsigned seen{};

    Desktop(Pipe& service, Handle pipe, Handle network) : control(service), channel(std::move(pipe)) {
        channel.shareWith(std::move(network));
    }
    // Input counts only while viewers see the desktop that would receive it.
    bool reachable() {
        if (!attached || seen != generation) {
            seen = generation;
            attached.reset();
            attached = std::make_unique<InputDesktop>();
        }
        return attached->current();
    }
    bool interactive() {
        std::lock_guard lock(guard);
        return !choice.viewOnly;
    }
    void refreshView() {
        if (refresh) SetEvent(refresh.value);
    }
    void connected() override {
        capture.wake();
        refreshView();
    }
    void disconnected() override {
        capture.wake();
        refreshView();
    }
    void wanted() override { capture.wake(); }
    void key(ClientId id, bool down, std::uint32_t symbol) override {
        if (!interactive() || !reachable()) return;
        if (down && input.attention(id, symbol))
            control.send(Message(FromDesktop::Attention));
        else {
            input.key(id, down, symbol, attached->secure() || locked);
            if (down) capture.afterInput();
        }
    }
    bool pointer(ClientId id, Byte buttons, int x, int y, const Display& target) override {
        if (!interactive() || !reachable() || !input.pointer(id, buttons, x, y, target)) return false;
        capture.afterInput();
        return true;
    }
    void release(ClientId id) override {
        InputDesktop desktop;
        input.release(id);
    }
    // Capture reports only what it cannot recover from. The service starts over.
    void log(std::string) override { finish(); }
    void finish() {
        ending = true;
        refreshView();
        channel.close();
        control.close();
    }

    // Moves the pointer and puts it back. Windows takes that for somebody at
    // the PC and turns on the displays or leaves them on.
    static void stir() {
        for (int step : {1, -1}) {
            INPUT move{};
            move.type = INPUT_MOUSE;
            move.mi.dx = step;
            move.mi.dwFlags = MOUSEEVENTF_MOVE;
            SendInput(1, &move, sizeof(move));
            if (step == 1) std::this_thread::sleep_for(40ms);
        }
    }
    static LRESULT CALLBACK window(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_DISPLAYCHANGE || msg == WM_DEVICECHANGE)
            if (auto changed = reinterpret_cast<bool*>(GetWindowLongPtrW(h, GWLP_USERDATA))) *changed = true;
        return DefWindowProcW(h, msg, wp, lp);
    }
    // Shares one desktop until another receives input. Windows ties windows and
    // screen access to a thread's desktop, so each gets a new thread.
    void show() {
        InputDesktop desktop;
        if (!desktop.current()) return;
        // Lift the keys and buttons that viewers still hold from the last one.
        input.clear();
        ++generation;
        bool changed = false;
        HWND h = CreateWindowExW(0, windowClass, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                                 GetModuleHandleW(nullptr), nullptr);
        SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&changed));
        Choice current;
        std::optional<View> reported;
        View view;
        bool applied = false;
        Clock::time_point rescan{}, nextStir{};
        while (!ending) {
            // Viewer and setting changes wake this thread alongside Windows
            // messages. Keep polling for switches of the input desktop.
            if (rescan != Clock::time_point{})
                MsgWaitForMultipleObjects(refresh ? 1 : 0, &refresh.value, FALSE, server.viewers() ? 50 : 200,
                                          QS_ALLINPUT);
            if (ending || !desktop.current()) break;
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
                DispatchMessageW(&msg);
            if (changed) {
                // Share nothing until Windows has settled on the new layout.
                changed = applied = false;
                capture.pause();
                input.clear();
                rescan = Clock::now() + 220ms;
            }
            const bool viewers = server.viewers() != 0, guarded = desktop.secure() || locked;
            // With nobody at the PC, Windows soon turns off its displays, and
            // some disappear until they are on again. Viewers need them.
            if (!viewers || !(guarded || (applied && !view.available)))
                nextStir = {};
            else if (Clock::now() >= nextStir) {
                stir();
                nextStir = Clock::now() + 25s;
            }
            Choice next;
            {
                std::lock_guard lock(guard);
                next = choice;
                capture.ignore(viewers && !guarded ? quiet : Rect{});
            }
            if (Clock::now() >= rescan) {
                auto found = displays();
                applied = applied && view.displays == found;
                view.displays = std::move(found);
                locked = sessionLocked();
                rescan = Clock::now() + 3s;
            } else if (!applied)
                continue;
            if (!applied || next != current) {
                auto layout = selectDisplays(view.displays, next.selected);
                view.available = layout.valid();
                capture.configure(layout, next.acceleration, next.fps, next.hold);
                input.clear();
                applied = true;
                current = std::move(next);
            }
            view.accelerated = capture.accelerated;
            if (reported != view) {
                Message m(FromDesktop::View);
                put(m, view);
                control.send(m);
                reported = view;
            }
        }
        capture.pause();
        DestroyWindow(h);
    }
    void run() {
        WNDCLASSW cls{};
        cls.lpfnWndProc = window;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = windowClass;
        RegisterClassW(&cls);
        std::thread viewers([this] {
            server.run();
            attached.reset();
            finish();
        });
        std::thread desktops([this] {
            while (!ending) {
                std::thread([this] {
                    try {
                        show();
                    } catch (const std::exception&) {
                        finish();
                    }
                }).join();
                if (!ending) std::this_thread::sleep_for(20ms); // Windows may still be switching.
            }
            std::thread([this] {
                InputDesktop desktop;
                input.clear();
            }).join();
        });
        receive();
        finish();
        viewers.join();
        desktops.join();
    }
    void receive() {
        Bytes message;
        while (control.receive(message)) {
            Reader m(message);
            if (ToDesktop(m.u8()) == ToDesktop::Show) update(m);
        }
    }
    void update(Reader& m) {
        Choice next;
        for (unsigned n = m.u16(); n--;)
            next.selected.insert(m.wide());
        next.fps = m.u8();
        next.acceleration = m.flag();
        next.viewOnly = m.flag();
        next.hold = m.flag();
        const Rect area = m.area();
        {
            std::lock_guard lock(guard);
            choice = std::move(next);
            quiet = area;
        }
        refreshView();
    }
};
} // namespace

int runDesktop(const Text& name) {
    Pipe control(connectPipe(name));
    Bytes first, second;
    if (!control.receive(first) || !control.receive(second)) return ERROR_BROKEN_PIPE;
    Reader connect(first), show(second);
    if (ToDesktop(connect.u8()) != ToDesktop::Connect || ToDesktop(show.u8()) != ToDesktop::Show)
        return ERROR_INVALID_DATA;
    auto handle = [&] { return Handle(reinterpret_cast<HANDLE>(std::uintptr_t(connect.u64()))); };
    auto pipe = handle(), network = handle();
    Desktop desktop(control, std::move(pipe), std::move(network));
    desktop.update(show);
    desktop.run();
    return 0;
}
} // namespace slate::service
