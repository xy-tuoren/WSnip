#include "win/collage_studio.hpp"
#include "win/text_note.hpp"

#include <iterator>
#include <utility>

namespace wsnip::win {
namespace {
constexpr size_t source_bytes_limit = 192ull * 1024 * 1024;

size_t backing_bytes(const CollageSource& source) {
    if (source.pixels) return source.pixels->pixels().size_bytes();
    return source.note.empty() ? 0 : text_note_pixel_budget * sizeof(uint32_t);
}
} // namespace

bool CollageStudio::can_add_sources() const {
    return !closing_ && !dialog_open_ && work_ != Work::Prepare && prepared_.size() + sources_.size() < max_collage_items;
}

bool CollageStudio::append_sources(std::vector<CollageSource> sources) {
    if (closing_ || sources.empty()) return false;
    if (work_ == Work::Prepare || dialog_open_) {
        status(L"请等当前操作完成", L"Wait for the current action to finish");
        return false;
    }
    if (sources.size() + sources_.size() + prepared_.size() > max_collage_items) {
        status(L"最多可加入 24 张图片", L"Add up to 24 images");
        return false;
    }
    size_t bytes{};
    for (const auto& item : prepared_) bytes += backing_bytes(item->source);
    for (const auto& item : sources_) bytes += backing_bytes(item);
    for (const auto& item : sources) bytes += backing_bytes(item);
    if (bytes > source_bytes_limit) {
        status(L"剪贴板和未保存截图所占内存已达上限，请先保存为图片文件", L"Image memory limit reached. Add these images as files.");
        return false;
    }
    sources_.reserve(sources_.size() + sources.size());
    std::ranges::move(sources, std::back_inserter(sources_));
    status(L"正在加入图片…", L"Adding images…");
    update_controls();
    dispatch_pending();
    return true;
}

void CollageStudio::dispatch_pending() {
    if (work_ != Work::Idle || closing_ || dialog_open_) return;
    if (!sources_.empty()) {
        start_work(Work::Prepare);
    } else if (preview_pending_) {
        preview_pending_ = false;
        start_work(Work::Preview, fit_collage(output_plan_, {1440, 1080}));
    }
}

void CollageStudio::request_export(Work work) {
    if (closing_ || dialog_open_ || !sources_.empty() || (work_ != Work::Idle && work_ != Work::Preview) || output_plan_.tiles.empty()) return;
    auto format = options_.background == CollageBackground::Transparent ? ImageFormat::PNG : preferences_.format;
    std::filesystem::path path;
    if (work == Work::Save) {
        dialog_open_ = true;
        update_controls();
        HRESULT result{};
        try {
            const auto name = L"WSnip-Collage-" + std::to_wstring(output_plan_.size.x) + L"x" + std::to_wstring(output_plan_.size.y);
            path = choose_image_destination(window_, preferences_.folder, format,
                preferences_.label(L"保存拼图", L"Save collage"), name.c_str(), result);
        } catch (...) { result = E_FAIL; }
        dialog_open_ = false;
        if (closing_) {
            if (work_ == Work::Idle) PostMessageW(host_, collage_closed, 0, reinterpret_cast<LPARAM>(window_));
            return;
        }
        if (path.empty()) {
            if (result != HRESULT_FROM_WIN32(ERROR_CANCELLED)) status(L"无法打开保存对话框", L"Couldn't open the save dialog");
            update_controls();
            dispatch_pending();
            return;
        }
    }
    if (work_ == Work::Preview) {
        worker_.request_stop();
        worker_.join();
        work_ = Work::Idle;
        preview_pending_ = true;
    }
    status(L"正在生成高清拼图…", L"Rendering full-resolution collage…");
    start_work(work, output_plan_, std::move(path), format);
}

void CollageStudio::start_work(Work work, CollagePlan plan, std::filesystem::path path, ImageFormat format) {
    work_ = work;
    work_revision_ = revision_;
    const auto job_id = ++work_id_;
    worker_failed_ = false;
    saved_ = false;
    worker_unreadable_ = 0;
    rendered_ = {};
    loaded_.clear();
    update_controls();
    try {
        auto sources = work == Work::Prepare ? sources_ : std::vector<CollageSource>{};
        auto inputs = work == Work::Prepare ? std::vector<Prepared>{} : prepared_;
        worker_ = std::jthread([this, destination = window_, job_id, work, plan = std::move(plan), path = std::move(path), format,
                                inputs = std::move(inputs), sources = std::move(sources), options = options_,
                                decoration = decoration_](std::stop_token stop) mutable {
            try {
                const bool preview = work == Work::Preview;
                struct Apartment {
                    HRESULT result;
                    explicit Apartment(bool initialize) : result(initialize ? CoInitializeEx(nullptr, COINIT_MULTITHREADED) : E_NOTIMPL) {}
                    ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
                } apartment(!preview || decoration.active());
                const auto wic = SUCCEEDED(apartment.result) ? imaging_factory() : ComPtr<IWICImagingFactory>{};
                if ((!preview || decoration.active()) && !wic) {
                    worker_failed_ = true;
                } else if (work == Work::Prepare) {
                    for (auto& source : sources) {
                        if (stop.stop_requested()) break;
                        auto input = prepare_collage_source(*wic.Get(), std::move(source), stop);
                        if (input.preview.empty()) ++worker_unreadable_;
                        else loaded_.push_back(std::make_shared<const PreparedCollageSource>(std::move(input)));
                    }
                } else {
                    auto image = render_collage(plan, options, [&](size_t index, Rect crop, Point size) {
                        if (preview) return collage_preview_pixels(*inputs[index], crop, size, stop);
                        return collage_source_pixels(*wic.Get(), *inputs[index], crop, size, stop);
                    }, stop);
                    if (!image.empty() && decoration.active() && !decorate_collage(*wic.Get(), image, plan, options, decoration, stop)) {
                        image = {};
                    }
                    if (!stop.stop_requested()) {
                        if (work == Work::Save) saved_ = save_image(image, format, path);
                        else rendered_ = std::move(image);
                    }
                }
            } catch (...) { worker_failed_ = true; }
            PostMessageW(destination, work_ready, job_id, 0);
        });
        if (work == Work::Prepare) sources_.clear();
    } catch (...) {
        work_ = Work::Idle;
        update_controls();
        status(L"无法启动拼图处理", L"Couldn't start the collage job");
    }
}

void CollageStudio::settle_work() {
    if (!worker_.joinable()) return;
    worker_.join();
    const auto complete = std::exchange(work_, Work::Idle);
    if (closing_) {
        if (!dialog_open_) PostMessageW(host_, collage_closed, 0, reinterpret_cast<LPARAM>(window_));
        return;
    }
    if (worker_failed_) status(L"拼图处理失败", L"Couldn't process the collage");
    else if (complete == Work::Prepare) {
        unreadable_ = worker_unreadable_;
        if (loaded_.empty()) {
            status(L"未找到可读取的图片", L"Couldn't read any of these images");
        } else {
            const auto first_added = static_cast<int>(prepared_.size());
            prepared_.reserve(prepared_.size() + loaded_.size());
            std::ranges::move(loaded_, std::back_inserter(prepared_));
            populate_sources(first_added);
            update_plan();
        }
    } else if (complete == Work::Preview && work_revision_ == revision_) {
        if (rendered_.empty()) status(L"无法生成预览", L"Couldn't render preview");
        else {
            preview_ = std::move(rendered_);
            surface_.bitmap.Reset();
        }
    } else if (complete == Work::Save) {
        if (saved_) status(L"已保存拼图", L"Collage saved");
        else status(L"无法读取素材或保存拼图", L"Couldn't read a source or save the collage");
    } else if (complete == Work::Copy || complete == Work::Pin) {
        if (rendered_.empty()) status(L"无法读取素材或生成拼图", L"Couldn't read a source or render the collage");
        else if (complete == Work::Pin && pin_) {
            if (pin_(std::move(rendered_))) status(L"已贴到桌面", L"Collage pinned");
            else status(L"无法贴到桌面", L"Couldn't pin the collage");
        } else if (copy_image(window_, rendered_)) status(L"已复制拼图", L"Collage copied");
        else status(L"无法写入剪贴板", L"Couldn't write to the clipboard");
    }
    loaded_.clear();
    rendered_ = {};
    InvalidateRect(canvas_, nullptr, FALSE);
    update_controls();
    dispatch_pending();
}

void CollageStudio::close() {
    if (closing_) return;
    closing_ = true;
    ShowWindow(window_, SW_HIDE);
    if (worker_.joinable()) worker_.request_stop();
    else if (!dialog_open_) PostMessageW(host_, collage_closed, 0, reinterpret_cast<LPARAM>(window_));
}

} // namespace wsnip::win
