#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <string>

struct ExportRequest {
    std::wstring inputPath;
    std::wstring outputPath;
    double startSeconds = 0;
    double endSeconds = 0;
    bool stripAudio = false;
    std::atomic<bool>* cancel = nullptr;
    HWND progressHwnd = nullptr;
};

struct ExportResult {
    bool ok = false;
    bool cancelled = false;
    std::wstring message;
};

ExportResult ExportMp4(const ExportRequest& request);

struct ProbeInfo {
    bool ok = false;
    double duration = 0;
    bool hasAudio = false;
    std::wstring message;
};

ProbeInfo ProbeMp4(const std::wstring& path);
ExportResult WriteTestClip(const std::wstring& path, double seconds);
