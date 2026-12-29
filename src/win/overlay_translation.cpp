#include "core/translation_text.hpp"
#include "win/overlay.hpp"
#include "win/language_picker.hpp"
#include "win/shelf_items.hpp"
#include "win/translation_direction.hpp"

#include <iterator>

namespace wsnip::win {
namespace {
bool pressed(int key) { return GetKeyState(key) < 0; }
} // namespace

void Overlay::confirm_start_action(bool alternate) {
    if (start_action_ == Output::Translate) toggle_translation(alternate);
    else finish(start_action_, alternate);
}

void Overlay::toggle_translation(bool alternate) {
    const bool review = tools_.in_place ? alternate : alternate != prefs_.screenshot_translation_review;
    if (review) { finish(Output::Translate); return; }
    if (tools_.in_place) { stop_translation(); return; }
    const auto& profile = prefs_.translation_profiles.default_service().connection;
    if (!profile.enabled || !valid_translation_profile(profile)) {
        finish(Output::Translate);
        return;
    }
    if (start_action_ == Output::Translate) start_action_.reset();
    start_translation(prefs_.translation_target_choice(), prefs_.translation_style);
}

void Overlay::start_translation(int language, std::wstring style) {
    if (selection_.empty() || language < 0 || language > automatic_translation_target ||
        tools_.redacting || drag_ != Drag::None || ended_) return;
    stop_translation(false);
    finish_polyline();
    end_text(true);
    auto image = render_export(graphics_, *frozen_, selection_, document_, {});
    if (image.empty()) {
        set_redaction_status(prefs_.label(L"无法生成翻译选区。", L"Couldn't render the translation region."));
        return;
    }
    target_language_ = language;
    target_style_ = style;
    const auto& profiles = prefs_.translation_profiles;
    const auto& service = profiles.default_service();
    std::optional<NamedTranslationProfile> backup;
    if (const auto* alternate = profiles.backup_for(service)) backup = *alternate;
    clear_barcode_scan();
    set_redaction_status({});
    tools_.in_place = true;
    tools_.focus.reset();
    translation_pending_ = true;
    set_translation_status(L"正在识字和翻译 · Esc 取消", L"Recognizing and translating · Esc cancels");
    announce_focus();
    const auto generation = ++translation_generation_;
    const auto ocr = prefs_.ocr_language == OcrLanguage::English ? L"en-US" : prefs_.ocr_language == OcrLanguage::Chinese ? L"zh-Hans" : L"";
    translation_worker_ = std::jthread([this, window = hwnd_, generation, ocr, service, backup = std::move(backup),
                                      chinese = prefs_.chinese(), language, style = std::move(style),
                                      image = std::move(image)](std::stop_token stop) mutable {
        try {
            translation_result_ = translate_screenshot(image, service, backup ? &*backup : nullptr, ocr, language, stop,
                [this, window, generation](ScreenshotTranslationProgress progress) {
                    bool notify;
                    {
                        std::scoped_lock lock(translation_progress_mutex_);
                        auto& pending = translation_progress_pending_;
                        notify = !pending.completed && !pending.reset;
                        if (progress.reset) {
                            pending.patches.clear();
                            pending.reset = true;
                        }
                        pending.patches.insert(pending.patches.end(), std::make_move_iterator(progress.patches.begin()),
                                               std::make_move_iterator(progress.patches.end()));
                        pending.completed = progress.completed;
                        pending.total = progress.total;
                    }
                    if (notify) PostMessageW(window, translation_progress, generation, 0);
                }, style);
            const auto& completed = translation_result_.used_backup ? *backup : service;
            translation_service_ = completed.connection.credential_scope;
            translation_service_name_ = completed.display_name(chinese);
        } catch (...) { translation_result_ = {}; }
        image = {};
        PostMessageW(window, translation_done, generation, 0);
    });
}

void Overlay::stop_translation(bool resume_scan) {
    if (!tools_.in_place) return;
    ++translation_generation_;
    translation_worker_.request_stop();
    if (translation_worker_.joinable()) translation_worker_.join();
    comparing_original_ = false;
    if (GetCapture() == hwnd_) ReleaseCapture();
    clear_translation_preview();
    translation_result_ = {};
    translation_pending_ = false;
    tools_.in_place = tools_.translation_ready = false;
    tools_.focus.reset();
    set_translation_status(nullptr, nullptr);
    announce_focus();
    if (resume_scan) schedule_barcode_scan();
}

void Overlay::complete_translation(WPARAM generation) {
    if (ended_ || generation != translation_generation_ || !translation_pending_) return;
    translation_worker_.join();
    clear_translation_preview();
    translation_pending_ = false;
    tools_.translation_ready = !translation_result_.patches.empty();
    if (!tools_.translation_ready) comparing_original_ = false;
    const auto suggest_review = [&](const wchar_t* zh, const wchar_t* en) {
        const auto key = canvas_key_name(canvas_keys()[canvas_index(CanvasAction::Translate)]);
        const auto caption = std::wstring(prefs_.label(zh, en)) + L" · Alt+" + key + prefs_.label(L" 双栏", L" opens review");
        set_translation_status(caption);
    };
    if (translation_result_.ocr == OcrStatus::Unavailable)
        suggest_review(L"识字语言不可用", L"OCR language unavailable");
    else if (translation_result_.ocr != OcrStatus::Complete)
        suggest_review(L"识字失败", L"OCR failed");
    else if (!translation_result_.block_count)
        suggest_review(L"未找到文字", L"No text found");
    else if (translation_result_.service.status == TranslateStatus::OfflineUnavailable)
        suggest_review(L"请检查离线组件和语言包", L"Check the offline component and language pack");
    else if (translation_result_.service.status == TranslateStatus::UnsupportedLanguage)
        set_translation_status(L"请选择当前服务支持的语种", L"Choose a language supported by this service");
    else if (translation_result_.service.status != TranslateStatus::Complete)
        suggest_review(L"未收到完整译文", L"Translation incomplete");
    else if (translation_result_.patches.size() < translation_result_.block_count)
        set_translation_status(L"部分译文放不下 · Shift+Enter 复制全文", L"Some text did not fit · Shift+Enter copies all text");
    else if (translation_result_.used_backup)
        set_translation_status(L"已由备用服务完成 · 按住对比", L"Completed by the backup service · Hold to compare");
    else set_translation_status(L"按住对比 · 右键切语言 · Shift+Enter 复制译文", L"Hold to compare · Right-click for languages · Shift+Enter copies text");
    if (tools_.translation_ready && record_source_language_ && !translation_result_.source.lines.empty()) {
        const auto source_text = join_ocr_lines(translation_result_.source.lines);
        const auto detected = detect_reliable_source_language(source_text);
        if (!detected.empty()) {
            const auto* hit = candidate_at(handle_point(selection_, Handle::None));
            const auto key = hit ? app_memory_key(hit->window) : std::string{};
            record_source_language_(key.empty() ? std::string_view(fallback_app_key_) : std::string_view(key), detected);
        }
    }
}

void Overlay::receive_translation_progress(WPARAM generation) {
    if (ended_ || generation != translation_generation_ || !translation_pending_) return;
    ScreenshotTranslationProgress progress;
    {
        std::scoped_lock lock(translation_progress_mutex_);
        progress = std::exchange(translation_progress_pending_, {});
    }
    if (progress.reset) {
        translation_preview_.clear();
        translation_bitmaps_.clear();
    }
    if (!progress.completed) {
        if (progress.reset) set_translation_status(L"正在翻译 · Esc 取消", L"Translating · Esc cancels");
        return;
    }
    translation_preview_.insert(translation_preview_.end(), std::make_move_iterator(progress.patches.begin()),
                                std::make_move_iterator(progress.patches.end()));
    auto caption = std::wstring(prefs_.label(L"正在翻译 ", L"Translating ")) + std::to_wstring(progress.completed) +
        L" / " + std::to_wstring(progress.total) + prefs_.label(L" · Esc 取消", L" · Esc cancels");
    set_translation_status(std::move(caption));
}

void Overlay::clear_translation_preview() {
    // The worker has joined, so there can be no new preview patches in flight.
    translation_progress_pending_ = {};
    translation_preview_.clear();
    translation_bitmaps_.clear();
}

void Overlay::set_translation_status(const wchar_t* zh, const wchar_t* en) {
    set_translation_status(zh ? prefs_.label(zh, en) : L"");
}

void Overlay::set_translation_status(std::wstring caption) {
    translation_status_ = std::move(caption);
    announce_description();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void Overlay::compare_original(bool original) {
    if (!showing_translation() || comparing_original_ == original) return;
    comparing_original_ = original;
    invalidate(selection_);
}

void Overlay::paint_translation(Painter& pen) {
    if (!showing_translation() || comparing_original_) return;
    const auto& patches = tools_.translation_ready ? translation_result_.patches : translation_preview_;
    translation_bitmaps_.resize(patches.size());
    for (size_t i = 0; i < patches.size(); ++i) {
        auto& bitmap = translation_bitmaps_[i];
        if (!bitmap) bitmap = make_bitmap(pen.target(), patches[i].pixels);
        if (bitmap) pen.target().DrawBitmap(bitmap.Get(), box(patches[i].bounds.offset(selection_.left, selection_.top)),
                                            1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    }
}

void Overlay::translation_menu(Point location) {
    const auto menu = CreatePopupMenu();
    if (!menu) return;
    constexpr UINT auto_command = automatic_translation_target + 1;
    AppendMenuW(menu, MF_STRING | (target_language_ == automatic_translation_target ? MF_CHECKED : 0), auto_command,
                prefs_.label(L"自动互译", L"Auto translate"));
    for (int i = 0; i < common_translation_language_count; ++i) {
        const auto& language = translation_languages[i];
        AppendMenuW(menu, MF_STRING | (i == target_language_ && target_style_.empty() ? MF_CHECKED : 0), i + 1, prefs_.label(language.zh, language.en));
    }
    if (target_style_.empty() && target_language_ >= common_translation_language_count && target_language_ < automatic_translation_target) {
        const auto& language = translation_languages[target_language_];
        AppendMenuW(menu, MF_STRING | MF_CHECKED, target_language_ + 1, prefs_.label(language.zh, language.en));
    }
    constexpr UINT review = auto_command + 1, leave = auto_command + 2, search = auto_command + 3;
    constexpr UINT current_custom = auto_command + 4;
    if (!target_style_.empty()) {
        std::wstring title = prefs_.label(L"自定义 · ", L"Custom · ");
        for (auto ch : target_style_) {
            if (ch == L'&') title += L'&'; // Menu mnemonics are reserved for commands.
            title += ch;
        }
        AppendMenuW(menu, MF_STRING | MF_CHECKED, current_custom, title.c_str());
    }
    AppendMenuW(menu, MF_STRING, search, prefs_.label(L"搜索所有语种…", L"Search all languages…"));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, review, prefs_.label(L"打开双栏核对…", L"Open translation review…"));
    AppendMenuW(menu, MF_STRING, leave, prefs_.label(L"退出原位翻译", L"Exit in-place translation"));
    const auto owner = hwnd_;
    const auto frame = selection_;
    auto command = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, location.x, location.y, 0, hwnd_, nullptr));
    DestroyMenu(menu);
    if (GetWindowLongPtrW(owner, GWLP_USERDATA) != reinterpret_cast<LONG_PTR>(this) || ended_ || selection_ != frame) return;
    std::wstring style;
    if (command == current_custom) return;
    if (command == search) {
        const auto choice = search_translation_languages(owner, prefs_.chinese(), target_language_, true, target_style_);
        if (!choice || GetWindowLongPtrW(owner, GWLP_USERDATA) != reinterpret_cast<LONG_PTR>(this) || ended_ || selection_ != frame) return;
        command = static_cast<UINT>(choice->language + 1);
        style = choice->style;
    }
    if (command == review) finish(Output::Translate);
    else if (command == leave) stop_translation();
    else if (command >= 1 && command <= auto_command) {
        const int choice = static_cast<int>(command - 1);
        const bool saved = prefs_.remember_translation_target(choice, style);
        start_translation(choice, std::move(style));
        if (!saved) set_translation_status(L"已在本次截图切换语种，无法保存到设置。", L"Language changed for this capture. Couldn't save the preference.");
    }
}

void Overlay::translation_key(UINT key, std::optional<CanvasAction> action, bool alt) {
    const bool shift = pressed(VK_SHIFT), control = pressed(VK_CONTROL);
    if (!control && !alt && action == CanvasAction::Cancel) {
        finish({});
    } else if (!control && action == CanvasAction::Translate) {
        if (alt) finish(Output::Translate);
        else stop_translation();
    } else if (key == VK_TAB) {
        std::vector<Item> allowed;
        for (const auto& button : layout_.buttons) {
            if (in_place_tool_enabled(button.item, tools_.translation_ready)) allowed.push_back(button.item);
        }
        if (allowed.empty()) return;
        const auto position = std::find(allowed.begin(), allowed.end(), tools_.focus);
        const auto count = allowed.size();
        const auto index = position == allowed.end() ? (shift ? count - 1 : 0) :
            (static_cast<size_t>(position - allowed.begin()) + (shift ? count - 1 : 1)) % count;
        tools_.focus = allowed[index];
        announce_focus();
        InvalidateRect(hwnd_, nullptr, FALSE);
    } else if (key == VK_APPS || (key == VK_F10 && shift)) {
        translation_menu(global(handle_point(selection_, Handle::None)));
    } else if (key == VK_RETURN && shift && !control) {
        if (!translation_pending_ && !translation_result_.text.empty() && copy_text(hwnd_, translation_result_.text))
            set_translation_status(L"已复制译文 · Esc 返回标注", L"Translation copied · Esc returns to editing");
    } else if ((key == VK_SPACE || key == VK_RETURN) && tools_.focus) {
        act(*tools_.focus);
    } else if (key == VK_SPACE) {
        compare_original(true);
    } else if (tools_.translation_ready && !alt) {
        // Plain keys follow the user's canvas bindings. Keep the standard
        // Ctrl+C and Ctrl+S accelerators even if those letters were reassigned.
        if (key == VK_RETURN || (control ? key == 'C' : action == CanvasAction::Copy)) finish(Output::Copy);
        else if (!control && action == CanvasAction::Pin) finish(Output::Pin);
        else if (control ? key == 'S' : action == CanvasAction::Save) finish(shift ? Output::SaveAs : Output::Save);
    }
}

} // namespace wsnip::win
