#include "Exporter.h"

#include "Messages.h"
#include "Util.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT32 kH264ProfileMain = 77;

bool Cancelled(const ExportRequest& request) {
    return request.cancel != nullptr && request.cancel->load();
}

void ReportProgress(const ExportRequest& request, int percent) {
    if (request.progressHwnd == nullptr) {
        return;
    }
    if (percent < 0) {
        percent = 0;
    }
    if (percent > 100) {
        percent = 100;
    }
    PostMessageW(request.progressHwnd, WM_EXPORT_PROGRESS, static_cast<WPARAM>(percent), 0);
}

std::wstring FailText(const wchar_t* step, HRESULT hr) {
    return std::wstring(step) + L": " + HrMessage(hr);
}

UINT32 NearestAacRate(UINT32 rate) {
    static const UINT32 kRates[] = {96000, 88200, 64000, 48000, 44100, 32000,
                                    24000, 22050, 16000, 12000, 11025, 8000};
    UINT32 best = 44100;
    UINT32 bestDiff = 0xFFFFFFFFu;
    for (UINT32 candidate : kRates) {
        const UINT32 diff = rate > candidate ? rate - candidate : candidate - rate;
        if (diff < bestDiff) {
            bestDiff = diff;
            best = candidate;
        }
    }
    return best;
}

bool FindStreams(IMFSourceReader* reader, DWORD& videoIndex, DWORD& audioIndex) {
    videoIndex = MAXDWORD;
    audioIndex = MAXDWORD;
    for (DWORD index = 0; index < 16; ++index) {
        ComPtr<IMFMediaType> type;
        const HRESULT hr = reader->GetNativeMediaType(index, 0, &type);
        if (hr == MF_E_INVALIDSTREAMNUMBER) {
            break;
        }
        if (FAILED(hr)) {
            continue;
        }
        GUID major = GUID_NULL;
        type->GetGUID(MF_MT_MAJOR_TYPE, &major);
        if (major == MFMediaType_Video && videoIndex == MAXDWORD) {
            videoIndex = index;
        } else if (major == MFMediaType_Audio && audioIndex == MAXDWORD) {
            audioIndex = index;
        }
    }
    return videoIndex != MAXDWORD;
}

HRESULT RequestVideo(IMFSourceReader* reader, DWORD videoIndex, const GUID& subtype, UINT32 width,
                     UINT32 height) {
    ComPtr<IMFMediaType> type;
    HRESULT hr = MFCreateMediaType(&type);
    if (FAILED(hr)) {
        return hr;
    }
    type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    type->SetGUID(MF_MT_SUBTYPE, subtype);
    if (width > 0 && height > 0) {
        MFSetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, width, height);
    }
    type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    return reader->SetCurrentMediaType(videoIndex, nullptr, type.Get());
}

HRESULT RequestPcm(IMFSourceReader* reader, DWORD audioIndex, UINT32 rate, UINT32 channels) {
    ComPtr<IMFMediaType> type;
    HRESULT hr = MFCreateMediaType(&type);
    if (FAILED(hr)) {
        return hr;
    }
    type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
    type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels);
    type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    type->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, channels * 2);
    type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, rate * channels * 2);
    return reader->SetCurrentMediaType(audioIndex, nullptr, type.Get());
}

HRESULT RequestPcmPartial(IMFSourceReader* reader, DWORD audioIndex) {
    ComPtr<IMFMediaType> type;
    HRESULT hr = MFCreateMediaType(&type);
    if (FAILED(hr)) {
        return hr;
    }
    type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    return reader->SetCurrentMediaType(audioIndex, nullptr, type.Get());
}

HRESULT OpenSourceReader(const wchar_t* path, bool videoProcessing, bool hardware, IMFSourceReader** reader) {
    ComPtr<IMFAttributes> attributes;
    HRESULT hr = MFCreateAttributes(&attributes, 2);
    if (FAILED(hr)) {
        return hr;
    }
    attributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hardware ? TRUE : FALSE);
    if (videoProcessing) {
        attributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
    }
    return MFCreateSourceReaderFromURL(path, attributes.Get(), reader);
}

bool IsAacSubtype(const GUID& subtype) {
    if (subtype == MFAudioFormat_AAC) {
        return true;
    }
    switch (subtype.Data1) {
    case 0x00FF:
    case 0x1600:
    case 0x1602:
    case 0x1610:
    case 0x6134706D:
        return true;
    default:
        return false;
    }
}

HRESULT CloneMediaType(IMFMediaType* source, IMFMediaType** copy) {
    ComPtr<IMFMediaType> type;
    HRESULT hr = MFCreateMediaType(&type);
    if (FAILED(hr)) {
        return hr;
    }
    hr = source->CopyAllItems(type.Get());
    if (FAILED(hr)) {
        return hr;
    }
    *copy = type.Detach();
    return S_OK;
}

void ReadAudioLayout(IMFMediaType* type, UINT32& rate, UINT32& channels, UINT32& bytesPerSecond, UINT32& blockAlign) {
    rate = 0;
    channels = 0;
    bytesPerSecond = 0;
    blockAlign = 0;
    if (type == nullptr) {
        return;
    }
    type->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    type->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
    type->GetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &bytesPerSecond);
    type->GetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, &blockAlign);
    if (bytesPerSecond == 0 && rate > 0 && blockAlign > 0) {
        bytesPerSecond = rate * blockAlign;
    }
}

struct PreparedAudio {
    ComPtr<IMFSourceReader> reader;
    DWORD index = 0;
    ComPtr<IMFMediaType> inputType;
    bool compressed = false;
    UINT32 sampleRate = 0;
    UINT32 channels = 0;
    UINT32 bytesPerSecond = 0;
    UINT32 blockAlign = 0;
};

// S_FALSE means the file has no audio track. A failed HRESULT means the track could not be read.
HRESULT PrepareAudio(const std::wstring& path, PreparedAudio& audio) {
    HRESULT hr = OpenSourceReader(path.c_str(), false, false, &audio.reader);
    if (FAILED(hr)) {
        return hr;
    }

    DWORD videoIndex = MAXDWORD;
    DWORD audioIndex = MAXDWORD;
    if (!FindStreams(audio.reader.Get(), videoIndex, audioIndex) || audioIndex == MAXDWORD) {
        audio.reader.Reset();
        return S_FALSE;
    }

    audio.index = audioIndex;
    audio.reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    audio.reader->SetStreamSelection(audioIndex, TRUE);

    ComPtr<IMFMediaType> native;
    hr = audio.reader->GetNativeMediaType(audioIndex, 0, &native);
    if (FAILED(hr)) {
        return hr;
    }

    GUID subtype = GUID_NULL;
    native->GetGUID(MF_MT_SUBTYPE, &subtype);
    UINT32 nativeRate = 44100;
    UINT32 nativeChannels = 2;
    UINT32 nativeBits = 0;
    native->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &nativeRate);
    native->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &nativeChannels);
    native->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &nativeBits);
    if (nativeChannels == 0) {
        nativeChannels = 2;
    }
    if (nativeRate == 0) {
        nativeRate = 44100;
    }
    const UINT32 requestedChannels = nativeChannels == 1 ? 1u : 2u;
    const UINT32 requestedRate = NearestAacRate(nativeRate);

    bool decoded = false;
    if (subtype == MFAudioFormat_PCM && nativeBits == 16 && nativeChannels > 0 && nativeChannels <= 2) {
        decoded = SUCCEEDED(audio.reader->SetCurrentMediaType(audioIndex, nullptr, native.Get()));
    }

    const UINT32 rates[] = {requestedRate, nativeRate, 48000u, 44100u};
    const UINT32 channelSets[] = {requestedChannels, 2u, 1u};
    for (UINT32 rate : rates) {
        if (decoded || rate == 0) {
            break;
        }
        for (UINT32 channels : channelSets) {
            if (channels == 0) {
                continue;
            }
            if (SUCCEEDED(RequestPcm(audio.reader.Get(), audioIndex, rate, channels))) {
                decoded = true;
                break;
            }
        }
    }
    if (!decoded) {
        decoded = SUCCEEDED(RequestPcmPartial(audio.reader.Get(), audioIndex));
    }

    if (decoded) {
        hr = audio.reader->GetCurrentMediaType(audioIndex, &audio.inputType);
        if (FAILED(hr)) {
            return hr;
        }
        ReadAudioLayout(audio.inputType.Get(), audio.sampleRate, audio.channels, audio.bytesPerSecond, audio.blockAlign);
        if (audio.channels > 2 && SUCCEEDED(RequestPcm(audio.reader.Get(), audioIndex, NearestAacRate(audio.sampleRate), 2))) {
            hr = audio.reader->GetCurrentMediaType(audioIndex, &audio.inputType);
            if (FAILED(hr)) {
                return hr;
            }
            ReadAudioLayout(audio.inputType.Get(), audio.sampleRate, audio.channels, audio.bytesPerSecond,
                            audio.blockAlign);
        }
        if (audio.sampleRate == 0 || audio.channels == 0 || audio.blockAlign == 0) {
            return E_FAIL;
        }
        audio.compressed = false;
        return S_OK;
    }

    if (!IsAacSubtype(subtype)) {
        return MF_E_TOPO_CODEC_NOT_FOUND;
    }

    audio.inputType = native;
    audio.compressed = true;
    ReadAudioLayout(native.Get(), audio.sampleRate, audio.channels, audio.bytesPerSecond, audio.blockAlign);
    if (audio.sampleRate == 0) {
        audio.sampleRate = nativeRate;
    }
    if (audio.channels == 0) {
        audio.channels = requestedChannels;
    }
    return S_OK;
}

HRESULT SeekTo(IMFSourceReader* reader, LONGLONG startHns) {
    PROPVARIANT pos{};
    pos.vt = VT_I8;
    pos.hVal.QuadPart = startHns;
    const HRESULT hr = reader->SetCurrentPosition(GUID_NULL, pos);
    PropVariantClear(&pos);
    return hr;
}

HRESULT TrimAudioBuffer(IMFSample* sample, LONGLONG sampleStart, LONGLONG rangeStart, LONGLONG rangeEnd,
                        UINT32 bytesPerSecond, UINT32 blockAlign) {
    if (bytesPerSecond == 0 || blockAlign == 0) {
        return E_FAIL;
    }
    ComPtr<IMFMediaBuffer> buffer;
    HRESULT hr = sample->ConvertToContiguousBuffer(&buffer);
    if (FAILED(hr)) {
        return hr;
    }
    BYTE* data = nullptr;
    DWORD capacity = 0;
    DWORD length = 0;
    hr = buffer->Lock(&data, &capacity, &length);
    if (FAILED(hr)) {
        return hr;
    }

    const auto toBytes = [&](LONGLONG hns) -> DWORD {
        if (hns <= 0) {
            return 0;
        }
        unsigned long long bytes = static_cast<unsigned long long>(hns) * bytesPerSecond / 10000000ULL;
        bytes -= bytes % blockAlign;
        return static_cast<DWORD>(bytes);
    };

    DWORD skip = toBytes(rangeStart - sampleStart);
    DWORD keep = toBytes(rangeEnd - rangeStart);
    if (skip > length) {
        skip = length - (length % blockAlign);
    }
    if (skip > length) {
        skip = length;
    }
    if (skip + keep > length) {
        keep = length - skip;
    }
    keep -= keep % blockAlign;
    if (keep == 0) {
        buffer->Unlock();
        return S_FALSE;
    }
    if (skip > 0 && data != nullptr) {
        memmove(data, data + skip, keep);
    }
    hr = buffer->SetCurrentLength(keep);
    buffer->Unlock();
    return hr;
}

// Returns S_OK to write, S_FALSE to skip, and S_FALSE with *stop set when the stream is past the end.
HRESULT FitSample(IMFSample* sample, LONGLONG startHns, LONGLONG endHns, bool isAudio, bool trimAudio,
                  UINT32 bytesPerSecond, UINT32 blockAlign, LONGLONG defaultDuration, bool& stop) {
    stop = false;
    LONGLONG timestamp = 0;
    if (FAILED(sample->GetSampleTime(&timestamp))) {
        return S_FALSE;
    }
    LONGLONG duration = 0;
    if (FAILED(sample->GetSampleDuration(&duration)) || duration <= 0) {
        duration = defaultDuration > 0 ? defaultDuration : 333333;
    }
    if (timestamp >= endHns) {
        stop = true;
        return S_FALSE;
    }
    if (timestamp + duration <= startHns) {
        return S_FALSE;
    }

    const LONGLONG rangeStart = timestamp < startHns ? startHns : timestamp;
    const LONGLONG rangeEnd = (timestamp + duration) > endHns ? endHns : (timestamp + duration);
    if (rangeEnd <= rangeStart) {
        return S_FALSE;
    }
    if (!trimAudio && isAudio) {
        const LONGLONG outTime = timestamp > startHns ? timestamp - startHns : 0;
        sample->SetSampleTime(outTime);
        sample->SetSampleDuration(duration);
        return S_OK;
    }
    if (isAudio && (rangeStart != timestamp || rangeEnd != timestamp + duration)) {
        const HRESULT hr =
            TrimAudioBuffer(sample, timestamp, rangeStart, rangeEnd, bytesPerSecond, blockAlign);
        if (hr == S_FALSE) {
            return S_FALSE;
        }
        if (FAILED(hr)) {
            return hr;
        }
    }
    sample->SetSampleTime(rangeStart - startHns);
    sample->SetSampleDuration(rangeEnd - rangeStart);
    return S_OK;
}

HRESULT PumpStream(const ExportRequest& request, IMFSourceReader* reader, IMFSinkWriter* writer,
                   DWORD readerStream, DWORD writerStream, LONGLONG startHns, LONGLONG endHns, bool isAudio,
                   bool trimAudio, UINT32 bytesPerSecond, UINT32 blockAlign, LONGLONG defaultDuration,
                   int progressStart, int progressEnd, bool required, ExportResult& result) {
    HRESULT hr = SeekTo(reader, startHns);
    if (FAILED(hr)) {
        result.message = FailText(L"Couldn't seek to the crop start", hr);
        return hr;
    }

    bool first = true;
    int lastPercent = progressStart;
    const double span = static_cast<double>(endHns - startHns);
    while (!Cancelled(request)) {
        DWORD index = 0;
        DWORD flags = 0;
        LONGLONG unused = 0;
        ComPtr<IMFSample> sample;
        hr = reader->ReadSample(readerStream, 0, &index, &flags, &unused, &sample);
        if (FAILED(hr)) {
            result.message = FailText(L"Couldn't read a frame", hr);
            return hr;
        }
        if (flags & MF_SOURCE_READERF_ERROR) {
            result.message = L"The source video stopped decoding.";
            return E_FAIL;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            if (required && first) {
                result.message = L"No video frames were found in the selected range.";
                return E_FAIL;
            }
            return S_OK;
        }
        if (!sample) {
            continue;
        }

        bool stop = false;
        hr = FitSample(sample.Get(), startHns, endHns, isAudio, trimAudio, bytesPerSecond, blockAlign,
                       defaultDuration, stop);
        if (FAILED(hr)) {
            result.message = FailText(L"Couldn't trim a sample", hr);
            return hr;
        }
        if (stop) {
            if (required && first) {
                result.message = L"No video frames were found in the selected range.";
                return E_FAIL;
            }
            return S_OK;
        }
        if (hr == S_FALSE) {
            continue;
        }

        if (first) {
            sample->SetUINT32(MFSampleExtension_Discontinuity, TRUE);
            if (!isAudio) {
                sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
            }
            first = false;
        }
        hr = writer->WriteSample(writerStream, sample.Get());
        if (FAILED(hr)) {
            result.message = FailText(isAudio ? L"Couldn't write audio" : L"Couldn't write video", hr);
            return hr;
        }

        if (span > 0) {
            LONGLONG timestamp = 0;
            sample->GetSampleTime(&timestamp);
            const int percent =
                progressStart + static_cast<int>((static_cast<double>(timestamp) / span) *
                                                 static_cast<double>(progressEnd - progressStart));
            if (percent != lastPercent) {
                lastPercent = percent;
                ReportProgress(request, percent);
            }
        }
    }

    result.cancelled = true;
    result.message = L"Export cancelled.";
    return E_ABORT;
}

}  // namespace

ExportResult ExportMp4(const ExportRequest& request) {
    ExportResult result;
    if (request.endSeconds <= request.startSeconds + 0.05) {
        result.message = L"The selected range is too short to save.";
        return result;
    }

    const LONGLONG startHns = SecondsToHns(request.startSeconds);
    const LONGLONG endHns = SecondsToHns(request.endSeconds);

    ComPtr<IMFSourceReader> reader;
    HRESULT hr = OpenSourceReader(request.inputPath.c_str(), true, true, &reader);
    if (FAILED(hr)) {
        result.message = FailText(L"Couldn't open the video", hr);
        return result;
    }

    DWORD videoIndex = MAXDWORD;
    DWORD audioIndex = MAXDWORD;
    if (!FindStreams(reader.Get(), videoIndex, audioIndex)) {
        result.message = L"This file has no video stream.";
        return result;
    }

    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    reader->SetStreamSelection(videoIndex, TRUE);

    ComPtr<IMFMediaType> nativeVideo;
    hr = reader->GetNativeMediaType(videoIndex, 0, &nativeVideo);
    if (FAILED(hr)) {
        result.message = FailText(L"Couldn't read the video format", hr);
        return result;
    }

    UINT32 width = 0;
    UINT32 height = 0;
    MFGetAttributeSize(nativeVideo.Get(), MF_MT_FRAME_SIZE, &width, &height);
    if (width < 2 || height < 2) {
        result.message = L"This video has an unsupported frame size.";
        return result;
    }
    const UINT32 evenWidth = width & ~1u;
    const UINT32 evenHeight = height & ~1u;

    UINT32 fpsNum = 30;
    UINT32 fpsDen = 1;
    MFGetAttributeRatio(nativeVideo.Get(), MF_MT_FRAME_RATE, &fpsNum, &fpsDen);
    if (fpsNum == 0 || fpsDen == 0 || fpsNum / fpsDen > 240) {
        fpsNum = 30;
        fpsDen = 1;
    }
    UINT32 parNum = 1;
    UINT32 parDen = 1;
    MFGetAttributeRatio(nativeVideo.Get(), MF_MT_PIXEL_ASPECT_RATIO, &parNum, &parDen);
    if (parNum == 0 || parDen == 0) {
        parNum = 1;
        parDen = 1;
    }
    UINT32 rotation = MFVideoRotationFormat_0;
    nativeVideo->GetUINT32(MF_MT_VIDEO_ROTATION, &rotation);

    hr = RequestVideo(reader.Get(), videoIndex, MFVideoFormat_NV12, evenWidth, evenHeight);
    if (FAILED(hr)) {
        hr = RequestVideo(reader.Get(), videoIndex, MFVideoFormat_NV12, 0, 0);
    }
    if (FAILED(hr)) {
        hr = RequestVideo(reader.Get(), videoIndex, MFVideoFormat_RGB32, evenWidth, evenHeight);
    }
    if (FAILED(hr)) {
        result.message = FailText(L"Couldn't decode the video", hr);
        return result;
    }

    ComPtr<IMFMediaType> currentVideo;
    hr = reader->GetCurrentMediaType(videoIndex, &currentVideo);
    if (FAILED(hr)) {
        result.message = FailText(L"Couldn't decode the video", hr);
        return result;
    }
    UINT32 outWidth = evenWidth;
    UINT32 outHeight = evenHeight;
    MFGetAttributeSize(currentVideo.Get(), MF_MT_FRAME_SIZE, &outWidth, &outHeight);
    if (outWidth < 2 || outHeight < 2) {
        result.message = L"This video has an unsupported frame size.";
        return result;
    }

    PreparedAudio audio;
    const bool wantAudio = !request.stripAudio && audioIndex != MAXDWORD;
    if (wantAudio) {
        hr = PrepareAudio(request.inputPath, audio);
        if (hr == S_FALSE) {
            audio.reader.Reset();
        } else if (FAILED(hr)) {
            result.message = FailText(L"Couldn't decode the audio. Use Strip Audio to save the video without it", hr);
            return result;
        }
    }
    const bool writeAudio = wantAudio && audio.reader && audio.inputType;

    if (Cancelled(request)) {
        result.cancelled = true;
        result.message = L"Export cancelled.";
        return result;
    }

    ComPtr<IMFAttributes> writerAttributes;
    hr = MFCreateAttributes(&writerAttributes, 3);
    if (FAILED(hr)) {
        result.message = FailText(L"Couldn't create the output file", hr);
        return result;
    }
    writerAttributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
    writerAttributes->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    writerAttributes->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);

    ComPtr<IMFSinkWriter> writer;
    hr = MFCreateSinkWriterFromURL(request.outputPath.c_str(), nullptr, writerAttributes.Get(), &writer);
    if (FAILED(hr)) {
        result.message = FailText(L"Couldn't create the output file", hr);
        return result;
    }

    auto discardOutput = [&]() {
        writer.Reset();
        DeleteFileW(request.outputPath.c_str());
    };

    ComPtr<IMFMediaType> videoOut;
    hr = MFCreateMediaType(&videoOut);
    if (FAILED(hr)) {
        discardOutput();
        result.message = FailText(L"Couldn't configure H.264 output", hr);
        return result;
    }
    videoOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    videoOut->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    const UINT64 pixels = static_cast<UINT64>(outWidth) * outHeight;
    UINT32 bitrate = static_cast<UINT32>(std::min<UINT64>(pixels * 4, 20000000ULL));
    if (bitrate < 800000) {
        bitrate = 800000;
    }
    videoOut->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
    MFSetAttributeSize(videoOut.Get(), MF_MT_FRAME_SIZE, outWidth, outHeight);
    MFSetAttributeRatio(videoOut.Get(), MF_MT_FRAME_RATE, fpsNum, fpsDen);
    MFSetAttributeRatio(videoOut.Get(), MF_MT_PIXEL_ASPECT_RATIO, parNum, parDen);
    videoOut->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    videoOut->SetUINT32(MF_MT_MPEG2_PROFILE, kH264ProfileMain);
    if (rotation == MFVideoRotationFormat_90 || rotation == MFVideoRotationFormat_180 ||
        rotation == MFVideoRotationFormat_270) {
        videoOut->SetUINT32(MF_MT_VIDEO_ROTATION, rotation);
    }

    DWORD writerVideo = 0;
    hr = writer->AddStream(videoOut.Get(), &writerVideo);
    if (FAILED(hr)) {
        videoOut->DeleteItem(MF_MT_MPEG2_PROFILE);
        hr = writer->AddStream(videoOut.Get(), &writerVideo);
    }
    if (FAILED(hr)) {
        discardOutput();
        result.message = FailText(L"Couldn't start the H.264 encoder", hr);
        return result;
    }
    hr = writer->SetInputMediaType(writerVideo, currentVideo.Get(), nullptr);
    if (FAILED(hr)) {
        discardOutput();
        result.message = FailText(L"Couldn't match the video format to the encoder", hr);
        return result;
    }

    DWORD writerAudio = 0;
    if (writeAudio) {
        ComPtr<IMFMediaType> audioOut;
        if (audio.compressed) {
            hr = CloneMediaType(audio.inputType.Get(), &audioOut);
        } else {
            hr = MFCreateMediaType(&audioOut);
            if (SUCCEEDED(hr)) {
                const UINT32 outputChannels = audio.channels == 1 ? 1u : 2u;
                audioOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                audioOut->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
                audioOut->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, outputChannels);
                audioOut->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, NearestAacRate(audio.sampleRate));
                audioOut->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                audioOut->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, outputChannels >= 2 ? 16000u : 10000u);
            }
        }
        if (FAILED(hr)) {
            discardOutput();
            result.message = FailText(L"Couldn't configure AAC audio", hr);
            return result;
        }
        hr = writer->AddStream(audioOut.Get(), &writerAudio);
        if (FAILED(hr)) {
            discardOutput();
            result.message = FailText(audio.compressed ? L"Couldn't copy the audio into the MP4" : L"Couldn't start the AAC encoder", hr);
            return result;
        }
        hr = writer->SetInputMediaType(writerAudio, audio.inputType.Get(), nullptr);
        if (FAILED(hr)) {
            discardOutput();
            result.message = FailText(audio.compressed ? L"Couldn't copy the audio into the MP4" : L"Couldn't match the audio format to the encoder", hr);
            return result;
        }
    }

    hr = writer->BeginWriting();
    if (FAILED(hr)) {
        discardOutput();
        result.message = FailText(L"Couldn't start writing the MP4", hr);
        return result;
    }

    ReportProgress(request, 0);
    reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    reader->SetStreamSelection(videoIndex, TRUE);
    const LONGLONG frameDuration = 10000000LL * static_cast<LONGLONG>(fpsDen) / static_cast<LONGLONG>(fpsNum);
    const int videoProgressEnd = writeAudio ? 92 : 99;
    hr = PumpStream(request, reader.Get(), writer.Get(), videoIndex, writerVideo, startHns, endHns, false, false, 0, 0,
                    frameDuration, 0, videoProgressEnd, true, result);
    if (FAILED(hr)) {
        discardOutput();
        return result;
    }

    if (writeAudio) {
        ReportProgress(request, 93);
        hr = PumpStream(request, audio.reader.Get(), writer.Get(), audio.index, writerAudio, startHns, endHns, true,
                        !audio.compressed, audio.bytesPerSecond, audio.blockAlign, 0, 93, 99, false, result);
        if (FAILED(hr)) {
            discardOutput();
            return result;
        }
    }

    hr = writer->Finalize();
    if (FAILED(hr)) {
        discardOutput();
        result.message = FailText(L"Couldn't finish the MP4", hr);
        return result;
    }
    writer.Reset();
    ReportProgress(request, 100);
    result.ok = true;
    result.message = request.outputPath;
    return result;
}

ProbeInfo ProbeMp4(const std::wstring& path) {
    ProbeInfo info;
    ComPtr<IMFSourceReader> reader;
    HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader);
    if (FAILED(hr)) {
        info.message = FailText(L"Couldn't open the video", hr);
        return info;
    }

    DWORD videoIndex = MAXDWORD;
    DWORD audioIndex = MAXDWORD;
    if (!FindStreams(reader.Get(), videoIndex, audioIndex)) {
        info.message = L"This file has no video stream.";
        return info;
    }
    info.hasAudio = audioIndex != MAXDWORD;

    PROPVARIANT duration{};
    hr = reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &duration);
    if (SUCCEEDED(hr) && (duration.vt == VT_I8 || duration.vt == VT_UI8) && duration.hVal.QuadPart > 0) {
        info.duration = static_cast<double>(duration.hVal.QuadPart) / 10000000.0;
    }
    PropVariantClear(&duration);

    if (!(info.duration > 0)) {
        reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        reader->SetStreamSelection(videoIndex, TRUE);
        LONGLONG lastEnd = 0;
        for (;;) {
            DWORD flags = 0;
            LONGLONG timestamp = 0;
            ComPtr<IMFSample> sample;
            hr = reader->ReadSample(videoIndex, 0, nullptr, &flags, &timestamp, &sample);
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) {
                break;
            }
            if (!sample) {
                continue;
            }
            LONGLONG sampleTime = timestamp;
            LONGLONG sampleDuration = 0;
            sample->GetSampleTime(&sampleTime);
            sample->GetSampleDuration(&sampleDuration);
            const LONGLONG end = sampleTime + (sampleDuration > 0 ? sampleDuration : 0);
            if (end > lastEnd) {
                lastEnd = end;
            }
        }
        if (lastEnd > 0) {
            info.duration = static_cast<double>(lastEnd) / 10000000.0;
        }
    }

    info.ok = info.duration > 0;
    if (!info.ok) {
        info.message = L"Couldn't read the video duration.";
    }
    return info;
}

ExportResult WriteTestClip(const std::wstring& path, double seconds) {
    ExportResult result;
    if (!(seconds > 0.2)) {
        result.message = L"Test clip is too short.";
        return result;
    }

    constexpr UINT32 kWidth = 320;
    constexpr UINT32 kHeight = 240;
    constexpr UINT32 kFps = 30;
    constexpr UINT32 kRate = 44100;
    constexpr UINT32 kChannels = 2;

    ComPtr<IMFAttributes> attributes;
    HRESULT hr = MFCreateAttributes(&attributes, 2);
    if (FAILED(hr)) {
        result.message = FailText(L"Couldn't create a test clip", hr);
        return result;
    }
    attributes->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
    attributes->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);

    ComPtr<IMFSinkWriter> writer;
    hr = MFCreateSinkWriterFromURL(path.c_str(), nullptr, attributes.Get(), &writer);
    if (FAILED(hr)) {
        result.message = FailText(L"Couldn't create a test clip", hr);
        return result;
    }
    auto discard = [&]() {
        writer.Reset();
        DeleteFileW(path.c_str());
    };

    ComPtr<IMFMediaType> videoOut;
    MFCreateMediaType(&videoOut);
    videoOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    videoOut->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    videoOut->SetUINT32(MF_MT_AVG_BITRATE, 1000000);
    MFSetAttributeSize(videoOut.Get(), MF_MT_FRAME_SIZE, kWidth, kHeight);
    MFSetAttributeRatio(videoOut.Get(), MF_MT_FRAME_RATE, kFps, 1);
    MFSetAttributeRatio(videoOut.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    videoOut->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    DWORD videoStream = 0;
    hr = writer->AddStream(videoOut.Get(), &videoStream);
    if (FAILED(hr)) {
        discard();
        result.message = FailText(L"Couldn't start the H.264 encoder", hr);
        return result;
    }

    ComPtr<IMFMediaType> videoIn;
    MFCreateMediaType(&videoIn);
    videoIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    videoIn->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    MFSetAttributeSize(videoIn.Get(), MF_MT_FRAME_SIZE, kWidth, kHeight);
    MFSetAttributeRatio(videoIn.Get(), MF_MT_FRAME_RATE, kFps, 1);
    MFSetAttributeRatio(videoIn.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    videoIn->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    videoIn->SetUINT32(MF_MT_DEFAULT_STRIDE, kWidth);
    hr = writer->SetInputMediaType(videoStream, videoIn.Get(), nullptr);
    if (FAILED(hr)) {
        discard();
        result.message = FailText(L"Couldn't configure the test video", hr);
        return result;
    }

    ComPtr<IMFMediaType> audioOut;
    MFCreateMediaType(&audioOut);
    audioOut->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    audioOut->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    audioOut->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, kChannels);
    audioOut->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate);
    audioOut->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    audioOut->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16000);
    DWORD audioStream = 0;
    hr = writer->AddStream(audioOut.Get(), &audioStream);
    if (FAILED(hr)) {
        discard();
        result.message = FailText(L"Couldn't start the AAC encoder", hr);
        return result;
    }

    ComPtr<IMFMediaType> audioIn;
    MFCreateMediaType(&audioIn);
    audioIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    audioIn->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    audioIn->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, kChannels);
    audioIn->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate);
    audioIn->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    audioIn->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, kChannels * 2);
    audioIn->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kRate * kChannels * 2);
    hr = writer->SetInputMediaType(audioStream, audioIn.Get(), nullptr);
    if (FAILED(hr)) {
        discard();
        result.message = FailText(L"Couldn't configure the test audio", hr);
        return result;
    }

    hr = writer->BeginWriting();
    if (FAILED(hr)) {
        discard();
        result.message = FailText(L"Couldn't start the test clip", hr);
        return result;
    }

    const int frameCount = static_cast<int>(seconds * kFps);
    const DWORD nv12Size = kWidth * kHeight * 3 / 2;
    const UINT32 audioSamplesPerFrame = kRate / kFps;
    const DWORD audioBytes = audioSamplesPerFrame * kChannels * sizeof(short);
    LONGLONG audioSampleIndex = 0;

    for (int frame = 0; frame < frameCount; ++frame) {
        ComPtr<IMFMediaBuffer> videoBuffer;
        hr = MFCreateMemoryBuffer(nv12Size, &videoBuffer);
        if (FAILED(hr)) {
            break;
        }
        BYTE* bytes = nullptr;
        hr = videoBuffer->Lock(&bytes, nullptr, nullptr);
        if (FAILED(hr)) {
            break;
        }
        const BYTE luma = static_cast<BYTE>(40 + (frame * 180 / frameCount));
        memset(bytes, luma, kWidth * kHeight);
        memset(bytes + kWidth * kHeight, 128, kWidth * kHeight / 2);
        videoBuffer->Unlock();
        videoBuffer->SetCurrentLength(nv12Size);

        ComPtr<IMFSample> videoSample;
        MFCreateSample(&videoSample);
        videoSample->AddBuffer(videoBuffer.Get());
        const LONGLONG frameTicks = 10000000LL / kFps;
        videoSample->SetSampleTime(frame * frameTicks);
        videoSample->SetSampleDuration(frameTicks);
        hr = writer->WriteSample(videoStream, videoSample.Get());
        if (FAILED(hr)) {
            break;
        }

        ComPtr<IMFMediaBuffer> audioBuffer;
        hr = MFCreateMemoryBuffer(audioBytes, &audioBuffer);
        if (FAILED(hr)) {
            break;
        }
        short* pcm = nullptr;
        hr = audioBuffer->Lock(reinterpret_cast<BYTE**>(&pcm), nullptr, nullptr);
        if (FAILED(hr)) {
            break;
        }
        for (UINT32 i = 0; i < audioSamplesPerFrame; ++i) {
            const double t = static_cast<double>(audioSampleIndex++) / kRate;
            const short sample = static_cast<short>(std::sin(t * 440.0 * 6.28318530718) * 8000.0);
            pcm[i * 2] = sample;
            pcm[i * 2 + 1] = sample;
        }
        audioBuffer->Unlock();
        audioBuffer->SetCurrentLength(audioBytes);

        ComPtr<IMFSample> audioSample;
        MFCreateSample(&audioSample);
        audioSample->AddBuffer(audioBuffer.Get());
        const LONGLONG audioTicks = 10000000LL * audioSamplesPerFrame / kRate;
        audioSample->SetSampleTime(frame * audioTicks);
        audioSample->SetSampleDuration(audioTicks);
        hr = writer->WriteSample(audioStream, audioSample.Get());
        if (FAILED(hr)) {
            break;
        }
    }

    if (FAILED(hr)) {
        discard();
        result.message = FailText(L"Couldn't write the test clip", hr);
        return result;
    }
    hr = writer->Finalize();
    if (FAILED(hr)) {
        discard();
        result.message = FailText(L"Couldn't finish the test clip", hr);
        return result;
    }
    result.ok = true;
    result.message = path;
    return result;
}
