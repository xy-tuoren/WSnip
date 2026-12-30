#pragma once

#include "core/barcode.hpp"
#include "win/formula_preview.hpp"
#include "win/formula_service.hpp"
#include "win/ocr_engine_options.hpp"
#include "win/result_editor_font.hpp"
#include "win/result_window_pin.hpp"
#include "win/msaa_properties.hpp"
#include "win/screenshot_translation.hpp"
#include "win/speech_playback.hpp"
#include "win/ui_theme.hpp"

#include <array>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace wsnip::win {

inline constexpr UINT ocr_window_closed = WM_APP + 46;
inline constexpr UINT ocr_translation_done = WM_APP + 74;
inline constexpr UINT ocr_original_image_action = WM_APP + 26;
enum class OcrImageAction { Pin, Formula };

class OcrWindow {
public:
    using ReviewAction = std::function<OcrWindow&(OcrWindow&)>;
    OcrWindow(HWND host, Preferences& prefs, BriefNotice& notice, OcrTextFlow& preferred_flow, OcrMode mode = OcrMode::Text,
              ReviewAction review_action = {});
    ~OcrWindow();
    static OcrReviewDecision presentation(const Preferences& prefs, const Image& image, Point anchor, bool alternate,
                                          OcrMode mode, int source_dpi = 0, bool scrolling_capture = false, bool force_copy = false);
    bool open(Image image, Point anchor, bool alternate, int source_dpi = 0, bool scrolling_capture = false, bool force_copy = false);
    bool open(std::shared_ptr<const Image> image, Point anchor, bool alternate, int source_dpi,
              bool scrolling_capture = false, bool force_copy = false);
    bool open_translation(Image image, Point anchor, std::optional<ScreenshotTranslationReview> seed = {});
    bool open_translation(std::shared_ptr<const Image> image, Point anchor, std::optional<ScreenshotTranslationReview> seed,
                          int source_dpi);
    void set_reverse_language_recorder(std::string app_key, std::function<void(std::string_view, std::string_view)> recorder) {
        source_app_key_ = std::move(app_key);
        record_source_language_ = std::move(recorder);
    }
    struct OriginalImage { std::shared_ptr<const Image> pixels; Point anchor; int dpi; };
    std::optional<OriginalImage> original_image() const;
    void show_review();
    void review_from(OcrWindow& compact);
    bool route(MSG& message);
    bool dismiss_copy_notice();
    HWND window() const { return window_; }
    bool ready_to_release() const { return closing_ && !worker_.joinable() && !translation_worker_.joinable(); }
    void reload_pin();
    void reload_translation_services();

private:
    static constexpr UINT recognition_ready = WM_APP + 47;
    static constexpr UINT translation_chunk = WM_APP + 73;
    static constexpr UINT translation_speech_event = WM_APP + 75;
    static constexpr UINT_PTR progress_timer = 2;
    static constexpr UINT_PTR counts_timer = 4;
    static constexpr int review_minimum_height = 336;
    static constexpr int translation_minimum_height = 506;
    enum Button { Copy = 1, Review, Close, CopyTable, Codes, FormulaFormat, Engine, Recognize, PinWindow,
                  TranslationPane, Translate, CopyTranslation, TranslationFrom, TranslationTo, TranslationService,
                  TranslationSettings, ReadSource, ReadTranslation, ResultService, ComparisonService, MergeParagraphs,
                  SwapLanguages, PinImage, RecognizeFormula, ReviewSettings, DarkAppearance, CopySourcePart, CopyResultPart };
    enum class SpeechPart { None, Source, Translation };
    enum class AutomaticTranslation { None, AfterRecognition, ReadyDefault, ReadySelected };
    struct RecognitionResult {
        OcrResult offline;
        std::optional<VisionResult> remote;
        std::vector<BarcodeHit> codes;
        bool scanned_codes{};
        bool used_offline_fallback{};
    };
    struct TranslationResponse {
        std::wstring service;
        std::wstring text;
        std::optional<TranslateResult> result;
        bool used_backup{};
        bool ready() const { return result && result->status == TranslateStatus::Complete; }
    };

    static LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK preview_proc(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR custom);
    static LRESULT CALLBACK text_proc(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR custom);
    static std::wstring read_text(HWND edit);
    static std::wstring_view selected_text(HWND edit, std::wstring_view text);
    static void place(HWND window, Rect area);
    LRESULT message(UINT message, WPARAM wp, LPARAM lp);
    bool create(Point anchor);
    HWND create_child(const wchar_t* kind, const wchar_t* label, DWORD style, int id = 0, DWORD extended = 0);
    void present(std::shared_ptr<const Image> image, Point anchor, int source_dpi, bool review, bool review_result,
                 std::optional<RecognitionResult> seed = {}, bool translation_entry = false,
                 std::optional<ScreenshotTranslationReview> translation = {});
    void clear_result();
    OcrWindow& request_review();
    void layout();
    void add_tip(HWND control);
    void name_selector(HWND combo, HWND label);
    void layout_commands(int right, int top, int& card_top);
    void layout_footer(int right, int top);
    void layout_image_heading();
    void show_source_counts(std::wstring_view draft);
    struct TranslationWidths {
        int from{}, to{}, service{}, names{}, single_row{};
    };
    TranslationWidths translation_widths() const;
    void layout_editor(Rect area, const TranslationWidths& widths);
    void paint_chrome(HDC dc);
    void appearance();
    void layout_preview();
    void paint_preview();
    void select_line(Point cursor);
    void select_text_line();
    void text_changed();
    void pan_preview(int steps);
    void refresh_engines(std::optional<std::wstring_view> preferred_key = std::nullopt);
    const RemoteOcrEngine* selected_engine() const;
    void engine_changed();
    void update_engine_button();
    void recognize_again();
    void start_next_recognition();
    void start_recognition(std::optional<RemoteOcrEngine> remote = std::nullopt, bool fallback_offline = false);
    void show_progress();
    void ready();
    void finish_result(RecognitionResult completed);
    OcrTextFlow displayed_flow(bool table) const;
    void sync_text_flow_control();
    void toggle_text_flow();
    bool reflow_text_result();
    void set_text_result(std::wstring text, std::vector<size_t> line_offsets = {});
    void finish_offline(OcrResult result, bool used_offline_fallback);
    void finish_remote(VisionResult result);
    bool copy_result(bool selection, bool used_offline_fallback = false);
    void copy_table();
    void finish_copy(const wchar_t* zh, const wchar_t* en);
    void update_formula_preview();
    void show_codes(std::optional<size_t> index = std::nullopt);
    void cancel_fade();
    void close();
    void notify_closed();
    void status(const wchar_t* zh, const wchar_t* en);
    bool create_translation();
    void toggle_translation();
    void layout_translation(Rect area, const TranslationWidths& widths);
    void update_translation_controls();
    void invalidate_translation();
    void start_automatic_translation();
    void start_translation();
    void swap_translation_languages();
    bool translation_source_fits();
    void seed_translation(ScreenshotTranslationReview seed);
    void receive_translation(size_t index, TranslationRequestEvent event, bool chinese);
    void drain_translation();
    void finish_translation();
    void rebuild_result_services();
    void select_translation_result(bool comparison);
    void refresh_translation_status();
    bool needs_translation_settings() const;
    bool translation_ready(bool comparison = false) const;
    void copy_translation(bool selection, bool comparison = false);
    void read_aloud(SpeechPart part);
    void set_speaking(SpeechPart part);
    void stop_speech();

    HWND host_;
    Preferences& prefs_;
    BriefNotice& notice_;
    OcrTextFlow& preferred_flow_;
    OcrMode mode_;
    ReviewAction review_action_;
    ResultWindowPin pin_;
    HWND window_{};
    HWND review_title_{}, tips_{};
    std::wstring tip_text_;
    ComPtr<IAccPropServices> accessibility_;
    Rect image_card_{}, source_card_{}, result_card_{};
    HWND engine_label_{};
    HWND engine_{};
    HWND recognize_{};
    HWND review_settings_{}, dark_appearance_{};
    HWND source_label_{}, source_hint_{}, source_counts_{};
    HWND preview_{};
    HWND pin_image_{};
    HWND recognize_formula_{};
    HWND text_label_{};
    HWND merge_paragraphs_{};
    HWND formula_label_{};
    HWND formula_preview_{};
    HWND formula_format_label_{};
    HWND formula_format_{};
    HWND text_{};
    HWND status_{};
    HWND copy_{};
    HWND copy_table_{};
    HWND codes_button_{};
    HWND review_{};
    HWND close_{};
    HWND translation_toggle_{}, from_label_{}, from_{}, swap_languages_{}, to_label_{}, to_{};
    HWND service_label_{}, services_{}, translate_{}, translation_label_{}, translation_edit_{}, copy_translation_{};
    HWND translation_settings_{}, read_source_{}, read_translation_{};
    HWND copy_source_part_{}, copy_result_part_{};
    HWND result_label_{}, result_services_{}, comparison_label_{}, comparison_services_{}, comparison_text_label_{}, comparison_edit_{};
    HFONT font_{}, heading_font_{}, card_font_{}, detail_font_{};
    ResultEditorFont editor_font_;
    HBRUSH background_{};
    HBRUSH field_{};
    Graphics graphics_;
    FormulaPreview math_;
    WindowSurface surface_;
    mutable UiControlPainter ui_painter_;
    Palette palette_{};
    std::shared_ptr<const Image> source_;
    Image proxy_;
    Rect preview_region_;
    Rect proxy_region_;
    Rect drawn_;
    Rect placement_frame_;
    Point anchor_;
    int source_dpi_{};
    Point preview_center_;
    std::vector<size_t> line_offsets_;
    std::wstring recognized_;
    std::wstring remote_transcript_;
    OcrResult result_;
    std::vector<BarcodeHit> codes_;
    std::vector<OcrEngineOption> engines_;
    RecognitionResult pending_;
    std::optional<RecognitionResult> seed_;
    std::optional<ScreenshotTranslationReview> translation_seed_;
    std::optional<size_t> active_line_;
    std::jthread worker_;
    std::jthread translation_worker_;
    std::mutex translation_mutex_;
    std::vector<GUID> translation_services_;
    std::array<TranslationUpdateBatch, translation_service_limit> pending_translations_;
    std::vector<TranslationResponse> translation_responses_;
    size_t translation_selected_{}, comparison_selected_{1};
    SpeechPlayback speech_;
    SpeechPart speaking_{SpeechPart::None};
    AutomaticTranslation automatic_translation_{AutomaticTranslation::None};
    OcrTextFlow text_flow_{OcrTextFlow::Lines};
    ULONGLONG started_{};
    ULONGLONG fade_deadline_{};
    int dpi_{96};
    int wheel_remainder_{};
    bool panoramic_{};
    bool draft_matches_recognition_{};
    bool setting_recognized_text_{};
    bool translation_visible_{};
    bool screenshot_translation_entry_{};
    bool translation_notified_{};
    bool accept_translation_updates_{};
    bool comparison_visible_{};
    bool table_ready_{};
    bool codes_ready_{};
    bool codes_scanned_{};
    bool using_remote_{};
    bool restart_pending_{};
    bool moving_to_anchor_{};
    bool applying_dpi_frame_{};
    bool review_result_{};
    bool review_when_ready_{};
    bool reviewing_{};
    bool closing_{};
    std::string source_app_key_;
    std::function<void(std::string_view, std::string_view)> record_source_language_;
};

} // namespace wsnip::win
