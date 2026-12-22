#include "core/audio_timeline.hpp"
#include "core/gif_writer.hpp"
#include "win/clip_export.hpp"
#include "win/file_clipboard.hpp"
#include "win/mp4_remux.hpp"
#include "win/mp4_writer.hpp"

#include <mfapi.h>
#include <shlobj.h>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>

using namespace wsnip;
using namespace wsnip::win;

namespace {
constexpr DWORD video_stream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);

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
    explicit ScratchFile(const wchar_t* extension = L".mp4") {
        GUID guid{};
        check(CoCreateGuid(&guid), "Name temporary video");
        wchar_t name[39]{};
        if (!StringFromGUID2(guid, name, static_cast<int>(std::size(name)))) throw std::runtime_error("name temporary video");
        path = std::filesystem::temp_directory_path() / (std::wstring(L"WSnip-") + name + extension);
    }
    ~ScratchFile() { DeleteFileW(path.c_str()); }
    std::filesystem::path path;
};

void verify_clip(const std::filesystem::path& file, bool audio) {
    MediaPlatform mf;
    ComPtr<IMFSourceReader> reader;
    check(MFCreateSourceReaderFromURL(file.c_str(), nullptr, &reader), "Read finalized MP4");
    ComPtr<IMFMediaType> type;
    check(reader->GetNativeMediaType(video_stream, 0, &type), "Read H.264 stream type");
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
    check(reader->SetCurrentMediaType(video_stream, nullptr, decoded.Get()), "Select H.264 decoder");
    int frames = 0;
    LONGLONG last = -1;
    for (int attempt = 0; attempt < 32; ++attempt) {
        DWORD flags{};
        LONGLONG time{};
        ComPtr<IMFSample> sample;
        check(reader->ReadSample(video_stream, 0, nullptr, &flags, &time, &sample), "Decode video frame");
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!sample) continue;
        if (time <= last) throw std::runtime_error("non-monotonic MP4 presentation timestamps");
        last = time;
        ++frames;
    }
    const bool kept_hold = (frames == 3 && last == media_second * 3 / 2) ||
        (frames == 4 && last >= 2 * media_second - media_second / 20 && last < 2 * media_second);
    if (!kept_hold) throw std::runtime_error("decoded MP4 lost frames or hold time");
    PROPVARIANT duration{};
    check(reader->GetPresentationAttribute(static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE), MF_PD_DURATION, &duration), "Read clip duration");
    const auto time = duration.vt == VT_UI8 ? duration.uhVal.QuadPart : 0;
    PropVariantClear(&duration);
    if (time < 2 * media_second || time > 2 * media_second + media_second / 10) throw std::runtime_error("final MP4 duration");
    if (audio) {
        ComPtr<IMFMediaType> native;
        check(reader->GetNativeMediaType(static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0, &native), "Read AAC stream type");
        check(native->GetGUID(MF_MT_SUBTYPE, &codec), "Read audio codec");
        if (codec != MFAudioFormat_AAC) throw std::runtime_error("file has no AAC track");
        UINT32 channels{}, rate{};
        check(native->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels), "Read audio channels");
        check(native->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate), "Read audio sample rate");
        if (channels != audio_channels || rate != audio_rate) throw std::runtime_error("AAC format");
    }
}

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

std::vector<char> file_bytes(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    require(static_cast<bool>(file), "Open file for byte comparison");
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void verify_file_clipboard() {
    const ScratchFile file;
    constexpr std::array bytes{'v', 'i', 'd', 'e', 'o'};
    {
        std::ofstream output(file.path, std::ios::binary);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        output.close();
        require(static_cast<bool>(output), "Write clipboard fixture");
    }
    struct Medium {
        STGMEDIUM value{};
        ~Medium() { ReleaseStgMedium(&value); }
    };
    ComPtr<IDataObject> object;
    const auto name = L"录屏片段.mp4";
    check(make_clipboard_file(file.path, name, object), "Create an on-demand clipboard file");
    FORMATETC description{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW)), nullptr,
        DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    {
        Medium medium;
        check(object->GetData(&description, &medium.value), "Get file clipboard descriptor");
        auto* group = static_cast<FILEGROUPDESCRIPTORW*>(GlobalLock(medium.value.hGlobal));
        require(group != nullptr, "Read clipboard file group");
        const bool valid = group->cItems == 1 && group->fgd[0].nFileSizeLow == bytes.size() &&
            std::wstring_view(group->fgd[0].cFileName) == name;
        GlobalUnlock(medium.value.hGlobal);
        require(valid, "Clipboard file descriptor carries its size and Unicode name");
    }
    FORMATETC contents{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILECONTENTS)), nullptr,
        DVASPECT_CONTENT, 0, TYMED_ISTREAM};
    ComPtr<IStream> clone;
    {
        Medium medium;
        check(object->GetData(&contents, &medium.value), "Open on-demand clipboard stream");
        ULONG count{};
        char prefix{};
        check(medium.value.pstm->Read(&prefix, 1, &count), "Read clipboard file prefix");
        require(count == 1 && prefix == bytes[0], "Stream starts at the file origin");
        check(medium.value.pstm->Clone(&clone), "Clone the paste stream at its current position");
        object.Reset();
        require(GetFileAttributesW(file.path.c_str()) != INVALID_FILE_ATTRIBUTES, "Keep file alive when the clipboard loses ownership");
    }
    std::array<char, bytes.size() - 1> remainder{};
    ULONG count{};
    check(clone->Read(remainder.data(), static_cast<ULONG>(remainder.size()), &count), "Read after clipboard replacement");
    require(count == remainder.size() && std::ranges::equal(remainder, std::span(bytes).subspan(1)),
        "A paste in progress still receives the file bytes");
    clone.Reset();
    require(GetFileAttributesW(file.path.c_str()) == INVALID_FILE_ATTRIBUTES, "Release the staged file after the last paste stream closes");
}

void verify_original(const std::filesystem::path& path, RecordingFormat format, int64_t duration) {
    const ScratchFile destination(format == RecordingFormat::Mp4 ? L".mp4" : L".gif");
    const std::vector<char> old_file{'o', 'l', 'd'};
    {
        std::ofstream file(destination.path, std::ios::binary);
        file.write(old_file.data(), static_cast<std::streamsize>(old_file.size()));
    }
    std::stop_source cancel;
    cancel.request_stop();
    require(export_clip(path, destination.path, format, {0, duration}, duration, cancel.get_token()) ==
        HRESULT_FROM_WIN32(ERROR_CANCELLED), "Cancelled recording export must report cancellation");
    require(file_bytes(destination.path) == old_file, "Cancelled export must preserve the existing file");
    check(export_clip(path, destination.path, format, {0, duration}, duration), "Export the full range");
    require(file_bytes(destination.path) == file_bytes(path), "Full-range export must be byte-identical");
    const std::array split{ClipRange{0, duration / 2}, ClipRange{duration / 2, duration}};
    check(export_clip(path, destination.path, format, split, duration), "Export two adjacent, untrimmed segments");
    require(file_bytes(destination.path) == file_bytes(path), "An untrimmed split must not re-encode the original");
}

// Drive the real-time sink without an audio device or a display. With a
// stationary desktop the video encoder can wait for more frames while
// WriteSample on the same worker waits for the audio queue to drain.
void verify_stationary_recording(int fps) {
    const ScratchFile file;
    constexpr int seconds = 12;
    constexpr int64_t change = 6 * media_second;
    constexpr int64_t duration = seconds * media_second;
    {
        Mp4Writer movie;
        check(movie.open(file.path, {320, 180}, fps, RecordingQuality::Standard, true), "Open live MP4");
        check(movie.add(Image(320, 180, 0xff284e89), 0), "Start stationary recording");
        std::array<int16_t, 1920 * audio_channels> tone{};
        for (size_t i = 0; i < tone.size(); ++i) tone[i] = static_cast<int16_t>((int(i % 96) - 48) * 96);
        int64_t cursor = 0;
        for (int frame = 1; frame <= seconds * fps; ++frame) {
            const auto now = frame * media_second / fps;
            // The worker normally retains 80 ms of audio. Pausing drains
            // those samples, and a delayed display can leave a much longer
            // stretch to flush before the next video frame is available.
            if (now > 7 * media_second && now < 11 * media_second) continue;
            const auto until = audio_frame_at(now == change || now == duration ? now : now - media_second * 8 / 100);
            while (cursor < until) {
                const auto frames = std::min<int64_t>(1920, until - cursor);
                check(movie.add_audio(std::span(tone).first(static_cast<size_t>(frames) * audio_channels), cursor),
                      "Add live PCM while the desktop is unchanged");
                cursor += frames;
            }
            if (now == change) check(movie.add(Image(320, 180, 0xffc44940), now), "Change frame after a hold");
            else if (now < duration) check(movie.hold(now), "Hold a live frame");
        }
        check(movie.finish(duration), "Finish stationary recording");
    }
    Mp4ClipReader reader;
    check(reader.open(file.path, true), "Open stationary recording");
    constexpr auto tolerance = media_second / 10;
    require(reader.info().audio && std::abs(reader.info().duration - duration) < tolerance, "Duration of a stationary recording");
    int video = 0;
    int64_t last = -1, audio_end = -1;
    bool complete = false, changed = false;
    std::array<bool, seconds> audible{};
    ClipSample sample;
    Image image;
    std::vector<int16_t> pcm;
    for (int i = 0; i < 1024; ++i) {
        check(reader.read(sample, true), "Decode stationary recording");
        if (sample.kind == ClipSample::Kind::End) { complete = true; break; }
        if (sample.kind == ClipSample::Kind::Video) {
            require(sample.time > last && (last < 0 ? sample.time == 0 : sample.time - last < media_second / 2),
                    "Keep sparse, increasing H.264 timestamps during an audio flush");
            check(reader.image(sample, image), "Read held pixels");
            const auto pixel = image.row(90)[160];
            const auto red = int((pixel >> 16) & 255), blue = int(pixel & 255);
            if (red > blue + 45 && !changed) {
                require(std::abs(sample.time - change) < media_second / 100, "Preserve the frame at the resume boundary");
                changed = true;
            }
            require(changed ? red > blue + 45 : blue > red + 45, "Hold the original pixels until the display changes");
            last = sample.time;
            ++video;
        } else if (sample.kind == ClipSample::Kind::Audio) {
            check(reader.audio(sample, pcm), "Decode live AAC");
            require(std::abs(sample.time - std::max<int64_t>(0, audio_end)) < tolerance, "Continuous AAC");
            audio_end = sample.time + audio_media_time(static_cast<int64_t>(pcm.size() / audio_channels));
            if (sample.time >= 0 && sample.time < duration &&
                std::any_of(pcm.begin(), pcm.end(), [](int wave) { return std::abs(wave) > 256; }))
                audible[static_cast<size_t>(sample.time / media_second)] = true;
        }
    }
    require(std::all_of(audible.begin(), audible.end(), [](bool value) { return value; }), "Signal in every second of AAC");
    require(complete && changed && video <= 4 * seconds + 3 && last >= duration - media_second / 2 &&
            std::abs(audio_end - duration) < tolerance, "Sparse live H.264 and AAC reach the end of the recording");
}

void verify_trimmed_mp4(const std::filesystem::path& path, bool with_audio) {
    const ScratchFile destination;
    constexpr auto start = media_second / 4;
    constexpr auto end = media_second;
    constexpr auto tolerance = media_second / 20;
    check(export_clip(path, destination.path, RecordingFormat::Mp4, {start, end}, 2 * media_second),
        "Trim MP4 inside a held frame");
    Mp4ClipReader reader;
    check(reader.open(destination.path, with_audio), "Open trimmed MP4");
    require(reader.info().audio == with_audio, "Trim must preserve presence of the audio track");
    require(std::abs(reader.info().duration - (end - start)) <= tolerance, "Trimmed MP4 duration");
    ClipSample sample;
    Image frame;
    std::vector<int16_t> pcm;
    int video_frames = 0;
    int64_t audio_last = -1;
    int64_t before_energy = 0, after_energy = 0;
    size_t before_samples = 0, after_samples = 0;
    for (int attempts = 0; attempts < 128; ++attempts) {
        check(reader.read(sample, with_audio), "Decode trimmed MP4");
        if (sample.kind == ClipSample::Kind::End) break;
        if (sample.kind == ClipSample::Kind::Video) {
            require(video_frames < 2, "Trim must omit frames outside the selected range");
            const auto expected = video_frames == 0 ? 0 : media_second / 4;
            require(std::abs(sample.time - expected) <= media_second / 100, "Trimmed MP4 video timestamps");
            check(reader.image(sample, frame), "Read the trimmed video pixels");
            const auto pixel = frame.row(72)[96];
            const auto red = static_cast<int>((pixel >> 16) & 0xff);
            const auto blue = static_cast<int>(pixel & 0xff);
            require(video_frames == 0 ? blue > red + 45 : red > blue + 45, "Trim must start on the held source frame");
            ++video_frames;
        } else if (sample.kind == ClipSample::Kind::Audio) {
            check(reader.audio(sample, pcm), "Read trimmed PCM");
            if (audio_last < 0) require(std::abs(sample.time) <= tolerance, "Trim must rebase audio to the clip origin");
            else require(std::abs(sample.time - audio_last) <= tolerance, "Trimmed audio must remain continuous");
            const auto first = audio_frame_at(sample.time);
            audio_last = audio_media_time(first + static_cast<int64_t>(pcm.size() / audio_channels));
            for (size_t i = 0; i < pcm.size(); i += audio_channels) {
                const auto time = first + static_cast<int64_t>(i / audio_channels);
                if (time >= audio_rate / 10 && time < audio_rate / 5) {
                    before_energy += std::abs(static_cast<int>(pcm[i]));
                    ++before_samples;
                } else if (time >= audio_rate * 2 / 5 && time < audio_rate / 2) {
                    after_energy += std::abs(static_cast<int>(pcm[i]));
                    ++after_samples;
                }
            }
        }
    }
    require(video_frames == 2, "Trim must preserve the first held frame and following change");
    if (with_audio) {
        require(std::abs(audio_last - (end - start)) <= tolerance, "Trimmed audio must end with the video");
        require(before_samples && after_samples && before_energy / static_cast<int64_t>(before_samples) < 100 &&
            after_energy / static_cast<int64_t>(after_samples) > 400, "AAC content must remain aligned with the video cut");
    }
}

void verify_single_held_mp4(const std::filesystem::path& path) {
    const ScratchFile destination;
    constexpr auto start = media_second * 7 / 10;
    constexpr auto end = media_second * 19 / 20;
    ClipExportOptions options;
    options.mute_audio = true; // Force an encode even if the cut could stream-copy a key frame.
    check(export_clip(path, destination.path, RecordingFormat::Mp4, {start, end}, 2 * media_second, {}, options),
        "Export only a portion of a held frame");
    Mp4ClipReader reader;
    check(reader.open(destination.path, false), "Open the held-frame clip");
    require(std::abs(reader.info().duration - (end - start)) <= media_second / 100, "Held MP4 frame duration");
    ClipSample sample;
    Image frame;
    int frames = 0;
    for (int attempts = 0; attempts < 16; ++attempts) {
        check(reader.read(sample), "Read held-frame clip");
        if (sample.kind == ClipSample::Kind::End) break;
        if (sample.kind != ClipSample::Kind::Video) continue;
        require(sample.time == 0 && frames == 0, "Only one frame belongs in the held-frame clip");
        check(reader.image(sample, frame), "Decode the held source image");
        const auto pixel = frame.row(72)[96];
        require(((pixel >> 16) & 0xff) > (pixel & 0xff) + 45, "Held clip must not show the previous scene");
        ++frames;
    }
    require(frames == 1, "Held-frame clip must have one video sample");
}

std::vector<std::vector<BYTE>> compressed_frames(const std::filesystem::path& path, size_t limit) {
    ComPtr<IMFSourceReader> reader;
    check(MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader), "Read native compressed frames");
    std::vector<std::vector<BYTE>> frames;
    for (int attempts = 0; attempts < 32 && frames.size() < limit; ++attempts) {
        ComPtr<IMFSample> sample;
        DWORD flags{};
        check(reader->ReadSample(video_stream, 0, nullptr, &flags, nullptr, &sample), "Read H.264 sample");
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!sample) continue;
        ComPtr<IMFMediaBuffer> buffer;
        check(sample->ConvertToContiguousBuffer(&buffer), "Read the encoded bytes");
        DWORD length{};
        check(buffer->GetCurrentLength(&length), "Read the H.264 sample length");
        std::vector<BYTE> bytes(length);
        BYTE* data{};
        check(buffer->Lock(&data, nullptr, nullptr), "Lock the H.264 sample");
        std::copy_n(data, length, bytes.data());
        check(buffer->Unlock(), "Unlock the H.264 sample");
        frames.push_back(std::move(bytes));
    }
    return frames;
}

void verify_lossless_excerpt(const std::filesystem::path& path) {
    const MediaPlatform media;
    const ScratchFile destination;
    constexpr ClipRange keep{media_second / 8, media_second * 4 / 5};
    require(try_remux_mp4(path, destination.path, keep) == S_OK,
            "A clip starting inside the first keyframe should be eligible for remuxing");
    const auto source = compressed_frames(path, 2);
    require(source.size() == 2 && compressed_frames(destination.path, 3) == source,
            "Lossless export must copy only the retained H.264 payloads, byte for byte");
    Mp4ClipReader reader;
    check(reader.open(destination.path, false), "Decode remuxed MP4");
    require(std::abs(reader.info().duration - keep.duration()) <= media_second / 100,
            "The remuxed clip must keep the exact shortened holds");
    ClipSample sample;
    check(reader.read(sample), "Read the first shortened frame");
    require(sample.kind == ClipSample::Kind::Video && sample.time == 0, "The remuxed track must start at time zero");
    check(reader.read(sample), "Read the next shortened frame");
    require(sample.kind == ClipSample::Kind::Video &&
            std::abs(sample.time - (media_second / 2 - keep.start)) <= media_second / 100,
            "The next compressed sample must move to the right edited time");
}

void verify_frame_snapshot(const std::filesystem::path& path) {
    Mp4ClipReader reader;
    check(reader.open(path, false), "Open MP4 for snapshots");
    Image image;
    for (auto [time, expect_red] : {std::pair{media_second * 5 / 4, true}, {media_second * 3 / 8, false}}) {
        check(reader.image_at(time, image), "Decode a full-resolution frame within a hold");
        require(image.width() == 192 && image.height() == 144, "Snapshots must use source resolution");
        const auto pixel = image.row(72)[96];
        const auto red = (pixel >> 16) & 0xff, blue = pixel & 0xff;
        require(expect_red ? red > blue + 45 : blue > red + 45, "Seek to the frame that covers the requested time");
    }
    std::stop_source cancel;
    cancel.request_stop();
    require(reader.image_at(media_second / 2, image, cancel.get_token()) == HRESULT_FROM_WIN32(ERROR_CANCELLED),
        "Frame extraction should stop before decoding when cancelled");
}

void verify_spatial_mp4(const std::filesystem::path& path) {
    const ScratchFile destination;
    const Rect requested{47, 13, 192, 134};
    const Rect effective{47, 13, 191, 133};
    Image full, snapshot, output;
    check(read_clip_frame(path, RecordingFormat::Mp4, 0, full), "Read the source frame for spatial comparison");
    check(read_clip_frame(path, RecordingFormat::Mp4, 0, snapshot, {}, requested), "Take a cropped MP4 snapshot");
    const auto expected = full.crop(effective);
    require(snapshot.bounds() == expected.bounds() && std::ranges::equal(snapshot.pixels(), expected.pixels()),
            "Snapshot must copy the exact source rows at an odd origin");

    ClipExportOptions options;
    options.crop = requested;
    check(export_clip(path, destination.path, RecordingFormat::Mp4, {0, 2 * media_second},
                      2 * media_second, {}, options), "Crop a complete MP4 without trimming time");
    Mp4ClipReader reader;
    check(reader.open(destination.path, true), "Open spatially cropped MP4");
    require(reader.info().size == Point{144, 120} && reader.info().audio &&
            std::abs(reader.info().duration - 2 * media_second) <= media_second / 20,
            "Crop changes frame dimensions while preserving duration and audio");
    check(reader.image_at(0, output), "Decode first cropped MP4 frame");
    const auto green_patch = output.row(9)[90];
    require(((green_patch >> 8) & 0xff) > ((green_patch >> 16) & 0xff) + 55,
            "Cropped video must sample the same offset as the snapshot");
}

void verify_muted_mp4(const std::filesystem::path& path) {
    const ScratchFile destination;
    ClipExportOptions options;
    options.mute_audio = true;
    check(export_clip(path, destination.path, RecordingFormat::Mp4, {0, 2 * media_second},
                      2 * media_second, {}, options), "Export a full-length recording without its audio track");
    Mp4ClipReader reader;
    check(reader.open(destination.path, true), "Read the muted export");
    require(!reader.info().audio && reader.info().size == Point{192, 144} &&
            std::abs(reader.info().duration - 2 * media_second) <= media_second / 30,
            "Muted export drops the track and retains the picture and duration");
}

void verify_mp4_to_gif(const std::filesystem::path& path, ClipSpeed speed) {
    const ScratchFile destination(L".gif");
    constexpr auto tick = media_second / 100;
    const std::array ranges{ClipRange{12 * tick, 29 * tick}, ClipRange{80 * tick, 111 * tick}};
    ClipExportOptions options;
    options.crop = Rect{47, 13, 192, 134};
    options.output_format = RecordingFormat::Gif;
    options.gif_quality = ClipGifQuality::Compact;
    options.speed = speed;
    check(export_clip(path, destination.path, RecordingFormat::Mp4, ranges, 2 * media_second, {}, options),
          "Convert two held MP4 segments to a cropped GIF");
    GifClipReader reader;
    check(reader.open(destination.path), "Decode the MP4-derived GIF");
    const auto join = speed == ClipSpeed::Normal ? 17 : 11;
    const auto duration = speed == ClipSpeed::Normal ? 48 : 32;
    require(reader.info().size == Point{144, 120} && reader.count() == 2 && reader.start(1) == join * tick &&
            reader.info().duration == duration * tick, "GIF conversion rounds the scaled boundaries and preserves held frames");
    const auto blue = reader.image().row(60)[55];
    require(reader.frame(1), "Read the second segment in the converted GIF");
    const auto red = reader.image().row(60)[55];
    require((blue & 0xff) > ((blue >> 16) & 0xff) + 45 && ((red >> 16) & 0xff) > (red & 0xff) + 45,
            "GIF conversion must keep both retained scenes");
}

void verify_joined_mp4(const std::filesystem::path& path, ClipSpeed speed) {
    const ScratchFile destination;
    const std::array ranges{ClipRange{0, media_second / 5}, ClipRange{media_second * 19 / 20, media_second * 6 / 5}};
    const auto join = clip_output_time(ranges[0].duration(), speed);
    const auto duration = clip_output_time(ranges[0].duration() + ranges[1].duration(), speed);
    ClipExportOptions options;
    options.speed = speed;
    check(export_clip(path, destination.path, RecordingFormat::Mp4, ranges, 2 * media_second, {}, options),
          "Join disjoint MP4 segments at the requested speed");
    Mp4ClipReader reader;
    check(reader.open(destination.path, true), "Open joined MP4");
    constexpr auto tolerance = media_second / 20;
    require(reader.info().audio && std::abs(reader.info().duration - duration) <= tolerance, "Joined clip duration and AAC track");
    ClipSample sample;
    Image frame;
    std::vector<int16_t> pcm;
    int frames = 0;
    int64_t audio_end = 0;
    const auto audio_join = audio_frame_at(join);
    const auto audio_tail = audio_frame_at(duration) - audio_join;
    int64_t energy_before = 0, energy_after = 0;
    size_t samples_before = 0, samples_after = 0;
    for (int attempts = 0; attempts < 128; ++attempts) {
        check(reader.read(sample, true), "Decode joined clips");
        if (sample.kind == ClipSample::Kind::End) break;
        if (sample.kind == ClipSample::Kind::Video) {
            require(frames < 2 && std::abs(sample.time - (frames == 0 ? 0 : join)) < media_second / 100,
                "Joined video must have a frame at each retained boundary");
            check(reader.image(sample, frame), "Read joined video pixels");
            const auto pixel = frame.row(72)[96];
            const auto red = (pixel >> 16) & 0xff, blue = pixel & 0xff;
            require(frames == 0 ? blue > red + 45 : red > blue + 45, "MP4 joins must keep the original frame at each cut");
            ++frames;
        } else if (sample.kind == ClipSample::Kind::Audio) {
            check(reader.audio(sample, pcm), "Read joined audio");
            const auto first = audio_frame_at(sample.time);
            audio_end = first + static_cast<int64_t>(pcm.size() / audio_channels);
            for (size_t i = 0; i < pcm.size(); i += audio_channels) {
                const auto at = first + static_cast<int64_t>(i / audio_channels);
                if (at >= audio_join / 4 && at < 3 * audio_join / 4) {
                    energy_before += std::abs(static_cast<int>(pcm[i]));
                    ++samples_before;
                } else if (at >= audio_join + audio_tail / 3 && at < audio_join + 3 * audio_tail / 4) {
                    energy_after += std::abs(static_cast<int>(pcm[i]));
                    ++samples_after;
                }
            }
        }
    }
    require(frames == 2 && samples_before && samples_after && energy_before / static_cast<int64_t>(samples_before) < 100 &&
        energy_after / static_cast<int64_t>(samples_after) > 400, "The second audio segment must move to the edited time");
    require(std::abs(audio_media_time(audio_end) - duration) <= tolerance, "AAC must end at the same scaled time as video");
}

void verify_gif_trim() {
    const ScratchFile source(L".gif"), destination(L".gif"), rounded(L".gif"), joined(L".gif");
    constexpr auto tick = media_second / 100;
    constexpr auto gray = 0xff222831u, red = 0xffc44940u, blue = 0xff284e89u;
    Image frame(24, 16, gray);
    {
        std::ofstream file(source.path, std::ios::binary);
        GifWriter writer(file, {24, 16});
        require(writer.add(frame, 0), "Write GIF base frame");
        for (int y = 4; y < 9; ++y) std::fill_n(frame.row(y) + 7, 6, red);
        require(writer.add(frame, 20 * tick), "Write GIF red delta tile");
        for (int y = 1; y < 3; ++y) std::fill_n(frame.row(y) + 2, 3, blue);
        require(writer.add(frame, 55 * tick) && writer.finish(90 * tick), "Finish GIF with two delta tiles");
    }
    {
        GifClipReader reader;
        check(reader.open(source.path), "Open opaque delta GIF");
        require(reader.count() == 3 && reader.info().duration == 90 * tick, "Source GIF timeline");
        require(reader.frame_at(66 * tick) && reader.image().row(4)[7] == red && reader.image().row(1)[2] == blue &&
            reader.image().row(0)[0] == gray, "GIF seek must combine each delta at its original offset");
        require(reader.frame_at(32 * tick) && reader.image().row(4)[7] == red && reader.image().row(1)[2] == gray,
            "Backward GIF seek must reconstruct the history without later tiles");
    }
    check(export_clip(source.path, destination.path, RecordingFormat::Gif, {25 * tick, 63 * tick}, 90 * tick),
        "Trim inside a GIF delta frame");
    {
        GifClipReader reader;
        check(reader.open(destination.path), "Read trimmed GIF");
        require(reader.count() == 2 && reader.start(1) == 30 * tick && reader.info().duration == 38 * tick,
            "Trimmed GIF must clip both boundary delays");
        require(reader.image().row(4)[7] == red && reader.image().row(1)[2] == gray && reader.frame(1) &&
            reader.image().row(4)[7] == red && reader.image().row(1)[2] == blue, "Trimmed GIF must reconstruct the initial frame");
    }
    check(export_clip(source.path, rounded.path, RecordingFormat::Gif, {194 * (tick / 10), 216 * (tick / 10)}, 90 * tick),
        "Trim GIF at sub-centisecond positions");
    {
        GifClipReader reader;
        check(reader.open(rounded.path), "Read rounded GIF trim");
        require(reader.count() == 2 && reader.start(1) == tick && reader.info().duration == 2 * tick,
            "Round GIF boundaries to representable delays without dropping a visible frame");
        require(reader.frame(1) && reader.image().row(4)[7] == red, "Rounded GIF trim must include the following delta");
    }
    const std::array ranges{ClipRange{2 * tick, 17 * tick}, ClipRange{57 * tick, 82 * tick}};
    check(export_clip(source.path, joined.path, RecordingFormat::Gif, ranges, 90 * tick), "Join GIF fragments across removed tiles");
    {
        GifClipReader reader;
        check(reader.open(joined.path), "Read joined GIF");
        require(reader.count() == 2 && reader.start(1) == 15 * tick && reader.info().duration == 40 * tick,
            "GIF joins must remove the deleted time");
        require(reader.image().row(4)[7] == gray && reader.frame(1) && reader.image().row(4)[7] == red &&
            reader.image().row(1)[2] == blue, "A GIF fragment inherits source delta tiles from the removed portion");
    }
    ClipExportOptions speed;
    speed.speed = ClipSpeed::Double;
    check(export_clip(source.path, joined.path, RecordingFormat::Gif, ranges, 90 * tick, {}, speed), "Speed up an edited GIF");
    {
        GifClipReader reader;
        check(reader.open(joined.path), "Read the faster GIF");
        require(reader.count() == 2 && reader.start(1) == 8 * tick && reader.info().duration == 20 * tick,
                "GIF rounds the concatenated time before writing delays");
        require(reader.frame(1) && reader.image().row(4)[7] == red && reader.image().row(1)[2] == blue,
                "Fast GIF reconstructs delta tiles from the discarded source frames");
    }
    check(export_clip(source.path, rounded.path, RecordingFormat::Gif, {20 * tick, 20 * tick + tick / 2}, 90 * tick, {}, speed),
          "Speed up a GIF shorter than one output tick");
    {
        GifClipReader reader;
        check(reader.open(rounded.path), "Read minimum-duration GIF");
        require(reader.count() == 1 && reader.info().duration == tick && reader.image().row(4)[7] == red,
                "A short accelerated GIF has one frame with a representable delay");
    }
    verify_original(source.path, RecordingFormat::Gif, 90 * tick);
    const ScratchFile cropped(L".gif");
    const Rect crop{3, 2, 14, 11};
    ClipExportOptions options;
    options.crop = crop;
    check(export_clip(source.path, cropped.path, RecordingFormat::Gif, {0, 90 * tick}, 90 * tick, {}, options),
        "Crop a full-length GIF with odd dimensions");
    Image snapshot;
    check(read_clip_frame(source.path, RecordingFormat::Gif, 66 * tick, snapshot, {}, crop), "Take a cropped GIF snapshot");
    GifClipReader reader;
    check(reader.open(cropped.path), "Open cropped GIF");
    require(reader.info().size == Point{11, 9} && reader.info().duration == 90 * tick && reader.frame_at(66 * tick),
            "Cropped GIF keeps the selected size and delays");
    const auto expected = frame.crop(crop);
    require(std::ranges::equal(snapshot.pixels(), expected.pixels()) && std::ranges::equal(reader.image().pixels(), expected.pixels()),
            "Cropped GIF output and snapshots reconstruct the original pixels including partial delta tiles");
}

void verify_non_multiple_of_16_stride() {
    const ScratchFile file;
    {
        Mp4Writer movie;
        check(movie.open(file.path, {600, 340}, 30, RecordingQuality::Standard, false, false),
              "Open non-16-aligned 600x340 MP4 writer");
        Image pattern(600, 340, 0xfff5f5f5);
        for (int y = 0; y < 340; ++y) std::fill_n(pattern.row(y) + 300, 300, 0xff1e4599);
        check(movie.add(pattern, 0), "Add 600x340 test pattern frame");
        check(movie.hold(media_second / 2), "Hold 600x340 frame");
        check(movie.finish(media_second), "Finalize 600x340 MP4");
    }
    Mp4ClipReader reader;
    check(reader.open(file.path, false), "Open 600x340 MP4 in Mp4ClipReader");
    require(reader.info().size == Point{600, 340}, "Preserve 600x340 display dimensions");
    Image decoded;
    check(reader.image_at(media_second / 4, decoded), "Decode 600x340 frame without stride shear");
    require(decoded.width() == 600 && decoded.height() == 340, "Decoded 600x340 image size");
    const auto is_bright = [](uint32_t px) {
        return ((px >> 16) & 0xff) > 180 && ((px >> 8) & 0xff) > 180 && (px & 0xff) > 180;
    };
    const auto is_blue = [](uint32_t px) {
        return (px & 0xff) > 100 && ((px >> 16) & 0xff) < 90;
    };
    for (int y : {40, 170, 300}) {
        require(is_bright(decoded.row(y)[120]), "Non-16-aligned MP4 left half stays unshifted at every row");
        require(is_blue(decoded.row(y)[480]), "Non-16-aligned MP4 right half stays unshifted at every row");
    }
}
} // namespace

int main() {
    try {
        const Apartment com;
        for (int fps : {24, 30, 120}) {
            std::cerr << "Record stationary desktop with audio at " << fps << " fps\n";
            verify_stationary_recording(fps);
        }
        for (const bool audio : {false, true}) {
            const ScratchFile file;
            std::cerr << (audio ? "Encode H.264 and AAC\n" : "Encode H.264\n");
            {
                Mp4Writer movie;
                // The trim fixtures explicitly control all source timestamps.
                check(movie.open(file.path, {192, 144}, 30, RecordingQuality::Standard, audio, false), "Open offline MP4 writer");
                Image first(192, 144, 0xff284e89);
                for (int y = 0; y < 40; ++y) std::fill_n(first.row(y) + 112, 80, 0xff208e22);
                check(movie.add(first, 0), "Add first video sample");
                const std::array<int16_t, audio_rate / 10 * audio_channels> silence{};
                std::array<int16_t, audio_rate / 10 * audio_channels> tone{};
                for (size_t i = 0; i < tone.size(); ++i) tone[i] = static_cast<int16_t>((static_cast<int>(i % 96) - 48) * 96);
                const auto emit_audio = [&](int begin, int end) {
                    if (audio) for (int packet = begin; packet < end; ++packet)
                        check(movie.add_audio(packet < 5 ? silence : tone, static_cast<int64_t>(packet) * audio_rate / 10), "Add audio sample");
                };
                emit_audio(0, 5);
                check(movie.add(Image(192, 144, 0xffc44940), media_second / 2), "Add updated video sample");
                emit_audio(5, 15);
                check(movie.hold(media_second * 3 / 2), "Repeat stationary sample");
                emit_audio(15, 20);
                std::cerr << "Finalize container\n";
                check(movie.finish(2 * media_second), "Finalize MP4 container");
            }
            std::cerr << "Decode and inspect container\n";
            verify_clip(file.path, audio);
            std::cerr << "Trim inside a held frame\n";
            verify_trimmed_mp4(file.path, audio);
            if (!audio) {
                std::cerr << "Trim to a single frame\n";
                verify_single_held_mp4(file.path);
                std::cerr << "Remux lossless excerpt\n";
                verify_lossless_excerpt(file.path);
                std::cerr << "Extract a frame\n";
                verify_frame_snapshot(file.path);
                std::cerr << "Copy original MP4\n";
                verify_original(file.path, RecordingFormat::Mp4, 2 * media_second);
            } else {
                std::cerr << "Join three ranges\n";
                verify_joined_mp4(file.path, ClipSpeed::Normal);
                std::cerr << "Join at double speed\n";
                verify_joined_mp4(file.path, ClipSpeed::Double);
                std::cerr << "Crop odd coordinates\n";
                verify_spatial_mp4(file.path);
                std::cerr << "Export without audio\n";
                verify_muted_mp4(file.path);
                std::cerr << "Convert MP4 to GIF\n";
                verify_mp4_to_gif(file.path, ClipSpeed::Normal);
                std::cerr << "Convert MP4 to GIF at 1.5x\n";
                verify_mp4_to_gif(file.path, ClipSpeed::OneAndHalf);
            }
        }
        std::cerr << "Decode non-16-aligned 600x340 MP4 without stride shear\n";
        verify_non_multiple_of_16_stride();
        std::cerr << "Trim GIF\n";
        verify_gif_trim();
        std::cerr << "Read the on-demand file clipboard\n";
        verify_file_clipboard();
        std::cout << "WSnip MP4 and GIF recording and trim tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
