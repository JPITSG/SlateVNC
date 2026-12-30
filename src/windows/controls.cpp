#include "controls.hpp"
#include <dwmapi.h>
#include <objidl.h>
#include <gdiplus.h>
#include <cmath>

namespace slate {
namespace G = Gdiplus;
namespace {
G::Color ink(Color c) {
    return G::Color(GetRValue(c), GetGValue(c), GetBValue(c));
}
void roundBox(G::Graphics& g, float x, float y, float w, float h, float radius, Color c) {
    G::SolidBrush b(ink(c));
    float d = std::min({2 * radius, w, h});
    if (d <= 0) {
        g.FillRectangle(&b, x, y, w, h);
        return;
    }
    G::GraphicsPath path;
    path.AddArc(x, y, d, d, 180, 90);
    path.AddArc(x + w - d, y, d, d, 270, 90);
    path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    path.AddArc(x, y + h - d, d, d, 90, 90);
    path.CloseFigure();
    g.FillPath(&b, &path);
}
} // namespace
int dpiFor(HWND h) {
    using Fn = UINT(WINAPI*)(HWND);
    auto f = reinterpret_cast<Fn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow")));
    if (f) return int(f(h));
    HDC dc = GetDC(h);
    int dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(h, dc);
    return dpi;
}
void reveal(HWND h, int command, const std::function<void()>& paint) {
    // A new window can reach the screen before it handles its first paint
    // request. Keep it off the screen until its contents are drawn.
    BOOL cloaked = !IsWindowVisible(h);
    if (cloaked) DwmSetWindowAttribute(h, DWMWA_CLOAK, &cloaked, sizeof(cloaked));
    ShowWindow(h, command);
    if (!cloaked) return;
    paint();
    cloaked = FALSE;
    DwmSetWindowAttribute(h, DWMWA_CLOAK, &cloaked, sizeof(cloaked));
}
void compose(HWND h, int width, int height, const std::function<void(HDC)>& draw,
             const std::function<void()>& ready) {
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP image = CreateCompatibleBitmap(screen, width, height);
    ReleaseDC(nullptr, screen);
    auto old = SelectObject(dc, image);
    SetBkMode(dc, TRANSPARENT);
    if (old) draw(dc);
    if (ready) ready();
    if (old) {
        // Unlike the paint request's own context, this one covers the controls.
        HDC front = GetDCEx(h, nullptr, DCX_CACHE);
        BitBlt(front, 0, 0, width, height, dc, 0, 0, SRCCOPY);
        ReleaseDC(h, front);
        GdiFlush();
        RedrawWindow(h, nullptr, nullptr, RDW_VALIDATE | RDW_NOERASE | RDW_ALLCHILDREN);
        SelectObject(dc, old);
    } else // Out of memory. Let every control paint itself.
        RedrawWindow(h, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    if (image) DeleteObject(image);
    DeleteDC(dc);
}
Fonts::Fonts() {
    HMODULE mod = GetModuleHandleW(nullptr);
    for (int i = 0; i < 4; ++i) {
        auto res = FindResourceW(mod, MAKEINTRESOURCEW(201 + i), RT_RCDATA);
        DWORD n = 0;
        if (res)
            files[i] = AddFontMemResourceEx(LockResource(LoadResource(mod, res)), SizeofResource(mod, res),
                                            nullptr, &n);
    }
}
Fonts::~Fonts() {
    for (auto h : font)
        if (h) DeleteObject(h);
    for (auto h : files)
        if (h) RemoveFontMemResourceEx(h);
    if (icon) DestroyIcon(icon);
}
void Fonts::reset(int newDpi) {
    dpi = newDpi;
    for (auto h : font)
        if (h) DeleteObject(h);
    auto make = [&](double size, int weight, int face) {
        const wchar_t* names[] = {L"Slate Sans", L"Slate Sans Medium", L"Slate Sans SemiBold", L"Slate Mono"};
        auto name = files[face] ? names[face]
                                : (face == 3   ? L"Consolas"
                                   : face == 2 ? L"Segoe UI Semibold"
                                               : L"Segoe UI");
        return CreateFontW(-int(std::lround(size * dpi / 96)), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, name);
    };
    font[Body] = make(13, 400, 0);
    font[Small] = make(12, 400, 0);
    font[Medium] = make(12.5, 500, 1);
    font[Strong] = make(13.5, 600, 2);
    font[Heading] = make(15, 600, 2);
    font[Mono] = make(12, 400, 3);
    font[Tag] = make(11, 400, 3);
    font[Field] = make(13, 400, 0);
    if (icon) DestroyIcon(icon);
    icon = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101), IMAGE_ICON, px(18), px(18), 0);
}
void Draw::box(Rect r, int radius, Color fill, Color edge) {
    G::Graphics g(dc);
    g.SetSmoothingMode(G::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(G::PixelOffsetModeHalf);
    float x = float(px(r.x)), y = float(px(r.y)), w = float(px(r.right()) - px(r.x)),
          h = float(px(r.bottom()) - px(r.y));
    float rad = float(px(radius));
    if (edge != CLR_INVALID) {
        roundBox(g, x, y, w, h, rad, edge);
        float s = float(std::max(1, px(1)));
        x += s;
        y += s;
        w -= 2 * s;
        h -= 2 * s;
        rad -= s;
    }
    roundBox(g, x, y, w, h, rad, fill);
}
void Draw::line(int x, int y, int w, Color c) {
    RECT r{px(x), px(y), px(x + w), px(y) + std::max(1, px(1))};
    SetDCBrushColor(dc, c);
    FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}
void Draw::rule(int x, int y, int h, Color c) {
    RECT r{px(x), px(y), px(x) + std::max(1, px(1)), px(y + h)};
    SetDCBrushColor(dc, c);
    FillRect(dc, &r, (HBRUSH)GetStockObject(DC_BRUSH));
}
// DrawText could do this too, but how it rounds is not documented.
int Draw::textTop(int top, int bottom) const {
    TEXTMETRICW text{};
    GetTextMetricsW(dc, &text);
    return top + (bottom - top - text.tmHeight) / 2;
}
void Draw::dot(int x, int y, int h, Font f, Color c) {
    const int top = px(y), bottom = px(y + h);
    float middle = float(top + bottom) / 2;
    SelectObject(dc, fonts.font[f]);
    TEXTMETRICW text{};
    GLYPHMETRICS capital{};
    const MAT2 upright{{0, 1}, {0, 0}, {0, 0}, {0, 1}};
    if (GetTextMetricsW(dc, &text) &&
        GetGlyphOutlineW(dc, L'H', GGO_METRICS, &capital, 0, nullptr, &upright) != GDI_ERROR) {
        const int baseline = textTop(top, bottom) + text.tmAscent;
        middle = float(baseline - capital.gmptGlyphOrigin.y) + float(capital.gmBlackBoxY) / 2;
    }
    const float size = float(px(7));
    G::Graphics g(dc);
    g.SetSmoothingMode(G::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(G::PixelOffsetModeHalf);
    G::SolidBrush b(ink(c));
    g.FillEllipse(&b, float(px(x)), middle - size / 2, size, size);
}
void Draw::label(Rect r, const Text& value, Font f, Color c, UINT align) {
    RECT rect{px(r.x), px(r.y), px(r.right()), px(r.bottom())};
    SelectObject(dc, fonts.font[f]);
    SetTextColor(dc, c);
    rect.top = textTop(rect.top, rect.bottom);
    DrawTextW(dc, value.c_str(), int(value.size()), &rect,
              DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX | align);
}
int Draw::width(const Text& value, Font f) {
    SIZE s{};
    SelectObject(dc, fonts.font[f]);
    GetTextExtentPoint32W(dc, value.c_str(), int(value.size()), &s);
    return fonts.dip(s.cx);
}

void Draw::monitor(Rect cell, int number, bool included) {
    Color edge = included ? t.green : t.muted;
    bool stand = cell.h >= 20;
    Rect screen{cell.x + 2, cell.y, cell.w - 4, cell.h - (stand ? 6 : 2)};
    box(screen, 3, included ? t.screenFill : t.base, edge);
    if (stand) {
        int x = screen.x + screen.w / 2, y = screen.bottom();
        int foot = std::min(7, screen.w / 3);
        box({x - 1, y, 2, 4}, 0, edge);
        box({x - foot, y + 3, 2 * foot, 1}, 0, edge);
    }
    label(screen, std::to_wstring(number), Medium, included ? t.screenText : t.subtle, DT_CENTER);
}

void Draw::icon(Icon i, int x, int y, int size, Color c) {
    if (i == None) return;
    G::Graphics g(dc);
    g.SetSmoothingMode(G::SmoothingModeAntiAlias);
    g.TranslateTransform(float(px(x)), float(px(y)));
    float unit = float(px(size)) / 24;
    g.ScaleTransform(unit, unit);
    G::Pen p(ink(c), i >= Close && i <= Restore ? 1.5f : 1.9f);
    p.SetLineCap(G::LineCapRound, G::LineCapRound, G::DashCapRound);
    p.SetLineJoin(G::LineJoinRound);
    auto lines = [&](std::initializer_list<G::Point> pts) { g.DrawLines(&p, pts.begin(), int(pts.size())); };
    auto rect = [&](int a, int b, int w, int h) { g.DrawRectangle(&p, a, b, w, h); };
    auto ellipse = [&](int a, int b, int w) { g.DrawEllipse(&p, a, b, w, w); };
    switch (i) {
    case Download:
        lines({{3, 15}, {3, 20}, {21, 20}, {21, 15}});
        lines({{12, 3}, {12, 15}});
        lines({{7, 10}, {12, 15}, {17, 10}});
        break;
    case Eye:
        g.DrawBezier(&p, 2, 12, 7, 3, 17, 3, 22, 12);
        g.DrawBezier(&p, 2, 12, 7, 21, 17, 21, 22, 12);
        ellipse(9, 9, 6);
        break;
    case Hide:
        lines({{3, 3}, {21, 21}});
        g.DrawBezier(&p, 3, 11, 6, 5, 11, 3, 17, 7);
        g.DrawBezier(&p, 21, 13, 16, 20, 8, 21, 3, 11);
        lines({{17, 7}, {21, 13}});
        ellipse(9, 9, 6);
        break;
    case Monitor:
        rect(2, 4, 20, 13);
        lines({{12, 17}, {12, 21}});
        lines({{8, 21}, {16, 21}});
        break;
    case Number:
        rect(2, 3, 20, 15);
        lines({{8, 22}, {16, 22}});
        lines({{10, 8}, {13, 6}, {13, 14}});
        break;
    case LayoutIcon:
        rect(2, 5, 11, 9);
        rect(16, 3, 6, 11);
        lines({{5, 18}, {19, 18}});
        break;
    case Refresh:
        g.DrawArc(&p, 3, 3, 18, 18, 199, 130);
        g.DrawArc(&p, 3, 3, 18, 18, 18, 130);
        lines({{21, 3}, {21, 9}, {15, 9}});
        lines({{3, 21}, {3, 15}, {9, 15}});
        break;
    case Help:
        ellipse(2, 2, 20);
        g.DrawArc(&p, 9, 6, 6, 6, 190, 255);
        lines({{13, 12}, {12, 13}, {12, 14}});
        ellipse(12, 17, 1);
        break;
    case Info:
        ellipse(2, 2, 20);
        lines({{12, 11}, {12, 16}});
        ellipse(12, 7, 1);
        break;
    case Sun:
        ellipse(7, 7, 10);
        for (int a = 0; a < 8; ++a) {
            g.DrawLine(&p, 12, 1, 12, 3);
            g.TranslateTransform(12, 12);
            g.RotateTransform(45);
            g.TranslateTransform(-12, -12);
        }
        break;
    case Moon:
        g.DrawArc(&p, 3, 3, 18, 18, 12, 246);
        g.DrawBezier(&p, 10, 3, 8, 11, 14, 16, 21, 14);
        break;
    case Check:
        lines({{4, 12}, {10, 18}, {20, 6}});
        break;
    case Chevron:
    case Down:
        lines({{6, 9}, {12, 15}, {18, 9}});
        break;
    case Up:
        lines({{6, 15}, {12, 9}, {18, 15}});
        break;
    case Copy:
        rect(8, 8, 13, 13);
        lines({{5, 16}, {3, 16}, {3, 3}, {16, 3}, {16, 5}});
        break;
    case Trash:
        lines({{3, 6}, {21, 6}});
        lines({{6, 6}, {7, 21}, {17, 21}, {18, 6}});
        lines({{9, 6}, {9, 3}, {15, 3}, {15, 6}});
        lines({{10, 10}, {10, 17}});
        lines({{14, 10}, {14, 17}});
        break;
    case Start:
        lines({{6, 3}, {20, 12}, {6, 21}, {6, 3}});
        break;
    case Stop:
        rect(5, 5, 14, 14);
        break;
    case Close:
        lines({{5, 5}, {19, 19}});
        lines({{5, 19}, {19, 5}});
        break;
    case Minimize:
        lines({{5, 12}, {19, 12}});
        break;
    case Maximize:
        rect(5, 5, 14, 14);
        break;
    case Restore:
        rect(4, 8, 12, 12);
        lines({{8, 5}, {8, 4}, {20, 4}, {20, 16}, {19, 16}});
        break;
    case Network:
        rect(9, 2, 6, 6);
        rect(2, 16, 6, 6);
        rect(16, 16, 6, 6);
        lines({{5, 16}, {5, 12}, {19, 12}, {19, 16}});
        lines({{12, 8}, {12, 12}});
        break;
    case Lock:
        rect(5, 10, 14, 11);
        g.DrawArc(&p, 8, 2, 8, 10, 180, 180);
        lines({{8, 7}, {8, 10}});
        lines({{16, 7}, {16, 10}});
        lines({{12, 14}, {12, 17}});
        break;
    case Unplug:
        lines({{3, 21}, {9, 15}, {6, 12}, {3, 15}, {9, 21}, {12, 18}, {9, 15}});
        lines({{21, 3}, {16, 8}, {13, 5}, {11, 7}, {17, 13}, {19, 11}, {16, 8}});
        break;
    case Speed:
        g.DrawArc(&p, 2, 5, 20, 20, 157, 226);
        lines({{12, 15}, {17, 10}});
        break;
    case Sliders:
        lines({{3, 6}, {8, 6}});
        ellipse(8, 4, 4);
        lines({{12, 6}, {21, 6}});
        lines({{3, 17}, {13, 17}});
        ellipse(13, 15, 4);
        lines({{17, 17}, {21, 17}});
        break;
    case Arrow:
        lines({{5, 5}, {20, 11}, {13, 13}, {11, 20}, {5, 5}});
        lines({{14, 14}, {20, 20}});
        break;
    default:
        break;
    }
}
} // namespace slate
