#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cmath>
#include <cwchar>
#include <string>

inline std::wstring FormatTime(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0) {
        seconds = 0;
    }
    const int totalCs = static_cast<int>(std::llround(seconds * 100.0));
    const int cs = totalCs % 100;
    const int totalSec = totalCs / 100;
    const int s = totalSec % 60;
    const int m = (totalSec / 60) % 60;
    const int h = totalSec / 3600;
    wchar_t buf[32];
    if (h > 0) {
        swprintf_s(buf, L"%d:%02d:%02d.%02d", h, m, s, cs);
    } else {
        swprintf_s(buf, L"%d:%02d.%02d", m, s, cs);
    }
    return buf;
}

inline std::wstring HrMessage(HRESULT hr) {
    wchar_t* buf = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                        FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD n = FormatMessageW(flags, nullptr, static_cast<DWORD>(hr),
                                   MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US),
                                   reinterpret_cast<LPWSTR>(&buf), 0, nullptr);
    std::wstring text;
    if (n != 0 && buf != nullptr) {
        text.assign(buf, n);
    }
    if (buf != nullptr) {
        LocalFree(buf);
    }
    while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ')) {
        text.pop_back();
    }
    wchar_t hex[20];
    swprintf_s(hex, L" (0x%08X)", static_cast<unsigned>(hr));
    if (text.empty()) {
        text = L"Unknown error";
    }
    text += hex;
    return text;
}

inline bool HasExtension(const std::wstring& path, const wchar_t* extension) {
    const size_t length = wcslen(extension);
    if (path.size() < length) {
        return false;
    }
    return _wcsnicmp(path.c_str() + (path.size() - length), extension, length) == 0;
}

inline bool IsMp4Path(const std::wstring& path) {
    return HasExtension(path, L".mp4");
}

inline bool IsVideoPath(const std::wstring& path) {
    return IsMp4Path(path) || HasExtension(path, L".mov");
}

inline std::wstring FileNameOf(const std::wstring& path) {
    const auto pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) {
        return path;
    }
    return path.substr(pos + 1);
}

inline std::wstring FullPathOf(const std::wstring& path) {
    const DWORD n = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (n == 0) {
        return path;
    }
    std::wstring buf(n, L'\0');
    GetFullPathNameW(path.c_str(), n, buf.data(), nullptr);
    while (!buf.empty() && buf.back() == L'\0') {
        buf.pop_back();
    }
    return buf;
}

inline bool SamePath(const std::wstring& a, const std::wstring& b) {
    return _wcsicmp(FullPathOf(a).c_str(), FullPathOf(b).c_str()) == 0;
}

inline std::wstring FileUrlOf(const std::wstring& path) {
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (bytes <= 1) {
        return L"file:///";
    }
    std::string utf8(static_cast<size_t>(bytes - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, path.c_str(), -1, utf8.data(), bytes, nullptr, nullptr);

    std::wstring url = L"file:///";
    url.reserve(utf8.size() + 16);
    for (unsigned char c : utf8) {
        if (c == '\\') {
            url.push_back(L'/');
        } else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                   c == '-' || c == '_' || c == '.' || c == ':' || c == '/') {
            url.push_back(static_cast<wchar_t>(c));
        } else {
            wchar_t hex[8];
            swprintf_s(hex, L"%%%02X", c);
            url += hex;
        }
    }
    return url;
}

inline std::wstring SuggestOutputPath(const std::wstring& input, bool stripAudio) {
    const auto slash = input.find_last_of(L"\\/");
    const std::wstring dir = slash == std::wstring::npos ? L"" : input.substr(0, slash + 1);
    const std::wstring file = slash == std::wstring::npos ? input : input.substr(slash + 1);
    const auto dot = file.find_last_of(L'.');
    const std::wstring stem = dot == std::wstring::npos ? file : file.substr(0, dot);
    return dir + stem + (stripAudio ? L"_noaudio.mp4" : L"_cropped.mp4");
}

inline LONGLONG SecondsToHns(double seconds) {
    if (!std::isfinite(seconds) || seconds <= 0) {
        return 0;
    }
    return static_cast<LONGLONG>(seconds * 10000000.0 + 0.5);
}
