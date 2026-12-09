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
    static constexpr size_t maximum = 200;

    explicit CaptureHistory(std::filesystem::path location = {});
    ~CaptureHistory();
    bool record(Image&& image) noexcept { return enqueue(image, &image, nullptr); }
    bool record_copy(const Image& image) noexcept { return enqueue(image, nullptr, nullptr); }
    std::optional<CaptureEntry> record_with_entry(Image&& image) noexcept;
    std::vector<CaptureEntry> recent();
    Image load(const CaptureEntry& entry);
    Image thumbnail(const CaptureEntry& entry);
    Image preview(const CaptureEntry& entry, Point limit);
    std::shared_ptr<const Image> pending_image(const CaptureEntry& entry);
    const std::filesystem::path& directory();
    bool remove(const CaptureEntry& entry);
    bool clear();
    bool set_limit(size_t limit);

private:
    struct Job {
        CaptureEntry entry;
        std::shared_ptr<const Image> pixels;
        uint64_t generation;
        bool discarded{};
    };
    static void CALLBACK on_work(PTP_CALLBACK_INSTANCE, void*, PTP_WORK);
    bool enqueue(const Image& image, Image* movable, CaptureEntry* receipt) noexcept;
    void run();
    void store(const Job& job);
    void discard_pending();

    std::filesystem::path location_;
    std::once_flag resolve_directory_;
    std::mutex state_;
    std::mutex disk_;
    std::deque<Job> jobs_;
    std::optional<Job> active_;
    size_t bytes_{};
    size_t limit_{capacity};
    uint64_t generation_{};
    PTP_WORK work_{};
    bool submitted_{};
};

} // namespace wsnip::win
