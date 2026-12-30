#include "win/hdr_recording_capture.hpp"

#include "win/graphics_capture.hpp"
#include "win/worker_process.hpp"

#include <atomic>
#include <cstring>

namespace wsnip::win {
namespace {

constexpr std::wstring_view worker_flag = L"--hdr-recording-worker";
constexpr DWORD frame_deadline_ms = 1500;
using CaptureState = DesktopDuplication::State;
using Handle = std::unique_ptr<void, decltype([](HANDLE handle) { CloseHandle(handle); })>;
using View = std::unique_ptr<std::byte, decltype([](std::byte* base) { UnmapViewOfFile(base); })>;

enum class Reply : uint32_t { Pending, Frame };

struct SharedFrame {
    HdrDisplay display;
    Rect region;
    HANDLE request{};
    HANDLE ready{};
    Reply reply{};
};

View map_frame(HANDLE mapping, size_t bytes = 0) {
    return View(static_cast<std::byte*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, bytes)));
}

bool monitor_matches(const HdrDisplay& display) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    return GetMonitorInfoW(display.monitor, &info) && rect(info.rcMonitor) == display.bounds;
}

int capture_frames(std::byte* view, size_t bytes) {
    if (bytes < sizeof(SharedFrame)) return 1;
    SharedFrame args{};
    std::memcpy(&args, view, sizeof(args));
    const auto count = capture_pixel_count(args.region);
    if (!count || count > (bytes - sizeof(args)) / sizeof(uint32_t) || !args.request || !args.ready ||
        !capture_pixel_count(args.display.bounds) || intersect(args.region, args.display.bounds) != args.region ||
        !monitor_matches(args.display)) return 1;

    const auto bounds = args.display.bounds;
    const auto crop = args.region.offset(-bounds.left, -bounds.top);
    GraphicsCapture capture;
    if (!capture.open_hdr_monitor(args.display.monitor, crop, {bounds.width(), bounds.height()})) return 1;
    const ScrgbToneMapper tone_map(args.display.sdr_white);
    const std::span pixels(view + sizeof(args), count * sizeof(uint32_t));
    const auto convert = [&](const MappedGraphicsFrame& frame) {
        return map_recording_frame(tone_map, frame, pixels);
    };

    bool first = true;
    while (WaitForSingleObject(args.request, INFINITE) == WAIT_OBJECT_0) {
        if (!monitor_matches(args.display)) return 1;
        const auto state = capture.read(convert, first ? 450 : 50);
        if (state == GraphicsCapture::State::Failed) return 1;
        args.reply = state == GraphicsCapture::State::Frame ? Reply::Frame : Reply::Pending;
        // Reply and pixels belong to the reader until it sends the next request.
        std::memcpy(view + offsetof(SharedFrame, reply), &args.reply, sizeof(args.reply));
        if (!SetEvent(args.ready)) return 1;
        first = false;
    }
    return 1;
}

} // namespace

bool map_recording_frame(const ScrgbToneMapper& mapper, const MappedGraphicsFrame& frame, std::span<std::byte> pixels) {
    const auto [width, height] = frame.size;
    const auto count = capture_pixel_count({0, 0, width, height});
    if (!count) return false;
    const auto pitch = static_cast<size_t>(width) * sizeof(uint32_t);
    const auto input_bytes = static_cast<size_t>(width) * 4 * sizeof(uint16_t);
    if (frame.pitch < input_bytes || pixels.size() / pitch < static_cast<size_t>(height) ||
        frame.bytes.size() < input_bytes || (frame.bytes.size() - input_bytes) / frame.pitch < static_cast<size_t>(height - 1)) return false;
    // Leave small selections on the calling thread. Reserve roughly half a megapixel per participant.
    const auto slots = static_cast<unsigned>(count / 500'000);
    const auto threads = slots < 2 ? 1u :
        std::min({4u, static_cast<unsigned>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)), slots});
    if (threads < 2)
        return mapper.map(frame.bytes, frame.pitch, pixels, pitch, frame.size, ScrgbAlpha::Opaque, ScrgbShoulder::Fixed);

    // Fixed mapping is independent of neighboring rows. Keep the mapped surface alive until all work returns.
    struct Rows {
        const ScrgbToneMapper& mapper;
        const MappedGraphicsFrame& frame;
        std::span<std::byte> pixels;
        size_t pitch;
        std::atomic<int> next{0};
        std::atomic<bool> ok{true};

        void process() {
            constexpr int batch = 32;
            for (;;) {
                const int y = next.fetch_add(batch, std::memory_order_relaxed);
                if (y >= frame.size.y) return;
                const int rows = std::min(batch, frame.size.y - y);
                if (!mapper.map(frame.bytes.subspan(static_cast<size_t>(y) * frame.pitch), frame.pitch,
                                pixels.subspan(static_cast<size_t>(y) * pitch), pitch,
                                {frame.size.x, rows}, ScrgbAlpha::Opaque, ScrgbShoulder::Fixed)) {
                    ok.store(false);
                    return;
                }
            }
        }

        static void CALLBACK run(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) {
            static_cast<Rows*>(context)->process();
        }
    } rows{mapper, frame, pixels, pitch};
    const auto work = CreateThreadpoolWork(Rows::run, &rows, nullptr);
    if (work) {
        for (unsigned i = 1; i < threads; ++i) SubmitThreadpoolWork(work);
    }
    rows.process();
    if (work) {
        WaitForThreadpoolWorkCallbacks(work, TRUE);
        CloseThreadpoolWork(work);
    }
    return rows.ok.load();
}

struct HdrRecordingCapture::Stream {
    Handle request, ready;
    View view;
    WorkerProcess child;
    Point size;
    ULONGLONG requested{};
    bool discard{};

    bool request_frame() {
        requested = GetTickCount64();
        return SetEvent(request.get()) != FALSE;
    }
};

HdrRecordingCapture::HdrRecordingCapture() = default;
HdrRecordingCapture::~HdrRecordingCapture() = default;

bool HdrRecordingCapture::open(const HdrDisplay& display, Rect region) {
    const auto count = capture_pixel_count(region);
    if (stream_ || !count || intersect(display.bounds, region) != region) return false;
    const auto bytes = sizeof(SharedFrame) + count * sizeof(uint32_t);
    auto stream = std::make_unique<Stream>();
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    const Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, &inherit, PAGE_READWRITE, 0, static_cast<DWORD>(bytes), nullptr));
    if (!mapping) return false;
    stream->view = map_frame(mapping.get(), bytes);
    stream->request.reset(CreateEventW(&inherit, FALSE, FALSE, nullptr));
    stream->ready.reset(CreateEventW(&inherit, FALSE, FALSE, nullptr));
    if (!stream->view || !stream->request || !stream->ready) return false;
    const SharedFrame args{display, region, stream->request.get(), stream->ready.get()};
    std::memcpy(stream->view.get(), &args, sizeof(args));
    HANDLE inherited_handles[]{mapping.get(), args.request, args.ready};
    if (!stream->child.start(current_executable(), worker_flag, inherited_handles) || !stream->request_frame()) return false;
    stream->size = {region.width(), region.height()};
    stream_ = std::move(stream);
    return true;
}

CaptureState HdrRecordingCapture::sample(Image& image, DWORD wait_ms, HANDLE canceled) {
    if (!stream_) return CaptureState::Unavailable;
    auto& stream = *stream_;
    const HANDLE events[]{stream.ready.get(), stream.child.handle(), canceled};
    switch (WaitForMultipleObjects(canceled ? 3 : 2, events, FALSE, wait_ms)) {
    case WAIT_OBJECT_0: break;
    case WAIT_TIMEOUT:
        return GetTickCount64() - stream.requested < frame_deadline_ms ? CaptureState::Unchanged : CaptureState::Unavailable;
    default: return CaptureState::Unavailable;
    }

    Reply reply{};
    std::memcpy(&reply, stream.view.get() + offsetof(SharedFrame, reply), sizeof(reply));
    const bool use_frame = reply == Reply::Frame && !stream.discard;
    if (use_frame) {
        image = Image(stream.size.x, stream.size.y);
        std::memcpy(image.pixels().data(), stream.view.get() + sizeof(SharedFrame), image.pixels().size_bytes());
    }
    stream.discard = false;
    if (!stream.request_frame()) {
        image = {};
        return CaptureState::Unavailable;
    }
    return use_frame ? CaptureState::Changed : CaptureState::Unchanged;
}

void HdrRecordingCapture::discard_pending() {
    if (stream_) stream_->discard = true;
}

std::optional<int> run_hdr_recording_worker(std::wstring_view command_line) noexcept {
    const auto separator = command_line.find(L' ');
    if (command_line.substr(0, separator) != worker_flag) return {};
    if (separator == std::wstring_view::npos) return 1;
    try {
        const auto value = read_inherited_handle(command_line.substr(separator + 1));
        if (!value) return 1;
        const Handle mapping(reinterpret_cast<HANDLE>(value));
        const auto view = map_frame(mapping.get());
        if (!view) return 1;
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(view.get(), &info, sizeof(info))) return 1;
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        return capture_frames(view.get(), info.RegionSize);
    } catch (...) {
        return 1;
    }
}

} // namespace wsnip::win
