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
#include <cstdint>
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

HRESULT MakeS16Type(UINT32 rate, UINT32 channels, IMFMediaType** type) {
    ComPtr<IMFMediaType> mediaType;
    HRESULT hr = MFCreateMediaType(&mediaType);
    if (FAILED(hr)) {
        return hr;
    }
    const UINT32 outputChannels = channels == 1 ? 1u : 2u;
    mediaType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    mediaType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    mediaType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
    mediaType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, outputChannels);
    mediaType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    mediaType->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, outputChannels * 2);
    mediaType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, rate * outputChannels * 2);
    *type = mediaType.Detach();
    return S_OK;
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
    case 0x00FF:      // WAVE_FORMAT_RAW_AAC1
    case 0x1600:      // WAVE_FORMAT_MPEG_ADTS_AAC
    case 0x1601:      // WAVE_FORMAT_MPEG_RAW_AAC
    case 0x1602:      // WAVE_FORMAT_MPEG_LOAS
    case 0x1610:      // WAVE_FORMAT_MPEG_HEAAC
    case 0xA106:      // WAVE_FORMAT_MPEG4_AAC
    case 0x6134706D:  // 'mp4a'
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

struct AudioConvert {
    UINT32 channels = 0;
    UINT32 bits = 0;
    UINT32 blockAlign = 0;
    UINT32 outChannels = 0;
    bool isFloat = false;
};

struct PreparedAudio {
    ComPtr<IMFSourceReader> reader;
    DWORD index = 0;
    ComPtr<IMFMediaType> inputType;
    bool compressed = false;
    bool decodeFailed = false;
    HRESULT failure = E_FAIL;
    UINT32 sampleRate = 0;
    UINT32 channels = 0;
    UINT32 bytesPerSecond = 0;
    UINT32 blockAlign = 0;
    bool convertPcm = false;
    AudioConvert sourcePcm{};
};

bool IsUncompressedAudio(const GUID& subtype) {
    return subtype == MFAudioFormat_PCM || subtype == MFAudioFormat_Float;
}

// S_FALSE means that stream is not audio.
HRESULT OpenAudioReader(const std::wstring& path, DWORD audioIndex, PreparedAudio& audio) {
    audio = PreparedAudio{};
    HRESULT hr = OpenSourceReader(path.c_str(), false, false, &audio.reader);
    if (FAILED(hr)) {
        return hr;
    }

    ComPtr<IMFMediaType> type;
    hr = audio.reader->GetNativeMediaType(audioIndex, 0, &type);
    if (FAILED(hr)) {
        audio.reader.Reset();
        return hr;
    }
    GUID major = GUID_NULL;
    type->GetGUID(MF_MT_MAJOR_TYPE, &major);
    if (major != MFMediaType_Audio) {
        audio.reader.Reset();
        return S_FALSE;
    }

    audio.index = audioIndex;
    audio.reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE);
    audio.reader->SetStreamSelection(audioIndex, TRUE);
    return S_OK;
}

// The reader is already producing PCM or float. The AAC encoder receives 16-bit mono or stereo.
HRESULT UseCurrentDecoded(PreparedAudio& audio) {
    ComPtr<IMFMediaType> current;
    HRESULT hr = audio.reader->GetCurrentMediaType(audio.index, &current);
    if (FAILED(hr)) {
        return hr;
    }

    GUID subtype = GUID_NULL;
    current->GetGUID(MF_MT_SUBTYPE, &subtype);
    const bool isFloat = subtype == MFAudioFormat_Float;
    if (!IsUncompressedAudio(subtype)) {
        return E_FAIL;
    }

    UINT32 rate = 0;
    UINT32 channels = 0;
    UINT32 bytesPerSecond = 0;
    UINT32 blockAlign = 0;
    UINT32 bits = 0;
    ReadAudioLayout(current.Get(), rate, channels, bytesPerSecond, blockAlign);
    current->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bits);
    if (rate == 0 || channels == 0) {
        return E_FAIL;
    }
    if (bits == 0) {
        if (isFloat) {
            bits = 32;
        } else if (blockAlign % channels == 0) {
            bits = (blockAlign / channels) * 8;
        }
    }
    if (bits != 8 && bits != 16 && bits != 24 && bits != 32) {
        return E_FAIL;
    }
    if (blockAlign == 0) {
        blockAlign = channels * (bits / 8);
    }
    if (blockAlign < channels || blockAlign % channels != 0) {
        return E_FAIL;
    }
    const UINT32 stride = blockAlign / channels;
    const UINT32 width = isFloat ? 4u : bits / 8;
    if (stride < width) {
        return E_FAIL;
    }

    const UINT32 outChannels = channels == 1 ? 1u : 2u;
    const bool packedS16 = !isFloat && bits == 16 && channels <= 2 && blockAlign == channels * 2;
    if (!packedS16) {
        audio.convertPcm = true;
        audio.sourcePcm.channels = channels;
        audio.sourcePcm.bits = bits;
        audio.sourcePcm.blockAlign = blockAlign;
        audio.sourcePcm.outChannels = outChannels;
        audio.sourcePcm.isFloat = isFloat;
    }

    audio.sampleRate = rate;
    audio.channels = outChannels;
    audio.blockAlign = outChannels * 2;
    audio.bytesPerSecond = rate * audio.blockAlign;
    audio.compressed = false;
    IMFMediaType* raw = nullptr;
    hr = MakeS16Type(rate, outChannels, &raw);
    if (FAILED(hr)) {
        return hr;
    }
    audio.inputType.Attach(raw);
    return S_OK;
}

// S_FALSE means this stream is not audio. A failed HRESULT means this stream could not be read.
HRESULT PrepareAudioIndex(const std::wstring& path, DWORD audioIndex, PreparedAudio& audio) {
    PreparedAudio probe;
    HRESULT hr = OpenAudioReader(path, audioIndex, probe);
    if (hr != S_OK) {
        return hr;
    }

    ComPtr<IMFMediaType> native;
    ComPtr<IMFMediaType> uncompressed;
    GUID nativeSubtype = GUID_NULL;
    for (DWORD typeIndex = 0; typeIndex < 8; ++typeIndex) {
        ComPtr<IMFMediaType> type;
        const HRESULT typeHr = probe.reader->GetNativeMediaType(probe.index, typeIndex, &type);
        if (FAILED(typeHr)) {
            break;
        }
        GUID subtype = GUID_NULL;
        type->GetGUID(MF_MT_SUBTYPE, &subtype);
        if (!native) {
            native = type;
            nativeSubtype = subtype;
        }
        if (!uncompressed && IsUncompressedAudio(subtype)) {
            uncompressed = type;
        }
    }
    probe.reader.Reset();
    if (!native) {
        return E_FAIL;
    }

    if (uncompressed) {
        PreparedAudio pcm;
        hr = OpenAudioReader(path, audioIndex, pcm);
        if (hr != S_OK) {
            return hr;
        }
        HRESULT setHr = pcm.reader->SetCurrentMediaType(pcm.index, nullptr, uncompressed.Get());
        if (FAILED(setHr)) {
            pcm.reader.Reset();
            if (!IsUncompressedAudio(nativeSubtype)) {
                setHr = E_FAIL;
            } else {
                hr = OpenAudioReader(path, audioIndex, pcm);
                if (hr != S_OK) {
                    return hr;
                }
                setHr = S_OK;
            }
        }
        if (SUCCEEDED(setHr)) {
            hr = UseCurrentDecoded(pcm);
            if (SUCCEEDED(hr)) {
                audio = std::move(pcm);
                return S_OK;
            }
        }
    }

    HRESULT decodeHr = E_FAIL;
    const GUID decodedFormats[] = {MFAudioFormat_PCM, MFAudioFormat_Float};
    for (const GUID& format : decodedFormats) {
        PreparedAudio attempt;
        hr = OpenAudioReader(path, audioIndex, attempt);
        if (hr != S_OK) {
            return hr;
        }
        ComPtr<IMFMediaType> wanted;
        hr = MFCreateMediaType(&wanted);
        if (FAILED(hr)) {
            return hr;
        }
        wanted->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        wanted->SetGUID(MF_MT_SUBTYPE, format);
        decodeHr = attempt.reader->SetCurrentMediaType(attempt.index, nullptr, wanted.Get());
        if (FAILED(decodeHr)) {
            continue;
        }
        hr = UseCurrentDecoded(attempt);
        if (SUCCEEDED(hr)) {
            audio = std::move(attempt);
            return S_OK;
        }
        decodeHr = hr;
    }

    if (!IsAacSubtype(nativeSubtype)) {
        return FAILED(decodeHr) ? decodeHr : static_cast<HRESULT>(MF_E_TOPO_CODEC_NOT_FOUND);
    }

    // AAC packets can be copied when Windows has no decoder for this profile.
    hr = OpenAudioReader(path, audioIndex, audio);
    if (hr != S_OK) {
        return hr;
    }
    audio.inputType = native;
    audio.compressed = true;
    audio.failure = FAILED(decodeHr) ? decodeHr : static_cast<HRESULT>(MF_E_TOPO_CODEC_NOT_FOUND);
    ReadAudioLayout(native.Get(), audio.sampleRate, audio.channels, audio.bytesPerSecond, audio.blockAlign);
    if (audio.channels == 0) {
        audio.channels = 2;
    }
    return S_OK;
}

// Phone videos can carry a stereo AAC track plus a spatial track Windows cannot decode.
// The first audio stream is not always the one to keep.
HRESULT PrepareAudio(const std::wstring& path, PreparedAudio& audio) {
    ComPtr<IMFSourceReader> reader;
    HRESULT hr = OpenSourceReader(path.c_str(), false, false, &reader);
    if (FAILED(hr)) {
        return hr;
    }

    std::vector<DWORD> audioStreams;
    for (DWORD index = 0; index < 16; ++index) {
        ComPtr<IMFMediaType> type;
        const HRESULT typeHr = reader->GetNativeMediaType(index, 0, &type);
        if (typeHr == MF_E_INVALIDSTREAMNUMBER) {
            break;
        }
        if (FAILED(typeHr)) {
            continue;
        }
        GUID major = GUID_NULL;
        type->GetGUID(MF_MT_MAJOR_TYPE, &major);
        if (major == MFMediaType_Audio) {
            audioStreams.push_back(index);
        }
    }
    reader.Reset();
    if (audioStreams.empty()) {
        return S_FALSE;
    }

    HRESULT last = MF_E_TOPO_CODEC_NOT_FOUND;
    for (DWORD index : audioStreams) {
        hr = PrepareAudioIndex(path, index, audio);
        if (hr == S_OK) {
            return S_OK;
        }
        if (FAILED(hr)) {
            last = hr;
        }
    }
    return last;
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

int16_t ReadPcmChannel(const BYTE* sample, UINT32 bits, bool isFloat) {
    if (isFloat) {
        float value = 0;
        memcpy(&value, sample, sizeof(value));
        if (!std::isfinite(value)) {
            return 0;
        }
        value = std::clamp(value, -1.0f, 1.0f);
        return static_cast<int16_t>(std::lrint(value * 32767.0f));
    }
    if (bits == 8) {
        return static_cast<int16_t>((static_cast<int>(sample[0]) - 128) << 8);
    }
    if (bits == 16) {
        int16_t value = 0;
        memcpy(&value, sample, sizeof(value));
        return value;
    }
    if (bits == 24) {
        int value = sample[0] | (sample[1] << 8) | (sample[2] << 16);
        if (value & 0x800000) {
            value |= ~0xFFFFFF;
        }
        return static_cast<int16_t>(value >> 8);
    }
    int32_t value = 0;
    memcpy(&value, sample, sizeof(value));
    return static_cast<int16_t>(value >> 16);
}

HRESULT ConvertSampleToS16(IMFSample* sample, const AudioConvert& convert) {
    if (convert.channels == 0 || convert.blockAlign < convert.channels || convert.blockAlign % convert.channels != 0 ||
        convert.outChannels == 0) {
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

    const DWORD frames = length / convert.blockAlign;
    const DWORD outBytes = frames * convert.outChannels * 2;
    const UINT32 stride = convert.blockAlign / convert.channels;
    ComPtr<IMFMediaBuffer> converted;
    hr = MFCreateMemoryBuffer(outBytes == 0 ? 2u : outBytes, &converted);
    if (FAILED(hr)) {
        buffer->Unlock();
        return hr;
    }
    BYTE* dest = nullptr;
    hr = converted->Lock(&dest, nullptr, nullptr);
    if (FAILED(hr)) {
        buffer->Unlock();
        return hr;
    }
    for (DWORD frame = 0; frame < frames; ++frame) {
        const BYTE* src = data + static_cast<size_t>(frame) * convert.blockAlign;
        int16_t* out = reinterpret_cast<int16_t*>(dest + static_cast<size_t>(frame) * convert.outChannels * 2);
        const int16_t first = ReadPcmChannel(src, convert.bits, convert.isFloat);
        if (convert.outChannels == 1) {
            out[0] = first;
            continue;
        }
        const int16_t second =
            convert.channels > 1 ? ReadPcmChannel(src + stride, convert.bits, convert.isFloat) : first;
        out[0] = first;
        out[1] = second;
    }
    converted->Unlock();
    converted->SetCurrentLength(outBytes);
    buffer->Unlock();
    hr = sample->RemoveAllBuffers();
    if (FAILED(hr)) {
        return hr;
    }
    return sample->AddBuffer(converted.Get());
}

struct Outgoing {
    IMFSourceReader* reader = nullptr;
    IMFSinkWriter* writer = nullptr;
    DWORD readerIndex = 0;
    DWORD writerIndex = 0;
    bool isAudio = false;
    bool trimAudio = false;
    bool required = false;
    bool done = false;
    bool wrote = false;
    int emptyReads = 0;
    UINT32 bytesPerSecond = 0;
    UINT32 blockAlign = 0;
    LONGLONG defaultDuration = 0;
    const AudioConvert* convert = nullptr;
    ComPtr<IMFSample> sample;
};

HRESULT PullSample(const ExportRequest& request, Outgoing& stream, LONGLONG startHns, LONGLONG endHns,
                   ExportResult& result) {
    if (stream.done) {
        return S_OK;
    }
    stream.sample.Reset();
    while (!Cancelled(request)) {
        DWORD flags = 0;
        LONGLONG stamp = 0;
        ComPtr<IMFSample> sample;
        const HRESULT hr =
            stream.reader->ReadSample(stream.readerIndex, 0, nullptr, &flags, &stamp, &sample);
        if (FAILED(hr)) {
            result.message = FailText(L"Couldn't read a frame", hr);
            return hr;
        }
        if (flags & MF_SOURCE_READERF_ERROR) {
            result.message = L"The source video stopped decoding.";
            return E_FAIL;
        }
        if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) || (flags & MF_SOURCE_READERF_STREAMTICK && stamp >= endHns)) {
            stream.done = true;
            if (stream.required && !stream.wrote) {
                result.message = L"No video frames were found in the selected range.";
                return E_FAIL;
            }
            return S_OK;
        }
        if (!sample) {
            if (++stream.emptyReads > 32) {
                stream.done = true;
                if (stream.required && !stream.wrote) {
                    result.message = L"No video frames were found in the selected range.";
                    return E_FAIL;
                }
                return S_OK;
            }
            continue;
        }
        stream.emptyReads = 0;

        if (stream.convert != nullptr) {
            const HRESULT convertHr = ConvertSampleToS16(sample.Get(), *stream.convert);
            if (FAILED(convertHr)) {
                result.message = FailText(L"Couldn't convert the audio", convertHr);
                return convertHr;
            }
        }

        bool stop = false;
        const HRESULT fitHr = FitSample(sample.Get(), startHns, endHns, stream.isAudio, stream.trimAudio,
                                        stream.bytesPerSecond, stream.blockAlign, stream.defaultDuration, stop);
        if (FAILED(fitHr)) {
            result.message = FailText(L"Couldn't trim a sample", fitHr);
            return fitHr;
        }
        if (stop) {
            stream.done = true;
            if (stream.required && !stream.wrote) {
                result.message = L"No video frames were found in the selected range.";
                return E_FAIL;
            }
            return S_OK;
        }
        if (fitHr == S_FALSE) {
            continue;
        }
        stream.sample = sample;
        return S_OK;
    }

    result.cancelled = true;
    result.message = L"Export cancelled.";
    return E_ABORT;
}

LONGLONG SampleTime(IMFSample* sample) {
    LONGLONG timestamp = 0;
    if (sample == nullptr || FAILED(sample->GetSampleTime(&timestamp)) || timestamp < 0) {
        return 0;
    }
    return timestamp;
}

// Video and audio are written in timestamp order. Writing one stream to the end first
// makes the MP4 sink block forever while it waits for the other stream.
HRESULT WriteInterleaved(const ExportRequest& request, Outgoing& video, Outgoing* audio, LONGLONG startHns,
                         LONGLONG endHns, ExportResult& result) {
    HRESULT hr = SeekTo(video.reader, startHns);
    if (FAILED(hr)) {
        result.message = FailText(L"Couldn't seek to the crop start", hr);
        return hr;
    }
    if (audio != nullptr) {
        hr = SeekTo(audio->reader, startHns);
        if (FAILED(hr)) {
            result.message = FailText(L"Couldn't seek to the crop start", hr);
            return hr;
        }
    }

    hr = PullSample(request, video, startHns, endHns, result);
    if (FAILED(hr)) {
        return hr;
    }
    if (audio != nullptr) {
        hr = PullSample(request, *audio, startHns, endHns, result);
        if (FAILED(hr)) {
            return hr;
        }
    }

    int lastPercent = 0;
    const double span = static_cast<double>(endHns - startHns);
    while (!Cancelled(request)) {
        Outgoing* pick = nullptr;
        if (video.sample && audio != nullptr && audio->sample) {
            pick = SampleTime(video.sample.Get()) <= SampleTime(audio->sample.Get()) ? &video : audio;
        } else if (video.sample) {
            pick = &video;
        } else if (audio != nullptr && audio->sample) {
            pick = audio;
        } else {
            break;
        }

        if (!pick->wrote) {
            pick->sample->SetUINT32(MFSampleExtension_Discontinuity, TRUE);
            if (!pick->isAudio) {
                pick->sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
            }
        }
        hr = pick->writer->WriteSample(pick->writerIndex, pick->sample.Get());
        if (FAILED(hr)) {
            result.message = FailText(pick->isAudio ? L"Couldn't write audio" : L"Couldn't write video", hr);
            return hr;
        }
        pick->wrote = true;

        if (span > 0) {
            const int percent = static_cast<int>((static_cast<double>(SampleTime(pick->sample.Get())) / span) * 98.0);
            if (percent != lastPercent) {
                lastPercent = percent;
                ReportProgress(request, percent < 0 ? 0 : percent);
            }
        }
        pick->sample.Reset();
        hr = PullSample(request, *pick, startHns, endHns, result);
        if (FAILED(hr)) {
            return hr;
        }
    }

    if (Cancelled(request)) {
        result.cancelled = true;
        result.message = L"Export cancelled.";
        return E_ABORT;
    }
    if (video.required && !video.wrote) {
        result.message = L"No video frames were found in the selected range.";
        return E_FAIL;
    }
    return S_OK;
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
    // Hardware H.264 encoders finish their work in Finalize and can wait forever on this thread.
    writerAttributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, FALSE);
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
            if (audio.compressed && audio.decodeFailed) {
                result.message = FailText(L"Couldn't decode the audio. Use Strip Audio to save the video without it", audio.failure);
            } else {
                result.message =
                    FailText(audio.compressed ? L"Couldn't copy the audio into the MP4" : L"Couldn't start the AAC encoder", hr);
            }
            return result;
        }
        hr = writer->SetInputMediaType(writerAudio, audio.inputType.Get(), nullptr);
        if (FAILED(hr)) {
            discardOutput();
            if (audio.compressed && audio.decodeFailed) {
                result.message = FailText(L"Couldn't decode the audio. Use Strip Audio to save the video without it", audio.failure);
            } else {
                result.message = FailText(
                    audio.compressed ? L"Couldn't copy the audio into the MP4" : L"Couldn't match the audio format to the encoder", hr);
            }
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

    Outgoing videoStream;
    videoStream.reader = reader.Get();
    videoStream.writer = writer.Get();
    videoStream.readerIndex = videoIndex;
    videoStream.writerIndex = writerVideo;
    videoStream.required = true;
    videoStream.defaultDuration = frameDuration;

    Outgoing audioStream;
    if (writeAudio) {
        audioStream.reader = audio.reader.Get();
        audioStream.writer = writer.Get();
        audioStream.readerIndex = audio.index;
        audioStream.writerIndex = writerAudio;
        audioStream.isAudio = true;
        audioStream.trimAudio = !audio.compressed;
        audioStream.bytesPerSecond = audio.bytesPerSecond;
        audioStream.blockAlign = audio.blockAlign;
        audioStream.convert = audio.convertPcm ? &audio.sourcePcm : nullptr;
    }

    hr = WriteInterleaved(request, videoStream, writeAudio ? &audioStream : nullptr, startHns, endHns, result);
    if (FAILED(hr)) {
        discardOutput();
        return result;
    }

    writer->NotifyEndOfSegment(writerVideo);
    if (writeAudio) {
        writer->NotifyEndOfSegment(writerAudio);
    }
    ReportProgress(request, 99);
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
