#include "win/clip_previews.hpp"


namespace wsnip::win {
namespace {
constexpr auto cancelled = HRESULT_FROM_WIN32(ERROR_CANCELLED);

std::shared_ptr<const Image> preview_image(const Image& image, Point maximum) {
    if (image.empty()) return {};
    const auto ratio = std::min({1.0, static_cast<double>(maximum.x) / image.width(), static_cast<double>(maximum.y) / image.height()});
    const Point size{std::max(1, static_cast<int>(image.width() * ratio)), std::max(1, static_cast<int>(image.height() * ratio))};
    return std::make_shared<const Image>(scale_recording_frame(image, size));
}

struct ComApartment {
    HRESULT status{CoInitializeEx(nullptr, COINIT_MULTITHREADED)};
    ~ComApartment() { if (SUCCEEDED(status)) CoUninitialize(); }
};
} // namespace

void ClipPreviewWorker::start(HWND window, std::filesystem::path path, RecordingFormat format) {
    thread_ = std::jthread([this, window, source = std::move(path), format](std::stop_token stop) {
        HRESULT status = E_FAIL;
        try {
            const ComApartment apartment;
            status = FAILED(apartment.status) ? apartment.status : run(window, source, format, stop);
        } catch (const std::bad_alloc&) { status = E_OUTOFMEMORY; }
        catch (...) {}
        if (FAILED(status) && !stop.stop_requested()) {
            std::lock_guard lock(mutex_);
            result_.status = status;
            notify(window);
        }
    });
}

void ClipPreviewWorker::stop() {
    if (!thread_.joinable()) return;
    thread_.request_stop();
    changed_.notify_one();
    thread_.join();
}

void ClipPreviewWorker::request(int64_t position) {
    {
        std::lock_guard lock(mutex_);
        position_ = position;
    }
    changed_.notify_one();
}

ClipPreviews ClipPreviewWorker::latest() {
    std::lock_guard lock(mutex_);
    notified_ = false;
    return result_;
}

void ClipPreviewWorker::notify(HWND window) {
    if (!notified_) notified_ = PostMessageW(window, clip_previews_ready, 0, 0) != FALSE;
}

HRESULT ClipPreviewWorker::run_mp4(HWND window, const std::filesystem::path& path, std::stop_token stop) {
    size_t slot = 0;
    while (!stop.stop_requested()) {
        if (slot == clip_thumbnail_count) {
            std::unique_lock lock(mutex_);
            changed_.wait(lock, stop, [this] { return position_.has_value(); });
            if (stop.stop_requested()) break;
        }
        // Release the decoder and its full-resolution buffer before waiting
        // for another batch of scrub requests during crop editing.
        Mp4ClipReader reader;
        auto status = reader.open(path, false);
        if (FAILED(status)) return status;
        {
            std::lock_guard lock(mutex_);
            result_.info = reader.info();
            notify(window);
        }
        Image image;
        while (!stop.stop_requested()) {
            std::optional<int64_t> want;
            {
                std::lock_guard lock(mutex_);
                want.swap(position_);
            }
            if (want) {
                if (FAILED(reader.image_at(*want, image, stop))) continue;
                auto pixels = preview_image(image, {1440, 960});
                std::lock_guard lock(mutex_);
                if (!position_) {
                    result_.frame = std::move(pixels);
                    notify(window);
                }
            } else if (slot < clip_thumbnail_count) {
                const auto index = slot++;
                const auto at = reader.info().duration * static_cast<int64_t>(index * 2 + 1) / static_cast<int64_t>(2 * clip_thumbnail_count);
                if (FAILED(reader.image_at(at, image, stop))) continue;
                auto thumbnail = preview_image(image, {128, 72});
                std::lock_guard lock(mutex_);
                result_.thumbnails[index] = std::move(thumbnail);
                notify(window);
            } else break;
        }
    }
    return cancelled;
}

HRESULT ClipPreviewWorker::run(HWND window, const std::filesystem::path& path, RecordingFormat format, std::stop_token stop) {
    if (format == RecordingFormat::Mp4) return run_mp4(window, path, stop);
    GifClipReader reader;
    const auto status = reader.open(path, stop);
    if (FAILED(status)) return status;
    auto first = preview_image(reader.image(), {1440, 960});
    {
        std::lock_guard lock(mutex_);
        result_.info = reader.info();
        result_.gif_frame_times = reader.frame_times();
        result_.frame = std::move(first);
        notify(window);
    }
    // Decode thumbnail and seek requests serially with one full-size GIF
    // canvas. Scrubbing can take over between thumbnails.
    size_t slot = 0;
    size_t displayed = 0;
    while (!stop.stop_requested()) {
        std::optional<int64_t> want;
        {
            std::unique_lock lock(mutex_);
            if (slot == clip_thumbnail_count) changed_.wait(lock, stop, [this] { return position_.has_value(); });
            if (stop.stop_requested()) return cancelled;
            want.swap(position_);
        }
        if (want) {
            const auto index = reader.frame_index(*want);
            if (index == displayed) continue;
            if (!reader.frame(index, stop)) return stop.stop_requested() ? cancelled : E_FAIL;
            auto pixels = preview_image(reader.image(), {1440, 960});
            displayed = index;
            std::lock_guard lock(mutex_);
            result_.frame = std::move(pixels);
            notify(window);
        } else if (slot < clip_thumbnail_count) {
            const auto at = reader.info().duration * static_cast<int64_t>(slot * 2 + 1) / static_cast<int64_t>(2 * clip_thumbnail_count);
            if (!reader.frame_at(at, stop)) return stop.stop_requested() ? cancelled : E_FAIL;
            auto thumbnail = preview_image(reader.image(), {128, 72});
            std::lock_guard lock(mutex_);
            result_.thumbnails[slot++] = std::move(thumbnail);
            notify(window);
        }
    }
    return cancelled;
}

} // namespace wsnip::win
