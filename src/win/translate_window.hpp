#pragma once

#include "win/local_dictionary.hpp"
#include "win/ocr_engine.hpp"
#include "win/result_window_pin.hpp"
#include "win/speech_playback.hpp"
#include "win/translation_history.hpp"
#include "win/translation_selection.hpp"

#include <array>
#include <mutex>
#include <thread>

namespace wsnip::win {

inline constexpr UINT translate_window_closed = WM_APP + 55;

class TranslateWindow {
public:
    TranslateWindow(HWND host, const Preferences& prefs, BriefNotice& notice, TranslationHistory* history = nullptr);
    ~TranslateWindow();
    bool open(HWND foreground, Point anchor, Image image = {}, std::wstring expected_selection = {});
    bool route(MSG& message);
    HWND window() const { return window_; }
    void activate(std::optional<Point> anchor = {});
    void reload_services();
    void reload_pin();

private:
    enum class Job { Idle, Selection, Ocr, Translation, Replacement, Dictionary };
    enum class SpeechPart { None, Source, Result, Headword };
    struct PendingResponse {
        std::wstring text;
        std::optional<TranslateResult> result;
    };
    struct Response {
        std::wstring name;
        std::wstring text;
        std::optional<TranslateResult> result;
        bool previous_cr{};
        GUID profile{};
    };
    static constexpr UINT worker_done = WM_APP + 53;
    static constexpr UINT new_text = WM_APP + 54;
    static constexpr UINT speech_event = WM_APP + 66;
    static constexpr UINT dictionary_ready = WM_APP + 67;
    static constexpr int result_edit_limit = 100000;
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK preview_proc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    LRESULT message(UINT, WPARAM, LPARAM);
    void paint_preview();
    void pan_preview(int steps);
    void follow_screen(Point anchor);
    void layout();
    void appearance();
    void select_task(TextTask task);
    const wchar_t* task_caption() const;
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
    void set_busy(bool running);
    void invalidate_result();
    void rebuild_result_picker();
    void show_result(size_t index);
    void show_comparison(size_t index);
    void refresh_result_status();
    void start();
    void copy();
    void read_aloud(SpeechPart part);
    void set_speaking(SpeechPart part);
    void stop_speech();
    void update_source_speech();
    void clear_edit_target();
    void start_replacement();
    void finish_replacement();
    void receive_response(size_t index, std::wstring_view text, std::optional<TranslateResult> result = {});
    void drain();
    void finished();
    void status(const wchar_t* zh, const wchar_t* en);
    void close();

    HWND host_{};
    const Preferences& prefs_;
    BriefNotice& notice_;
    TranslationHistory* history_{};
    HWND window_{};
    ResultWindowPin pin_;
    TextTask task_{TextTask::Translate};
    std::array<HWND, 4> task_buttons_{};
    HWND history_button_{};
    HWND dictionary_menu_{}, definition_label_{}, definition_{}, read_word_{}, hide_definition_{};
    HWND source_label_{}, target_label_{}, original_label_{}, translated_label_{};
    HWND from_{}, to_{}, source_{}, translated_{}, status_{}, paste_{}, settings_{}, translate_{}, copy_{}, close_{};
    HWND service_label_{}, services_{};
    HWND result_service_label_{}, result_services_{};
    HWND comparison_service_label_{}, comparison_services_{}, comparison_label_{}, comparison_{};
    HWND read_source_{}, read_result_{}, replace_{};
    HWND image_label_{}, preview_{};
    SpeechPlayback speech_;
    SpeechPart speaking_{SpeechPart::None};
    Graphics graphics_;
    WindowSurface preview_surface_;
    Image image_, preview_proxy_;
    Rect sampled_, visible_;
    Rect placement_frame_;
    Point preview_center_;
    bool panoramic_{}, service_row_{}, choose_all_services_{}, result_service_row_{}, comparison_visible_{};
    std::optional<GUID> chosen_service_;
    int wheel_remainder_{};
    OcrStatus ocr_status_{OcrStatus::Failed};
    HFONT font_{};
    HBRUSH panel_{}, field_{};
    COLORREF ink_{}, panel_color_{}, field_color_{};
    int dpi_{96};
    bool closing_{}, translated_ready_{}, translate_selection_on_open_{}, moving_to_anchor_{};
    bool dictionary_dialog_open_{};
    Job job_{Job::Idle};
    std::mutex chunks_mutex_;
    std::array<PendingResponse, translation_service_limit> pending_;
    std::optional<DictionaryEntry> pending_dictionary_;
    bool pending_notified_{};
    std::vector<Response> responses_;
    size_t shown_response_{}, shown_comparison_{1};
    std::wstring selection_;
    std::optional<EditableSelection> pending_edit_, edit_target_;
    ReplaceSelectionStatus replacement_status_{ReplaceSelectionStatus::Failed};
    DictionaryResult dictionary_result_;
    std::wstring dictionary_word_;
    std::jthread worker_;
};

} // namespace wsnip::win
