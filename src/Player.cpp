#include "Player.h"

#include "Messages.h"
#include "Util.h"

#include <d3d11_4.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfmediaengine.h>
#include <wrl/client.h>

#include <atomic>
#include <cmath>
#include <utility>

using Microsoft::WRL::ComPtr;

struct VideoPlayer::Impl {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain1> swapChain;
    ComPtr<IMFDXGIDeviceManager> dxgiManager;
    ComPtr<IMFMediaEngine> engine;
    ComPtr<IMFMediaEngineNotify> notify;
    UINT resetToken = 0;
    std::atomic<bool> acceptEvents{false};
};

struct VideoPlayer::Notify : IMFMediaEngineNotify {
    Notify(HWND hwnd, VideoPlayer* owner) : hwnd_(hwnd), owner_(owner) {}

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (ppv == nullptr) {
            return E_POINTER;
        }
        if (riid == __uuidof(IMFMediaEngineNotify) || riid == IID_IUnknown) {
            *ppv = static_cast<IMFMediaEngineNotify*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    STDMETHODIMP_(ULONG) AddRef() override { return InterlockedIncrement(&ref_); }

    STDMETHODIMP_(ULONG) Release() override {
        const ULONG n = InterlockedDecrement(&ref_);
        if (n == 0) {
            delete this;
        }
        return n;
    }

    STDMETHODIMP EventNotify(DWORD event, DWORD_PTR, DWORD) override {
        if (owner_ == nullptr || owner_->impl_ == nullptr || !owner_->impl_->acceptEvents.load()) {
            return S_OK;
        }
        if (hwnd_ != nullptr) {
            PostMessageW(hwnd_, WM_PLAYER_NOTIFY, event, static_cast<LPARAM>(owner_->generation_));
        }
        return S_OK;
    }

    LONG ref_ = 1;
    HWND hwnd_ = nullptr;
    VideoPlayer* owner_ = nullptr;
};

VideoPlayer::~VideoPlayer() { Shutdown(); }

bool VideoPlayer::Initialize(HWND videoHwnd, HWND notifyHwnd) {
    videoHwnd_ = videoHwnd;
    notifyHwnd_ = notifyHwnd;
    impl_ = new Impl();

    if (!CreateDevice()) {
        return false;
    }
    if (!CreateSwapChain()) {
        return false;
    }
    if (!CreateEngine()) {
        return false;
    }
    engineReady_ = true;
    return true;
}

void VideoPlayer::Shutdown() {
    ReleaseEngine();
    if (impl_ != nullptr) {
        impl_->swapChain.Reset();
        if (impl_->context) {
            impl_->context->ClearState();
        }
        impl_->context.Reset();
        impl_->dxgiManager.Reset();
        impl_->device.Reset();
        delete impl_;
        impl_ = nullptr;
    }
    engineReady_ = false;
    open_ = false;
}

bool VideoPlayer::CreateDevice() {
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_0,
    };
    D3D_FEATURE_LEVEL chosen = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                                   ARRAYSIZE(levels), D3D11_SDK_VERSION, &impl_->device, &chosen,
                                   &impl_->context);
    if (FAILED(hr)) {
        flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels,
                               ARRAYSIZE(levels), D3D11_SDK_VERSION, &impl_->device, &chosen,
                               &impl_->context);
    }
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, levels, ARRAYSIZE(levels),
                               D3D11_SDK_VERSION, &impl_->device, &chosen, &impl_->context);
    }
    if (FAILED(hr)) {
        lastError_ = L"Couldn't create a video device. " + HrMessage(hr);
        return false;
    }

    ComPtr<ID3D11Multithread> multithread;
    if (SUCCEEDED(impl_->device.As(&multithread))) {
        multithread->SetMultithreadProtected(TRUE);
    }

    hr = MFCreateDXGIDeviceManager(&impl_->resetToken, &impl_->dxgiManager);
    if (FAILED(hr)) {
        lastError_ = L"Couldn't set up video playback. " + HrMessage(hr);
        return false;
    }
    hr = impl_->dxgiManager->ResetDevice(impl_->device.Get(), impl_->resetToken);
    if (FAILED(hr)) {
        lastError_ = L"Couldn't attach the video device. " + HrMessage(hr);
        return false;
    }
    return true;
}

bool VideoPlayer::CreateSwapChain() {
    RECT rc{};
    GetClientRect(videoHwnd_, &rc);
    width_ = rc.right - rc.left;
    height_ = rc.bottom - rc.top;
    if (width_ < 1) {
        width_ = 16;
    }
    if (height_ < 1) {
        height_ = 16;
    }

    ComPtr<IDXGIDevice> dxgiDevice;
    HRESULT hr = impl_->device.As(&dxgiDevice);
    if (FAILED(hr)) {
        lastError_ = HrMessage(hr);
        return false;
    }
    ComPtr<IDXGIAdapter> adapter;
    hr = dxgiDevice->GetAdapter(&adapter);
    if (FAILED(hr)) {
        lastError_ = HrMessage(hr);
        return false;
    }
    ComPtr<IDXGIFactory2> factory;
    hr = adapter->GetParent(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        lastError_ = HrMessage(hr);
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = static_cast<UINT>(width_);
    desc.Height = static_cast<UINT>(height_);
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

    hr = factory->CreateSwapChainForHwnd(impl_->device.Get(), videoHwnd_, &desc, nullptr, nullptr,
                                         &impl_->swapChain);
    if (FAILED(hr)) {
        lastError_ = L"Couldn't create the preview surface. " + HrMessage(hr);
        return false;
    }
    factory->MakeWindowAssociation(videoHwnd_, DXGI_MWA_NO_ALT_ENTER);
    return true;
}

bool VideoPlayer::CreateEngine() {
    ComPtr<IMFMediaEngineClassFactory> factory;
    HRESULT hr = CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        lastError_ = L"Media Foundation playback isn't available. " + HrMessage(hr);
        return false;
    }

    auto* notify = new Notify(notifyHwnd_, this);
    impl_->notify = notify;
    notify->Release();

    ComPtr<IMFAttributes> attributes;
    hr = MFCreateAttributes(&attributes, 4);
    if (FAILED(hr)) {
        lastError_ = HrMessage(hr);
        return false;
    }
    attributes->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, impl_->notify.Get());
    attributes->SetUINT32(MF_MEDIA_ENGINE_VIDEO_OUTPUT_FORMAT, DXGI_FORMAT_B8G8R8A8_UNORM);
    attributes->SetUnknown(MF_MEDIA_ENGINE_DXGI_MANAGER, impl_->dxgiManager.Get());

    hr = factory->CreateInstance(0, attributes.Get(), &impl_->engine);
    if (FAILED(hr)) {
        lastError_ = L"Couldn't start the video player. " + HrMessage(hr);
        return false;
    }
    impl_->engine->SetVolume(1.0);
    impl_->engine->SetLoop(FALSE);
    impl_->engine->SetMuted(FALSE);
    return true;
}

void VideoPlayer::ReleaseEngine() {
    if (impl_ == nullptr) {
        return;
    }
    impl_->acceptEvents.store(false);
    if (impl_->engine) {
        impl_->engine->Shutdown();
        impl_->engine.Reset();
    }
    impl_->notify.Reset();
    open_ = false;
}

bool VideoPlayer::Open(const std::wstring& path) {
    if (impl_ == nullptr || !impl_->engine) {
        lastError_ = L"The player isn't ready.";
        return false;
    }
    ++generation_;
    open_ = false;
    hasAudio_ = false;
    duration_ = 0;
    lastError_.clear();
    impl_->acceptEvents.store(true);

    const std::wstring url = FileUrlOf(path);
    BSTR bstr = SysAllocString(url.c_str());
    if (bstr == nullptr) {
        lastError_ = L"Out of memory.";
        return false;
    }
    const HRESULT hr = impl_->engine->SetSource(bstr);
    SysFreeString(bstr);
    if (FAILED(hr)) {
        impl_->acceptEvents.store(false);
        lastError_ = L"Couldn't open that file. " + HrMessage(hr);
        return false;
    }
    impl_->engine->SetVolume(1.0);
    impl_->engine->SetLoop(FALSE);
    return true;
}

bool VideoPlayer::Unload() {
    if (impl_ == nullptr) {
        return false;
    }
    ++generation_;
    impl_->acceptEvents.store(false);
    open_ = false;
    hasAudio_ = false;
    if (impl_->engine) {
        impl_->engine->Pause();
        impl_->engine->Shutdown();
        impl_->engine.Reset();
    }
    impl_->notify.Reset();
    const bool ok = CreateEngine();
    ClearPreview();
    return ok;
}

bool VideoPlayer::RefreshMetadata() {
    if (impl_ == nullptr || !impl_->engine) {
        return false;
    }
    const double duration = impl_->engine->GetDuration();
    if (!std::isfinite(duration) || !(duration > 0)) {
        return false;
    }
    duration_ = duration;
    hasAudio_ = impl_->engine->HasAudio() == TRUE;
    open_ = true;
    dirty_ = true;
    return true;
}

void VideoPlayer::Play() {
    if (impl_ != nullptr && impl_->engine && open_) {
        impl_->engine->Play();
    }
}

void VideoPlayer::Pause() {
    if (impl_ != nullptr && impl_->engine && open_) {
        impl_->engine->Pause();
    }
}

void VideoPlayer::SetMuted(bool muted) {
    if (impl_ != nullptr && impl_->engine) {
        impl_->engine->SetMuted(muted ? TRUE : FALSE);
    }
}

void VideoPlayer::Seek(double seconds) {
    if (impl_ == nullptr || !impl_->engine || !open_) {
        return;
    }
    if (!std::isfinite(seconds) || seconds < 0) {
        seconds = 0;
    }
    if (duration_ > 0 && seconds > duration_) {
        seconds = duration_;
    }
    impl_->engine->SetCurrentTime(seconds);
    dirty_ = true;
}

double VideoPlayer::CurrentTime() const {
    if (impl_ == nullptr || !impl_->engine || !open_) {
        return 0;
    }
    const double t = impl_->engine->GetCurrentTime();
    if (!std::isfinite(t) || t < 0) {
        return 0;
    }
    return t;
}

void VideoPlayer::RequestFrame() { dirty_ = true; }

void VideoPlayer::Resize(int width, int height) {
    if (width < 1 || height < 1 || impl_ == nullptr || !impl_->swapChain) {
        return;
    }
    if (width == width_ && height == height_) {
        return;
    }
    width_ = width;
    height_ = height;
    if (impl_->context) {
        impl_->context->ClearState();
    }
    impl_->swapChain->ResizeBuffers(0, static_cast<UINT>(width), static_cast<UINT>(height),
                                    DXGI_FORMAT_UNKNOWN, 0);
    dirty_ = true;
}

void VideoPlayer::ClearPreview() {
    if (impl_ == nullptr || !impl_->swapChain || !impl_->context || width_ < 1 || height_ < 1) {
        return;
    }
    ComPtr<ID3D11Texture2D> back;
    if (FAILED(impl_->swapChain->GetBuffer(0, IID_PPV_ARGS(&back)))) {
        return;
    }
    ComPtr<ID3D11RenderTargetView> view;
    if (FAILED(impl_->device->CreateRenderTargetView(back.Get(), nullptr, &view))) {
        return;
    }
    const float black[4] = {0, 0, 0, 1};
    impl_->context->ClearRenderTargetView(view.Get(), black);
    ID3D11RenderTargetView* unbound = nullptr;
    impl_->context->OMSetRenderTargets(1, &unbound, nullptr);
    impl_->context->Flush();
    impl_->swapChain->Present(0, 0);
}

bool VideoPlayer::Present() {
    if (impl_ == nullptr || !impl_->engine || !impl_->swapChain || !open_ || width_ < 1 || height_ < 1) {
        return false;
    }
    LONGLONG pts = 0;
    const HRESULT tick = impl_->engine->OnVideoStreamTick(&pts);
    if (tick != S_OK && !dirty_) {
        return false;
    }

    ComPtr<ID3D11Texture2D> back;
    if (FAILED(impl_->swapChain->GetBuffer(0, IID_PPV_ARGS(&back)))) {
        return false;
    }

    const MFVideoNormalizedRect src{0.f, 0.f, 1.f, 1.f};
    const RECT dst{0, 0, width_, height_};
    const MFARGB border{0, 0, 0, 255};
    const HRESULT hr = impl_->engine->TransferVideoFrame(back.Get(), &src, &dst, &border);
    if (FAILED(hr)) {
        return false;
    }
    impl_->swapChain->Present(0, 0);
    dirty_ = false;
    return true;
}

std::wstring VideoPlayer::ConsumeError() {
    if (impl_ != nullptr && impl_->engine) {
        ComPtr<IMFMediaError> error;
        if (SUCCEEDED(impl_->engine->GetError(&error)) && error) {
            const HRESULT extended = error->GetExtendedErrorCode();
            const USHORT code = error->GetErrorCode();
            if (code == MF_MEDIA_ENGINE_ERR_SRC_NOT_SUPPORTED) {
                lastError_ = L"This MP4 isn't supported by Windows Media Foundation.";
                if (extended != S_OK) {
                    lastError_ += L" " + HrMessage(extended);
                }
            } else if (FAILED(extended)) {
                lastError_ = L"Couldn't play this MP4. " + HrMessage(extended);
            } else {
                lastError_ = L"Couldn't play this MP4.";
            }
        }
    }
    if (lastError_.empty()) {
        lastError_ = L"Couldn't play this MP4.";
    }
    return lastError_;
}
