#pragma once
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace decoder_test {
inline void check(HRESULT result, const char* operation) {
    if (FAILED(result)) {
        std::ostringstream text;
        text << operation << " 0x" << std::hex << static_cast<uint32_t>(result);
        throw std::runtime_error(text.str());
    }
}
template <class T> struct Ref {
    T* p = nullptr;
    ~Ref() {
        if (p)
            p->Release();
    }
    T* operator->() {
        return p;
    }
};
// Use Microsoft's installed FLAC decoder as an independent interoperability check.
inline std::vector<int16_t> decode(const std::filesystem::path& path) {
    check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "COM");
    struct ExitCOM {
        ~ExitCOM() {
            CoUninitialize();
        }
    } com;
    check(MFStartup(MF_VERSION), "Media Foundation startup");
    struct ExitMF {
        ~ExitMF() {
            MFShutdown();
        }
    } mf;
    Ref<IMFSourceReader> reader;
    Ref<IMFMediaType> requested;
    check(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader.p),
          "Open FLAC with Windows decoder");
    check(MFCreateMediaType(&requested.p), "Create PCM type");
    check(requested->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio), "Set audio type");
    check(requested->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM), "Set PCM format");
    check(requested->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16), "Set PCM bits");
    check(reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, requested.p),
          "Configure Windows FLAC decoder");
    std::vector<int16_t> samples;
    for (;;) {
        Ref<IMFSample> sample;
        DWORD flags = 0;
        check(reader->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, nullptr,
                                 &sample.p),
              "Decode FLAC with Windows");
        if (sample.p) {
            Ref<IMFMediaBuffer> buffer;
            check(sample->ConvertToContiguousBuffer(&buffer.p), "Read decoded PCM");
            BYTE* data = nullptr;
            DWORD size = 0;
            check(buffer->Lock(&data, nullptr, &size), "Lock decoded PCM");
            size_t first = samples.size();
            samples.resize(first + size / 2);
            std::memcpy(samples.data() + first, data, size);
            check(buffer->Unlock(), "Unlock decoded PCM");
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM)
            return samples;
    }
}
} // namespace decoder_test
