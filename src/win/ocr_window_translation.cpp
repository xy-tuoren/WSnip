#include "win/ocr_window.hpp"
#include "win/language_picker.hpp"

#include "win/screen.hpp"
#include "win/translation_direction.hpp"
#include "win/selection_view.hpp"
#include "win/shelf_items.hpp"

#include <algorithm>
#include <commctrl.h>
#include <utility>

namespace wsnip::win {
namespace {
constexpr size_t result_limit = 100'000;
constexpr auto whitespace = L" \t\r\n";

std::wstring native_line_breaks(std::wstring_view text, bool previous_cr = false) {
    std::wstring result;
    result.reserve(text.size());
    for (const auto ch : text) {
        if (ch == L'\n' && !previous_cr) result += L'\r';
        result += ch;
        previous_cr = ch == L'\r';
    }
    return result;
}
} // namespace

bool OcrWindow::create_translation() {
    constexpr DWORD label = SS_CENTERIMAGE;
    constexpr DWORD combo = WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_HASSTRINGS;
    from_label_ = create_child(L"STATIC", prefs_.label(L"源语种", L"From"), label);
    from_ = create_child(L"COMBOBOX", L"", combo, Button::TranslationFrom);
    swap_languages_ = create_child(L"BUTTON", prefs_.label(L"互换语种", L"Swap languages"), WS_TABSTOP, Button::SwapLanguages);
    to_label_ = create_child(L"STATIC", prefs_.label(L"目标语种", L"To"), label);
    to_ = create_child(L"COMBOBOX", L"", combo, Button::TranslationTo);
    service_label_ = create_child(L"STATIC", prefs_.label(L"服务", L"Service"), label);
    services_ = create_child(L"COMBOBOX", L"", combo, Button::TranslationService);
    translate_ = create_child(L"BUTTON", prefs_.label(L"翻译", L"Translate"), WS_TABSTOP, Button::Translate);
    translation_settings_ = create_child(L"BUTTON", prefs_.label(L"服务设置", L"Service settings"), WS_TABSTOP, Button::TranslationSettings);
    result_label_ = create_child(L"STATIC", prefs_.label(L"译文服务", L"Result service"), label);
    result_services_ = create_child(L"COMBOBOX", L"", combo, Button::ResultService);
    translation_label_ = create_child(L"STATIC", prefs_.label(L"译文", L"Translation"), label);
    translation_edit_ = create_child(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL);
    read_translation_ = create_child(L"BUTTON", prefs_.label(L"朗读译文", L"Read result"), WS_TABSTOP, Button::ReadTranslation);
    copy_result_part_ = create_child(L"BUTTON", prefs_.label(L"复制此条译文", L"Copy this translation"),
                                     WS_TABSTOP, Button::CopyResultPart);
    copy_translation_ = create_child(L"BUTTON", prefs_.label(L"复制译文", L"Copy translation"), WS_TABSTOP, Button::CopyTranslation);
    const auto comparison_service = prefs_.label(L"对照服务", L"Comparison service");
    comparison_label_ = create_child(L"STATIC", comparison_service, label);
    comparison_services_ = create_child(L"COMBOBOX", L"", combo, Button::ComparisonService);
    comparison_text_label_ = create_child(L"STATIC", prefs_.label(L"对照译文", L"Comparison text"), label);
    comparison_edit_ = create_child(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL);
    const auto controls = {&from_label_, &from_, &swap_languages_, &to_label_, &to_, &service_label_, &services_, &translate_,
                           &translation_settings_, &result_label_, &result_services_, &translation_label_,
                           &translation_edit_, &read_translation_, &copy_result_part_, &copy_translation_, &comparison_label_,
                           &comparison_services_, &comparison_text_label_, &comparison_edit_};
    if (std::ranges::any_of(controls, [](const HWND* control) { return !*control; }) ||
        !SetWindowSubclass(translation_edit_, text_proc, 1, reinterpret_cast<DWORD_PTR>(this)) ||
        !SetWindowSubclass(comparison_edit_, text_proc, 1, reinterpret_cast<DWORD_PTR>(this))) {
        for (auto control : controls) if (*control) DestroyWindow(std::exchange(*control, nullptr));
        return false;
    }
    // Keep the new native controls between the source editor and the original footer in Tab order.
    HWND after = text_;
    for (const auto control : controls) {
        SetWindowPos(*control, after, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE);
        if (*control != translation_edit_ && *control != comparison_edit_)
            SendMessageW(*control, WM_SETFONT, reinterpret_cast<WPARAM>(*control == translation_label_ ? card_font_ : font_), FALSE);
        after = *control;
    }
    editor_font_.apply(dpi_, {translation_edit_, comparison_edit_});
    if (!initialize_language_combo(from_, prefs_.chinese(), LanguageMenu::Source, 0) ||
        !initialize_language_combo(to_, prefs_.chinese(), LanguageMenu::Target, prefs_.translation_target_choice(), prefs_.translation_style)) return false;
    SendMessageW(translation_edit_, EM_SETLIMITTEXT, result_limit, 0);
    SendMessageW(comparison_edit_, EM_SETLIMITTEXT, result_limit, 0);
    for (HWND combo_ctrl : {from_, to_, services_, result_services_, comparison_services_})
        install_modern_combo_subclass(combo_ctrl, prefs_.appearance, prefs_.surface_style, true, ControlPalette::Result);
    for (HWND box : {translation_edit_, comparison_edit_})
        install_modern_edit_subclass(box, prefs_.appearance, prefs_.surface_style, true, ControlPalette::Result);
    for (const auto control : {swap_languages_, read_translation_, copy_result_part_, translation_settings_, translate_,
                               from_, to_, services_, result_services_, comparison_services_}) add_tip(control);
    name_selector(from_, from_label_);
    name_selector(to_, to_label_);
    name_selector(services_, service_label_);
    name_selector(translation_edit_, translation_label_);
    reload_translation_services();
    return true;
}

void OcrWindow::reload_translation_services() {
    if (closing_ || !services_) return;
    const auto current = SendMessageW(services_, CB_GETCURSEL, 0, 0);
    const bool first = SendMessageW(services_, CB_GETCOUNT, 0, 0) == 0;
    std::optional<GUID> chosen;
    if (current > 0 && static_cast<size_t>(current) <= translation_services_.size()) chosen = translation_services_[current - 1];
    const bool all = current > 0 && static_cast<size_t>(current) == translation_services_.size() + 1;
    translation_services_.clear();
    SendMessageW(services_, CB_RESETCONTENT, 0, 0);
    SendMessageW(services_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(prefs_.label(L"选择服务", L"Pick service")));
    size_t selected = 0;
    const auto& profiles = prefs_.translation_profiles;
    for (size_t i = 0; i < profiles.entries.size(); ++i) {
        const auto& entry = profiles.entries[i];
        const auto& profile = entry.connection;
        if (!translation_profile_ready(profile)) continue;
        if (SendMessageW(services_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(entry.display_name(prefs_.chinese()))) < 0) continue;
        translation_services_.push_back(profile.credential_scope);
        if ((chosen && IsEqualGUID(*chosen, profile.credential_scope)) || (first && i == profiles.primary))
            selected = translation_services_.size();
    }
    if (translation_services_.size() > 1) {
        SendMessageW(services_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(prefs_.label(L"所有已启用服务", L"All enabled services")));
        if (all) selected = translation_services_.size() + 1;
    }
    SendMessageW(services_, CB_SETCURSEL, selected, 0);
    const bool had_result = !translation_responses_.empty();
    invalidate_translation();
    if (translation_visible_) layout();
    if (translation_visible_ && had_result) status(L"服务设置已更新，可重新翻译。", L"Services updated. Translate again when ready.");
}

void OcrWindow::toggle_translation() {
    if (closing_ || !reviewing_ || mode_ != OcrMode::Text) return;
    if (!translation_edit_ && !create_translation()) {
        SendMessageW(translation_toggle_, BM_SETCHECK, BST_UNCHECKED, 0);
        status(L"无法打开翻译对照。", L"Couldn't open the translation pane.");
        return;
    }
    translation_visible_ = !translation_visible_;
    SendMessageW(translation_toggle_, BM_SETCHECK, translation_visible_ ? BST_CHECKED : BST_UNCHECKED, 0);
    SetWindowTextW(window_, translation_visible_ ? prefs_.label(L"WSnip 识字与翻译", L"WSnip OCR and Translation")
                                                 : prefs_.label(L"WSnip 识字", L"WSnip OCR"));
    SetWindowTextW(copy_, translation_visible_ ? prefs_.label(L"复制原文", L"Copy source") : prefs_.label(L"复制全文", L"Copy all"));
    if (translation_visible_ && !IsZoomed(window_) && !IsIconic(window_)) {
        RECT bounds{};
        if (GetWindowRect(window_, &bounds)) {
            const auto area = work_area(handle_point(rect(bounds), Handle::None));
            const int height = std::min(area.height(), dip(translation_minimum_height, dpi_));
            if (bounds.bottom - bounds.top < height) {
                const int top = std::clamp(static_cast<int>(bounds.top), area.top, area.bottom - height);
                place(window_, {bounds.left, top, bounds.right, top + height});
            }
        }
    }
    if (!translation_visible_) {
        const bool running = translation_worker_.joinable() && !translation_worker_.get_stop_token().stop_requested();
        const bool had_result = translation_ready();
        stop_speech();
        invalidate_translation();
        if (running) status(L"翻译已停止", L"Translation stopped");
        else if (had_result) status(L"已收起译文", L"Translation pane closed");
    }
    for (auto control : {from_label_, from_, swap_languages_, to_label_, to_, service_label_, services_, translate_, translation_label_,
                         translation_edit_, copy_translation_, copy_result_part_, read_translation_, translation_settings_}) {
        if (!translation_visible_ && GetFocus() == control) SetFocus(translation_toggle_);
        ShowWindow(control, translation_visible_ ? SW_SHOWNA : SW_HIDE);
    }
    rebuild_result_services();
    update_translation_controls();
}

OcrWindow::TranslationWidths OcrWindow::translation_widths() const {
    if (!translation_visible_) return {};
    const auto u = [this](int n) { return dip(n, dpi_); };
    const int from = combo_caption_width(from_, dpi_);
    const int to = combo_caption_width(to_, dpi_);
    const int service = std::max(u(75), combo_caption_width(services_, dpi_));
    const int names = std::max(u(75), from) + std::max(u(75), to) + service;
    return {from, to, service, names, names + 5 * u(20) + 7 * u(2)};
}

void OcrWindow::layout_translation(Rect area, const TranslationWidths& widths) {
    const auto u = [this](int n) { return dip(n, dpi_); };
    const bool zh = prefs_.chinese();
    const int row = u(25);
    const bool multiple = translation_responses_.size() > 1;
    const bool labels = !accessibility_ || high_contrast();
    const int intro = u(zh ? 34 : 74);
    const auto [from_width, to_width, service_width, names, single_row] = widths;
    // Measure all three names before spending any remaining space on
    // the heading, the translation caption and larger tool buttons.
    const int service_label = u(zh ? 32 : 43);
    const int full_run = u(zh ? 44 : 75);
    const int room = area.width() - names;
    const bool one_row = !labels && area.width() >= single_row;
    const int service_row = service_width + full_run + 3 * row + 4 * u(4) + (labels ? service_label + u(4) : 0);
    const bool compact = one_row ? room < 5 * row + 7 * u(4) : area.width() < service_row;
    const int gap = u(compact ? 2 : 4), tool = compact ? u(20) : row;
    const int step = row + gap;
    const int advance = tool + gap;
    const int spare = room - 4 * tool - 7 * gap;
    const bool heading = one_row ? spare >= intro + tool : !labels && area.width() >= service_row + intro;
    const int run = one_row ? (spare < full_run + (heading ? intro : 0) ? tool : full_run)
                            : (compact ? u(zh ? 38 : 60) : full_run);
    const int tools = run + advance * 3;
    const int language_end = one_row ? area.right - tools - gap * 2 - service_width : area.right;
    const int language_start = area.left + (one_row && heading ? intro : 0);
    const int pair = std::max(0, language_end - language_start - tool - gap * 2);
    const int from_label = u(zh ? 39 : 34), to_label = u(zh ? 50 : 20);
    const bool above = labels && pair < from_width + to_width + from_label + to_label + 2 * gap;
    const bool service_above = labels && area.width() < service_label + service_width + tools + 2 * gap;
    const int rows = (one_row ? 1 : 2) + (multiple ? 1 : 0) + (above ? 1 : 0) + (service_above ? 1 : 0);
    const int separation = u(24);
    const int available = area.height() - separation - rows * step;
    const int source_height = std::max(1, available * 2 / 5);
    source_card_.bottom = area.top + source_height + u(8);
    result_card_ = {source_card_.left, source_card_.bottom + u(8), source_card_.right, area.bottom + u(8)};
    place(text_, {area.left, area.top, area.right, area.top + source_height});
    int y = result_card_.top + u(5) + (above ? step : 0);
    const int first = from_width + (labels && !above ? from_label + gap : 0);
    const int second = to_width + (labels && !above ? to_label + gap : 0);
    const int width = source_picker_width(pair, first, second, u(75));
    const auto selector = [&](HWND label, HWND combo, int left, int right, int label_width, bool stacked = false) {
        ShowWindow(label, labels ? SW_SHOWNA : SW_HIDE);
        if (stacked) place(label, {left, y - step, right, y - gap});
        else if (labels) {
            place(label, {left, y, left + label_width, y + row});
            left += label_width + gap;
        }
        place(combo, {left, y, right, y + u(220)});
        SendMessageW(combo, CB_SETDROPPEDWIDTH, u(220), 0);
    };
    const int swap = language_start + width + gap;
    selector(from_label_, from_, language_start, swap - gap, from_label, above);
    place(swap_languages_, {swap, y, swap + tool, y + row});
    selector(to_label_, to_, swap + advance, language_end, to_label, above);
    if (!one_row) y += step;
    if (service_above) y += step;
    // On narrow screens the service label replaces the result heading in this row.
    ShowWindow(translation_label_, heading ? SW_SHOWNA : SW_HIDE);
    if (heading) place(translation_label_, {area.left, y, area.left + intro - gap, y + row});
    selector(service_label_, services_, one_row ? language_end + gap : area.left + (heading ? intro : 0),
             area.right - tools - gap, service_label, service_above);
    place(translate_, {area.right - tools, y, area.right - 3 * advance, y + row});
    place(translation_settings_, {area.right - 3 * advance + gap, y, area.right - 2 * advance, y + row});
    place(read_translation_, {area.right - 2 * advance + gap, y, area.right - advance, y + row});
    place(copy_result_part_, {area.right - tool, y, area.right, y + row});
    y += step;
    const int half = area.left + area.width() / 2;
    const bool compare = multiple && area.width() >= u(414) && area.bottom - y >= 4 * row;
    if (compare != comparison_visible_) {
        comparison_visible_ = compare;
        if (!compare && (GetFocus() == comparison_services_ || GetFocus() == comparison_edit_)) SetFocus(result_services_);
        for (auto control : {comparison_label_, comparison_services_, comparison_text_label_, comparison_edit_})
            ShowWindow(control, compare ? SW_SHOWNA : SW_HIDE);
        SetWindowTextW(comparison_edit_, compare ? translation_responses_[comparison_selected_].text.c_str() : L"");
    }
    const int end = compare ? half - gap : area.right;
    if (multiple) {
        const int title = u(zh ? 65 : 94);
        place(result_label_, {area.left, y, area.left + title, y + row});
        place(result_services_, {area.left + title + gap, y, end, y + u(190)});
        if (compare) {
            const int comparison_title = u(zh ? 65 : 116);
            place(comparison_label_, {half + gap, y, half + gap + comparison_title, y + row});
            place(comparison_services_, {half + 2 * gap + comparison_title, y, area.right, y + u(190)});
        }
        y += step;
    }
    place(translation_edit_, {area.left, y, end, area.bottom});
    if (compare) {
        place(comparison_text_label_, {half + gap, y, area.right, y + row});
        place(comparison_edit_, {half + gap, y + step, area.right, area.bottom});
    }
}

void OcrWindow::update_translation_controls() {
    const bool has_source = reviewing_ && !worker_.joinable() && GetWindowTextLengthW(text_) > 0;
    if (read_source_) EnableWindow(read_source_, has_source);
    if (copy_source_part_) EnableWindow(copy_source_part_, has_source);
    if (!translation_edit_) return;
    const bool busy = translation_worker_.joinable();
    const bool running = busy && !translation_worker_.get_stop_token().stop_requested();
    SetWindowTextW(translate_, running ? prefs_.label(L"停止", L"Stop") : prefs_.label(L"翻译", L"Translate"));
    EnableWindow(translate_, translation_visible_ && (running || (!busy && has_source)));
    EnableWindow(swap_languages_, translation_visible_ && !worker_.joinable());
    EnableWindow(read_translation_, translation_visible_ && translation_ready());
    EnableWindow(copy_result_part_, translation_visible_ && translation_ready());
    EnableWindow(copy_translation_, translation_visible_ && translation_ready());
}

void OcrWindow::invalidate_translation() {
    automatic_translation_ = AutomaticTranslation::None;
    if (!translation_edit_) {
        update_translation_controls();
        return;
    }
    translation_worker_.request_stop();
    accept_translation_updates_ = false;
    if (speaking_ == SpeechPart::Translation) stop_speech();
    const bool had_multiple = translation_responses_.size() > 1;
    translation_responses_.clear();
    translation_selected_ = 0;
    comparison_selected_ = 1;
    if (GetWindowTextLengthW(translation_edit_) > 0) SetWindowTextW(translation_edit_, L"");
    if (GetWindowTextLengthW(comparison_edit_) > 0) SetWindowTextW(comparison_edit_, L"");
    if (had_multiple) rebuild_result_services();
    update_translation_controls();
}

void OcrWindow::seed_translation(ScreenshotTranslationReview seed) {
    const auto service = std::ranges::find_if(translation_services_, [&](const GUID& id) { return IsEqualGUID(id, seed.service); });
    const auto selected = service == translation_services_.end() ? 0 : 1 + (service - translation_services_.begin());
    SendMessageW(services_, CB_SETCURSEL, selected, 0);
    set_language_choice(from_, 0);
    set_language_choice(to_, seed.target, std::move(seed.style));
    layout();
    auto translated = native_line_breaks(seed.translated);
    if (translated.find_first_not_of(whitespace) == translated.npos) return;
    if (translated.size() > result_limit) {
        status(L"译文超出长度限制。", L"The translation exceeds the review length limit.");
        return;
    }
    translation_responses_.push_back({std::move(seed.service_name), std::move(translated), TranslateResult{TranslateStatus::Complete}});
    SetWindowTextW(translation_edit_, translation_responses_.front().text.c_str());
    update_translation_controls();
    const auto caption = std::wstring(prefs_.label(L"已沿用原位译文 · ", L"Reused in-place translation · ")) +
        translation_responses_.front().service;
    status(caption.c_str(), caption.c_str());
}

void OcrWindow::start_automatic_translation() {
    // The previous capture's canceled worker retains ownership of its updates until it joins.
    if (translation_worker_.joinable() || (automatic_translation_ != AutomaticTranslation::ReadyDefault &&
        automatic_translation_ != AutomaticTranslation::ReadySelected)) return;
    if (std::exchange(automatic_translation_, AutomaticTranslation::None) == AutomaticTranslation::ReadySelected) {
        start_translation();
        return;
    }
    const auto& profile = prefs_.translation_profiles.default_service().connection;
    const auto service = std::ranges::find_if(translation_services_, [&](const GUID& id) {
        return IsEqualGUID(id, profile.credential_scope);
    });
    if (!translation_profile_ready(profile) || service == translation_services_.end()) {
        SendMessageW(services_, CB_SETCURSEL, 0, 0);
        return;
    }
    SendMessageW(services_, CB_SETCURSEL, service - translation_services_.begin() + 1, 0);
    start_translation();
}

bool OcrWindow::translation_source_fits() {
    if (GetWindowTextLengthW(text_) <= translation_text_limit) return true;
    status(L"原文超过 12,000 字符，请分段翻译。", L"Source exceeds 12,000 characters. Try a shorter passage.");
    return false;
}

void OcrWindow::swap_translation_languages() {
    if (!language_style(to_).empty()) {
        status(L"自定义目标风格不支持直接互换，请先选标准语种。", L"Choose a standard language before swapping a custom target.");
        return;
    }
    if (closing_ || !translation_visible_ || worker_.joinable() || !translation_source_fits()) return;
    const auto from = language_choice(from_);
    const auto to = language_choice(to_);
    const auto direction = resolve_text_direction(from, to, read_text(text_));
    if (!direction) return;
    const auto reverse = direction->swapped();
    set_language_choice(from_, reverse.source + 1);
    set_language_choice(to_, reverse.target);
    stop_speech();
    invalidate_translation();
    layout();
    // Keep the editable OCR text, its selection and its native undo buffer.
    automatic_translation_ = AutomaticTranslation::ReadySelected;
    if (translation_worker_.joinable()) status(L"正在按当前语种重新翻译…", L"Restarting with the selected languages…");
    start_automatic_translation();
}

void OcrWindow::start_translation() {
    if (closing_ || !translation_visible_ || worker_.joinable()) return;
    if (translation_worker_.joinable()) {
        if (translation_worker_.request_stop()) {
            update_translation_controls();
            status(L"正在停止翻译…", L"Stopping translation…");
        }
        return;
    }
    if (!translation_source_fits()) return;
    auto text = read_text(text_);
    if (text.find_first_not_of(whitespace) == text.npos) return;
    const auto selection = SendMessageW(services_, CB_GETCURSEL, 0, 0);
    const bool all = translation_services_.size() > 1 && selection == static_cast<LRESULT>(translation_services_.size() + 1);
    std::vector<NamedTranslationProfile> services;
    if (selection > 0) {
        for (const auto& entry : prefs_.translation_profiles.entries) {
            const auto& profile = entry.connection;
            const bool chosen = all || (static_cast<size_t>(selection) <= translation_services_.size() &&
                IsEqualGUID(translation_services_[selection - 1], profile.credential_scope));
            if (chosen && translation_profile_ready(profile)) services.push_back(entry);
        }
    }
    if (services.empty()) {
        status(L"请选择服务，也可在设置中启用翻译服务。", L"Choose a service or enable one in Settings.");
        return;
    }
    std::optional<NamedTranslationProfile> backup;
    if (!all)
        if (const auto* alternate = prefs_.translation_profiles.backup_for(services.front())) backup = *alternate;
    const auto from = language_choice(from_);
    const auto to = language_choice(to_);
    const auto direction = resolve_text_direction(from, to, text);
    if (!direction) return;
    const auto* source = from == 0 ? L"" : translation_languages[direction->source].en;
    const auto* target = translation_languages[direction->target].en;
    invalidate_translation();
    for (const auto& service : services) translation_responses_.push_back({service.display_name(prefs_.chinese()), {}, {}});
    rebuild_result_services();
    accept_translation_updates_ = true;
    refresh_translation_status();
    try {
        translation_worker_ = std::jthread([this, hwnd = window_, services = std::move(services), text = std::move(text),
                                            source, target, style = std::wstring(language_style(to_)), backup = std::move(backup), chinese = prefs_.chinese()](std::stop_token stop) {
            run_translation_requests(services, text, source, target, TextTask::Translate, stop,
                [this, chinese](size_t index, TranslationRequestEvent event) { receive_translation(index, event, chinese); },
                backup ? &*backup : nullptr, style);
            PostMessageW(hwnd, ocr_translation_done, 0, 0);
        });
    } catch (...) {
        invalidate_translation();
        status(L"无法开始翻译，可重试。", L"Couldn't start translation. Try again.");
    }
    update_translation_controls();
}

void OcrWindow::receive_translation(size_t index, TranslationRequestEvent event, bool chinese) {
    std::scoped_lock lock(translation_mutex_);
    pending_translations_[index].receive(event, chinese);
    if (!translation_notified_) translation_notified_ = PostMessageW(window_, translation_chunk, 0, 0) != FALSE;
}

void OcrWindow::drain_translation() {
    std::array<TranslationUpdateBatch, translation_service_limit> batch;
    {
        std::scoped_lock lock(translation_mutex_);
        pending_translations_.swap(batch);
        translation_notified_ = false;
    }
    if (closing_ || !translation_visible_ || !accept_translation_updates_) return;
    for (size_t i = 0; i < translation_responses_.size(); ++i) {
        auto& update = batch[i];
        auto& response = translation_responses_[i];
        const HWND field = i == translation_selected_ ? translation_edit_ :
            comparison_visible_ && i == comparison_selected_ ? comparison_edit_ : nullptr;
        if (update.reset) {
            response.text.clear();
            response.result.reset();
            if (field) SetWindowTextW(field, L"");
        }
        if (response.result || (update.text.empty() && !update.result)) continue;
        const bool previous_cr = !response.text.empty() && response.text.back() == L'\r';
        const auto normalized = native_line_breaks(update.text, previous_cr);
        if (normalized.size() > result_limit - response.text.size()) response.result = TranslateResult{TranslateStatus::Limit};
        else {
            if (field && !normalized.empty()) {
                SendMessageW(field, EM_SETREADONLY, FALSE, 0);
                SendMessageW(field, EM_SETSEL, response.text.size(), response.text.size());
                SendMessageW(field, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(normalized.c_str()));
                SendMessageW(field, EM_SETREADONLY, TRUE, 0);
            }
            response.text += normalized;
            response.result = update.result;
            if (response.ready() && response.text.find_first_not_of(whitespace) == response.text.npos)
                response.result = TranslateResult{TranslateStatus::InvalidResponse};
            if (response.ready() && !update.backup_name.empty()) {
                response.service = std::move(update.backup_name);
                response.used_backup = true;
            }
        }
        if (response.result && !response.ready()) {
            response.text.clear();
            if (field) SetWindowTextW(field, L"");
        }
        if (i == translation_selected_ && response.result) refresh_translation_status();
    }
}

void OcrWindow::finish_translation() {
    if (!translation_worker_.joinable()) return;
    const bool canceled = translation_worker_.get_stop_token().stop_requested();
    translation_worker_.join();
    drain_translation();
    if (closing_) { notify_closed(); return; }
    if (std::exchange(accept_translation_updates_, false)) {
        for (auto& response : translation_responses_) {
            if (!response.result) response.result = TranslateResult{canceled ? TranslateStatus::Canceled : TranslateStatus::Network};
        }
        refresh_translation_status();
        if (record_source_language_ && !source_app_key_.empty() &&
            std::ranges::any_of(translation_responses_, [](const TranslationResponse& r) { return r.ready() && !r.text.empty(); })) {
            const int from = language_choice(from_);
            std::string code;
            if (from > 0 && from <= automatic_translation_target) {
                code = normalize_language_code(translation_languages[from - 1].codes.standard);
            } else {
                code = detect_reliable_source_language(read_text(text_));
            }
            if (!code.empty()) record_source_language_(source_app_key_, code);
        }
    } else update_translation_controls();
    start_automatic_translation();
}

void OcrWindow::rebuild_result_services() {
    const bool multiple = translation_visible_ && translation_responses_.size() > 1;
    for (auto control : {result_services_, comparison_services_}) {
        SendMessageW(control, CB_RESETCONTENT, 0, 0);
        if (!multiple) continue;
        for (const auto& response : translation_responses_) {
            SendMessageW(control, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(response.service.c_str()));
        }
        SendMessageW(control, CB_SETCURSEL, control == result_services_ ? translation_selected_ : comparison_selected_, 0);
    }
    if (!multiple && (GetFocus() == result_services_ || GetFocus() == comparison_services_ || GetFocus() == comparison_edit_))
        SetFocus(translation_visible_ ? text_ : translation_toggle_);
    for (auto control : {result_label_, result_services_}) ShowWindow(control, multiple ? SW_SHOWNA : SW_HIDE);
    if (!multiple) {
        comparison_visible_ = false;
        for (auto control : {comparison_label_, comparison_services_, comparison_text_label_, comparison_edit_}) ShowWindow(control, SW_HIDE);
    }
    layout();
}

void OcrWindow::select_translation_result(bool comparison) {
    const auto index = SendMessageW(comparison ? comparison_services_ : result_services_, CB_GETCURSEL, 0, 0);
    if (index < 0 || static_cast<size_t>(index) >= translation_responses_.size()) return;
    auto& current = comparison ? comparison_selected_ : translation_selected_;
    auto& other = comparison ? translation_selected_ : comparison_selected_;
    if (current == static_cast<size_t>(index)) return;
    if (other == static_cast<size_t>(index)) other = current;
    current = static_cast<size_t>(index);
    if (speaking_ == SpeechPart::Translation) stop_speech();
    SendMessageW(result_services_, CB_SETCURSEL, translation_selected_, 0);
    SendMessageW(comparison_services_, CB_SETCURSEL, comparison_selected_, 0);
    SetWindowTextW(translation_edit_, translation_responses_[translation_selected_].text.c_str());
    if (comparison_visible_)
        SetWindowTextW(comparison_edit_, translation_responses_[comparison_selected_].text.c_str());
    refresh_translation_status();
}

bool OcrWindow::needs_translation_settings() const {
    if (!translation_visible_) return false;
    if (translation_services_.empty()) return true;
    if (translation_selected_ >= translation_responses_.size()) return false;
    const auto& result = translation_responses_[translation_selected_].result;
    return result && result->status != TranslateStatus::Complete && result->status != TranslateStatus::Canceled;
}

void OcrWindow::refresh_translation_status() {
    update_translation_controls();
    if (translation_selected_ >= translation_responses_.size()) return;
    const auto& response = translation_responses_[translation_selected_];
    const auto& result = response.result;
    if (!result) { status(L"正在翻译…", L"Translating…"); return; }
    switch (result->status) {
    case TranslateStatus::Complete:
        if (response.used_backup) status(L"已由备用服务完成", L"Completed by the backup service");
        else status(L"翻译完成", L"Translation complete");
        return;
    case TranslateStatus::Canceled: status(L"翻译已停止", L"Translation stopped"); return;
    case TranslateStatus::InvalidProfile: case TranslateStatus::Disabled:
        status(L"请检查翻译服务设置。", L"Check the translation service settings."); return;
    case TranslateStatus::HttpError: {
        const auto caption = std::wstring(prefs_.label(L"服务返回 HTTP ", L"Service returned HTTP ")) + std::to_wstring(result->http_status);
        status(caption.c_str(), caption.c_str());
        return;
    }
    case TranslateStatus::Limit: status(L"结果超出限制，请分段翻译。", L"Result exceeded the size limit. Try a shorter passage."); return;
    case TranslateStatus::InvalidResponse: status(L"未收到完整译文。", L"The service did not return a complete translation."); return;
    case TranslateStatus::Network: status(L"无法连接翻译服务。", L"Couldn't reach the translation service."); return;
    case TranslateStatus::OfflineUnavailable:
        status(L"离线翻译不可用，请检查组件和语言包。", L"Offline translation unavailable. Check the component and language pack."); return;
    case TranslateStatus::UnsupportedLanguage:
        status(L"请选择当前服务支持的翻译语种。", L"Choose a language pair supported by this service."); return;
    }
}

bool OcrWindow::translation_ready(bool comparison) const {
    const auto index = comparison ? comparison_selected_ : translation_selected_;
    return index < translation_responses_.size() && translation_responses_[index].ready();
}

void OcrWindow::copy_translation(bool selection, bool comparison) {
    if (!translation_visible_ || !translation_ready(comparison)) return;
    const auto& text = translation_responses_[comparison ? comparison_selected_ : translation_selected_].text;
    const auto selected = selection ? selected_text(comparison ? comparison_edit_ : translation_edit_, text) : std::wstring_view{};
    if (copy_text(window_, selected.empty() ? std::wstring_view(text) : selected)) finish_copy(L"已复制译文", L"Translation copied");
    else status(L"无法写入剪贴板，可再次复制。", L"Couldn't write to the clipboard. Try copying again.");
}

void OcrWindow::set_speaking(SpeechPart part) {
    if (std::exchange(speaking_, part) == part) return;
    SetWindowTextW(read_source_, part == SpeechPart::Source ? prefs_.label(L"停止朗读", L"Stop reading") :
                                                            prefs_.label(L"朗读原文", L"Read source"));
    if (read_translation_)
        SetWindowTextW(read_translation_, part == SpeechPart::Translation ? prefs_.label(L"停止朗读", L"Stop reading") :
                                                                          prefs_.label(L"朗读译文", L"Read result"));
}

void OcrWindow::stop_speech() {
    if (speaking_ == SpeechPart::None) return;
    speech_.stop();
    set_speaking(SpeechPart::None);
}

void OcrWindow::read_aloud(SpeechPart part) {
    const bool source = part == SpeechPart::Source;
    if (closing_ || !reviewing_ || (!source && !translation_visible_)) return;
    if (!IsWindowEnabled(source ? read_source_ : read_translation_)) return;
    if (speaking_ == part) { stop_speech(); return; }
    stop_speech();
    auto index = translation_visible_ ? language_choice(source ? from_ : to_) - (source ? 1 : 0) : -1;
    if (!source && index == automatic_translation_target) {
        const auto from = language_choice(from_);
        if (const auto direction = resolve_text_direction(from, automatic_translation_target, read_text(text_))) index = direction->target;
    }
    const auto* language = index >= 0 && index < static_cast<LRESULT>(std::size(translation_languages)) ? translation_languages[index].tag : nullptr;
    const auto text = source ? read_text(text_) : read_text(translation_edit_);
    switch (speech_.start(window_, translation_speech_event, text, language, prefs_.preferred_speech_voice)) {
    case SpeechStart::Started: set_speaking(part); break;
    case SpeechStart::Empty: break;
    case SpeechStart::NoVoice:
        status(L"找不到当前语言的 Windows 桌面语音。", L"No Windows desktop voice is installed for this language."); break;
    case SpeechStart::Failed: status(L"无法开始朗读。", L"Couldn't start reading aloud."); break;
    }
}

} // namespace wsnip::win
