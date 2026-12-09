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

size_t backing_bytes(const PreparedCollageSource& item) {
    return backing_bytes(item.source) + (item.original ? backing_bytes(item.original->source) : 0);
}
} // namespace

bool CollageStudio::can_add_sources() const {
    return !closing_ && !dialog_open_ && !annotator_ && work_ != Work::Prepare &&
        !applying_or_opening_editor() && prepared_.size() + sources_.size() < max_collage_items;
}

bool CollageStudio::append_sources(std::vector<CollageSource> sources) {
    if (closing_ || sources.empty()) return false;
    if (work_ == Work::Prepare || applying_or_opening_editor() || annotator_ || dialog_open_) {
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
    if (!sources_.empty()) {
        start_work(Work::Prepare);
    } else if (preview_pending_) {
        preview_pending_ = false;
        start_work(Work::Preview, fit_collage(output_plan_, {1440, 1080}));
    }
}

void CollageStudio::request_export(Work work) {
    if (closing_ || dialog_open_ || annotator_ || !sources_.empty() ||
        (work_ != Work::Idle && work_ != Work::Preview) || output_plan_.tiles.empty()) return;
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
    if (work == Work::Annotate) editing_source_.reset();
    if (work == Work::AnnotateSource) status(L"正在读取素材…", L"Loading source image…");
    else status(L"正在生成高清拼图…", L"Rendering full-resolution collage…");
    start_work(work, output_plan_, std::move(path), format);
}

void CollageStudio::start_work(Work work, CollagePlan plan, std::filesystem::path path, ImageFormat format,
                               std::optional<AnnotationEdit> edit) {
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
                                decoration = decoration_, annotated = annotated_ ? annotated_->pixels : nullptr, target = editing_source_,
                                edit = std::move(edit)](std::stop_token stop) mutable {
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
                } else if (work == Work::AnnotateSource && target && *target < inputs.size()) {
                    const auto& input = *inputs[*target];
                    rendered_ = collage_source_pixels(*wic.Get(), input, {0, 0, input.size.x, input.size.y}, input.size, stop);
                } else if (work == Work::ApplyEdits && edit && !stop.stop_requested()) {
                    if (edit->region == edit->original.bounds() && edit->document.marks().empty() && !edit->radius && edit->watermark.empty()) {
                        rendered_ = std::move(edit->original);
                    } else {
                        Graphics graphics;
                        if (graphics.open()) rendered_ = render_export(graphics, edit->original, edit->region, edit->document,
                                                                       {edit->radius, edit->watermark}, stop);
                    }
                    if (!stop.stop_requested() && !rendered_.empty()) {
                        if (edit->action == Output::Rotate) rendered_ = rendered_.rotated_right();
                        else if (edit->action == Output::Flip) rendered_.flip_horizontal();
                    }
                } else {
                    auto image = annotated ? sample_collage_image(*annotated, annotated->bounds(), plan.size, stop) :
                        render_collage(plan, options, [&](size_t index, Rect crop, Point size) {
                        if (preview) return collage_preview_pixels(*inputs[index], crop, size, stop);
                        return collage_source_pixels(*wic.Get(), *inputs[index], crop, size, stop);
                    }, stop);
                    if (!annotated && !image.empty() && decoration.active() && !decorate_collage(*wic.Get(), image, plan, options, decoration, stop)) {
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
    Work export_work = Work::Idle;
    auto focus = editing_source_ ? EditSource : Annotate;
    if (worker_failed_) {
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
    } else if (complete == Work::Preview && work_revision_ == revision_) {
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
        const bool transform = after_apply_ == Output::Rotate || after_apply_ == Output::Flip;
        if (transform && !rendered_.empty() && enter_annotation(std::move(rendered_), true)) {
            // The transform stays inside this editing session until the user applies it.
        } else {
            if (transform || rendered_.empty() || (applying_changes_ && !apply_annotation_image())) {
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
        } else if (copy_image(window_, rendered_)) status(L"已复制拼图", L"Collage copied");
        else status(L"无法写入剪贴板", L"Couldn't write to the clipboard");
    }
    loaded_.clear();
    rendered_ = {};
    InvalidateRect(canvas_, nullptr, FALSE);
    update_controls();
    if (complete == Work::ApplyEdits && !annotator_) SetFocus(control(focus));
    if (export_work != Work::Idle) request_export(export_work);
    else dispatch_pending();
}

bool CollageStudio::applying_or_opening_editor() const {
    return work_ == Work::Annotate || work_ == Work::AnnotateSource || work_ == Work::ApplyEdits;
}

void CollageStudio::edit_source() {
    if (!IsWindowEnabled(control(EditSource))) return;
    const auto index = ListView_GetNextItem(control(Sources), -1, LVNI_SELECTED);
    if (index < 0 || static_cast<size_t>(index) >= prepared_.size()) return;
    editing_source_ = static_cast<size_t>(index);
    request_export(Work::AnnotateSource);
}

void CollageStudio::source_menu(POINT where) {
    if (annotator_ || dialog_open_ || applying_or_opening_editor() || closing_) return;
    const auto list = control(Sources);
    if (where.x != -1 || where.y != -1) {
        LVHITTESTINFO hit{where, 0, -1, 0, 0};
        ScreenToClient(list, &hit.pt);
        const int index = ListView_HitTest(list, &hit);
        if (index < 0) return;
        ListView_SetItemState(list, index, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    } else {
        RECT anchor{};
        const int index = ListView_GetNextItem(list, -1, LVNI_SELECTED);
        if (index < 0 || !ListView_GetItemRect(list, index, &anchor, LVIR_ICON)) return;
        where = {anchor.left, anchor.bottom};
        ClientToScreen(list, &where);
    }
    const int selected = ListView_GetNextItem(list, -1, LVNI_SELECTED);
    if (selected < 0 || static_cast<size_t>(selected) >= prepared_.size()) return;
    const auto menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING | (IsWindowEnabled(control(EditSource)) ? 0 : MF_GRAYED), 1,
                preferences_.label(L"标注素材…", L"Edit source…"));
    AppendMenuW(menu, MF_STRING | (prepared_[selected]->original ? 0 : MF_GRAYED), 2,
                preferences_.label(L"还原原图", L"Restore source"));
    const auto action = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, where.x, where.y, 0, window_, nullptr);
    DestroyMenu(menu);
    if (action == 1) edit_source();
    else if (action == 2) revert_source();
}

void CollageStudio::revert_source() {
    if (closing_ || annotator_ || applying_or_opening_editor()) return;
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
    const auto source = image.bounds();
    auto editor = std::make_unique<Overlay>(window_, source, std::move(image),
        std::vector<WindowCandidate>{}, preferences_, false, true);
    if (!editor->open(source, {window_, editing_source_.has_value(), transformed})) return false;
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
    if (edit) {
        after_apply_ = edit->action;
        applying_changes_ = edit->changed;
        status(L"正在处理修改…", L"Processing edits…");
        start_work(Work::ApplyEdits, {}, {}, ImageFormat::PNG, std::move(edit));
    } else {
        const auto focus = editing_source_ ? EditSource : Annotate;
        editing_source_.reset();
        show_dimensions();
        update_controls();
        SetFocus(control(focus));
        dispatch_pending();
    }
}

bool CollageStudio::apply_annotation_image() {
    if (!editing_source_) {
        clear_annotation_backup();
        annotated_ = EditedCollage{std::make_shared<const Image>(std::move(rendered_)), editing_scale_};
        return true;
    }
    const auto index = *editing_source_;
    if (index >= prepared_.size()) return false;
    const auto original = prepared_[index]->original ? prepared_[index]->original : prepared_[index];
    auto bytes = rendered_.pixels().size_bytes() + backing_bytes(original->source);
    for (size_t i = 0; i < prepared_.size(); ++i) {
        if (i != index) bytes += backing_bytes(*prepared_[i]);
    }
    if (bytes > source_bytes_limit) return false;
    const auto wic = imaging_factory();
    if (!wic) return false;
    auto source = CollageSource{prepared_[index]->source.name, {}, std::make_shared<const Image>(std::move(rendered_))};
    auto input = prepare_collage_source(*wic.Get(), std::move(source));
    if (input.preview.empty()) return false;
    input.original = original;
    prepared_[index] = std::make_shared<const PreparedCollageSource>(std::move(input));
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
    discarded_annotation_ = std::exchange(annotated_, std::nullopt);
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
    ShowWindow(window_, SW_HIDE);
    if (worker_.joinable()) worker_.request_stop();
    else if (!dialog_open_) PostMessageW(host_, collage_closed, 0, reinterpret_cast<LPARAM>(window_));
}

} // namespace wsnip::win
