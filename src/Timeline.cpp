#include "Timeline.h"

#include "UiTheme.h"
#include "Util.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

#include <windowsx.h>
#include <objidl.h>
#include <gdiplus.h>

namespace {

Gdiplus::Color FromColor(COLORREF color, BYTE alpha = 255) {
    return Gdiplus::Color(alpha, GetRValue(color), GetGValue(color), GetBValue(color));
}

void AddRoundRect(Gdiplus::GraphicsPath& path, const Gdiplus::RectF& rect, float radius) {
    const float limit = std::min(rect.Width, rect.Height) / 2.f;
    if (radius > limit) {
        radius = limit;
    }
    if (radius < 1.f) {
        path.AddRectangle(rect);
        path.CloseFigure();
        return;
    }
    const float diameter = radius * 2.f;
    path.AddArc(rect.X, rect.Y, diameter, diameter, 180.f, 90.f);
    path.AddArc(rect.GetRight() - diameter, rect.Y, diameter, diameter, 270.f, 90.f);
    path.AddArc(rect.GetRight() - diameter, rect.GetBottom() - diameter, diameter, diameter, 0.f, 90.f);
    path.AddArc(rect.X, rect.GetBottom() - diameter, diameter, diameter, 90.f, 90.f);
    path.CloseFigure();
}

void DrawCropIcon(Gdiplus::Graphics& g, const Gdiplus::RectF& r, const Gdiplus::Color& color) {
    Gdiplus::Pen pen(color, std::max(1.4f, r.Width * 0.1f));
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    const float x = r.X;
    const float y = r.Y;
    const float s = r.Width;
    const float a = s * 0.08f;
    const float b = s * 0.42f;
    const float c = s * 0.58f;
    const float d = s * 0.92f;
    g.DrawLine(&pen, x + a, y + b, x + a, y + a);
    g.DrawLine(&pen, x + a, y + a, x + b, y + a);
    g.DrawLine(&pen, x + c, y + a, x + d, y + a);
    g.DrawLine(&pen, x + d, y + a, x + d, y + b);
    g.DrawLine(&pen, x + d, y + c, x + d, y + d);
    g.DrawLine(&pen, x + d, y + d, x + c, y + d);
    g.DrawLine(&pen, x + b, y + d, x + a, y + d);
    g.DrawLine(&pen, x + a, y + d, x + a, y + c);
}

}  // namespace

Timeline::~Timeline() {
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

bool Timeline::Create(HWND parent) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = Timeline::WndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"VideoCropperTimeline";
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.style = CS_DBLCLKS;
        if (RegisterClassW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return false;
        }
        registered = true;
    }

    hwnd_ = CreateWindowExW(0, L"VideoCropperTimeline", L"", WS_CHILD | WS_VISIBLE, 0, 0, 100, 40, parent,
                            nullptr, GetModuleHandleW(nullptr), this);
    return hwnd_ != nullptr;
}

void Timeline::SetState(const TimelineState& state) {
    const auto close = [](double a, double b) { return std::fabs(a - b) < 0.005; };
    if (close(state_.duration, state.duration) && close(state_.current, state.current) &&
        close(state_.cropStart, state.cropStart) && close(state_.cropEnd, state.cropEnd)) {
        return;
    }
    state_ = state;
    if (hwnd_ != nullptr) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void Timeline::SetEnabled(bool enabled) {
    if (enabled_ == enabled) {
        return;
    }
    enabled_ = enabled;
    if (!enabled_) {
        FinishDrag();
    }
    if (hwnd_ != nullptr) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

LRESULT CALLBACK Timeline::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    Timeline* self = reinterpret_cast<Timeline*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<Timeline*>(create->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self != nullptr) {
            self->hwnd_ = hwnd;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    if (self == nullptr) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    return self->Handle(msg, wParam, lParam);
}

int Timeline::Scale(int px) const {
    const int dpi = hwnd_ != nullptr ? static_cast<int>(GetDpiForWindow(hwnd_)) : 96;
    return MulDiv(px, dpi, 96);
}

RECT Timeline::Client() const {
    RECT rc{};
    if (hwnd_ != nullptr) {
        GetClientRect(hwnd_, &rc);
    }
    return rc;
}

int Timeline::XAt(double time) const {
    const RECT rc = Client();
    const int handle = Scale(14);
    const int left = Scale(2) + handle / 2;
    const int right = (rc.right - rc.left) - Scale(2) - handle / 2;
    if (right <= left || !(state_.duration > 0)) {
        return left;
    }
    const double t = std::clamp(time, 0.0, state_.duration);
    return left + static_cast<int>((t / state_.duration) * static_cast<double>(right - left));
}

double Timeline::TimeAt(int x) const {
    const RECT rc = Client();
    const int handle = Scale(14);
    const int left = Scale(2) + handle / 2;
    const int right = (rc.right - rc.left) - Scale(2) - handle / 2;
    if (right <= left || !(state_.duration > 0)) {
        return 0;
    }
    const double frac = std::clamp(static_cast<double>(x - left) / static_cast<double>(right - left), 0.0, 1.0);
    return frac * state_.duration;
}

void Timeline::ApplyDrag(int x) {
    if (!(state_.duration > 0)) {
        return;
    }
    const double minKeep = state_.duration < 0.25 ? state_.duration : 0.1;
    const double time = TimeAt(x);
    if (drag_ == Drag::Start) {
        state_.cropStart = std::clamp(time, 0.0, std::max(0.0, state_.cropEnd - minKeep));
        state_.current = state_.cropStart;
    } else if (drag_ == Drag::End) {
        state_.cropEnd = std::clamp(time, std::min(state_.duration, state_.cropStart + minKeep), state_.duration);
        state_.current = state_.cropEnd;
    } else if (drag_ == Drag::Seek) {
        state_.current = std::clamp(time, 0.0, state_.duration);
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
    if (onChanged) {
        onChanged(drag_ == Drag::Seek ? TimelineChange::Seek : TimelineChange::Crop);
    }
}

void Timeline::FinishDrag() {
    if (drag_ != Drag::None && hwnd_ != nullptr) {
        ReleaseCapture();
    }
    drag_ = Drag::None;
}

LRESULT Timeline::Handle(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd_, &ps);
        Paint(hdc);
        EndPaint(hwnd_, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        if (!enabled_ || !(state_.duration > 0)) {
            return 0;
        }
        const int x = GET_X_LPARAM(lParam);
        const int startX = XAt(state_.cropStart);
        const int endX = XAt(state_.cropEnd);
        const int slop = Scale(14);
        const int distStart = std::abs(x - startX);
        const int distEnd = std::abs(x - endX);
        if (distStart <= slop && distStart <= distEnd) {
            drag_ = Drag::Start;
        } else if (distEnd <= slop) {
            drag_ = Drag::End;
        } else {
            drag_ = Drag::Seek;
        }
        SetCapture(hwnd_);
        ApplyDrag(x);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (drag_ != Drag::None) {
            ApplyDrag(GET_X_LPARAM(lParam));
        }
        return 0;
    case WM_LBUTTONUP:
        FinishDrag();
        return 0;
    case WM_CAPTURECHANGED:
        drag_ = Drag::None;
        return 0;
    case WM_SETCURSOR: {
        if (!enabled_ || !(state_.duration > 0)) {
            break;
        }
        POINT pt{};
        GetCursorPos(&pt);
        ScreenToClient(hwnd_, &pt);
        const int slop = Scale(14);
        const bool onHandle = std::abs(pt.x - XAt(state_.cropStart)) <= slop ||
                              std::abs(pt.x - XAt(state_.cropEnd)) <= slop;
        SetCursor(LoadCursorW(nullptr, onHandle ? IDC_SIZEWE : IDC_HAND));
        return TRUE;
    }
    case WM_NCDESTROY:
        hwnd_ = nullptr;
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void Timeline::Paint(HDC hdc) {
    const RECT rc = Client();
    const int width = std::max(1L, rc.right - rc.left);
    const int height = std::max(1L, rc.bottom - rc.top);

    Gdiplus::Bitmap buffer(width, height, PixelFormat32bppPARGB);
    Gdiplus::Graphics g(&buffer);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
    g.Clear(FromColor(Theme::Window));

    Gdiplus::FontFamily family(L"Segoe UI");
    const Gdiplus::FontFamily* face =
        family.IsAvailable() ? &family : Gdiplus::FontFamily::GenericSansSerif();
    const float hintSize = static_cast<float>(Scale(13));
    const float labelSize = static_cast<float>(Scale(13));
    Gdiplus::Font hintFont(face, hintSize, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::Font labelFont(face, labelSize, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::SolidBrush mutedBrush(FromColor(Theme::Muted));

    const int pad = Scale(2);
    const int handle = Scale(14);
    const float barLeft = static_cast<float>(pad);
    const float barRight = static_cast<float>(width - pad);
    const float barTop = static_cast<float>(Scale(34));
    const float barHeight = static_cast<float>(Scale(26));
    const float radius = barHeight / 2.f;
    Gdiplus::RectF bar(barLeft, barTop, std::max(1.f, barRight - barLeft), barHeight);

    const float iconSize = static_cast<float>(Scale(15));
    DrawCropIcon(g, Gdiplus::RectF(bar.X, static_cast<float>(Scale(6)), iconSize, iconSize), FromColor(Theme::Muted));
    const std::wstring hint =
        L"Drag the left handle to crop the beginning and the right handle to crop the end. Click the bar to preview.";
    Gdiplus::RectF hintRect(bar.X + iconSize + static_cast<float>(Scale(8)), static_cast<float>(Scale(2)),
                            std::max(1.f, bar.Width - iconSize - static_cast<float>(Scale(8))),
                            static_cast<float>(Scale(22)));
    Gdiplus::StringFormat hintFormat;
    hintFormat.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    hintFormat.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    hintFormat.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    g.DrawString(hint.c_str(), -1, &hintFont, hintRect, &hintFormat, &mutedBrush);

    Gdiplus::GraphicsPath barPath;
    AddRoundRect(barPath, bar, radius);
    Gdiplus::SolidBrush cropBrush(FromColor(enabled_ ? Theme::Crop : RGB(42, 44, 56)));
    g.FillPath(&cropBrush, &barPath);

    if (enabled_ && state_.duration > 0 && bar.Width > 1.f) {
        const float startX = static_cast<float>(XAt(state_.cropStart));
        const float endX = static_cast<float>(XAt(state_.cropEnd));
        Gdiplus::RectF keep(startX, barTop, std::max(1.f, endX - startX), barHeight);
        g.SetClip(&barPath);
        if (keep.Width >= 2.f) {
            Gdiplus::LinearGradientBrush keepBrush(keep, FromColor(Theme::Keep), FromColor(Theme::KeepEnd),
                                                   Gdiplus::LinearGradientModeHorizontal);
            g.FillRectangle(&keepBrush, keep);
        } else {
            Gdiplus::SolidBrush keepBrush(FromColor(Theme::Keep));
            g.FillRectangle(&keepBrush, keep);
        }
        g.ResetClip();

        const auto drawHandle = [&](float center) {
            const float w = static_cast<float>(handle);
            Gdiplus::RectF grip(center - w / 2.f, barTop, w, barHeight);
            Gdiplus::GraphicsPath gripPath;
            AddRoundRect(gripPath, grip, w / 2.f);
            Gdiplus::SolidBrush handleBrush(FromColor(Theme::Handle));
            g.FillPath(&handleBrush, &gripPath);
        };
        drawHandle(startX);
        if (std::fabs(endX - startX) > 1.f) {
            drawHandle(endX);
        }

        const float playX = static_cast<float>(XAt(state_.current));
        const float stem = std::max(2.f, static_cast<float>(Scale(2)));
        Gdiplus::SolidBrush playBrush(FromColor(Theme::Playhead));
        g.FillRectangle(&playBrush, playX - stem / 2.f, barTop, stem, barHeight);
        const float dot = static_cast<float>(Scale(16));
        Gdiplus::SolidBrush shadow(Gdiplus::Color(70, 0, 0, 0));
        g.FillEllipse(&shadow, playX - dot / 2.f, barTop + (barHeight - dot) / 2.f + 1.f, dot, dot);
        g.FillEllipse(&playBrush, playX - dot / 2.f, barTop + (barHeight - dot) / 2.f, dot, dot);
    }

    std::wstring left = L"Cropped from start: " + FormatTime(state_.cropStart);
    std::wstring right = L"Cropped from end: " + FormatTime(std::max(0.0, state_.duration - state_.cropEnd));
    std::wstring middle = L"Now: " + FormatTime(state_.current) + L"      Kept: " +
                          FormatTime(std::max(0.0, state_.cropEnd - state_.cropStart));
    if (!enabled_) {
        left = L"Cropped from start: 0:00.00";
        middle = L"Now: 0:00.00      Kept: 0:00.00";
        right = L"Cropped from end: 0:00.00";
    }

    const float labelTop = barTop + barHeight + static_cast<float>(Scale(8));
    const float labelH = static_cast<float>(Scale(20));
    const float labelW = (bar.Width) / 3.f;
    Gdiplus::SolidBrush labelBrush(FromColor(Theme::Label));
    Gdiplus::StringFormat leftFormat;
    leftFormat.SetAlignment(Gdiplus::StringAlignmentNear);
    leftFormat.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    leftFormat.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    Gdiplus::StringFormat centerFormat;
    centerFormat.SetAlignment(Gdiplus::StringAlignmentCenter);
    centerFormat.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    centerFormat.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    Gdiplus::StringFormat rightFormat;
    rightFormat.SetAlignment(Gdiplus::StringAlignmentFar);
    rightFormat.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    rightFormat.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);

    g.DrawString(left.c_str(), -1, &labelFont, Gdiplus::RectF(bar.X, labelTop, labelW, labelH), &leftFormat,
                 &labelBrush);
    g.DrawString(middle.c_str(), -1, &labelFont,
                 Gdiplus::RectF(bar.X + labelW, labelTop, labelW, labelH), &centerFormat, &labelBrush);
    g.DrawString(right.c_str(), -1, &labelFont,
                 Gdiplus::RectF(bar.X + labelW * 2.f, labelTop, labelW, labelH), &rightFormat, &labelBrush);

    Gdiplus::Graphics screen(hdc);
    screen.DrawImage(&buffer, 0, 0);
}
