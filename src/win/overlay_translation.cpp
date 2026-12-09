#include "win/overlay.hpp"
#include "win/shelf_items.hpp"

namespace wsnip::win {
namespace {
bool pressed(int key) { return GetKeyState(key) < 0; }
} // namespace

void Overlay::toggle_translation() {
    if (pressed(VK_MENU)) { finish(Output::Translate); return; }
    if (tools_.in_place) { stop_translation(); return; }
    const auto& profile = prefs_.translation_profiles.default_service().connection;
    if (!profile.enabled || !valid_translation_profile(profile)) {
        finish(Output::Translate);
        return;
    }
    start_translation(prefs_.chinese() ? 0 : 1);
}

void Overlay::start_translation(size_t language) {
    if (selection_.empty() || language >= std::size(translation_languages) || tools_.redacting || ended_) return;
    stop_translation(false);
    cancel_drag();
    end_text(true);
    auto image = render_export(graphics_, *frozen_, selection_, document_, {});
    if (image.empty()) {
        set_redaction_status(prefs_.label(L"无法生成翻译选区。", L"Couldn't render the translation region."));
        return;
    }
    target_language_ = language;
    clear_barcode_scan();
    set_redaction_status({});
    tools_.in_place = true;
    tools_.focus.reset();
    translation_pending_ = true;
    set_translation_status(L"正在识字和翻译 · Esc 取消", L"Recognizing and translating · Esc cancels");
    announce_focus();
    const auto generation = ++translation_generation_;
    const auto ocr = prefs_.ocr_language == OcrLanguage::English ? L"en-US" : prefs_.ocr_language == OcrLanguage::Chinese ? L"zh-Hans" : L"";
    translation_worker_ = std::jthread([this, window = hwnd_, generation, ocr, profile = prefs_.translation_profiles.default_service().connection,
                                      target = translation_languages[language].en, image = std::move(image)](std::stop_token stop) mutable {
        try { translation_result_ = translate_screenshot(image, profile, ocr, target, stop); }
        catch (...) { translation_result_ = {}; }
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
    translation_bitmaps_.clear();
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
    translation_pending_ = false;
    tools_.translation_ready = !translation_result_.patches.empty();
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
        set_translation_status(L"请选择离线支持的语种", L"Choose a supported offline language");
    else if (translation_result_.service.status != TranslateStatus::Complete)
        suggest_review(L"未收到完整译文", L"Translation incomplete");
    else if (translation_result_.patches.size() < translation_result_.block_count)
        set_translation_status(L"部分译文放不下 · Shift+Enter 复制全文", L"Some text did not fit · Shift+Enter copies all text");
    else set_translation_status(L"按住对比 · 右键切语言 · Shift+Enter 复制译文", L"Hold to compare · Right-click for languages · Shift+Enter copies text");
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
    if (!tools_.translation_ready || comparing_original_ == original) return;
    comparing_original_ = original;
    invalidate(selection_);
}

void Overlay::paint_translation(Painter& pen) {
    if (!tools_.translation_ready || comparing_original_) return;
    const auto& patches = translation_result_.patches;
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
    for (UINT i = 0; i < std::size(translation_languages); ++i) {
        const auto& language = translation_languages[i];
        AppendMenuW(menu, MF_STRING | (i == target_language_ ? MF_CHECKED : 0), i + 1, prefs_.label(language.zh, language.en));
    }
    constexpr UINT review = 100, leave = 101;
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, review, prefs_.label(L"打开双栏核对…", L"Open translation review…"));
    AppendMenuW(menu, MF_STRING, leave, prefs_.label(L"退出原位翻译", L"Exit in-place translation"));
    const auto command = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, location.x, location.y, 0, hwnd_, nullptr));
    DestroyMenu(menu);
    if (command == review) finish(Output::Translate);
    else if (command == leave) stop_translation();
    else if (command >= 1 && command <= std::size(translation_languages)) start_translation(command - 1);
}

void Overlay::translation_key(UINT key, std::optional<CanvasAction> action, bool alt) {
    const bool shift = pressed(VK_SHIFT), control = pressed(VK_CONTROL);
    if (!control && !alt && action == CanvasAction::Cancel) {
        finish({});
    } else if (key == VK_ESCAPE) {
        stop_translation();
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
    } else if (tools_.translation_ready) {
        if (key == VK_RETURN || key == 'C') finish(Output::Copy);
        else if (key == 'P' && !control) finish(Output::Pin);
        else if (key == 'S') finish(shift ? Output::SaveAs : Output::Save);
    }
}

} // namespace wsnip::win
