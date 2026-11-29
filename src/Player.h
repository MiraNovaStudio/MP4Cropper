#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <string>

class VideoPlayer {
public:
    VideoPlayer() = default;
    ~VideoPlayer();

    VideoPlayer(const VideoPlayer&) = delete;
    VideoPlayer& operator=(const VideoPlayer&) = delete;

    bool Initialize(HWND videoHwnd, HWND notifyHwnd);
    void Shutdown();

    bool Open(const std::wstring& path);
    // Drops the open file so another thread can read it, keeping the preview device.
    bool Unload();
    // Call after a loaded-metadata notification. False until duration is known.
    bool RefreshMetadata();

    void Play();
    void Pause();
    void SetMuted(bool muted);
    void Seek(double seconds);
    bool Present();
    // Draws a saving meter into the preview. The preview window is a flip-model
    // swap chain, so ordinary window painting stays invisible after the first frame.
    void ShowExportProgress(int percent);
    void Resize(int width, int height);
    void RequestFrame();

    bool IsReady() const { return engineReady_; }
    bool IsOpen() const { return open_; }
    bool HasAudio() const { return hasAudio_; }
    double Duration() const { return duration_; }
    double CurrentTime() const;
    const std::wstring& LastError() const { return lastError_; }
    std::wstring ConsumeError();

    // Posted as LPARAM of WM_PLAYER_NOTIFY. Stale events carry an older value.
    int Generation() const { return generation_; }

private:
    struct Notify;
    bool CreateDevice();
    bool CreateEngine();
    bool CreateSwapChain();
    void ReleaseEngine();
    void ClearPreview();

    HWND videoHwnd_ = nullptr;
    HWND notifyHwnd_ = nullptr;
    int width_ = 0;
    int height_ = 0;
    int generation_ = 0;
    bool engineReady_ = false;
    bool open_ = false;
    bool hasAudio_ = false;
    bool dirty_ = false;
    double duration_ = 0;
    std::wstring lastError_;

    // Held as opaque pointers in the header so the window code doesn't include Media Foundation.
    struct Impl;
    Impl* impl_ = nullptr;
};
