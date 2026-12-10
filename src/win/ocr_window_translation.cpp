#include "win/ocr_window.hpp"

#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "win/shelf_items.hpp"

#include <algorithm>
#include <commctrl.h>
#include <utility>

namespace wsnip::win {
namespace {
constexpr size_t result_limit = 100'000;
constexpr auto whitespace = L" \t\r\n";
} // namespace

bool OcrWindow::create_translation() {
    constexpr DWORD label = SS_CENTERIMAGE;
    constexpr DWORD combo = WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_HASSTRINGS;
    from_label_ = create_child(L"STATIC", prefs_.label(L"源语种", L"From"), label);
    from_ = create_child(L"COMBOBOX", L"", combo, Button::TranslationFrom);
    to_label_ = create_child(L"STATIC", prefs_.label(L"目标语种", L"To"), label);
    to_ = create_child(L"COMBOBOX", L"", combo, Button::TranslationTo);
    service_label_ = create_child(L"STATIC", prefs_.label(L"服务", L"Service"), label);
    services_ = create_child(L"COMBOBOX", L"", combo, Button::TranslationService);
    translate_ = create_child(L"BUTTON", prefs_.label(L"翻译", L"Translate"), WS_TABSTOP, Button::Translate);
    translation_label_ = create_child(L"STATIC", prefs_.label(L"译文", L"Translation"), label);
    translation_edit_ = create_child(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                                     0, WS_EX_CLIENTEDGE);
    copy_translation_ = create_child(L"BUTTON", prefs_.label(L"复制译文", L"Copy translation"), WS_TABSTOP, Button::CopyTranslation);
    const auto controls = {&from_label_, &from_, &to_label_, &to_, &service_label_, &services_, &translate_,
                           &translation_label_, &translation_edit_, &copy_translation_};
    if (std::ranges::any_of(controls, [](const HWND* control) { return !*control; }) ||
        !SetWindowSubclass(translation_edit_, text_proc, 1, reinterpret_cast<DWORD_PTR>(this))) {
        for (auto control : controls) if (*control) DestroyWindow(std::exchange(*control, nullptr));
        return false;
    }
    // Keep the new native controls between the source editor and the original footer in Tab order.
    HWND after = text_;
    for (const auto control : controls) {
        SetWindowPos(*control, after, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE);
        SendMessageW(*control, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
        after = *control;
    }
    SendMessageW(from_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(prefs_.label(L"自动检测", L"Detect automatically")));
    for (const auto& language : translation_languages) {
        const auto name = reinterpret_cast<LPARAM>(prefs_.label(language.zh, language.en));
        SendMessageW(from_, CB_ADDSTRING, 0, name);
        SendMessageW(to_, CB_ADDSTRING, 0, name);
    }
    SendMessageW(from_, CB_SETCURSEL, 0, 0);
    SendMessageW(to_, CB_SETCURSEL, prefs_.chinese() ? 0 : 1, 0);
    SendMessageW(translation_edit_, EM_SETLIMITTEXT, result_limit, 0);
    reload_translation_services();
    return true;
}

void OcrWindow::reload_translation_services() {
    if (closing_ || !services_) return;
    const auto current = SendMessageW(services_, CB_GETCURSEL, 0, 0);
    const bool first = SendMessageW(services_, CB_GETCOUNT, 0, 0) == 0;
    std::optional<GUID> chosen;
    if (current > 0 && static_cast<size_t>(current) <= translation_services_.size()) chosen = translation_services_[current - 1];
    translation_services_.clear();
    SendMessageW(services_, CB_RESETCONTENT, 0, 0);
    SendMessageW(services_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(prefs_.label(L"选择服务", L"Choose a service")));
    size_t selected = 0;
    const auto& profiles = prefs_.translation_profiles;
    for (size_t i = 0; i < profiles.entries.size(); ++i) {
        const auto& entry = profiles.entries[i];
        const auto& profile = entry.connection;
        if (!profile.enabled || !valid_translation_profile(profile)) continue;
        if (SendMessageW(services_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(entry.display_name(prefs_.chinese()))) < 0) continue;
        translation_services_.push_back(profile.credential_scope);
        if ((chosen && IsEqualGUID(*chosen, profile.credential_scope)) || (first && i == profiles.primary))
            selected = translation_services_.size();
    }
    SendMessageW(services_, CB_SETCURSEL, selected, 0);
    const bool had_result = translation_ready_ || translation_worker_.joinable();
    invalidate_translation();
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
        const bool had_result = translation_ready_;
        invalidate_translation();
        if (running) status(L"翻译已停止", L"Translation stopped");
        else if (had_result) status(L"已收起译文", L"Translation pane closed");
    }
    layout();
    for (auto control : {from_label_, from_, to_label_, to_, service_label_, services_, translate_, translation_label_,
                         translation_edit_, copy_translation_}) {
        if (!translation_visible_ && GetFocus() == control) SetFocus(translation_toggle_);
        ShowWindow(control, translation_visible_ ? SW_SHOWNA : SW_HIDE);
    }
    update_translation_controls();
}

void OcrWindow::layout_translation(Rect area) {
    const int gap = dip(6, dpi_), row = dip(27, dpi_);
    const int toggle_width = std::min(dip(126, dpi_), area.width() * 3 / 5);
    place(translation_toggle_, {area.right - toggle_width, area.top, area.right, area.top + row});
    place(text_label_, {area.left, area.top, area.right - toggle_width - gap, area.top + row});
    area.top += row + gap;
    if (!translation_visible_) { place(text_, area); return; }

    const bool stack_languages = area.width() < dip(405, dpi_);
    const bool stack_submit = area.width() < dip(300, dpi_);
    const int rows = 2 + stack_languages + stack_submit;
    const int source_height = std::max(1, (area.height() - (rows + 1) * row - (rows + 3) * gap) / 2);
    place(text_, {area.left, area.top, area.right, area.top + source_height});
    int y = area.top + source_height + gap * 2;
    const auto option = [&](HWND label, HWND combo, int left, int right) {
        const int label_right = left + dip(64, dpi_);
        place(label, {left, y, label_right, y + row});
        place(combo, {label_right, y, right, y + dip(204, dpi_)});
        SendMessageW(combo, CB_SETDROPPEDWIDTH, dip(185, dpi_), 0);
    };
    const int half = area.left + area.width() / 2;
    option(from_label_, from_, area.left, stack_languages ? area.right : half - gap);
    if (stack_languages) y += row + gap;
    option(to_label_, to_, stack_languages ? area.left : half + gap, area.right);
    y += row + gap;
    const int translate_width = std::min(dip(100, dpi_), area.width() / 2);
    option(service_label_, services_, area.left, stack_submit ? area.right : area.right - translate_width - gap);
    if (stack_submit) y += row + gap;
    place(translate_, {area.right - translate_width, y, area.right, y + row});
    y += row + gap;
    const int copy_width = std::min(dip(132, dpi_), area.width() * 3 / 5);
    place(translation_label_, {area.left, y, area.right - copy_width - gap, y + row});
    place(copy_translation_, {area.right - copy_width, y, area.right, y + row});
    place(translation_edit_, {area.left, y + row + gap, area.right, area.bottom});
}

void OcrWindow::update_translation_controls() {
    if (!translation_edit_) return;
    const bool busy = translation_worker_.joinable();
    const bool running = busy && !translation_worker_.get_stop_token().stop_requested();
    SetWindowTextW(translate_, running ? prefs_.label(L"停止", L"Stop") : prefs_.label(L"翻译", L"Translate"));
    EnableWindow(translate_, translation_visible_ && (running || (!busy && !worker_.joinable() && GetWindowTextLengthW(text_) > 0)));
    EnableWindow(copy_translation_, translation_visible_ && translation_ready_);
}

void OcrWindow::invalidate_translation() {
    if (!translation_edit_) return;
    translation_worker_.request_stop();
    translation_ready_ = false;
    if (GetWindowTextLengthW(translation_edit_) > 0) SetWindowTextW(translation_edit_, L"");
    update_translation_controls();
}

void OcrWindow::start_translation() {
    if (closing_ || !translation_visible_ || worker_.joinable()) return;
    if (translation_worker_.joinable()) {
        if (!translation_worker_.get_stop_token().stop_requested()) {
            invalidate_translation();
            status(L"翻译已停止", L"Translation stopped");
        }
        return;
    }
    if (GetWindowTextLengthW(text_) > translation_text_limit) {
        status(L"原文超过 12,000 字符，请分段翻译。", L"Source exceeds 12,000 characters. Try a shorter passage.");
        return;
    }
    auto text = read_text(text_);
    if (text.find_first_not_of(whitespace) == text.npos) return;
    const auto selection = SendMessageW(services_, CB_GETCURSEL, 0, 0);
    if (selection <= 0 || static_cast<size_t>(selection) > translation_services_.size()) {
        status(L"请选择服务，也可在设置中启用翻译服务。", L"Choose a service or enable one in Settings.");
        return;
    }
    const auto id = translation_services_[selection - 1];
    const auto& entries = prefs_.translation_profiles.entries;
    const auto service = std::ranges::find_if(entries, [&](const auto& entry) {
        return IsEqualGUID(entry.connection.credential_scope, id) && entry.connection.enabled && valid_translation_profile(entry.connection);
    });
    if (service == entries.end()) { reload_translation_services(); return; }
    const auto from = SendMessageW(from_, CB_GETCURSEL, 0, 0);
    const auto to = SendMessageW(to_, CB_GETCURSEL, 0, 0);
    const auto count = static_cast<LRESULT>(std::size(translation_languages));
    if (from < 0 || from > count || to < 0 || to >= count) return;
    const auto* source = from == 0 ? L"" : translation_languages[from - 1].en;
    const auto* target = translation_languages[to].en;
    invalidate_translation();
    status(L"正在翻译…", L"Translating…");
    try {
        translation_worker_ = std::jthread([this, hwnd = window_, profile = service->connection, text = std::move(text),
                                            source, target](std::stop_token stop) {
            size_t length = 0;
            bool previous_cr = false;
            bool too_long = false;
            TranslateResult result;
            try {
                result = translate_text(profile, text, source, target, stop, [&](std::wstring_view piece) {
                    if (stop.stop_requested() || too_long) return;
                    std::wstring normalized;
                    normalized.reserve(piece.size());
                    for (const auto ch : piece) {
                        if (ch == L'\n' && !previous_cr) normalized += L'\r';
                        normalized += ch;
                        previous_cr = ch == L'\r';
                    }
                    if (normalized.size() > result_limit - length) { too_long = true; return; }
                    length += normalized.size();
                    std::scoped_lock lock(translation_mutex_);
                    pending_translation_ += normalized;
                    if (!translation_notified_) translation_notified_ = PostMessageW(hwnd, translation_chunk, 0, 0) != FALSE;
                });
            } catch (...) {}
            translation_result_ = too_long ? TranslateResult{TranslateStatus::Limit} : result;
            PostMessageW(hwnd, translation_done, 0, 0);
        });
    } catch (...) {
        status(L"无法开始翻译，可重试。", L"Couldn't start translation. Try again.");
    }
    update_translation_controls();
}

void OcrWindow::drain_translation() {
    std::wstring next;
    {
        std::scoped_lock lock(translation_mutex_);
        next.swap(pending_translation_);
        translation_notified_ = false;
    }
    if (closing_ || !translation_visible_ || next.empty() || translation_worker_.get_stop_token().stop_requested()) return;
    const auto offset = GetWindowTextLengthW(translation_edit_);
    SendMessageW(translation_edit_, EM_SETREADONLY, FALSE, 0);
    SendMessageW(translation_edit_, EM_SETSEL, offset, offset);
    SendMessageW(translation_edit_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(next.c_str()));
    SendMessageW(translation_edit_, EM_SETREADONLY, TRUE, 0);
}

void OcrWindow::finish_translation() {
    if (!translation_worker_.joinable()) return;
    translation_worker_.join();
    drain_translation();
    if (closing_) { notify_closed(); return; }
    if (translation_worker_.get_stop_token().stop_requested() || !translation_visible_) { update_translation_controls(); return; }
    auto result = translation_result_.status;
    if (result == TranslateStatus::Complete && read_text(translation_edit_).find_first_not_of(whitespace) == std::wstring::npos)
        result = TranslateStatus::InvalidResponse;
    translation_ready_ = result == TranslateStatus::Complete;
    if (!translation_ready_) SetWindowTextW(translation_edit_, L"");
    update_translation_controls();
    switch (result) {
    case TranslateStatus::Complete: status(L"翻译完成", L"Translation complete"); return;
    case TranslateStatus::Canceled: status(L"翻译已停止", L"Translation stopped"); return;
    case TranslateStatus::InvalidProfile: case TranslateStatus::Disabled:
        status(L"请检查翻译服务设置。", L"Check the translation service settings."); return;
    case TranslateStatus::HttpError: {
        const auto caption = std::wstring(prefs_.label(L"服务返回 HTTP ", L"Service returned HTTP ")) + std::to_wstring(translation_result_.http_status);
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

void OcrWindow::copy_translation(bool selection) {
    if (!translation_visible_ || !translation_ready_) return;
    const auto text = read_text(translation_edit_);
    const auto selected = selection ? selected_text(translation_edit_, text) : std::wstring_view{};
    if (copy_text(window_, selected.empty() ? std::wstring_view(text) : selected)) finish_copy(L"已复制译文", L"Translation copied");
    else status(L"无法写入剪贴板，可再次复制。", L"Couldn't write to the clipboard. Try copying again.");
}

} // namespace wsnip::win
