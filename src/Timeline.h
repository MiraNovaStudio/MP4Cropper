#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <functional>

struct TimelineState {
    double duration = 0;
    double current = 0;
    double cropStart = 0;
    double cropEnd = 0;
};

enum class TimelineChange {
    Seek,
    Crop,
};

class Timeline {
public:
    Timeline() = default;
    ~Timeline();

    Timeline(const Timeline&) = delete;
    Timeline& operator=(const Timeline&) = delete;

    bool Create(HWND parent);
    HWND Hwnd() const { return hwnd_; }

    void SetState(const TimelineState& state);
    const TimelineState& State() const { return state_; }
    void SetEnabled(bool enabled);
    bool IsDragging() const { return drag_ != Drag::None; }

    std::function<void(TimelineChange)> onChanged;

private:
    enum class Drag { None, Start, End, Seek };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT Handle(UINT msg, WPARAM wParam, LPARAM lParam);
    void Paint(HDC hdc);
    RECT Client() const;
    int Scale(int px) const;
    double TimeAt(int x) const;
    int XAt(double time) const;
    void ApplyDrag(int x);
    void FinishDrag();

    HWND hwnd_ = nullptr;
    TimelineState state_;
    bool enabled_ = false;
    Drag drag_ = Drag::None;
};
