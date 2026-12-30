#pragma once

#include "win/local_dictionary.hpp"
#include "win/msaa_properties.hpp"
#include "win/result_editor_font.hpp"
#include "win/result_window_pin.hpp"
#include "win/speech_playback.hpp"
#include "win/selection_prompt.hpp"
#include "win/translation_history.hpp"
#include "win/translation_selection.hpp"
#include "win/ui_theme.hpp"

#include <array>
#include <mutex>
#include <thread>

namespace wsnip::win {

inline constexpr UINT translate_window_closed = WM_APP + 55;

class TranslateWindow {
public:
    using RecordSourceLanguage = std::function<void(std::string_view app_key, std::string_view language_code)>;
    TranslateWindow(HWND host, Preferences& prefs, TranslationHistory* history = nullptr, RecordSourceLanguage recorder = {});
    ~TranslateWindow();
    bool open(HWND foreground, Point anchor, std::wstring expected_selection = {}, TextTask initial_task = TextTask::Translate,
              DWORD verified_clipboard_sequence = 0, std::optional<ShortcutCopy> user_copy = {});
    void refresh_selection_availability();
    bool route(MSG& message);
    HWND window() const { return window_; }
    void activate(std::optional<Point> anchor = {});
    void reload_services();
    void reload_pin();

private:
    enum class Job { Idle, Selection, Translation, Replacement, Dictionary };
    enum class SpeechPart { None, Source, Result, Headword };
    struct Response {
        std::wstring name;
        std::wstring text;
        std::optional<TranslateResult> result;
        bool previous_cr{};
        GUID profile{};
        bool used_backup{};
    };
    struct SessionCacheEntry {
        GUID profile{};
        TextTask task{TextTask::Translate};
        PolishTone tone{PolishTone::Natural};
        int from{};
        int to{};
        std::wstring style;
        std::wstring source;
        Response response;
    };
    static constexpr UINT_PTR copy_feedback_timer = 18;
    static constexpr int minimum_width = 410;
    static constexpr int minimum_height = 260;
    static constexpr UINT worker_done = WM_APP + 53;
    static constexpr UINT new_text = WM_APP + 54;
    static constexpr UINT speech_event = WM_APP + 66;
    static constexpr UINT dictionary_ready = WM_APP + 67;
    static constexpr UINT fit_content = WM_APP + 68;
    static constexpr int result_edit_limit = 100000;
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK source_input(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    LRESULT message(UINT, WPARAM, LPARAM);
    int preferred_input_height() const;
    void request_fit();
    void layout(bool fit = false);
    int layout_languages(int width, int top, int edge, int height, int column);
    void name_selectors();
    UiTheme window_theme() const;
    bool layout_page(bool fit);
    void scroll_to(int offset);
    void reveal_focus();
    void install_tooltips();
    int layout_header(int width, int edge, int height);
    void layout_results(int left, int top, int width, int bottom);
    void paint_chrome(HDC dc);
    void appearance();
    void select_task(TextTask task);
    const wchar_t* task_caption() const;
    const wchar_t* tone_caption(PolishTone tone) const;
    void select_tone(PolishTone tone);
    void task_hint();
    void remember_history();
    void show_history();
    void restore_history(const TranslationHistoryEntry& entry);
    void show_dictionary_menu();
    std::filesystem::path select_dictionary();
    void start_dictionary_lookup();
    void lookup_word(std::filesystem::path path, std::wstring query);
    void finish_dictionary_lookup();
    void receive_dictionary(DictionaryEntry entry);
    void drain_dictionary();
    void show_definition(const DictionaryEntry& entry, bool focus);
    void hide_definition();
    std::wstring read_edit(HWND window, int limit = translation_text_limit) const;
    bool load_source(std::wstring text);
    void write_source(const std::wstring& text);
    void clear_source();
    void update_source_counter();
    void source_changed();
    void toggle_merge_lines();
    void split_identifiers();
    void swap_languages();
    void rerun_current_source();
    void set_busy(bool running);
    void invalidate_result();
    void rebuild_result_picker();
    void show_result(size_t index);
    void show_comparison(size_t index);
    void render_visible_results();
    bool restore_cached_service(GUID profile);
    void refresh_result_status();
    void start();
    void copy();
    void read_aloud(SpeechPart part);
    void set_speaking(SpeechPart part);
    void stop_speech();
    void update_source_speech();
    void clear_edit_target();
    void reset_selection_prompt();
    void start_replacement();
    void finish_replacement();
    void receive_response(size_t index, TranslationRequestEvent event, bool chinese);
    void drain();
    void finished();
    void status(const wchar_t* zh, const wchar_t* en);
    void show_status(const wchar_t* text);
    void end_copy_feedback();
    void close();

    HWND host_{};
    Preferences& prefs_;
    TranslationHistory* history_{};
    RecordSourceLanguage record_source_language_;
    std::string source_app_key_;
    HWND window_{};
    ResultWindowPin pin_;
    SelectionPrompt selection_prompt_;
    std::optional<SelectionApp> pending_selection_app_;
    HWND selection_window_{};
    bool restored_menu_text_{};
    std::optional<std::wstring> status_after_copy_;
    TextTask task_{TextTask::Translate};
    std::array<HWND, 4> task_buttons_{};
    PolishTone tone_{PolishTone::Natural};
    std::array<HWND, 3> tone_buttons_{};
    HWND history_button_{}, dark_appearance_{}, tips_{};
    std::wstring tip_text_;
    HWND dictionary_menu_{}, definition_label_{}, pronunciation_{}, definition_{}, read_word_{}, hide_definition_{};
    HWND source_label_{}, target_label_{}, original_label_{}, translated_label_{};
    HWND from_{}, to_{}, source_{}, translated_{}, status_{}, paste_{}, clear_{}, settings_{}, translate_{}, copy_{}, close_{};
    HWND service_label_{}, services_{}, configure_service_{};
    ComPtr<IAccPropServices> accessibility_;
    HWND result_service_label_{}, result_services_{};
    HWND comparison_service_label_{}, comparison_services_{}, comparison_label_{}, comparison_{};
    HWND read_source_{}, read_result_{}, replace_{};
    HWND merge_lines_{}, split_names_{}, swap_languages_{};
    std::optional<std::wstring> source_before_merge_;
    bool writing_source_{}, rerun_pending_{}, composing_{};
    SpeechPlayback speech_;
    SpeechPart speaking_{SpeechPart::None};
    Rect placement_frame_;
    bool service_row_{}, choose_all_services_{}, result_service_row_{}, comparison_visible_{};
    std::optional<GUID> chosen_service_;
    HFONT font_{}, heading_font_{};
    ResultEditorFont editor_font_;
    HBRUSH panel_{}, field_{};
    HBRUSH card_{};
    COLORREF ink_{}, panel_color_{}, card_color_{}, field_color_{};
    mutable UiControlPainter ui_painter_;
    Rect task_track_{}, tone_track_{}, left_card_{}, definition_card_{}, right_card_{};
    int left_divider_y_{}, right_divider_y_{};
    int footer_divider_y_{}, minimum_client_height_{};
    int page_offset_{}, page_extent_{}, wheel_delta_{}, fitted_input_height_{};
    bool laying_out_{}, automatic_height_{}, fit_pending_{};
    int dpi_{96};
    bool closing_{}, translated_ready_{}, translate_selection_on_open_{}, moving_to_anchor_{};
    bool dictionary_dialog_open_{};
    Job job_{Job::Idle};
    std::mutex chunks_mutex_;
    std::array<TranslationUpdateBatch, translation_service_limit> pending_;
    std::optional<DictionaryEntry> pending_dictionary_;
    bool pending_notified_{};
    std::vector<Response> responses_;
    std::vector<SessionCacheEntry> session_cache_;
    ULONGLONG translation_started_{};
    ULONGLONG last_stream_markdown_{};
    size_t shown_response_{}, shown_comparison_{1};
    std::wstring selection_;
    std::optional<EditableSelection> pending_edit_, edit_target_;
    ReplaceSelectionStatus replacement_status_{ReplaceSelectionStatus::Failed};
    DictionaryResult dictionary_result_;
    std::wstring dictionary_word_;
    std::jthread worker_;
};

} // namespace wsnip::win
