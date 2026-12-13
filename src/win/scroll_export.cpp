#include "win/scroll_export.hpp"

#include <windows.h>

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <new>
#include <system_error>
#include <thread>

namespace wsnip::win {
namespace {
void release_pages(uint32_t* base) noexcept {
    VirtualFree(base, 0, MEM_RELEASE);
}

// A large export otherwise commits a second copy of the entire document
// while the captured strips are still live. Reserve addresses once, then
// commit only the rows or columns the stitcher is about to write.
class PagedOutput final : public ScrollOutputBuffer {
public:
    ~PagedOutput() override { stop(); }

    int begin(Point size, ScrollAxis axis) override {
        constexpr size_t mib = 1024 * 1024;
        const auto bytes = static_cast<size_t>(size.x) * size.y * sizeof(uint32_t);
        if (bytes < 32 * mib) return 0;
        memory_.reset(static_cast<uint32_t*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE, PAGE_READWRITE)));
        if (!memory_) return 0;
        size_ = size;
        vertical_ = axis == ScrollAxis::Vertical;
        extent_ = vertical_ ? size.y : size.x;

        // Aim for 8 MiB per batch. A wide horizontal image needs one
        // commit per destination row, so prefer two pages at a time.
        const int cross = vertical_ ? size.x : size.y;
        const int lines = static_cast<int>(8 * mib / (sizeof(uint32_t) * cross));
        SYSTEM_INFO info{};
        GetSystemInfo(&info);
        page_size_ = info.dwPageSize;
        const int column_page = static_cast<int>(page_size_ / sizeof(uint32_t));
        batch_ = vertical_ ? std::max(1, lines) : (lines > column_page ? 2 : 1) * column_page;
        try {
            worker_ = std::thread([this] { prepare_ahead(); });
        } catch (const std::system_error&) {
            // Low on thread resources. Commit on the exporting thread.
        }
        return batch_;
    }

    uint32_t* prepare(int first, int end) override {
        if (worker_.joinable()) {
            std::unique_lock lock(mutex_);
            consumed_ = first;
            changed_.notify_one();
            changed_.wait(lock, [&] { return prepared_ >= end || failed_; });
            if (failed_) throw std::bad_alloc();
        } else if (!make_visible(first, end, false)) {
            throw std::bad_alloc();
        }
        return memory_.get();
    }

    Image finish() override {
        stop();
        return Image::from_buffer(size_.x, size_.y, static_cast<size_t>(size_.x) * size_.y, std::move(memory_));
    }

private:
    bool commit(size_t start, size_t pixels, bool touch) {
        auto* base = memory_.get() + start;
        const size_t bytes = pixels * sizeof(uint32_t);
        if (!VirtualAlloc(base, bytes, MEM_COMMIT, PAGE_READWRITE)) return false;
        if (touch) {
            // Resolve first-write faults before the copy. Each write
            // stays inside the batch, even on a partially shared page.
            volatile auto* data = reinterpret_cast<unsigned char*>(base);
            for (size_t i = 0; i < bytes; i += page_size_) data[i] = 0;
        }
        return true;
    }

    bool make_visible(int first, int end, bool touch) {
        const auto length = static_cast<size_t>(end - first);
        if (vertical_) return commit(static_cast<size_t>(first) * size_.x, length * size_.x, touch);
        for (int y = 0; y < size_.y; ++y) {
            if (!commit(static_cast<size_t>(y) * size_.x + first, length, touch)) return false;
        }
        return true;
    }

    void prepare_ahead() {
        // At most the batch being copied and its immediate successor.
        for (int first = 0; first < extent_;) {
            {
                std::unique_lock lock(mutex_);
                changed_.wait(lock, [&] { return stopping_ || first <= consumed_ + batch_; });
                if (stopping_) return;
            }
            const int end = std::min(extent_, first + batch_);
            const bool ok = make_visible(first, end, true);
            {
                std::lock_guard lock(mutex_);
                failed_ = !ok;
                if (ok) prepared_ = end;
            }
            changed_.notify_one();
            if (!ok) return;
            first = end;
        }
    }

    void stop() {
        if (!worker_.joinable()) return;
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        changed_.notify_one();
        worker_.join();
    }

    Image::Buffer memory_{nullptr, release_pages};
    Point size_{};
    bool vertical_{};
    size_t page_size_{};
    int extent_{}, batch_{};
    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable changed_;
    int prepared_{}, consumed_{};
    bool failed_{}, stopping_{};
};
} // namespace

Image export_scroll(ScrollStitcher& stitch) {
    PagedOutput output;
    return stitch.take_output(&output);
}
} // namespace wsnip::win
