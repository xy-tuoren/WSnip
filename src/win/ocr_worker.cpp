#include "win/ocr_worker.hpp"

#include "win/ocr_worker_detail.hpp"
#include "win/worker_process.hpp"

#include <array>
#include <atomic>
#include <cstring>
#include <memory>

namespace wsnip::win {
namespace {
using namespace ocr_worker_detail;
using Handle = std::unique_ptr<void, decltype([](HANDLE value) { CloseHandle(value); })>;
using View = std::unique_ptr<std::byte, decltype([](std::byte* value) { UnmapViewOfFile(value); })>;

constexpr auto worker_flag = L"--ocr-worker";
constexpr uint32_t protocol_version = 1;
constexpr size_t reply_capacity = 8 * 1024 * 1024;
constexpr ULONGLONG worker_timeout_ms = 45'000;
std::atomic_bool enabled{};

struct Transfer {
    uint32_t version{protocol_version};
    Operation operation{};
    int32_t width{}, height{};
    uint32_t language_length{};
    std::array<wchar_t, 85> language{};
    OcrStatus status{OcrStatus::Failed};
    uint32_t reply_size{};
};
static_assert(sizeof(Transfer) % alignof(uint32_t) == 0);
static_assert(sizeof(Transfer) + Image::max_pixels * sizeof(uint32_t) + reply_capacity <= MAXDWORD);

size_t image_bytes(const Transfer& transfer) {
    if (transfer.width <= 0 || transfer.height <= 0) return 0;
    const auto count = static_cast<uint64_t>(transfer.width) * transfer.height;
    if (count > Image::max_pixels) return 0;
    return static_cast<size_t>(count) * sizeof(uint32_t);
}

size_t transfer_bytes(size_t pixels) { return sizeof(Transfer) + pixels + reply_capacity; }

View map(HANDLE mapping, size_t bytes, DWORD access) {
    return View(static_cast<std::byte*>(MapViewOfFile(mapping, access, 0, 0, bytes)));
}

bool copy_pixels(std::byte* destination, const Image& image, Rect area, std::stop_token stop) {
    const auto stride = static_cast<size_t>(area.width()) * sizeof(uint32_t);
    // Check cancellation even when copying an unusually wide strip.
    constexpr size_t limit = 512 * 1024;
    for (int y = area.top; y < area.bottom; ++y) {
        const auto* source = reinterpret_cast<const std::byte*>(image.row(y) + area.left);
        for (size_t offset = 0; offset < stride; offset += limit) {
            if (stop.stop_requested()) return false;
            std::memcpy(destination + offset, source + offset, std::min(limit, stride - offset));
        }
        destination += stride;
    }
    return true;
}

int recognize_mapping(HANDLE mapping) {
    auto header = map(mapping, sizeof(Transfer), FILE_MAP_READ);
    if (!header) return 1;
    Transfer transfer;
    std::memcpy(&transfer, header.get(), sizeof(transfer));
    header.reset();
    const auto size = image_bytes(transfer);
    if (transfer.version != protocol_version || !size || transfer.language_length > transfer.language.size() ||
        transfer.operation > Operation::Sensitive) return 1;
    const auto view = map(mapping, transfer_bytes(size), FILE_MAP_WRITE);
    if (!view) return 1;
    const auto* data = reinterpret_cast<const uint32_t*>(view.get() + sizeof(transfer));
    const Pixels pixels{transfer.width, transfer.height, data};
    const auto output = recognize_in_process(pixels, pixels.bounds(), transfer.operation,
        std::wstring_view(transfer.language.data(), transfer.language_length), {});
    const auto count = write_response({view.get() + sizeof(transfer) + size, reply_capacity}, transfer.operation, output);
    if (!count) return 1;
    transfer.status = output.text.status;
    transfer.reply_size = static_cast<uint32_t>(*count);
    std::memcpy(view.get(), &transfer, sizeof(transfer));
    return 0;
}
} // namespace

void enable_ocr_worker() { enabled.store(true, std::memory_order_relaxed); }

std::optional<int> run_ocr_worker(std::wstring_view command_line) noexcept {
    const auto separator = command_line.find(L' ');
    if (command_line.substr(0, separator) != worker_flag) return {};
    if (separator == std::wstring_view::npos) return 1;
    try {
        const Handle mapping(reinterpret_cast<HANDLE>(read_inherited_handle(command_line.substr(separator + 1))));
        return mapping ? recognize_mapping(mapping.get()) : 1;
    } catch (...) {
        return 1;
    }
}

namespace ocr_worker_detail {
std::optional<Response> recognize_isolated(const Image& image, Rect area, Operation operation, std::wstring_view language,
                                          std::stop_token stop) {
    if (stop.stop_requested()) return Response{{OcrStatus::Canceled}, {}};
    if (!enabled.load(std::memory_order_relaxed)) return {};
    area = intersect(area, image.bounds());
    if (image.empty() || area.empty()) return Response{{OcrStatus::Complete}, {}};
    try {
        Transfer transfer;
        if (language.size() > transfer.language.size()) return {};
        transfer.operation = operation;
        transfer.width = area.width();
        transfer.height = area.height();
        transfer.language_length = static_cast<uint32_t>(language.size());
        std::copy(language.begin(), language.end(), transfer.language.begin());
        const auto size = image_bytes(transfer);
        if (!size) return {};
        const auto bytes = transfer_bytes(size);
        SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
        const Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, &attributes, PAGE_READWRITE, 0, static_cast<DWORD>(bytes), nullptr));
        if (!mapping) return {};
        const auto view = map(mapping.get(), bytes, FILE_MAP_WRITE);
        if (!view) return {};
        std::memcpy(view.get(), &transfer, sizeof(transfer));
        if (!copy_pixels(view.get() + sizeof(transfer), image, area, stop)) return Response{{OcrStatus::Canceled}, {}};
        const auto exit = run_isolated_worker(current_executable(), worker_flag, mapping.get(), stop,
                                              GetTickCount64() + worker_timeout_ms);
        if (stop.stop_requested()) return Response{{OcrStatus::Canceled}, {}};
        if (exit != 0) return {};
        std::memcpy(&transfer, view.get(), sizeof(transfer));
        if (transfer.version != protocol_version || transfer.reply_size > reply_capacity || transfer.status < OcrStatus::Complete ||
            transfer.status > OcrStatus::Canceled) return {};
        auto result = read_response({view.get() + sizeof(transfer) + size, transfer.reply_size}, operation, transfer.status,
                                    {0, 0, area.width(), area.height()});
        if (stop.stop_requested()) return Response{{OcrStatus::Canceled}, {}};
        if (result && operation == Operation::Sensitive)
            for (auto& box : result->masks) box = box.offset(area.left, area.top);
        return result;
    } catch (...) {
        return {};
    }
}
} // namespace ocr_worker_detail
} // namespace wsnip::win
