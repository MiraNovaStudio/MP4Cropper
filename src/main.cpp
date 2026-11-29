#include "Util.h"

#include "Exporter.h"
#include "resource.h"
#include "Messages.h"
#include "Player.h"
#include "Timeline.h"
#include "UiTheme.h"
#include "Version.h"

#include <dwmapi.h>
#include <mfapi.h>
#include <mfmediaengine.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <windowsx.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <string>

#include <gdiplus.h>

using Microsoft::WRL::ComPtr;

namespace {

constexpr int IDC_OPEN = 1001;
constexpr int IDC_PLAY = 1002;
constexpr int IDC_SAVE = 1003;
constexpr int IDC_STRIP = 1004;
constexpr int IDC_EXIT = 1005;
constexpr int IDC_ABOUT = 1006;
constexpr UINT_PTR kFrameTimer = 1;

struct App {
    HINSTANCE instance = nullptr;
    HWND hwnd = nullptr;
    HWND video = nullptr;
    HWND openButton = nullptr;
    HWND playButton = nullptr;
    HWND saveButton = nullptr;
    HWND stripButton = nullptr;
    HWND exitButton = nullptr;
    HWND status = nullptr;
    HWND noAudioLabel = nullptr;
    HWND aboutLink = nullptr;
    HWND hotButton = nullptr;
    HFONT font = nullptr;
    HBRUSH background = nullptr;
    HBRUSH black = nullptr;

    Timeline timeline;
    VideoPlayer player;

    std::wstring path;
    double duration = 0;
    double current = 0;
    double cropStart = 0;
    double cropEnd = 0;
    bool mediaReady = false;
    bool playing = false;
    bool hasAudio = false;
    bool frameShown = false;
    bool restoring = false;
    bool pendingSeek = false;
    bool errorShown = false;
    bool exporting = false;
    int exportProgress = 0;
    bool closeAfterExport = false;
    bool stripAudio = false;
    std::atomic<bool> cancelExport{false};
    HANDLE exportThread = nullptr;
};

int Scale(HWND hwnd, int px) {
    const int dpi = hwnd != nullptr ? static_cast<int>(GetDpiForWindow(hwnd)) : 96;
    return MulDiv(px, dpi, 96);
}

void SetStatus(App* app, const std::wstring& text) {
    if (app->status != nullptr) {
        SetWindowTextW(app->status, text.c_str());
    }
}

void PushTimeline(App* app) {
    if (app->timeline.IsDragging()) {
        return;
    }
    TimelineState state;
    state.duration = app->duration;
    state.current = app->current;
    state.cropStart = app->cropStart;
    state.cropEnd = app->cropEnd;
    app->timeline.SetState(state);
}

void UpdateChrome(App* app) {
    const bool ready = app->mediaReady && !app->exporting;
    EnableWindow(app->openButton, app->exporting ? FALSE : TRUE);
    EnableWindow(app->saveButton, ready ? TRUE : FALSE);
    EnableWindow(app->stripButton, ready ? TRUE : FALSE);
    EnableWindow(app->exitButton, TRUE);
    EnableWindow(app->playButton, (app->mediaReady || app->exporting) ? TRUE : FALSE);
    if (app->exporting) {
        SetWindowTextW(app->playButton, L"Cancel");
    } else {
        SetWindowTextW(app->playButton, app->playing ? L"Pause" : L"Play");
    }
    app->timeline.SetEnabled(ready);
    const HWND buttons[] = {app->openButton, app->playButton, app->saveButton, app->stripButton, app->exitButton};
    for (HWND button : buttons) {
        if (button != nullptr) {
            InvalidateRect(button, nullptr, FALSE);
        }
    }
}

void ApplyFont(App* app) {
    if (app->font != nullptr) {
        DeleteObject(app->font);
    }
    app->font = CreateFontW(-Scale(app->hwnd, 14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                            L"Segoe UI");
    const HWND controls[] = {app->openButton, app->playButton, app->saveButton, app->stripButton, app->exitButton,
                             app->status, app->noAudioLabel, app->aboutLink};
    for (HWND control : controls) {
        if (control != nullptr) {
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(app->font), TRUE);
        }
    }
}

void Layout(App* app) {
    RECT client{};
    GetClientRect(app->hwnd, &client);
    const int pad = Scale(app->hwnd, 18);
    const int gap = Scale(app->hwnd, 12);
    const int toolbarH = Scale(app->hwnd, 68);
    const int buttonH = Scale(app->hwnd, 36);
    const int buttonY = (toolbarH - buttonH) / 2;
    const int openW = Scale(app->hwnd, 148);
    const int playW = Scale(app->hwnd, 104);
    const int saveW = Scale(app->hwnd, 140);
    const int stripW = Scale(app->hwnd, 156);
    const int exitW = Scale(app->hwnd, 100);
    const int statusH = Scale(app->hwnd, 26);
    const int timelineH = Scale(app->hwnd, 108);
    const int frame = Scale(app->hwnd, 3);

    const int groupW = playW + saveW + stripW + exitW + gap * 3;
    int groupX = (client.right - groupW) / 2;
    const int openRight = pad + openW + gap;
    if (groupX < openRight) {
        groupX = openRight;
    }

    MoveWindow(app->openButton, pad, buttonY, openW, buttonH, TRUE);
    MoveWindow(app->playButton, groupX, buttonY, playW, buttonH, TRUE);
    MoveWindow(app->saveButton, groupX + playW + gap, buttonY, saveW, buttonH, TRUE);
    MoveWindow(app->stripButton, groupX + playW + gap + saveW + gap, buttonY, stripW, buttonH, TRUE);
    MoveWindow(app->exitButton, groupX + playW + gap + saveW + gap + stripW + gap, buttonY, exitW, buttonH, TRUE);

    const int bottomPad = Scale(app->hwnd, 12);
    int statusTop = client.bottom - bottomPad - statusH;
    int timelineTop = statusTop - Scale(app->hwnd, 4) - timelineH;
    int videoTop = toolbarH + frame + Scale(app->hwnd, 6);
    if (timelineTop < videoTop + Scale(app->hwnd, 80)) {
        timelineTop = videoTop + Scale(app->hwnd, 80);
        statusTop = timelineTop + timelineH + Scale(app->hwnd, 4);
    }
    const int videoH = std::max(1, timelineTop - Scale(app->hwnd, 12) - videoTop);
    MoveWindow(app->video, pad, videoTop, std::max(1L, client.right - pad * 2), videoH, TRUE);
    MoveWindow(app->timeline.Hwnd(), pad, timelineTop, std::max(1L, client.right - pad * 2), timelineH, TRUE);

    const int right = client.right - pad;
    const int aboutW = Scale(app->hwnd, 100);
    const bool showNoAudio = app->noAudioLabel != nullptr && IsWindowVisible(app->noAudioLabel);
    const int indicatorW = showNoAudio ? Scale(app->hwnd, 118) : 0;
    const int aboutX = right - aboutW;
    const int indicatorGap = Scale(app->hwnd, 18);
    const int indicatorX = aboutX - indicatorGap - indicatorW;
    int statusW = (showNoAudio ? indicatorX : aboutX) - gap - pad;
    if (statusW < Scale(app->hwnd, 40)) {
        statusW = Scale(app->hwnd, 40);
    }
    MoveWindow(app->status, pad, statusTop, statusW, statusH, TRUE);
    MoveWindow(app->noAudioLabel, indicatorX, statusTop, std::max(indicatorW, 1), statusH, TRUE);
    MoveWindow(app->aboutLink, aboutX, statusTop, aboutW, statusH, TRUE);
}

double MinKeep(const App* app) {
    if (!(app->duration > 0)) {
        return 0;
    }
    return app->duration < 0.25 ? app->duration : 0.1;
}

void RememberCropFromTimeline(App* app) {
    const TimelineState& state = app->timeline.State();
    app->cropStart = state.cropStart;
    app->cropEnd = state.cropEnd;
    app->current = state.current;
}

void TogglePlay(App* app) {
    if (app->exporting) {
        app->cancelExport.store(true);
        SetStatus(app, L"Cancelling...");
        return;
    }
    if (!app->mediaReady || !app->player.IsOpen()) {
        return;
    }
    if (app->playing) {
        app->player.Pause();
        app->playing = false;
        app->current = app->player.CurrentTime();
    } else {
        if (app->current < app->cropStart || app->current >= app->cropEnd - 0.02) {
            app->current = app->cropStart;
            app->pendingSeek = true;
            app->player.Seek(app->current);
        }
        app->player.Play();
        app->playing = true;
    }
    UpdateChrome(app);
    PushTimeline(app);
}

void Nudge(App* app, double delta) {
    if (!app->mediaReady || app->exporting || !app->player.IsOpen()) {
        return;
    }
    if (app->playing) {
        app->player.Pause();
        app->playing = false;
        UpdateChrome(app);
    }
    app->current = std::clamp(app->current + delta, 0.0, app->duration);
    app->pendingSeek = true;
    app->player.Seek(app->current);
    PushTimeline(app);
}

void SetCropEdge(App* app, bool startEdge) {
    if (!app->mediaReady || app->exporting) {
        return;
    }
    const double minKeep = MinKeep(app);
    if (startEdge) {
        app->cropStart = std::clamp(app->current, 0.0, std::max(0.0, app->cropEnd - minKeep));
    } else {
        app->cropEnd = std::clamp(app->current, std::min(app->duration, app->cropStart + minKeep), app->duration);
    }
    PushTimeline(app);
}

bool HandleKey(App* app, const MSG& msg) {
    if (msg.message != WM_KEYDOWN && msg.message != WM_SYSKEYDOWN) {
        return false;
    }
    if (app->hwnd == nullptr || (msg.hwnd != app->hwnd && !IsChild(app->hwnd, msg.hwnd))) {
        return false;
    }
    const bool repeat = (msg.lParam & (1L << 30)) != 0;
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    switch (msg.wParam) {
    case VK_SPACE:
        if (!repeat) {
            TogglePlay(app);
        }
        return true;
    case VK_LEFT:
        Nudge(app, shift ? -1.0 : -0.25);
        return true;
    case VK_RIGHT:
        Nudge(app, shift ? 1.0 : 0.25);
        return true;
    case VK_OEM_4:
        if (!repeat) {
            SetCropEdge(app, true);
        }
        return true;
    case VK_OEM_6:
        if (!repeat) {
            SetCropEdge(app, false);
        }
        return true;
    default:
        return false;
    }
}

void UpdateAudioIndicator(App* app);

void OnMetadata(App* app) {
    if (!app->player.RefreshMetadata()) {
        return;
    }
    app->duration = app->player.Duration();
    app->hasAudio = app->player.HasAudio();
    if (!app->mediaReady) {
        app->mediaReady = true;
        app->errorShown = false;
        if (app->restoring) {
            app->cropStart = std::clamp(app->cropStart, 0.0, app->duration);
            app->cropEnd = std::clamp(app->cropEnd, 0.0, app->duration);
            if (app->cropEnd < app->cropStart + 0.05) {
                app->cropEnd = app->duration;
            }
            app->current = std::clamp(app->current, 0.0, app->duration);
            app->restoring = false;
        } else {
            app->cropStart = 0;
            app->cropEnd = app->duration;
            app->current = 0;
            SetStatus(app, L"Drag the left handle to crop the beginning, or the right handle to crop the end.");
        }
        app->pendingSeek = true;
        UpdateChrome(app);
    }
    app->player.SetMuted(app->stripAudio || !app->hasAudio);
    UpdateAudioIndicator(app);
    if (app->cropEnd > app->duration) {
        app->cropEnd = app->duration;
    }
    if (app->cropStart > app->cropEnd) {
        app->cropStart = 0;
    }
    if (app->pendingSeek && app->player.IsOpen()) {
        app->player.Seek(app->current);
    }
    PushTimeline(app);
    if (app->player.Present()) {
        app->frameShown = true;
    }
}

void OpenPath(App* app, const std::wstring& path) {
    if (app->exporting) {
        return;
    }
    if (!IsVideoPath(path)) {
        MessageBoxW(app->hwnd, L"Open an MP4 or MOV file.", L"MP4Cropper", MB_ICONINFORMATION);
        return;
    }
    if (HasExtension(path, L".mov")) {
        const int choice = MessageBoxW(app->hwnd,
                                       L"This MOV will be saved as an MP4. The original file is left unchanged.",
                                       L"MP4Cropper", MB_OKCANCEL | MB_ICONWARNING);
        if (choice != IDOK) {
            return;
        }
    }
    if (app->playing) {
        app->player.Pause();
        app->playing = false;
    }
    app->mediaReady = false;
    app->frameShown = false;
    app->restoring = false;
    app->pendingSeek = false;
    app->errorShown = false;
    app->hasAudio = false;
    app->stripAudio = false;
    app->player.SetMuted(false);
    app->duration = 0;
    app->cropStart = 0;
    app->cropEnd = 0;
    app->current = 0;
    UpdateChrome(app);
    UpdateAudioIndicator(app);
    PushTimeline(app);
    InvalidateRect(app->video, nullptr, TRUE);
    SetWindowTextW(app->hwnd, (L"MP4Cropper | " + FileNameOf(path)).c_str());
    SetStatus(app, L"Loading...");
    if (!app->player.Open(path)) {
        SetWindowTextW(app->hwnd, L"MP4Cropper");
        SetStatus(app, app->player.LastError());
        MessageBoxW(app->hwnd, app->player.LastError().c_str(), L"MP4Cropper", MB_ICONWARNING);
        return;
    }
    app->path = path;
}

std::wstring PickOpenFile(HWND owner) {
    ComPtr<IFileOpenDialog> dialog;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (FAILED(hr)) {
        return {};
    }
    COMDLG_FILTERSPEC filters[] = {{L"Video", L"*.mp4;*.mov"}, {L"MP4 video", L"*.mp4"}, {L"QuickTime movie", L"*.mov"}};
    dialog->SetFileTypes(3, filters);
    dialog->SetTitle(L"Open video");
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST | FOS_STRICTFILETYPES);
    hr = dialog->Show(owner);
    if (FAILED(hr)) {
        return {};
    }
    ComPtr<IShellItem> item;
    if (FAILED(dialog->GetResult(&item))) {
        return {};
    }
    PWSTR path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || path == nullptr) {
        return {};
    }
    std::wstring result = path;
    CoTaskMemFree(path);
    return result;
}

std::wstring PickSaveFile(HWND owner, const std::wstring& suggested) {
    ComPtr<IFileSaveDialog> dialog;
    HRESULT hr = CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (FAILED(hr)) {
        return {};
    }
    COMDLG_FILTERSPEC filters[] = {{L"MP4 video", L"*.mp4"}};
    dialog->SetFileTypes(1, filters);
    dialog->SetDefaultExtension(L"mp4");
    dialog->SetTitle(L"Save MP4");
    dialog->SetFileName(FileNameOf(suggested).c_str());

    std::wstring folder = suggested;
    const auto slash = folder.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        folder.resize(slash);
    }
    if (folder.size() > 3) {
        ComPtr<IShellItem> place;
        if (SUCCEEDED(SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&place)))) {
            dialog->SetFolder(place.Get());
        }
    }

    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT | FOS_STRICTFILETYPES);
    hr = dialog->Show(owner);
    if (FAILED(hr)) {
        return {};
    }
    ComPtr<IShellItem> item;
    if (FAILED(dialog->GetResult(&item))) {
        return {};
    }
    PWSTR path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || path == nullptr) {
        return {};
    }
    std::wstring result = path;
    CoTaskMemFree(path);
    return result;
}

struct ExportJob {
    ExportRequest request;
    HWND hwnd = nullptr;
};

DWORD WINAPI ExportThreadProc(LPVOID param) {
    std::unique_ptr<ExportJob> job(static_cast<ExportJob*>(param));
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION);
    ExportResult result = ExportMp4(job->request);
    MFShutdown();
    CoUninitialize();
    auto* payload = new ExportResult(std::move(result));
    if (!PostMessageW(job->hwnd, WM_EXPORT_FINISHED, 0, reinterpret_cast<LPARAM>(payload))) {
        delete payload;
    }
    return 0;
}

void FinishExport(App* app, ExportResult* result) {
    std::unique_ptr<ExportResult> owned(result);
    app->exporting = false;
    app->cancelExport.store(false);
    if (app->exportThread != nullptr) {
        CloseHandle(app->exportThread);
        app->exportThread = nullptr;
    }
    app->playing = false;
    UpdateChrome(app);

    if (app->closeAfterExport) {
        DestroyWindow(app->hwnd);
        return;
    }

    if (!app->path.empty()) {
        app->restoring = true;
        app->pendingSeek = true;
        app->frameShown = false;
        if (!app->player.Open(app->path)) {
            app->restoring = false;
            app->mediaReady = false;
            UpdateChrome(app);
            MessageBoxW(app->hwnd, app->player.LastError().c_str(), L"MP4Cropper", MB_ICONWARNING);
        }
    }

    if (owned->cancelled) {
        SetStatus(app, L"Export cancelled.");
    } else if (!owned->ok) {
        SetStatus(app, owned->message);
        MessageBoxW(app->hwnd, owned->message.c_str(), L"MP4Cropper", MB_ICONWARNING);
    } else {
        SetStatus(app, L"Saved " + owned->message);
    }
}

void StartExport(App* app) {
    if (!app->mediaReady || app->exporting || app->path.empty()) {
        return;
    }
    const bool stripAudio = app->stripAudio;

    const std::wstring output = PickSaveFile(app->hwnd, SuggestOutputPath(app->path, stripAudio));
    if (output.empty()) {
        return;
    }
    if (!IsMp4Path(output)) {
        MessageBoxW(app->hwnd, L"Save the video as an MP4 file.", L"MP4Cropper", MB_ICONINFORMATION);
        return;
    }
    if (SamePath(app->path, output)) {
        MessageBoxW(app->hwnd, L"Choose a different file name. The original is left untouched.", L"MP4Cropper",
                    MB_ICONINFORMATION);
        return;
    }

    if (app->playing) {
        app->player.Pause();
        app->playing = false;
    }
    app->player.Unload();
    app->frameShown = false;
    app->exportProgress = 0;
    app->player.ShowExportProgress(0);

    auto* job = new ExportJob();
    job->hwnd = app->hwnd;
    job->request.inputPath = app->path;
    job->request.outputPath = output;
    job->request.startSeconds = app->cropStart;
    job->request.endSeconds = std::min(app->cropEnd, app->duration);
    job->request.stripAudio = stripAudio;
    job->request.cancel = &app->cancelExport;
    job->request.progressHwnd = app->hwnd;

    app->cancelExport.store(false);
    app->exporting = true;
    UpdateChrome(app);
    SetStatus(app, stripAudio ? L"Saving without audio..." : L"Saving cropped video...");

    app->exportThread = CreateThread(nullptr, 0, ExportThreadProc, job, 0, nullptr);
    if (app->exportThread == nullptr) {
        delete job;
        app->exporting = false;
        UpdateChrome(app);
        app->restoring = true;
        app->player.Open(app->path);
        MessageBoxW(app->hwnd, L"Couldn't start the export.", L"MP4Cropper", MB_ICONWARNING);
    }
}

void OnPlayerEvent(App* app, DWORD event, int generation) {
    if (generation != app->player.Generation()) {
        return;
    }
    switch (event) {
    case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA:
    case MF_MEDIA_ENGINE_EVENT_DURATIONCHANGE:
    case MF_MEDIA_ENGINE_EVENT_CANPLAY:
        OnMetadata(app);
        break;
    case MF_MEDIA_ENGINE_EVENT_SEEKED:
        app->pendingSeek = false;
        app->player.RequestFrame();
        if (app->player.Present()) {
            app->frameShown = true;
        }
        break;
    case MF_MEDIA_ENGINE_EVENT_FIRSTFRAMEREADY:
    case MF_MEDIA_ENGINE_EVENT_FORMATCHANGE:
        app->player.RequestFrame();
        if (app->player.Present()) {
            app->frameShown = true;
        }
        break;
    case MF_MEDIA_ENGINE_EVENT_ENDED:
        app->playing = false;
        app->current = app->player.CurrentTime();
        UpdateChrome(app);
        PushTimeline(app);
        break;
    case MF_MEDIA_ENGINE_EVENT_ERROR:
        if (!app->errorShown) {
            app->errorShown = true;
            app->mediaReady = false;
            app->playing = false;
            UpdateChrome(app);
            const std::wstring message = app->player.ConsumeError();
            SetStatus(app, message);
            MessageBoxW(app->hwnd, message.c_str(), L"MP4Cropper", MB_ICONWARNING);
        }
        break;
    default:
        break;
    }
}

void UpdateAudioIndicator(App* app) {
    if (app->noAudioLabel == nullptr) {
        return;
    }
    const bool show = app->mediaReady && (app->stripAudio || !app->hasAudio);
    const bool visible = IsWindowVisible(app->noAudioLabel) == TRUE;
    if (show == visible) {
        return;
    }
    ShowWindow(app->noAudioLabel, show ? SW_SHOW : SW_HIDE);
    Layout(app);
}

void StripAudio(App* app) {
    if (!app->mediaReady || app->exporting) {
        return;
    }
    app->stripAudio = !app->stripAudio;
    app->player.SetMuted(app->stripAudio || !app->hasAudio);
    UpdateAudioIndicator(app);
    if (app->stripButton != nullptr) {
        InvalidateRect(app->stripButton, nullptr, FALSE);
    }
}

struct AboutState {
    RECT ok{};
    HFONT titleFont = nullptr;
    HFONT versionFont = nullptr;
    HFONT creditFont = nullptr;
    bool pressed = false;
    bool hot = false;
};

void AddRoundRect(Gdiplus::GraphicsPath& path, const Gdiplus::RectF& rect, float radius);
Gdiplus::Color ToColor(COLORREF color);

void PaintAbout(HWND hwnd, AboutState* state) {
    PAINTSTRUCT paint{};
    HDC hdc = BeginPaint(hwnd, &paint);
    RECT client{};
    GetClientRect(hwnd, &client);
    const int dpi = static_cast<int>(GetDpiForWindow(hwnd));
    auto S = [&](int px) { return MulDiv(px, dpi, 96); };

    HBRUSH background = CreateSolidBrush(Theme::Window);
    FillRect(hdc, &client, background);
    DeleteObject(background);

    HPEN border = CreatePen(PS_SOLID, 1, Theme::Frame);
    HGDIOBJ oldPen = SelectObject(hdc, border);
    HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(HOLLOW_BRUSH));
    Rectangle(hdc, 0, 0, client.right, client.bottom);
    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    DeleteObject(border);

    SetBkMode(hdc, TRANSPARENT);
    RECT title = client;
    title.top = S(36);
    title.bottom = title.top + S(40);
    SetTextColor(hdc, Theme::Text);
    HGDIOBJ oldFont = SelectObject(hdc, state->titleFont);
    DrawTextW(hdc, L"MP4Cropper", -1, &title, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    RECT version = client;
    version.top = S(92);
    version.bottom = version.top + S(28);
    SetTextColor(hdc, Theme::Label);
    SelectObject(hdc, state->versionFont);
    DrawTextW(hdc, L"Version " MP4CROPPER_VERSION_STRINGW, -1, &version, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    RECT credit = client;
    credit.top = S(148);
    credit.bottom = credit.top + S(24);
    SetTextColor(hdc, Theme::Muted);
    SelectObject(hdc, state->creditFont);
    DrawTextW(hdc, L"\u00A9 2026 MiraNova Studio", -1, &credit, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    const int buttonW = S(112);
    const int buttonH = S(36);
    state->ok.left = (client.right - buttonW) / 2;
    state->ok.top = S(198);
    state->ok.right = state->ok.left + buttonW;
    state->ok.bottom = state->ok.top + buttonH;
    COLORREF buttonColor = Theme::Accent;
    if (state->pressed) {
        buttonColor = Theme::AccentDown;
    } else if (state->hot) {
        buttonColor = Theme::AccentHot;
    }
    const float left = static_cast<float>(state->ok.left);
    const float top = static_cast<float>(state->ok.top);
    const float width = static_cast<float>(state->ok.right - state->ok.left);
    const float height = static_cast<float>(state->ok.bottom - state->ok.top);
    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
    Gdiplus::GraphicsPath pill;
    AddRoundRect(pill, Gdiplus::RectF(left + 0.5f, top + 0.5f, width - 1.f, height - 1.f), height / 2.f);
    Gdiplus::SolidBrush fillBrush(ToColor(buttonColor));
    g.FillPath(&fillBrush, &pill);
    Gdiplus::FontFamily family(L"Segoe UI");
    const Gdiplus::FontFamily* face = family.IsAvailable() ? &family : Gdiplus::FontFamily::GenericSansSerif();
    Gdiplus::Font font(face, static_cast<float>(S(14)), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::StringFormat format(Gdiplus::StringFormat::GenericTypographic());
    format.SetAlignment(Gdiplus::StringAlignmentCenter);
    format.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    Gdiplus::SolidBrush textBrush(ToColor(RGB(244, 245, 248)));
    g.DrawString(L"OK", -1, &font, Gdiplus::RectF(left, top, width, height), &format, &textBrush);

    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    SelectObject(hdc, oldFont);
    EndPaint(hwnd, &paint);
}

LRESULT CALLBACK AboutProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<AboutState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* created = new AboutState();
        const int dpi = static_cast<int>(GetDpiForWindow(hwnd));
        auto S = [&](int px) { return MulDiv(px, dpi, 96); };
        created->titleFont = CreateFontW(-S(28), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                         OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                         DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        created->versionFont = CreateFontW(-S(16), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                           DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        created->creditFont = CreateFontW(-S(15), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                          OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                          DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(created));
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    if (state == nullptr) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    switch (msg) {
    case WM_PAINT:
        PaintAbout(hwnd, state);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEMOVE: {
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const bool hot = PtInRect(&state->ok, point) != FALSE;
        if (hot != state->hot) {
            state->hot = hot;
            InvalidateRect(hwnd, &state->ok, FALSE);
        }
        if (hot) {
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&track);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        if (state->hot) {
            state->hot = false;
            InvalidateRect(hwnd, &state->ok, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        if (PtInRect(&state->ok, point)) {
            state->pressed = true;
            SetCapture(hwnd);
            InvalidateRect(hwnd, &state->ok, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const bool dismiss = state->pressed && PtInRect(&state->ok, point);
        state->pressed = false;
        ReleaseCapture();
        if (dismiss) {
            DestroyWindow(hwnd);
        } else {
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_KEYDOWN:
        if (wParam == VK_RETURN || wParam == VK_SPACE || wParam == VK_ESCAPE) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_SETCURSOR: {
        POINT point{};
        GetCursorPos(&point);
        ScreenToClient(hwnd, &point);
        SetCursor(LoadCursorW(nullptr, PtInRect(&state->ok, point) ? IDC_HAND : IDC_ARROW));
        return TRUE;
    }
    case WM_DESTROY:
        if (state->titleFont != nullptr) {
            DeleteObject(state->titleFont);
        }
        if (state->versionFont != nullptr) {
            DeleteObject(state->versionFont);
        }
        if (state->creditFont != nullptr) {
            DeleteObject(state->creditFont);
        }
        delete state;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ShowAbout(HWND owner) {
    const int dpi = static_cast<int>(GetDpiForWindow(owner));
    const int width = MulDiv(440, dpi, 96);
    const int height = MulDiv(280, dpi, 96);
    RECT ownerRect{};
    GetWindowRect(owner, &ownerRect);
    const int x = ownerRect.left + ((ownerRect.right - ownerRect.left) - width) / 2;
    const int y = ownerRect.top + ((ownerRect.bottom - ownerRect.top) - height) / 2;

    EnableWindow(owner, FALSE);
    HWND dialog = CreateWindowExW(WS_EX_TOPMOST, L"MP4CropperAbout", L"About MP4Cropper", WS_POPUP | WS_VISIBLE, x,
                                  y, width, height, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (dialog == nullptr) {
        EnableWindow(owner, TRUE);
        return;
    }
    SetFocus(dialog);

    MSG message{};
    while (IsWindow(dialog) && GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (message.message == WM_QUIT) {
            PostQuitMessage(static_cast<int>(message.wParam));
            break;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    EnableWindow(owner, TRUE);
    SetForegroundWindow(owner);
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

Gdiplus::Color ToColor(COLORREF color) {
    return Gdiplus::Color(255, GetRValue(color), GetGValue(color), GetBValue(color));
}

void DrawInfoIcon(Gdiplus::Graphics& g, const Gdiplus::RectF& r, const Gdiplus::Color& color) {
    Gdiplus::Pen pen(color, std::max(1.3f, r.Width * 0.1f));
    g.DrawEllipse(&pen, r);
    Gdiplus::SolidBrush brush(color);
    const float s = r.Width;
    g.FillEllipse(&brush, r.X + s * 0.40f, r.Y + s * 0.22f, s * 0.20f, s * 0.20f);
    g.FillRectangle(&brush, r.X + s * 0.44f, r.Y + s * 0.48f, s * 0.12f, s * 0.30f);
}

void DrawSpeakerOff(Gdiplus::Graphics& g, const Gdiplus::RectF& r, const Gdiplus::Color& color) {
    Gdiplus::Pen pen(color, std::max(1.4f, r.Width * 0.1f));
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    const float x = r.X;
    const float y = r.Y;
    const float s = r.Width;
    g.DrawRectangle(&pen, x + s * 0.06f, y + s * 0.36f, s * 0.16f, s * 0.28f);
    const Gdiplus::PointF cone[] = {
        {x + s * 0.22f, y + s * 0.38f},
        {x + s * 0.50f, y + s * 0.16f},
        {x + s * 0.50f, y + s * 0.84f},
        {x + s * 0.22f, y + s * 0.62f},
    };
    g.DrawPolygon(&pen, cone, 4);
    g.DrawLine(&pen, x + s * 0.62f, y + s * 0.30f, x + s * 0.92f, y + s * 0.70f);
    g.DrawLine(&pen, x + s * 0.92f, y + s * 0.30f, x + s * 0.62f, y + s * 0.70f);
}

enum class FooterIcon { Info, Speaker };

void PaintFooter(HWND hwnd, const wchar_t* text, COLORREF color, FooterIcon icon, bool alignRight) {
    PAINTSTRUCT paint{};
    HDC hdc = BeginPaint(hwnd, &paint);
    RECT client{};
    GetClientRect(hwnd, &client);
    HBRUSH background = CreateSolidBrush(Theme::Window);
    FillRect(hdc, &client, background);
    DeleteObject(background);

    const int iconPx = Scale(hwnd, 15);
    const int gap = Scale(hwnd, 7);
    HFONT font = reinterpret_cast<HFONT>(SendMessageW(hwnd, WM_GETFONT, 0, 0));
    HGDIOBJ previous = SelectObject(hdc, font != nullptr ? font : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT)));
    SIZE textSize{};
    GetTextExtentPoint32W(hdc, text, static_cast<int>(wcslen(text)), &textSize);
    const int content = iconPx + gap + textSize.cx;
    const int x = alignRight ? std::max(0, static_cast<int>(client.right) - content) : 0;
    const int y = std::max(0, (static_cast<int>(client.bottom) - iconPx) / 2);
    {
        Gdiplus::Graphics graphics(hdc);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        const Gdiplus::RectF bounds(static_cast<float>(x), static_cast<float>(y), static_cast<float>(iconPx),
                                    static_cast<float>(iconPx));
        if (icon == FooterIcon::Info) {
            DrawInfoIcon(graphics, bounds, ToColor(color));
        } else {
            DrawSpeakerOff(graphics, bounds, ToColor(color));
        }
    }
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, color);
    RECT textRect{x + iconPx + gap, 0, client.right, client.bottom};
    DrawTextW(hdc, text, -1, &textRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(hdc, previous);
    EndPaint(hwnd, &paint);
}

LRESULT CALLBACK AboutLinkProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        PaintFooter(hwnd, L"ABOUT", Theme::Gold, FooterIcon::Info, true);
        return 0;
    case WM_LBUTTONUP:
        SendMessageW(GetParent(hwnd), WM_COMMAND, MAKEWPARAM(IDC_ABOUT, BN_CLICKED), reinterpret_cast<LPARAM>(hwnd));
        return 0;
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return TRUE;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK StatusProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        wchar_t text[256]{};
        GetWindowTextW(hwnd, text, 256);
        PaintFooter(hwnd, text, Theme::Muted, FooterIcon::Info, false);
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK NoAudioProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        PaintFooter(hwnd, L"No audio", Theme::Gold, FooterIcon::Speaker, false);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void PaintVideo(App* app, HWND hwnd) {
    PAINTSTRUCT paint{};
    HDC hdc = BeginPaint(hwnd, &paint);
    RECT client{};
    GetClientRect(hwnd, &client);
    FillRect(hdc, &client, app->black);
    if (!app->mediaReady || !app->frameShown) {
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(170, 170, 180));
        HFONT previous = static_cast<HFONT>(SelectObject(hdc, app->font));
        const wchar_t* text = app->mediaReady ? L"" : L"Drop an MP4 or MOV here, or click Open Video";
        DrawTextW(hdc, text, -1, &client, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, previous);
    }
    EndPaint(hwnd, &paint);
}

LRESULT CALLBACK VideoProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    App* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    if (app == nullptr) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    switch (msg) {
    case WM_SIZE: {
        RECT client{};
        GetClientRect(hwnd, &client);
        const int width = std::max(0L, client.right - client.left);
        const int height = std::max(0L, client.bottom - client.top);
        if (width > 2 && height > 2) {
            const int radius = Scale(hwnd, 16);
            HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1, radius * 2, radius * 2);
            SetWindowRgn(hwnd, region, TRUE);
        }
        app->player.Resize(width, height);
        if (app->player.Present()) {
            app->frameShown = true;
        }
        return 0;
    }
    case WM_ERASEBKGND:
        if (!app->frameShown) {
            RECT client{};
            GetClientRect(hwnd, &client);
            FillRect(reinterpret_cast<HDC>(wParam), &client, app->black);
        }
        return 1;
    case WM_PAINT:
        if (app->exporting) {
            PAINTSTRUCT paint{};
            BeginPaint(hwnd, &paint);
            EndPaint(hwnd, &paint);
            app->player.ShowExportProgress(app->exportProgress);
            return 0;
        }
        if (app->frameShown && app->player.IsOpen()) {
            PAINTSTRUCT paint{};
            BeginPaint(hwnd, &paint);
            EndPaint(hwnd, &paint);
            return 0;
        }
        PaintVideo(app, hwnd);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

void DrawFolderIcon(Gdiplus::Graphics& g, const Gdiplus::RectF& r, const Gdiplus::Pen& pen) {
    const float x = r.X;
    const float y = r.Y;
    const float s = r.Width;
    Gdiplus::GraphicsPath tab;
    tab.StartFigure();
    tab.AddLine(x + s * 0.08f, y + s * 0.42f, x + s * 0.08f, y + s * 0.30f);
    tab.AddLine(x + s * 0.08f, y + s * 0.30f, x + s * 0.38f, y + s * 0.30f);
    tab.AddLine(x + s * 0.38f, y + s * 0.30f, x + s * 0.48f, y + s * 0.40f);
    g.DrawPath(&pen, &tab);
    Gdiplus::GraphicsPath body;
    AddRoundRect(body, Gdiplus::RectF(x + s * 0.08f, y + s * 0.40f, s * 0.84f, s * 0.48f), s * 0.12f);
    g.DrawPath(&pen, &body);
}

void DrawButtonIcon(Gdiplus::Graphics& g, int id, const wchar_t* text, const Gdiplus::RectF& r, const Gdiplus::Color& color) {
    Gdiplus::Pen pen(color, std::max(1.5f, r.Width * 0.1f));
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    Gdiplus::SolidBrush brush(color);
    const float x = r.X;
    const float y = r.Y;
    const float s = r.Width;
    if (id == IDC_OPEN) {
        DrawFolderIcon(g, r, pen);
    } else if (id == IDC_PLAY && wcscmp(text, L"Pause") == 0) {
        const float w = s * 0.18f;
        Gdiplus::GraphicsPath left;
        AddRoundRect(left, Gdiplus::RectF(x + s * 0.22f, y + s * 0.16f, w, s * 0.68f), w / 2.f);
        Gdiplus::GraphicsPath right;
        AddRoundRect(right, Gdiplus::RectF(x + s * 0.60f, y + s * 0.16f, w, s * 0.68f), w / 2.f);
        g.FillPath(&brush, &left);
        g.FillPath(&brush, &right);
    } else if (id == IDC_PLAY && wcscmp(text, L"Cancel") == 0) {
        g.DrawLine(&pen, x + s * 0.26f, y + s * 0.26f, x + s * 0.74f, y + s * 0.74f);
        g.DrawLine(&pen, x + s * 0.74f, y + s * 0.26f, x + s * 0.26f, y + s * 0.74f);
    } else if (id == IDC_PLAY) {
        const Gdiplus::PointF triangle[] = {
            {x + s * 0.30f, y + s * 0.16f},
            {x + s * 0.30f, y + s * 0.84f},
            {x + s * 0.82f, y + s * 0.50f},
        };
        g.FillPolygon(&brush, triangle, 3);
    } else if (id == IDC_SAVE) {
        g.DrawLine(&pen, x + s * 0.50f, y + s * 0.10f, x + s * 0.50f, y + s * 0.58f);
        g.DrawLine(&pen, x + s * 0.28f, y + s * 0.40f, x + s * 0.50f, y + s * 0.62f);
        g.DrawLine(&pen, x + s * 0.72f, y + s * 0.40f, x + s * 0.50f, y + s * 0.62f);
        g.DrawLine(&pen, x + s * 0.16f, y + s * 0.74f, x + s * 0.16f, y + s * 0.90f);
        g.DrawLine(&pen, x + s * 0.16f, y + s * 0.90f, x + s * 0.84f, y + s * 0.90f);
        g.DrawLine(&pen, x + s * 0.84f, y + s * 0.90f, x + s * 0.84f, y + s * 0.74f);
    } else if (id == IDC_STRIP) {
        DrawSpeakerOff(g, r, color);
    } else if (id == IDC_EXIT) {
        g.DrawLine(&pen, x + s * 0.46f, y + s * 0.16f, x + s * 0.22f, y + s * 0.16f);
        g.DrawLine(&pen, x + s * 0.22f, y + s * 0.16f, x + s * 0.22f, y + s * 0.84f);
        g.DrawLine(&pen, x + s * 0.22f, y + s * 0.84f, x + s * 0.46f, y + s * 0.84f);
        g.DrawLine(&pen, x + s * 0.40f, y + s * 0.50f, x + s * 0.88f, y + s * 0.50f);
        g.DrawLine(&pen, x + s * 0.68f, y + s * 0.30f, x + s * 0.88f, y + s * 0.50f);
        g.DrawLine(&pen, x + s * 0.68f, y + s * 0.70f, x + s * 0.88f, y + s * 0.50f);
    }
}

WNDPROC g_buttonProc = nullptr;

LRESULT CALLBACK PillButtonProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    App* app = reinterpret_cast<App*>(GetWindowLongPtrW(GetParent(hwnd), GWLP_USERDATA));
    if (msg == WM_MOUSEMOVE && app != nullptr) {
        if (app->hotButton != hwnd) {
            HWND previous = app->hotButton;
            app->hotButton = hwnd;
            if (previous != nullptr) {
                InvalidateRect(previous, nullptr, FALSE);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&track);
    } else if (msg == WM_MOUSELEAVE && app != nullptr && app->hotButton == hwnd) {
        app->hotButton = nullptr;
        InvalidateRect(hwnd, nullptr, FALSE);
    }
    return CallWindowProcW(g_buttonProc, hwnd, msg, wParam, lParam);
}

void HookButton(HWND button) {
    if (g_buttonProc == nullptr) {
        g_buttonProc = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(button, GWLP_WNDPROC));
    }
    SetWindowLongPtrW(button, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(PillButtonProc));
}

HWND CreatePill(HWND parent, int id, const wchar_t* text, HINSTANCE instance) {
    HWND button = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 80, 28,
                                  parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance, nullptr);
    HookButton(button);
    return button;
}

void DrawPillButton(App* app, const DRAWITEMSTRUCT* item) {
    const int width = std::max(1L, item->rcItem.right - item->rcItem.left);
    const int height = std::max(1L, item->rcItem.bottom - item->rcItem.top);
    const bool disabled = (item->itemState & ODS_DISABLED) != 0;
    const bool pressed = (item->itemState & ODS_SELECTED) != 0;
    const bool hot = !disabled && app->hotButton == item->hwndItem;
    wchar_t text[64]{};
    GetWindowTextW(item->hwndItem, text, 64);
    const bool accent = item->CtlID == IDC_PLAY && wcscmp(text, L"Cancel") != 0 && !disabled;
    const bool stripOn = item->CtlID == IDC_STRIP && app->stripAudio && !disabled;

    COLORREF fill = Theme::Button;
    if (disabled) {
        fill = RGB(34, 36, 46);
    } else if (accent) {
        fill = pressed ? Theme::AccentDown : (hot ? Theme::AccentHot : Theme::Accent);
    } else if (stripOn) {
        fill = pressed ? RGB(58, 44, 18) : (hot ? RGB(92, 70, 28) : RGB(72, 54, 22));
    } else if (pressed) {
        fill = Theme::ButtonDown;
    } else if (hot) {
        fill = Theme::ButtonHot;
    }
    const COLORREF foreground = disabled ? RGB(120, 124, 138) : (stripOn ? Theme::Gold : RGB(244, 245, 248));

    Gdiplus::Bitmap buffer(width, height, PixelFormat32bppPARGB);
    Gdiplus::Graphics g(&buffer);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
    g.Clear(ToColor(Theme::Window));

    Gdiplus::GraphicsPath pill;
    AddRoundRect(pill, Gdiplus::RectF(0.5f, 0.5f, static_cast<float>(width) - 1.f, static_cast<float>(height) - 1.f),
                 static_cast<float>(height) / 2.f);
    Gdiplus::SolidBrush fillBrush(ToColor(fill));
    g.FillPath(&fillBrush, &pill);
    if (stripOn) {
        Gdiplus::Pen ring(ToColor(Theme::Gold), 1.5f);
        g.DrawPath(&ring, &pill);
    }

    const float icon = static_cast<float>(Scale(app->hwnd, 16));
    const float gap = static_cast<float>(Scale(app->hwnd, 8));
    Gdiplus::FontFamily family(L"Segoe UI");
    const Gdiplus::FontFamily* face = family.IsAvailable() ? &family : Gdiplus::FontFamily::GenericSansSerif();
    Gdiplus::Font font(face, static_cast<float>(Scale(app->hwnd, 14)), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::StringFormat format(Gdiplus::StringFormat::GenericTypographic());
    format.SetFormatFlags(Gdiplus::StringFormatFlagsMeasureTrailingSpaces | Gdiplus::StringFormatFlagsNoWrap);
    Gdiplus::RectF measured;
    g.MeasureString(text, -1, &font, Gdiplus::PointF(0.f, 0.f), &format, &measured);
    const float content = icon + gap + measured.Width;
    const float origin = std::max(gap, (static_cast<float>(width) - content) / 2.f);
    DrawButtonIcon(g, item->CtlID, text,
                    Gdiplus::RectF(origin, (static_cast<float>(height) - icon) / 2.f, icon, icon), ToColor(foreground));
    Gdiplus::SolidBrush textBrush(ToColor(foreground));
    g.DrawString(text, -1, &font,
                 Gdiplus::PointF(origin + icon + gap, (static_cast<float>(height) - measured.Height) / 2.f), &format,
                 &textBrush);

    Gdiplus::Graphics screen(item->hDC);
    screen.DrawImage(&buffer, 0, 0);
}

void EnableDarkTitle(HWND hwnd) {
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    const COLORREF caption = Theme::Window;
    const COLORREF captionText = Theme::Text;
    DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
    DwmSetWindowAttribute(hwnd, DWMWA_TEXT_COLOR, &captionText, sizeof(captionText));
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &caption, sizeof(caption));
}

void PaintVideoFrame(App* app, HDC hdc) {
    if (app->video == nullptr) {
        return;
    }
    RECT frame{};
    GetWindowRect(app->video, &frame);
    MapWindowPoints(HWND_DESKTOP, app->hwnd, reinterpret_cast<POINT*>(&frame), 2);
    const int grow = Scale(app->hwnd, 3);
    InflateRect(&frame, grow, grow);
    const int radius = Scale(app->hwnd, 18);
    HBRUSH brush = CreateSolidBrush(Theme::Frame);
    HPEN pen = CreatePen(PS_SOLID, 1, Theme::Frame);
    HGDIOBJ oldBrush = SelectObject(hdc, brush);
    HGDIOBJ oldPen = SelectObject(hdc, pen);
    RoundRect(hdc, frame.left, frame.top, frame.right, frame.bottom, radius * 2, radius * 2);
    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    DeleteObject(brush);
    DeleteObject(pen);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    App* app = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    if (app == nullptr) {
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    switch (msg) {
    case WM_CREATE: {
        app->hwnd = hwnd;
        app->background = CreateSolidBrush(Theme::Window);
        app->black = CreateSolidBrush(RGB(0, 0, 0));
        EnableDarkTitle(hwnd);
        app->openButton = CreatePill(hwnd, IDC_OPEN, L"Open Video", app->instance);
        app->playButton = CreatePill(hwnd, IDC_PLAY, L"Play", app->instance);
        app->saveButton = CreatePill(hwnd, IDC_SAVE, L"Save Crop", app->instance);
        app->stripButton = CreatePill(hwnd, IDC_STRIP, L"Strip Audio", app->instance);
        app->exitButton = CreatePill(hwnd, IDC_EXIT, L"Exit", app->instance);
        app->status = CreateWindowExW(0, L"MP4CropperStatus", L"Open an MP4 or MOV to get started.", WS_CHILD | WS_VISIBLE, 0,
                                     0, 80, 28, hwnd, nullptr, app->instance, nullptr);
        app->noAudioLabel =
            CreateWindowExW(0, L"MP4CropperNoAudio", L"No audio", WS_CHILD, 0, 0, 80, 28, hwnd, nullptr, app->instance,
                            nullptr);
        app->aboutLink = CreateWindowExW(0, L"MP4CropperAboutLink", L"ABOUT", WS_CHILD | WS_VISIBLE, 0, 0, 80, 28, hwnd,
                                         reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_ABOUT)), app->instance,
                                         nullptr);
        app->video = CreateWindowExW(0, L"MP4CropperView", L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 80, 80,
                                     hwnd, nullptr, app->instance, app);
        if (!app->timeline.Create(hwnd)) {
            return -1;
        }
        ApplyFont(app);
        Layout(app);
        if (!app->player.Initialize(app->video, hwnd)) {
            MessageBoxW(hwnd, app->player.LastError().c_str(), L"MP4Cropper", MB_ICONWARNING);
            return -1;
        }
        app->timeline.onChanged = [app](TimelineChange change) {
            RememberCropFromTimeline(app);
            if (!app->player.IsOpen()) {
                return;
            }
            if (change == TimelineChange::Crop && app->playing) {
                app->player.Pause();
                app->playing = false;
                UpdateChrome(app);
            }
            app->pendingSeek = true;
            app->player.Seek(app->current);
        };
        UpdateChrome(app);
        SetTimer(hwnd, kFrameTimer, 16, nullptr);
        DragAcceptFiles(hwnd, TRUE);
        return 0;
    }
    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED) {
            Layout(app);
        }
        return 0;
    case WM_DPICHANGED: {
        auto* suggested = reinterpret_cast<RECT*>(lParam);
        SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                     suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        ApplyFont(app);
        Layout(app);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        info->ptMinTrackSize.x = Scale(hwnd, 980);
        info->ptMinTrackSize.y = Scale(hwnd, 680);
        return 0;
    }
    case WM_ERASEBKGND: {
        RECT client{};
        GetClientRect(hwnd, &client);
        HDC dc = reinterpret_cast<HDC>(wParam);
        FillRect(dc, &client, app->background);
        PaintVideoFrame(app, dc);
        return 1;
    }
    case WM_DRAWITEM:
        DrawPillButton(app, reinterpret_cast<const DRAWITEMSTRUCT*>(lParam));
        return TRUE;
    case WM_COMMAND: {
        const int id = LOWORD(wParam);
        if (HIWORD(wParam) != BN_CLICKED) {
            break;
        }
        if (id == IDC_OPEN) {
            const std::wstring path = PickOpenFile(hwnd);
            if (!path.empty()) {
                OpenPath(app, path);
            }
        } else if (id == IDC_PLAY) {
            TogglePlay(app);
        } else if (id == IDC_SAVE) {
            StartExport(app);
        } else if (id == IDC_STRIP) {
            StripAudio(app);
        } else if (id == IDC_EXIT) {
            SendMessageW(hwnd, WM_CLOSE, 0, 0);
        } else if (id == IDC_ABOUT) {
            ShowAbout(hwnd);
        }
        return 0;
    }
    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wParam);
        const UINT chars = DragQueryFileW(drop, 0, nullptr, 0);
        std::wstring path(chars + 1, L'\0');
        DragQueryFileW(drop, 0, path.data(), chars + 1);
        path.resize(wcslen(path.c_str()));
        DragFinish(drop);
        if (!path.empty()) {
            OpenPath(app, path);
        }
        return 0;
    }
    case WM_TIMER:
        if (wParam == kFrameTimer && !app->exporting) {
            if (app->playing && app->player.IsOpen() && !app->timeline.IsDragging()) {
                const double time = app->player.CurrentTime();
                const bool trimmed = app->cropEnd < app->duration - 0.05;
                if (trimmed && time >= app->cropEnd - 0.02) {
                    app->player.Pause();
                    app->playing = false;
                    app->current = app->cropEnd;
                    app->pendingSeek = true;
                    app->player.Seek(app->current);
                    UpdateChrome(app);
                } else {
                    app->current = time;
                }
                PushTimeline(app);
            }
            if (app->player.Present()) {
                app->frameShown = true;
            }
        }
        return 0;
    case WM_PLAYER_NOTIFY:
        OnPlayerEvent(app, static_cast<DWORD>(wParam), static_cast<int>(lParam));
        return 0;
    case WM_EXPORT_PROGRESS:
        if (app->exporting) {
            int percent = static_cast<int>(wParam);
            if (percent < 0) {
                percent = 0;
            }
            if (percent > 100) {
                percent = 100;
            }
            app->exportProgress = percent;
            app->player.ShowExportProgress(percent);
            SetStatus(app, L"Saving... " + std::to_wstring(percent) + L"%");
        }
        return 0;
    case WM_EXPORT_FINISHED:
        FinishExport(app, reinterpret_cast<ExportResult*>(lParam));
        return 0;
    case WM_CLOSE:
        if (app->exporting) {
            app->cancelExport.store(true);
            app->closeAfterExport = true;
            SetStatus(app, L"Cancelling...");
            return 0;
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, kFrameTimer);
        app->player.Shutdown();
        if (app->font != nullptr) {
            DeleteObject(app->font);
            app->font = nullptr;
        }
        if (app->background != nullptr) {
            DeleteObject(app->background);
            app->background = nullptr;
        }
        if (app->black != nullptr) {
            DeleteObject(app->black);
            app->black = nullptr;
        }
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool RegisterClasses(HINSTANCE instance) {
    WNDCLASSEXW main{};
    main.cbSize = sizeof(main);
    main.lpfnWndProc = WndProc;
    main.hInstance = instance;
    main.lpszClassName = L"MP4CropperMain";
    main.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    main.hIcon = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                               GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON),
                                               LR_DEFAULTCOLOR | LR_SHARED));
    main.hIconSm = static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                                 GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON),
                                                 LR_DEFAULTCOLOR | LR_SHARED));
    main.hbrBackground = nullptr;
    main.style = CS_HREDRAW | CS_VREDRAW;

    WNDCLASSW about{};
    about.lpfnWndProc = AboutProc;
    about.hInstance = instance;
    about.lpszClassName = L"MP4CropperAbout";
    about.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    about.style = CS_DROPSHADOW;

    WNDCLASSW aboutLink{};
    aboutLink.lpfnWndProc = AboutLinkProc;
    aboutLink.hInstance = instance;
    aboutLink.lpszClassName = L"MP4CropperAboutLink";
    aboutLink.hCursor = LoadCursorW(nullptr, IDC_HAND);

    WNDCLASSW status{};
    status.lpfnWndProc = StatusProc;
    status.hInstance = instance;
    status.lpszClassName = L"MP4CropperStatus";
    status.hCursor = LoadCursorW(nullptr, IDC_ARROW);

    WNDCLASSW noAudio{};
    noAudio.lpfnWndProc = NoAudioProc;
    noAudio.hInstance = instance;
    noAudio.lpszClassName = L"MP4CropperNoAudio";
    noAudio.hCursor = LoadCursorW(nullptr, IDC_ARROW);

    WNDCLASSW view{};
    view.lpfnWndProc = VideoProc;
    view.hInstance = instance;
    view.lpszClassName = L"MP4CropperView";
    view.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    view.hbrBackground = nullptr;

    if (RegisterClassExW(&main) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    if (RegisterClassW(&view) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    if (RegisterClassW(&about) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    if (RegisterClassW(&aboutLink) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    if (RegisterClassW(&status) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    if (RegisterClassW(&noAudio) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }
    return true;
}

void CliWrite(const std::wstring& text) {
    AttachConsole(ATTACH_PARENT_PROCESS);
    HANDLE console = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD written = 0;
    const std::wstring line = text + L"\r\n";
    if (console == nullptr || console == INVALID_HANDLE_VALUE ||
        !WriteConsoleW(console, line.c_str(), static_cast<DWORD>(line.size()), &written, nullptr)) {
        OutputDebugStringW(line.c_str());
    }
}

int RunProbe(const std::wstring& path) {
    const ProbeInfo info = ProbeMp4(path);
    if (!info.ok) {
        CliWrite(info.message.empty() ? L"Probe failed." : info.message);
        return 1;
    }
    wchar_t line[256];
    swprintf_s(line, L"duration=%.3f audio=%d", info.duration, info.hasAudio ? 1 : 0);
    CliWrite(line);
    return 0;
}

int RunExportCli(int argc, wchar_t** argv) {
    if (argc < 6) {
        CliWrite(L"Usage: MP4Cropper --export input.mp4 output.mp4 startSec endSec [strip]");
        return 2;
    }
    ExportRequest request;
    request.inputPath = argv[2];
    request.outputPath = argv[3];
    request.startSeconds = _wtof(argv[4]);
    request.endSeconds = _wtof(argv[5]);
    request.stripAudio = argc >= 7 && (argv[6][0] == L'1' || _wcsicmp(argv[6], L"strip") == 0);
    const ExportResult result = ExportMp4(request);
    CliWrite(result.ok ? (L"OK " + result.message) : result.message);
    return result.ok ? 0 : 1;
}

int RunSelfTest() {
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    const std::wstring dir = temp;
    const std::wstring source = dir + L"MP4Cropper-selftest.mp4";
    const std::wstring cropped = dir + L"MP4Cropper-selftest-cropped.mp4";
    const std::wstring silent = dir + L"MP4Cropper-selftest-silent.mp4";
    DeleteFileW(source.c_str());
    DeleteFileW(cropped.c_str());
    DeleteFileW(silent.c_str());

    ExportResult created = WriteTestClip(source, 2.0);
    if (!created.ok) {
        CliWrite(created.message);
        return 1;
    }
    const ProbeInfo original = ProbeMp4(source);
    if (!original.ok || !original.hasAudio || original.duration < 1.5) {
        CliWrite(L"Test clip probe failed. " + original.message);
        return 1;
    }

    ExportRequest crop;
    crop.inputPath = source;
    crop.outputPath = cropped;
    crop.startSeconds = 0.5;
    crop.endSeconds = 1.5;
    crop.stripAudio = false;
    const ExportResult cropResult = ExportMp4(crop);
    if (!cropResult.ok) {
        CliWrite(cropResult.message);
        return 1;
    }
    const ProbeInfo croppedInfo = ProbeMp4(cropped);
    if (!croppedInfo.ok || !croppedInfo.hasAudio || croppedInfo.duration < 0.7 || croppedInfo.duration > 1.4) {
        wchar_t line[256];
        swprintf_s(line, L"Cropped duration %.3f audio %d was outside the expected range.", croppedInfo.duration,
                   croppedInfo.hasAudio ? 1 : 0);
        CliWrite(line);
        return 1;
    }

    ExportRequest strip;
    strip.inputPath = source;
    strip.outputPath = silent;
    strip.startSeconds = 0.0;
    strip.endSeconds = original.duration;
    strip.stripAudio = true;
    const ExportResult stripResult = ExportMp4(strip);
    if (!stripResult.ok) {
        CliWrite(stripResult.message);
        return 1;
    }
    const ProbeInfo silentInfo = ProbeMp4(silent);
    if (!silentInfo.ok || silentInfo.hasAudio) {
        CliWrite(L"Strip audio left an audio track in the file.");
        return 1;
    }

    DeleteFileW(source.c_str());
    DeleteFileW(cropped.c_str());
    DeleteFileW(silent.c_str());
    CliWrite(L"selftest ok");
    return 0;
}

int RunCommand(int argc, wchar_t** argv) {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        return 1;
    }
    hr = MFStartup(MF_VERSION);
    if (FAILED(hr)) {
        CoUninitialize();
        return 1;
    }
    int code = 1;
    if (argc >= 2 && _wcsicmp(argv[1], L"--selftest") == 0) {
        code = RunSelfTest();
    } else if (argc >= 3 && _wcsicmp(argv[1], L"--maketest") == 0) {
        const double seconds = argc >= 4 ? _wtof(argv[3]) : 2.0;
        const ExportResult created = WriteTestClip(argv[2], seconds);
        CliWrite(created.ok ? L"OK" : created.message);
        code = created.ok ? 0 : 1;
    } else if (argc >= 2 && _wcsicmp(argv[1], L"--probe") == 0 && argc >= 3) {
        code = RunProbe(argv[2]);
    } else if (argc >= 2 && _wcsicmp(argv[1], L"--export") == 0) {
        code = RunExportCli(argc, argv);
    }
    MFShutdown();
    CoUninitialize();
    return code;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const bool cli = argc >= 2 && argv[1][0] == L'-';
    if (cli) {
        const int code = RunCommand(argc, argv);
        LocalFree(argv);
        return code;
    }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr)) {
        return 1;
    }
    hr = MFStartup(MF_VERSION);
    if (FAILED(hr)) {
        CoUninitialize();
        return 1;
    }
    Gdiplus::GdiplusStartupInput gdiplusInput;
    ULONG_PTR gdiplusToken = 0;
    if (Gdiplus::GdiplusStartup(&gdiplusToken, &gdiplusInput, nullptr) != Gdiplus::Ok) {
        MFShutdown();
        CoUninitialize();
        return 1;
    }
    if (!RegisterClasses(instance)) {
        Gdiplus::GdiplusShutdown(gdiplusToken);
        MFShutdown();
        CoUninitialize();
        return 1;
    }

    auto app = std::make_unique<App>();
    app->instance = instance;

    const int dpi = static_cast<int>(GetDpiForSystem());
    const int width = MulDiv(1120, dpi, 96);
    const int height = MulDiv(760, dpi, 96);
    const int x = std::max(0, (GetSystemMetrics(SM_CXSCREEN) - width) / 2);
    const int y = std::max(0, (GetSystemMetrics(SM_CYSCREEN) - height) / 2);

    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW | WS_EX_ACCEPTFILES, L"MP4CropperMain", L"MP4Cropper",
                                WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, width, height, nullptr, nullptr, instance,
                                app.get());
    if (hwnd == nullptr) {
        Gdiplus::GdiplusShutdown(gdiplusToken);
        MFShutdown();
        CoUninitialize();
        LocalFree(argv);
        return 1;
    }

    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);
    if (argc >= 2 && IsVideoPath(argv[1])) {
        OpenPath(app.get(), argv[1]);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (HandleKey(app.get(), msg)) {
            continue;
        }
        if (IsDialogMessageW(hwnd, &msg)) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (argv != nullptr) {
        LocalFree(argv);
    }
    Gdiplus::GdiplusShutdown(gdiplusToken);
    MFShutdown();
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}
