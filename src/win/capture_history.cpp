#include "win/capture_history.hpp"

#include "core/recording.hpp"

#include <cwchar>
#include <shlobj.h>

namespace wsnip::win {
namespace {
constexpr size_t pending_jobs = 4;
constexpr size_t pending_bytes = 192ull * 1024 * 1024;
constexpr uint64_t disk_bytes = 384ull * 1024 * 1024;
constexpr auto thumb_prefix = L"thumb-";
constexpr auto stage_prefix = L"stage-";

Image small_preview(const Image& image) {
    const auto thumb = aspect_fit_rect({0, 0, 212, 124}, {image.width(), image.height()});
    return scale_recording_frame(image, {thumb.width(), thumb.height()});
}

CaptureEntry entry_for(Point size) {
    GUID id{};
    wchar_t guid[39]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, guid, static_cast<int>(std::size(guid)))) return {};
    FILETIME time{};
    GetSystemTimePreciseAsFileTime(&time);
    const auto ticks = (static_cast<uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
    wchar_t name[96]{};
    if (swprintf_s(name, L"shot-%016llx-%dx%d-%ls.png", static_cast<unsigned long long>(ticks), size.x, size.y, guid) < 0)
        return {};
    return {name, time, size};
}

std::optional<CaptureEntry> parse_entry(const std::wstring& name) {
    if (!name.starts_with(L"shot-") || !name.ends_with(L"}.png") || name.size() < 66 || name.size() > 86) return {};
    unsigned long long ticks{};
    Point size{};
    if (swscanf_s(name.c_str(), L"shot-%16llx-%7dx%7d-{", &ticks, &size.x, &size.y) != 3 || size.x <= 0 || size.y <= 0 ||
        static_cast<uint64_t>(size.x) * size.y > Image::max_pixels) return {};
    const auto id = name.substr(name.size() - 42, 38);
    GUID guid{};
    if (id.front() != L'{' || id.back() != L'}' || FAILED(CLSIDFromString(id.c_str(), &guid))) return {};
    return CaptureEntry{name, {static_cast<DWORD>(ticks), static_cast<DWORD>(ticks >> 32)}, size};
}

struct StoredEntry { CaptureEntry entry; uint64_t bytes; };

std::vector<StoredEntry> files_in(const std::filesystem::path& directory, bool* complete = nullptr) {
    if (complete) *complete = true;
    if (directory.empty()) return {};
    struct Scan {
        HANDLE handle;
        ~Scan() { if (handle != INVALID_HANDLE_VALUE) FindClose(handle); }
    };
    WIN32_FIND_DATAW file{};
    const Scan scan{FindFirstFileW((directory / L"shot-*.png").c_str(), &file)};
    if (scan.handle == INVALID_HANDLE_VALUE) {
        const auto status = GetLastError();
        if (complete) *complete = status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
        return {};
    }
    std::vector<StoredEntry> entries;
    do {
        if (file.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        auto entry = parse_entry(file.cFileName);
        if (entry) entries.push_back({std::move(*entry), (static_cast<uint64_t>(file.nFileSizeHigh) << 32) | file.nFileSizeLow});
    } while (FindNextFileW(scan.handle, &file));
    if (complete) *complete = GetLastError() == ERROR_NO_MORE_FILES;
    std::ranges::sort(entries, std::greater{}, [](const StoredEntry& item) { return item.entry.name; });
    return entries;
}

bool remove_file(const std::filesystem::path& file) {
    if (DeleteFileW(file.c_str())) return true;
    const auto status = GetLastError();
    return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
}

bool remove_entry(const std::filesystem::path& directory, const CaptureEntry& entry) {
    const bool removed = remove_file(directory / entry.name);
    const bool removed_thumb = remove_file(directory / (thumb_prefix + entry.name));
    return removed && removed_thumb;
}

bool prune(const std::filesystem::path& directory, size_t limit) {
    bool removed{};
    const auto entries = files_in(directory, &removed);
    uint64_t total = 0;
    for (size_t i = 0; i < entries.size(); ++i) {
        if (i >= limit || entries[i].bytes > disk_bytes - total) removed = remove_entry(directory, entries[i].entry) && removed;
        else total += entries[i].bytes;
    }
    return removed;
}

void remove_stale_writes(const std::filesystem::path& directory) {
    std::error_code error;
    for (std::filesystem::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
        const auto name = it->path().filename().native();
        if (name.starts_with(L"stage-shot-") || name.starts_with(L"stage-thumb-shot-")) remove_file(it->path());
    }
}
} // namespace

CaptureHistory::CaptureHistory(std::filesystem::path location) : location_(std::move(location)) {}

CaptureHistory::~CaptureHistory() {
    if (!work_) return;
    WaitForThreadpoolWorkCallbacks(work_, FALSE);
    CloseThreadpoolWork(work_);
}

const std::filesystem::path& CaptureHistory::directory() {
    std::call_once(resolve_directory_, [this] {
        if (location_.empty()) {
            PWSTR known{};
            if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &known))) {
                std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> folder(known, CoTaskMemFree);
                location_ = std::filesystem::path(folder.get()) / L"WSnip" / L"History";
            }
        }
        if (!location_.empty()) remove_stale_writes(location_);
    });
    return location_;
}

std::optional<CaptureEntry> CaptureHistory::record_with_entry(Image&& image) noexcept {
    CaptureEntry receipt;
    if (!enqueue(image, &image, &receipt)) return {};
    return receipt;
}

bool CaptureHistory::enqueue(const Image& image, Image* movable, CaptureEntry* receipt) noexcept {
    if (image.empty()) return false;
    try {
        std::lock_guard lock(state_);
        const auto bytes = image.pixels().size_bytes();
        if (!limit_ || jobs_.size() + active_.has_value() >= pending_jobs || bytes > pending_bytes - bytes_) return false;
        if (!work_) work_ = CreateThreadpoolWork(on_work, this, nullptr);
        if (!work_) return false;
        auto entry = entry_for({image.width(), image.height()});
        if (entry.name.empty()) return false;
        if (receipt) *receipt = entry;
        auto pixels = movable ? std::make_shared<Image>(std::move(*movable)) : std::make_shared<Image>(image);
        jobs_.push_back({std::move(entry), std::move(pixels), generation_});
        bytes_ += bytes;
        if (!submitted_) {
            submitted_ = true;
            SubmitThreadpoolWork(work_);
        }
        return true;
    } catch (...) {
        // History is optional. The clipboard, pin and export still work.
        return false;
    }
}

void CALLBACK CaptureHistory::on_work(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) {
    static_cast<CaptureHistory*>(context)->run();
}

void CaptureHistory::run() {
    const auto apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    for (;;) {
        const Job* job{};
        {
            std::lock_guard lock(state_);
            if (jobs_.empty()) { submitted_ = false; break; }
            active_.emplace(std::move(jobs_.front()));
            jobs_.pop_front();
            job = &*active_;
        }
        if (SUCCEEDED(apartment)) {
            try { store(*job); }
            catch (...) { /* A failed cache write does not stop following writes. */ }
        }
        {
            std::lock_guard lock(state_);
            bytes_ -= job->pixels->pixels().size_bytes();
            active_.reset();
        }
    }
    if (SUCCEEDED(apartment)) CoUninitialize();
}

void CaptureHistory::store(const Job& job) {
    const auto& folder = directory();
    if (folder.empty()) return;
    const auto thumbnail_file = thumb_prefix + job.entry.name;
    struct Staging {
        std::filesystem::path image, thumb;
        ~Staging() { DeleteFileW(image.c_str()); DeleteFileW(thumb.c_str()); }
    } stage{folder / (stage_prefix + job.entry.name), folder / (stage_prefix + thumbnail_file)};
    if (!save_image(*job.pixels, ImageFormat::PNG, stage.image)) return;
    const auto thumb = small_preview(*job.pixels);
    const bool has_thumb = save_image(thumb, ImageFormat::PNG, stage.thumb);
    std::lock_guard lock_disk(disk_);
    {
        std::lock_guard lock_state(state_);
        if (job.generation != generation_ || job.discarded) return;
    }
    const auto image_path = folder / job.entry.name;
    if (MoveFileExW(stage.image.c_str(), image_path.c_str(), MOVEFILE_WRITE_THROUGH)) {
        if (has_thumb) MoveFileExW(stage.thumb.c_str(), (folder / thumbnail_file).c_str(), MOVEFILE_WRITE_THROUGH);
        prune(folder, limit_);
    }
}

std::vector<CaptureEntry> CaptureHistory::recent() {
    std::lock_guard lock_disk(disk_);
    if (!limit_) return {};
    auto entries = files_in(directory());
    std::vector<CaptureEntry> result;
    result.reserve(entries.size() + pending_jobs);
    for (auto& file : entries) result.push_back(std::move(file.entry));
    {
        std::lock_guard lock_state(state_);
        const auto append = [&](const Job& job) {
            if (job.generation == generation_ && !job.discarded) result.push_back(job.entry);
        };
        if (active_) append(*active_);
        for (const auto& job : jobs_) append(job);
    }
    std::ranges::sort(result, std::greater{}, &CaptureEntry::name);
    result.erase(std::unique(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.name == b.name; }), result.end());
    if (result.size() > limit_) result.resize(limit_);
    return result;
}

std::shared_ptr<const Image> CaptureHistory::pending_image(const CaptureEntry& entry) {
    std::lock_guard lock(state_);
    const auto match = [&](const Job& job) {
        return job.generation == generation_ && !job.discarded && job.entry.name == entry.name;
    };
    if (active_ && match(*active_)) return active_->pixels;
    if (const auto it = std::ranges::find_if(jobs_, match); it != jobs_.end()) return it->pixels;
    return {};
}

Image CaptureHistory::load(const CaptureEntry& entry) {
    if (const auto pending = pending_image(entry)) return *pending;
    const auto& folder = directory();
    return folder.empty() ? Image{} : load_image(folder / entry.name);
}

Image CaptureHistory::preview(const CaptureEntry& entry, Point limit) {
    if (limit.x <= 0 || limit.y <= 0) return {};
    if (const auto pending = pending_image(entry)) {
        if (pending->width() <= limit.x && pending->height() <= limit.y) return *pending;
        const auto fit = aspect_fit_rect({0, 0, limit.x, limit.y}, {pending->width(), pending->height()});
        return scale_recording_frame(*pending, {fit.width(), fit.height()});
    }
    const auto& folder = directory();
    return folder.empty() ? Image{} : load_image(folder / entry.name, limit);
}

Image CaptureHistory::thumbnail(const CaptureEntry& entry) {
    if (const auto pending = pending_image(entry)) return small_preview(*pending);
    const auto& folder = directory();
    return folder.empty() ? Image{} : load_image(folder / (thumb_prefix + entry.name));
}

bool CaptureHistory::remove(const CaptureEntry& entry) {
    if (!parse_entry(entry.name)) return false;
    std::lock_guard lock_disk(disk_);
    {
        std::lock_guard lock_state(state_);
        if (active_ && active_->entry.name == entry.name) active_->discarded = true;
        const auto queued = std::ranges::find_if(jobs_, [&](const Job& job) { return job.entry.name == entry.name; });
        if (queued != jobs_.end()) {
            bytes_ -= queued->pixels->pixels().size_bytes();
            jobs_.erase(queued);
        }
    }
    const auto& folder = directory();
    return folder.empty() || remove_entry(folder, entry);
}

bool CaptureHistory::clear() {
    std::lock_guard lock_disk(disk_);
    discard_pending();
    return prune(directory(), 0);
}

bool CaptureHistory::set_limit(size_t limit) {
    limit = std::min(limit, maximum);
    std::lock_guard lock_disk(disk_);
    const bool trim = limit < limit_;
    {
        std::lock_guard lock_state(state_);
        limit_ = limit;
    }
    if (!trim) return true;
    if (!limit) discard_pending();
    return prune(directory(), limit);
}

void CaptureHistory::discard_pending() {
    // The caller holds disk_, so a staged write cannot publish during this reset.
    std::lock_guard lock(state_);
    ++generation_;
    for (const auto& job : jobs_) bytes_ -= job.pixels->pixels().size_bytes();
    jobs_.clear();
}

} // namespace wsnip::win
