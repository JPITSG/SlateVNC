#pragma once
#include "platform.hpp"
#include <functional>

namespace slate {
using Color = COLORREF;
struct Theme {
    Color base, panel, line, edge, text, subtle, muted, hover, button, onButton, green, amber, red, focus;
    Color screenFill, screenText;
};
constexpr Theme light{RGB(255, 255, 255), RGB(248, 248, 250), RGB(229, 229, 232), RGB(214, 214, 219),
                      RGB(12, 12, 15),    RGB(82, 82, 91),    RGB(120, 120, 130), RGB(242, 242, 245),
                      RGB(24, 24, 27),    RGB(255, 255, 255), RGB(22, 163, 74),   RGB(180, 83, 9),
                      RGB(210, 38, 38),   RGB(79, 70, 229),   RGB(228, 247, 235), RGB(17, 103, 55)};
constexpr Theme dark{RGB(12, 12, 14),    RGB(18, 18, 21),    RGB(38, 38, 43),    RGB(54, 54, 61),
                     RGB(247, 247, 248), RGB(179, 179, 188), RGB(133, 133, 145), RGB(30, 30, 35),
                     RGB(244, 244, 245), RGB(12, 12, 15),    RGB(74, 222, 128),  RGB(251, 191, 36),
                     RGB(248, 113, 113), RGB(148, 155, 255), RGB(19, 52, 36),    RGB(134, 239, 172)};
enum Icon {
    None,
    Monitor,
    Number,
    LayoutIcon,
    Refresh,
    Help,
    Sun,
    Moon,
    Check,
    Chevron,
    Up,
    Down,
    Copy,
    Trash,
    Start,
    Stop,
    Close,
    Minimize,
    Maximize,
    Restore,
    Network,
    Lock,
    Unplug,
    Speed,
    Info,
    Sliders,
    Arrow,
    Eye,
    Hide,
    Download
};
enum Font { Body, Small, Medium, Strong, Heading, Mono, Tag, Field, FontCount };
int dpiFor(HWND window);
// Shows a hidden window with its first image already painted by "paint".
void reveal(HWND window, int command, const std::function<void()>& paint);
// Draws a window together with its controls and copies the result to the
// screen in one step, so none of them is ever seen blank or out of place.
// "ready" runs just before the copy and can resize the window to match.
void compose(HWND window, int width, int height, const std::function<void(HDC)>& draw,
             const std::function<void()>& ready = {});
struct Fonts {
    HFONT font[FontCount]{};
    HANDLE files[4]{};
    HICON icon{};
    int dpi = 96;
    Fonts();
    ~Fonts();
    void reset(int);
    int px(int logical) const { return MulDiv(logical, dpi, 96); }
    int dip(int physical) const { return MulDiv(physical, 96, dpi); }
};
struct Draw {
    HDC dc;
    Fonts& fonts;
    const Theme& t;
    int px(int logical) const { return fonts.px(logical); }
    void box(Rect r, int radius, Color fill, Color edge = CLR_INVALID);
    void line(int x, int y, int w, Color);
    void rule(int x, int y, int h, Color);
    // Belongs to a label in the same row. The dot is centered on its capitals.
    void dot(int x, int y, int h, Font, Color);
    void icon(Icon i, int x, int y, int size, Color);
    void monitor(Rect, int number, bool included);
    void label(Rect r, const Text&, Font, Color, UINT align = DT_LEFT);
    int width(const Text&, Font);

  private:
    // The top of a line of text in the middle of this row, in pixels. Uses the selected font.
    int textTop(int top, int bottom) const;
};
} // namespace slate
