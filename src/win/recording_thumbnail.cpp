#include "win/recording_thumbnail.hpp"

#include "win/clip_reader.hpp"
#include "win/image_io.hpp"
#include "win/worker_process.hpp"

#include <algorithm>
#include <array>
#include <cstring>

namespace wsnip::win {
namespace {
constexpr std::wstring_view flag = L"--recording-thumbnail";
constexpr DWORD timeout_ms = 3200;
constexpr auto edge = recording_thumbnail_edge;
using Handle = std::unique_ptr<void, decltype([](HANDLE handle) { CloseHandle(handle); })>;

struct Thumbnail {
    std::array<wchar_t, 32768> path;
    Point size;
    std::array<uint32_t, edge * edge> pixels;
};
using View = std::unique_ptr<Thumbnail, decltype([](Thumbnail* view) { UnmapViewOfFile(view); })>;

View view_thumbnail(HANDLE mapping) {
    return View(static_cast<Thumbnail*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(Thumbnail))));
}

Image first_frame(const std::filesystem::path& path) {
    const auto extension = path.extension().native();
    if (CompareStringOrdinal(extension.c_str(), -1, L".gif", -1, TRUE) == CSTR_EQUAL)
        return load_image(path, {edge, edge});
    Image frame;
    if (FAILED(read_clip_frame(path, RecordingFormat::Mp4, 0, frame, {}))) return {};
    if (frame.width() <= edge && frame.height() <= edge) return frame;
    const auto fit = aspect_fit_rect({0, 0, edge, edge}, {frame.width(), frame.height()});
    return scale_recording_frame(frame, {fit.width(), fit.height()});
}

bool valid(Point size) {
    return size.x > 0 && size.y > 0 && size.x <= edge && size.y <= edge;
}
} // namespace

Image read_recording_thumbnail(const std::filesystem::path& file, std::stop_token stop) {
    if (stop.stop_requested() || !file.is_absolute()) return {};
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
    const Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, &attributes, PAGE_READWRITE, 0, sizeof(Thumbnail), nullptr));
    if (!mapping) return {};
    const auto view = view_thumbnail(mapping.get());
    const auto& path = file.native();
    if (!view || path.size() >= view->path.size()) return {};
    std::copy(path.begin(), path.end(), view->path.begin());
    view->path[path.size()] = 0;
    const auto exit = run_isolated_worker(current_executable(), flag, mapping.get(), stop, GetTickCount64() + timeout_ms);
    if (exit != 0 || !valid(view->size) || stop.stop_requested()) return {};
    Image result(view->size.x, view->size.y);
    std::memcpy(result.pixels().data(), view->pixels.data(), result.pixels().size_bytes());
    return result;
}

std::optional<int> run_recording_thumbnail_process(std::wstring_view command_line) {
    const auto separator = command_line.find(L' ');
    if (command_line.substr(0, separator) != flag) return std::nullopt;
    if (separator == command_line.npos) return 1;
    try {
        const Handle mapping(reinterpret_cast<HANDLE>(read_inherited_handle(command_line.substr(separator + 1))));
        const auto view = mapping ? view_thumbnail(mapping.get()) : View{};
        if (!view) return 1;
        const auto end = std::ranges::find(view->path, L'\0');
        if (end == view->path.end()) return 1;
        const std::filesystem::path path(view->path.begin(), end);
        if (!path.is_absolute() || FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 1;
        struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
        const auto thumbnail = first_frame(path);
        const Point size{thumbnail.width(), thumbnail.height()};
        if (!valid(size)) return 1;
        std::memcpy(view->pixels.data(), thumbnail.pixels().data(), thumbnail.pixels().size_bytes());
        view->size = size;
        return 0;
    } catch (...) {
        return 1;
    }
}

} // namespace wsnip::win
