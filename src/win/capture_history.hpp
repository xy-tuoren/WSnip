#pragma once

#include "win/image_io.hpp"

#include <deque>
#include <mutex>

namespace wsnip::win {

struct CaptureEntry {
    std::wstring name;
    FILETIME time{};
    Point size;
};

class CaptureHistory {
public:
    static constexpr size_t capacity = 15;

    explicit CaptureHistory(std::filesystem::path location = {});
    ~CaptureHistory();
    void record(Image&& image) noexcept { enqueue(image, &image); }
    void record_copy(const Image& image) noexcept { enqueue(image, nullptr); }
    std::vector<CaptureEntry> recent();
    Image load(const CaptureEntry& entry);
    Image thumbnail(const CaptureEntry& entry);
    const std::filesystem::path& directory();
    bool clear();

private:
    struct Job {
        CaptureEntry entry;
        std::shared_ptr<const Image> pixels;
        uint64_t generation;
    };
    static void CALLBACK on_work(PTP_CALLBACK_INSTANCE, void*, PTP_WORK);
    void enqueue(const Image& image, Image* movable) noexcept;
    void run();
    void store(const Job& job);

    std::filesystem::path location_;
    std::once_flag resolve_directory_;
    std::mutex state_;
    std::mutex disk_;
    std::deque<Job> jobs_;
    std::optional<Job> active_;
    size_t bytes_{};
    uint64_t generation_{};
    PTP_WORK work_{};
    bool submitted_{};
};

} // namespace wsnip::win
