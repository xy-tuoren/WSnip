#include "win/translate_window.hpp"

#include "win/image_io.hpp"

namespace wsnip::win {
namespace {
enum DictionaryCommand : UINT { Lookup = 1, ChooseFile, ForgetFile };
} // namespace

void TranslateWindow::show_dictionary_menu() {
    if (closing_ || dictionary_dialog_open_ || job_ != Job::Idle) return;
    const auto menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, Lookup, prefs_.label(L"查词\tCtrl+D", L"Look up\tCtrl+D"));
    AppendMenuW(menu, MF_STRING, ChooseFile, prefs_.label(L"选择词典文件…", L"Choose dictionary file…"));
    if (!local_dictionary_path().empty())
        AppendMenuW(menu, MF_STRING, ForgetFile, prefs_.label(L"取消关联词典文件", L"Forget dictionary file"));
    RECT anchor{};
    GetWindowRect(dictionary_menu_, &anchor);
    TPMPARAMS avoid{sizeof(avoid), anchor};
    const auto owner = window_;
    const auto choice = TrackPopupMenuEx(menu, TPM_RIGHTALIGN | TPM_RETURNCMD | TPM_NONOTIFY,
                                        anchor.right, anchor.bottom, owner, &avoid);
    DestroyMenu(menu);
    if (!choice || GetWindowLongPtrW(owner, GWLP_USERDATA) != reinterpret_cast<LONG_PTR>(this) || closing_ || job_ != Job::Idle) return;
    if (choice == Lookup) start_dictionary_lookup();
    if (choice == ChooseFile) select_dictionary();
    if (choice == ForgetFile) {
        if (store_local_dictionary_path({})) {
            hide_definition();
            status(L"已取消关联词典文件。", L"Dictionary file forgotten.");
        } else {
            status(L"无法保存词典设置。", L"Couldn't save dictionary settings.");
        }
    }
}

std::filesystem::path TranslateWindow::select_dictionary() {
    if (closing_ || dictionary_dialog_open_) return {};
    dictionary_dialog_open_ = true;
    const auto owner = window_;
    auto path = choose_dictionary_file(owner, prefs_.chinese());
    if (GetWindowLongPtrW(owner, GWLP_USERDATA) != reinterpret_cast<LONG_PTR>(this)) return {};
    dictionary_dialog_open_ = false;
    if (closing_) {
        PostMessageW(host_, translate_window_closed, 0, reinterpret_cast<LPARAM>(owner));
        return {};
    }
    if (path.empty()) return {};
    if (!store_local_dictionary_path(path)) {
        status(L"无法保存词典设置。", L"Couldn't save dictionary settings.");
        return {};
    }
    hide_definition();
    status(L"已关联本地词典，按 Ctrl+D 查词。", L"Local dictionary ready. Press Ctrl+D to look up text.");
    return path;
}

void TranslateWindow::start_dictionary_lookup() {
    if (!dictionary_menu_ || closing_ || dictionary_dialog_open_ || job_ != Job::Idle) return;
    auto text = read_edit(source_);
    DWORD first{}, last{};
    SendMessageW(source_, EM_GETSEL, reinterpret_cast<WPARAM>(&first), reinterpret_cast<LPARAM>(&last));
    const auto input = std::wstring_view(text);
    auto query = dictionary_query(first < last && last <= input.size() ? input.substr(first, last - first) : input);
    if (query.empty()) {
        status(L"请输入或选中要查的词语（单行，最多 72 个字符）。", L"Enter or select a term on one line (up to 72 characters).");
        return;
    }
    auto path = local_dictionary_path();
    if (path.empty()) path = select_dictionary();
    if (!path.empty()) lookup_word(std::move(path), std::move(query));
}

void TranslateWindow::lookup_word(std::filesystem::path path, std::wstring query) {
    hide_definition();
    if (GetFocus() == dictionary_menu_ || GetFocus() == translate_) SetFocus(source_);
    job_ = Job::Dictionary;
    set_busy(true);
    status(L"正在查找本地词典…", L"Looking up the local dictionary…");
    try {
        worker_ = std::jthread([this, window = window_, path = std::move(path), query = std::move(query)](std::stop_token stop) {
            try { dictionary_result_ = lookup_dictionary(path, query, stop); }
            catch (...) { dictionary_result_ = {}; }
            PostMessageW(window, worker_done, 0, 0);
        });
    } catch (...) {
        job_ = Job::Idle;
        set_busy(false);
        status(L"无法开始查词。", L"Couldn't start the lookup.");
    }
}

void TranslateWindow::finish_dictionary_lookup() {
    job_ = Job::Idle;
    set_busy(false);
    auto result = std::move(dictionary_result_);
    dictionary_result_ = {};
    switch (result.status) {
    case DictionaryStatus::Match:
        show_definition(result.entry, true);
        status(L"已找到本地词典释义。", L"Definition found in the local dictionary.");
        break;
    case DictionaryStatus::NoMatch:
        status(L"本地词典没有收录这个词。", L"No matching entry in the local dictionary.");
        break;
    case DictionaryStatus::Unavailable:
        status(L"无法读取词典。请选择不超过 32 MB 的 UTF-8 文件。", L"Couldn't read the dictionary. Choose a UTF-8 file up to 32 MB.");
        break;
    case DictionaryStatus::Canceled:
        status(L"已取消查词。", L"Lookup canceled.");
        break;
    }
}

void TranslateWindow::receive_dictionary(DictionaryEntry entry) {
    {
        std::scoped_lock lock(chunks_mutex_);
        pending_dictionary_ = std::move(entry);
    }
    PostMessageW(window_, dictionary_ready, 0, 0);
}

void TranslateWindow::drain_dictionary() {
    std::optional<DictionaryEntry> entry;
    {
        std::scoped_lock lock(chunks_mutex_);
        entry.swap(pending_dictionary_);
    }
    if (entry && !closing_ && job_ == Job::Translation && !responses_.empty()) show_definition(*entry, false);
}

void TranslateWindow::show_definition(const DictionaryEntry& entry, bool focus) {
    dictionary_word_ = entry.word;
    // Compact windows can show only two lines of the definition. Keep the headword
    // above the editor so even a long word leaves the first definition line visible.
    SetWindowTextW(definition_label_, dictionary_word_.c_str());
    SetWindowTextW(pronunciation_, entry.pronunciation.c_str());
    SetWindowTextW(definition_, entry.definition.c_str());
    SendMessageW(definition_, EM_SETSEL, 0, 0);
    SendMessageW(definition_, EM_SCROLLCARET, 0, 0);
    layout(true);
    for (auto control : {definition_label_, definition_, read_word_, hide_definition_}) ShowWindow(control, SW_SHOWNA);
    ShowWindow(pronunciation_, entry.pronunciation.empty() ? SW_HIDE : SW_SHOWNA);
    if (focus && GetActiveWindow() == window_ && GetFocus() == source_) SetFocus(definition_);
}

void TranslateWindow::hide_definition() {
    if (dictionary_word_.empty()) return;
    if (speaking_ == SpeechPart::Headword) stop_speech();
    const auto focus = GetFocus();
    if (focus == definition_ || focus == read_word_ || focus == hide_definition_) SetFocus(source_);
    for (auto control : {definition_label_, pronunciation_, definition_, read_word_, hide_definition_}) ShowWindow(control, SW_HIDE);
    SetWindowTextW(definition_label_, L"");
    SetWindowTextW(pronunciation_, L"");
    SetWindowTextW(definition_, L"");
    dictionary_word_.clear();
    layout(true);
}

} // namespace wsnip::win
