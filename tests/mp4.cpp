#include "win/mp4_writer.hpp"

#include <mfapi.h>
#include <iostream>
#include <stdexcept>

using namespace wsnip;
using namespace wsnip::win;

namespace {
void check(HRESULT status, const char* operation) {
    if (SUCCEEDED(status)) return;
    std::cerr << operation << " returned 0x" << std::hex << static_cast<uint32_t>(status) << '\n';
    throw std::runtime_error(operation);
}

struct Apartment {
    Apartment() { check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "Initialize COM"); }
    ~Apartment() { CoUninitialize(); }
};

struct MediaPlatform {
    MediaPlatform() { check(MFStartup(MF_VERSION, MFSTARTUP_LITE), "Start Media Foundation"); }
    ~MediaPlatform() { MFShutdown(); }
};

struct ScratchFile {
    ScratchFile() {
        GUID guid{};
        check(CoCreateGuid(&guid), "Name temporary video");
        wchar_t name[39]{};
        if (!StringFromGUID2(guid, name, static_cast<int>(std::size(name)))) throw std::runtime_error("name temporary video");
        path = std::filesystem::temp_directory_path() / (std::wstring(L"WSnip-") + name + L".mp4");
    }
    ~ScratchFile() { DeleteFileW(path.c_str()); }
    std::filesystem::path path;
};

void verify_clip(const std::filesystem::path& file, bool audio) {
    MediaPlatform mf;
    ComPtr<IMFSourceReader> reader;
    check(MFCreateSourceReaderFromURL(file.c_str(), nullptr, &reader), "Read finalized MP4");
    ComPtr<IMFMediaType> type;
    check(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &type), "Read H.264 stream type");
    GUID codec{};
    check(type->GetGUID(MF_MT_SUBTYPE, &codec), "Read codec");
    if (codec != MFVideoFormat_H264) throw std::runtime_error("file has no H.264 track");
    UINT32 width{}, height{};
    check(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &width, &height), "Read video dimensions");
    if (width != 192 || height != 144) throw std::runtime_error("video dimensions do not match source");
    ComPtr<IMFMediaType> decoded;
    check(MFCreateMediaType(&decoded), "Make decoded video type");
    check(decoded->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "Set decoded video type");
    check(decoded->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12), "Set NV12 decoder output");
    check(reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, decoded.Get()), "Select H.264 decoder");
    int frames = 0;
    LONGLONG last = -1;
    for (int attempt = 0; attempt < 32; ++attempt) {
        DWORD flags{};
        LONGLONG time{};
        ComPtr<IMFSample> sample;
        check(reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &time, &sample), "Decode video frame");
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!sample) continue;
        if (time <= last) throw std::runtime_error("non-monotonic MP4 presentation timestamps");
        last = time;
        ++frames;
    }
    if (frames != 3 || last < media_second * 3 / 2) throw std::runtime_error("decoded MP4 lost frames or hold time");
    PROPVARIANT duration{};
    check(reader->GetPresentationAttribute(MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &duration), "Read clip duration");
    const auto time = duration.vt == VT_UI8 ? duration.uhVal.QuadPart : 0;
    PropVariantClear(&duration);
    if (time < 2 * media_second || time > 2 * media_second + media_second / 10) throw std::runtime_error("final MP4 duration");
    if (audio) {
        ComPtr<IMFMediaType> native;
        check(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, &native), "Read AAC stream type");
        check(native->GetGUID(MF_MT_SUBTYPE, &codec), "Read audio codec");
        if (codec != MFAudioFormat_AAC) throw std::runtime_error("file has no AAC track");
        UINT32 channels{}, rate{};
        check(native->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels), "Read audio channels");
        check(native->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate), "Read audio sample rate");
        if (channels != audio_channels || rate != audio_rate) throw std::runtime_error("AAC format");
    }
}
} // namespace

int main() {
    try {
        const Apartment com;
        for (const bool audio : {false, true}) {
            const ScratchFile file;
            {
                Mp4Writer movie;
                check(movie.open(file.path, {192, 144}, 30, RecordingQuality::Standard, audio), "Open MP4 writer");
                check(movie.add(Image(192, 144, 0xff284e89), 0), "Add first video sample");
                std::array<int16_t, audio_rate / 10 * audio_channels> pcm{};
                for (size_t i = 0; i < pcm.size(); ++i) pcm[i] = static_cast<int16_t>((static_cast<int>(i % 96) - 48) * 96);
                const auto emit_audio = [&](int begin, int end) {
                    if (audio) for (int packet = begin; packet < end; ++packet)
                        check(movie.add_audio(pcm, static_cast<int64_t>(packet) * audio_rate / 10), "Add audio sample");
                };
                emit_audio(0, 5);
                check(movie.add(Image(192, 144, 0xffc44940), media_second / 2), "Add updated video sample");
                emit_audio(5, 15);
                check(movie.hold(media_second * 3 / 2), "Repeat stationary sample");
                emit_audio(15, 20);
                check(movie.finish(2 * media_second), "Finalize MP4 container");
            }
            verify_clip(file.path, audio);
        }
        std::cout << "WSnip Media Foundation encoding and decoding passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
