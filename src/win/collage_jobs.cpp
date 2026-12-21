#include "win/collage_studio.hpp"
#include "win/image_clipboard.hpp"
#include "win/text_note.hpp"

#include <iterator>
#include <utility>

namespace wsnip::win {
namespace {
constexpr size_t source_bytes_limit = 192ull * 1024 * 1024;
constexpr Point preview_limit{1440, 1080};

size_t backing_bytes(const CollageSource& source) {
    if (source.pixels) return source.pixels->pixels().size_bytes();
    return source.note.empty() ? 0 : text_note_pixel_budget * sizeof(uint32_t);
}

size_t backing_bytes(const PreparedCollageSource& item) {
    return backing_bytes(item.source) + (item.original ? backing_bytes(item.original->source) : 0);
}

using SourcePtr = std::shared_ptr<const PreparedCollageSource>;

bool replacement_fits(std::span<const SourcePtr> inputs, size_t index, uint64_t bytes) {
    const auto& current = inputs[index];
    const auto& original = current->original ? current->original : current;
    bytes += backing_bytes(original->source);
    for (size_t i = 0; i < inputs.size(); ++i) {
        if (i != index) bytes += backing_bytes(*inputs[i]);
    }
    return bytes <= source_bytes_limit;
}

SourcePtr edited_source(IWICImagingFactory& wic, const SourcePtr& current, std::shared_ptr<const Image> pixels,
                        std::stop_token stop) {
    CollageSource source{current->source.name, {}, std::move(pixels)};
    auto next = prepare_collage_source(wic, std::move(source), stop);
    if (next.preview.empty() || stop.stop_requested()) return {};
    // Keep just the original and current versions, even after a series of edits.
    next.original = current->original ? current->original : current;
    return std::make_shared<const PreparedCollageSource>(std::move(next));
}

SourcePtr transform_source(IWICImagingFactory& wic, const SourcePtr& current, bool rotate, std::stop_token stop) {
    Image image;
    const Image* source = current->source.pixels.get();
    if (!source) {
        const auto size = current->size;
        image = collage_source_pixels(wic, *current, {0, 0, size.x, size.y}, size, stop);
        source = &image;
    }
    if (source->empty() || stop.stop_requested()) return {};
    if (rotate) image = source->rotated_right(stop);
    else {
        if (source != &image) image = *source;
        image.flip_horizontal(stop);
    }
    if (image.empty() || stop.stop_requested()) return {};
    return edited_source(wic, current, std::make_shared<const Image>(std::move(image)), stop);
}

std::shared_ptr<const Image> bake_annotation(const AnnotationCanvas& canvas, std::stop_token stop) {
    if (!canvas.needs_render()) return canvas.base;
    Graphics graphics;
    if (!graphics.open()) return {};
    auto image = render_export(graphics, *canvas.base, canvas.region, canvas.document,
                               {canvas.radius, canvas.watermark}, stop);
    if (image.empty()) return {};
    return std::make_shared<const Image>(std::move(image));
}

bool geometry_action(Output action) {
    return action == Output::Rotate || action == Output::Flip;
}

Image flip_collage(const Image& source, std::stop_token stop) {
    Image result = source;
    result.flip_horizontal(stop);
    return result;
}
} // namespace

bool CollageStudio::can_add_sources() const {
    return !closing_ && !dialog_open_ && !viewer_.window() && !annotator_ && work_ != Work::Prepare &&
        !applying_or_opening_editor() && prepared_.size() + sources_.size() < max_collage_items;
}

bool CollageStudio::append_sources(std::vector<CollageSource> sources) {
    if (closing_ || sources.empty()) return false;
    if (work_ == Work::Prepare || applying_or_opening_editor() || annotator_ || dialog_open_ || viewer_.window()) {
        status(L"请等当前操作完成", L"Wait for the current action to finish");
        return false;
    }
    if (sources.size() + sources_.size() + prepared_.size() > max_collage_items) {
        status(L"最多可加入 24 张图片", L"Add up to 24 images");
        return false;
    }
    size_t bytes{};
    for (const auto& item : prepared_) bytes += backing_bytes(*item);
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
    if (work_ != Work::Idle || closing_ || dialog_open_ || annotator_) return;
    if (viewer_.window()) {
        if (std::exchange(inspect_pending_, false)) request_export(Work::Inspect);
    } else if (!sources_.empty()) {
        start_work(Work::Prepare);
    } else if (preview_pending_) {
        preview_pending_ = false;
        start_work(Work::Preview, fit_collage(output_plan_, preview_limit));
    }
}

void CollageStudio::request_export(Work work, std::shared_ptr<const Image> baked) {
    if (closing_ || dialog_open_ || annotator_ || !sources_.empty() ||
        (work_ != Work::Idle && work_ != Work::Preview) || output_plan_.tiles.empty()) return;
    if (viewer_.window() && work != Work::Inspect) return;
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
    if (work == Work::Annotate) {
        editing_source_.reset();
        if (annotated_) {
            editing_scale_ = annotated_->scale;
            if (!enter_annotation(annotated_->canvas)) {
                status(L"无法打开拼图标注", L"Couldn't open collage annotation");
                dispatch_pending();
            }
            return;
        }
    }
    if (work == Work::Inspect) { start_work(work, output_plan_); return; }
    if (source_transform(work)) status(L"正在变换素材…", L"Transforming source…");
    else if (work == Work::AnnotateSource) status(L"正在读取素材…", L"Loading source image…");
    else status(L"正在生成高清拼图…", L"Rendering full-resolution collage…");
    start_work(work, output_plan_, std::move(path), format, {}, std::move(baked));
}

void CollageStudio::start_work(Work work, CollagePlan plan, std::filesystem::path path, ImageFormat format,
                               std::optional<AnnotationEdit> edit, std::shared_ptr<const Image> baked) {
    work_ = work;
    work_revision_ = revision_;
    const auto job_id = ++work_id_;
    worker_failed_ = false;
    saved_ = false;
    worker_unreadable_ = 0;
    rendered_ = {};
    pending_annotation_.reset();
    pending_source_.reset();
    shared_result_.reset();
    loaded_.clear();
    update_controls();
    try {
        auto sources = work == Work::Prepare ? sources_ : std::vector<CollageSource>{};
        auto inputs = work == Work::Prepare ? std::vector<Prepared>{} : prepared_;
        worker_ = std::jthread([this, destination = window_, job_id, work, plan = std::move(plan), path = std::move(path), format,
                                inputs = std::move(inputs), sources = std::move(sources), options = options_,
                                decoration = decoration_, annotated = annotated_, target = work == Work::Inspect ? viewer_.source() : editing_source_,
                                edit = std::move(edit), editing_scale = editing_scale_, baked = std::move(baked)](std::stop_token stop) mutable {
            try {
                const bool preview = work == Work::Preview;
                const bool needs_imaging = !preview || (!annotated && decoration.active());
                struct Apartment {
                    HRESULT result;
                    explicit Apartment(bool initialize) : result(initialize ? CoInitializeEx(nullptr, COINIT_MULTITHREADED) : E_NOTIMPL) {}
                    ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
                } apartment(needs_imaging);
                const auto wic = SUCCEEDED(apartment.result) ? imaging_factory() : ComPtr<IWICImagingFactory>{};
                if (needs_imaging && !wic) {
                    worker_failed_ = true;
                } else if (work == Work::Prepare) {
                    for (auto& source : sources) {
                        if (stop.stop_requested()) break;
                        auto input = prepare_collage_source(*wic.Get(), std::move(source), stop);
                        if (input.preview.empty()) ++worker_unreadable_;
                        else loaded_.push_back(std::make_shared<const PreparedCollageSource>(std::move(input)));
                    }
                } else if (source_transform(work) && target && *target < inputs.size()) {
                    const auto& current = inputs[*target];
                    const auto pixels = static_cast<uint64_t>(current->size.x) * current->size.y;
                    if (pixels <= max_collage_pixels && replacement_fits(inputs, *target, pixels * sizeof(uint32_t)))
                        pending_source_ = transform_source(*wic.Get(), current, work == Work::RotateSource, stop);
                } else if ((work == Work::AnnotateSource || work == Work::Inspect) && target && *target < inputs.size()) {
                    const auto& input = *inputs[*target];
                    if (work == Work::Inspect && input.source.pixels) shared_result_ = input.source.pixels;
                    else rendered_ = collage_source_pixels(*wic.Get(), input, {0, 0, input.size.x, input.size.y}, input.size, stop);
                } else if (work == Work::ApplyEdits && edit && !stop.stop_requested()) {
                    auto pixels = bake_annotation(edit->canvas, stop);
                    if (pixels && !stop.stop_requested()) {
                        if (geometry_action(edit->action)) {
                            rendered_ = edit->action == Output::Rotate ? pixels->rotated_right(stop) : flip_collage(*pixels, stop);
                        } else if (target) {
                            if (*target < inputs.size() && replacement_fits(inputs, *target, pixels->pixels().size_bytes()))
                                pending_source_ = edited_source(*wic.Get(), inputs[*target], std::move(pixels), stop);
                        } else {
                            // Keep one full-size base. Only the fitted preview stays rasterized between exports.
                            const Point size{pixels->width(), pixels->height()};
                            const auto fit = fit_collage(CollagePlan{size, {}, 1}, preview_limit).size;
                            auto preview_pixels = pixels;
                            if (size != fit) {
                                auto thumbnail = sample_collage_image(*pixels, pixels->bounds(), fit, stop);
                                preview_pixels = thumbnail.empty() ? nullptr : std::make_shared<const Image>(std::move(thumbnail));
                            }
                            if (preview_pixels) {
                                pending_annotation_ = std::make_shared<const EditedCollage>(
                                    EditedCollage{std::move(edit->canvas), std::move(preview_pixels), editing_scale});
                                if (edit->action != Output::Apply) shared_result_ = std::move(pixels);
                            }
                        }
                    }
                } else if (annotated) {
                    const auto region = annotated->canvas.region;
                    const auto cached = annotated->preview->bounds();
                    if (!baked && (preview || Point{region.width(), region.height()} == Point{cached.width(), cached.height()}))
                        baked = annotated->preview;
                    if (!baked) baked = bake_annotation(annotated->canvas, stop);
                    if (baked && !stop.stop_requested()) {
                        if (work == Work::Inspect && plan.size == Point{baked->width(), baked->height()}) {
                            shared_result_ = std::move(baked);
                        } else if (work == Work::Save && plan.size == Point{baked->width(), baked->height()}) {
                            saved_ = save_image(*baked, format, path);
                        } else {
                            auto image = sample_collage_image(*baked, baked->bounds(), plan.size, stop);
                            if (work == Work::Save) saved_ = save_image(image, format, path);
                            else rendered_ = std::move(image);
                        }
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
                if (work == Work::Inspect && !rendered_.empty() && !stop.stop_requested())
                    shared_result_ = std::make_shared<const Image>(std::move(rendered_));
            } catch (...) { worker_failed_ = true; }
            PostMessageW(destination, work_ready, job_id, 0);
        });
        if (work == Work::Prepare) sources_.clear();
    } catch (...) {
        work_ = Work::Idle;
        update_controls();
        if (work == Work::Inspect) viewer_.display({});
        if (work == Work::AnnotateSource || work == Work::ApplyEdits || source_transform(work)) editing_source_.reset();
        status(L"无法启动拼图处理", L"Couldn't start the collage job");
    }
}

void CollageStudio::settle_work() {
    if (!worker_.joinable()) return;
    const bool cancelled = worker_.get_stop_token().stop_requested();
    worker_.join();
    const auto complete = std::exchange(work_, Work::Idle);
    if (closing_) {
        if (!dialog_open_) PostMessageW(host_, collage_closed, 0, reinterpret_cast<LPARAM>(window_));
        return;
    }
    Work export_work = Work::Idle;
    const auto focus = editing_source_ ? source_edit_trigger_ : control(Annotate);
    if (complete == Work::Inspect) {
        if (viewer_.window() && !cancelled && !inspect_pending_ && work_revision_ == revision_)
            viewer_.display(worker_failed_ ? nullptr : std::move(shared_result_));
    } else if (source_transform(complete)) {
        if (!cancelled && work_revision_ == revision_) {
            if (!worker_failed_ && apply_annotation_image()) update_plan();
            else status(L"无法变换素材，请检查图片文件和大小", L"Couldn't transform the source. Check the file and its size.");
        }
        editing_source_.reset();
    } else if (worker_failed_) {
        if (complete == Work::Annotate || complete == Work::AnnotateSource || complete == Work::ApplyEdits) editing_source_.reset();
        status(L"拼图处理失败", L"Couldn't process the collage");
    }
    else if (complete == Work::Prepare) {
        unreadable_ = worker_unreadable_;
        if (loaded_.empty()) {
            status(L"未找到可读取的图片", L"Couldn't read any of these images");
        } else {
            const auto first_added = static_cast<int>(prepared_.size());
            prepared_.reserve(prepared_.size() + loaded_.size());
            stash_annotation();
            std::ranges::move(loaded_, std::back_inserter(prepared_));
            populate_sources(first_added);
            update_plan();
        }
    } else if (complete == Work::Preview && !cancelled && work_revision_ == revision_) {
        if (rendered_.empty()) status(L"无法生成预览", L"Couldn't render preview");
        else {
            preview_ = std::move(rendered_);
            surface_.bitmap.Reset();
        }
    } else if (complete == Work::Annotate || complete == Work::AnnotateSource) {
        editing_scale_ = complete == Work::Annotate ? output_plan_.scale : 1;
        if (rendered_.empty() || !enter_annotation(std::move(rendered_))) {
            status(L"无法打开拼图标注", L"Couldn't open collage annotation");
            editing_source_.reset();
        }
    } else if (complete == Work::ApplyEdits) {
        const bool transform = geometry_action(after_apply_);
        if (transform && !rendered_.empty() && enter_annotation(std::move(rendered_), true)) {
            // The transform stays inside this editing session until the user applies it.
        } else {
            if (transform || !apply_annotation_image()) {
                status(L"无法应用修改", L"Couldn't apply the edits");
            } else {
                update_plan();
                layout();
                if (after_apply_ == Output::Save || after_apply_ == Output::SaveAs) export_work = Work::Save;
                else if (after_apply_ == Output::Copy) export_work = Work::Copy;
                else if (after_apply_ == Output::Pin) export_work = Work::Pin;
            }
            editing_source_.reset();
        }
    } else if (complete == Work::Save) {
        if (saved_) status(L"已保存拼图", L"Collage saved");
        else status(L"无法读取素材或保存拼图", L"Couldn't read a source or save the collage");
    } else if (complete == Work::Copy || complete == Work::Pin) {
        if (rendered_.empty()) status(L"无法读取素材或生成拼图", L"Couldn't read a source or render the collage");
        else if (complete == Work::Pin && pin_) {
            if (pin_(std::move(rendered_))) status(L"已贴到桌面", L"Collage pinned");
            else status(L"无法贴到桌面", L"Couldn't pin the collage");
        } else if (clipboard_.copy(host_, std::make_shared<const Image>(std::move(rendered_)))) status(L"已复制拼图", L"Collage copied");
        else status(L"无法写入剪贴板", L"Couldn't write to the clipboard");
    }
    loaded_.clear();
    rendered_ = {};
    pending_annotation_.reset();
    pending_source_.reset();
    auto baked = std::exchange(shared_result_, nullptr);
    InvalidateRect(canvas_, nullptr, FALSE);
    update_controls();
    if (complete == Work::ApplyEdits && !annotator_) SetFocus(focus);
    if (source_transform(complete) && GetForegroundWindow() == window_) SetFocus(control(Sources));
    if (export_work != Work::Idle) request_export(export_work, std::move(baked));
    else dispatch_pending();
}

bool CollageStudio::applying_or_opening_editor() const {
    return work_ == Work::Annotate || work_ == Work::AnnotateSource || work_ == Work::ApplyEdits || source_transform(work_);
}

void CollageStudio::edit_source(Work work) {
    if (!IsWindowEnabled(control(EditSource))) return;
    const auto index = ListView_GetNextItem(control(Sources), -1, LVNI_SELECTED);
    if (index < 0 || static_cast<size_t>(index) >= prepared_.size()) return;
    editing_source_ = static_cast<size_t>(index);
    source_edit_trigger_ = GetFocus() == control(EditSource) ? control(EditSource) : control(Sources);
    request_export(work);
}

void CollageStudio::inspect(bool source) {
    if (closing_ || dialog_open_ || annotator_ || viewer_.window() || !IsWindowEnabled(canvas_)) return;
    std::optional<size_t> index;
    if (source) {
        const int selected = ListView_GetNextItem(control(Sources), -1, LVNI_SELECTED);
        if (selected < 0 || static_cast<size_t>(selected) >= prepared_.size()) return;
        index = static_cast<size_t>(selected);
    }
    if (!viewer_.open(window_, source ? control(Sources) : canvas_, preferences_, graphics_, index, prepared_.size()))
        status(L"无法打开全尺寸预览", L"Couldn't open the full-size preview");
}

void CollageStudio::queue_inspection() {
    if (closing_ || !viewer_.window()) return;
    const auto index = viewer_.source();
    viewer_.loading(index ? prepared_.at(*index)->source.name : preferences_.label(L"拼图成品", L"Collage result"));
    inspect_pending_ = true;
    if (work_ == Work::Preview || work_ == Work::Inspect) {
        if (work_ == Work::Preview) preview_pending_ = true;
        worker_.request_stop();
    }
    dispatch_pending();
}

void CollageStudio::revert_source() {
    if (closing_ || dialog_open_ || viewer_.window() || annotator_ || applying_or_opening_editor()) return;
    const int selected = ListView_GetNextItem(control(Sources), -1, LVNI_SELECTED);
    if (selected < 0 || static_cast<size_t>(selected) >= prepared_.size()) return;
    auto original = prepared_[selected]->original;
    if (!original) return;
    stash_annotation();
    prepared_[selected] = std::move(original);
    populate_sources(selected);
    update_plan();
    dispatch_pending();
}

bool CollageStudio::enter_annotation(Image image, bool transformed) {
    const auto bounds = image.bounds();
    return enter_annotation({std::make_shared<const Image>(std::move(image)), bounds, {}, 0, {}, transformed});
}

bool CollageStudio::enter_annotation(AnnotationCanvas canvas) {
    const auto region = canvas.region;
    const auto transformed = canvas.transformed;
    auto editor = std::make_unique<Overlay>(window_, preferences_, std::move(canvas));
    if (!editor->open(region, {window_, editing_source_.has_value(), transformed})) return false;
    annotator_ = std::move(editor);
    for (auto id : {Sources, Add, Paste, Remove, Earlier, Later, Copy, PinResult, Save, Annotate, EditSource, ResetEdits})
        ShowWindow(control(id), SW_HIDE);
    ShowWindow(canvas_, SW_HIDE);
    ShowWindow(inspector_, SW_HIDE);
    ShowWindow(status_, SW_HIDE);
    return true;
}

void CollageStudio::settle_annotation() {
    auto edit = annotator_->take_edit();
    annotator_.reset();
    if (closing_) return;
    for (auto id : {Sources, Add, Paste, Remove, Earlier, Later, Copy, PinResult, Save, Annotate})
        ShowWindow(control(id), SW_SHOWNA);
    ShowWindow(canvas_, SW_SHOWNA);
    ShowWindow(inspector_, SW_SHOWNA);
    ShowWindow(status_, SW_SHOWNA);
    layout();
    if (edit && (edit->canvas.has_changes() || geometry_action(edit->action))) {
        after_apply_ = edit->action;
        status(L"正在处理修改…", L"Processing edits…");
        start_work(Work::ApplyEdits, {}, {}, ImageFormat::PNG, std::move(edit));
    } else {
        const auto focus = editing_source_ ? source_edit_trigger_ : control(Annotate);
        if (edit && !editing_source_ && annotated_) {
            annotated_.reset();
            clear_annotation_backup();
            update_plan();
        }
        editing_source_.reset();
        show_dimensions();
        update_controls();
        SetFocus(focus);
        if (edit && edit->action == Output::Copy) request_export(Work::Copy);
        else if (edit && edit->action == Output::Pin) request_export(Work::Pin);
        else if (edit && (edit->action == Output::Save || edit->action == Output::SaveAs)) request_export(Work::Save);
        else dispatch_pending();
    }
}

bool CollageStudio::apply_annotation_image() {
    if (!editing_source_) {
        if (!pending_annotation_) return false;
        clear_annotation_backup();
        annotated_ = std::move(pending_annotation_);
        return true;
    }
    const auto index = *editing_source_;
    if (index >= prepared_.size() || !pending_source_) return false;
    prepared_[index] = std::move(pending_source_);
    stash_annotation();
    populate_sources(static_cast<int>(index));
    return true;
}

void CollageStudio::reset_annotation() {
    if (!IsWindowEnabled(control(ResetEdits))) return;
    if (annotated_) annotated_.reset();
    else if (discarded_annotation_) annotated_ = std::move(discarded_annotation_);
    else return;
    clear_annotation_backup();
    update_plan();
    layout();
    SetFocus(control(Annotate));
    dispatch_pending();
}

void CollageStudio::stash_annotation() {
    if (!annotated_) return;
    discarded_annotation_ = std::exchange(annotated_, nullptr);
    if (!SetTimer(window_, edit_backup_timer, 7500, nullptr)) discarded_annotation_.reset();
}

void CollageStudio::clear_annotation_backup() {
    if (!discarded_annotation_) return;
    KillTimer(window_, edit_backup_timer);
    discarded_annotation_.reset();
}

void CollageStudio::close() {
    if (closing_) return;
    closing_ = true;
    cancel_source_gesture();
    viewer_.close(false);
    ShowWindow(window_, SW_HIDE);
    if (worker_.joinable()) worker_.request_stop();
    else if (!dialog_open_) PostMessageW(host_, collage_closed, 0, reinterpret_cast<LPARAM>(window_));
}

} // namespace wsnip::win
