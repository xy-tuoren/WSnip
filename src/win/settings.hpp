#pragma once

#include "win/hotkey_settings.hpp"
#include "win/msaa_properties.hpp"
#include "win/translation_credentials.hpp"
#include "win/translation_models.hpp"

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

namespace wsnip::win {

enum class OcrMode;

class Settings {
public:
    using ApplySettings = std::function<PreferenceChange(Preferences)>;
    Settings(HWND host, Preferences& preferences, const HotkeyRegistrations& registered,
             ApplySettings apply_settings, std::function<void()> retry_shortcuts);
    ~Settings();
    bool open(int tab = -1, bool above_results = false);
    bool route(MSG& message);
    void refresh_selection_bubble();
    void refresh_shelf_trigger();
    void set_available_update(std::wstring_view version);
    bool capture_registered_shortcut(Hotkey shortcut);
    bool commit_capture_number(HWND field, int step = 0);
    bool commit_watermark(HWND field);
    bool commit_ocr_limit(HWND control, bool choosing_preset = false);
    HWND window() const { return hwnd_; }

private:
    // Controls stay native siblings so tab order, accessibility and dialog commands
    // continue to work. In a column, positive x values anchor left and negative ones right.
    enum class Column { Body, Number, NumberEdit, Services, Details, Footer };
    struct Control {
        HWND window{};
        Rect bounds{};
        Column column{};
        bool themed_scrollbars{};
        int field_height{};
        Rect clip{};
    };
    struct Section {
        const wchar_t* title{};
        int top{}, bottom{}, stride{};
    };
    static constexpr int header_height = 50, footer_height = 42, row_height = 44;
    static constexpr int stacked_header_height = 74;
    bool stacked_header(int width) const { return width < units(colors_.contrast ? 600 : 520); }
    static constexpr int form_width = 840, form_height = 620, minimum_width = 620, minimum_height = 460;
    static constexpr int minimum_page_width = 470;
    HWND scrollbar_{};
    static LRESULT CALLBACK paint_scrollbar(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    int page_height_{};
    int built_tab_{-1};
    bool built_canvas_{};
    Column column_{};
    std::vector<Section> sections_;
    enum class Integration { Off, On, Conflict };
    std::array<Integration, 2> integrations_{};
    int section(const wchar_t* zh, const wchar_t* en, int rows);
    int page_width() const;
    int extra_page_height() const;
    int side_inset() const;
    int sidebar_width() const;
    Rect body_view() const;
    Rect position(Rect bounds, Column column) const;
    void layout_controls(bool body_only = false);
    static std::wstring duration_field_text(int tenths);
    void build_general();
    void refresh_integrations();
    void refresh_selection_options();
    struct SelectionSection {
        size_t index{}, options{}, search{}, end{};
    } selection_section_;
    void show_selection_help(bool clicked);
    bool hide_selection_help();
    static LRESULT CALLBACK selection_help_message(HWND, UINT, WPARAM, LPARAM);
    void build_recognition();
    void build_footer();
    void draw_page(ID2D1RenderTarget& target);
    struct Segment {
        std::wstring name;
        RECT area{};
        HFONT font{};
        bool hot{}, icon{};
    };
    std::array<Segment, 3> measure_segments(HWND control, HDC dc, int count) const;
    void draw_segments(HWND control, HDC dc) const;
    bool draw_switch(const NMCUSTOMDRAW& draw) const;
    void build_shortcut_strip();
    void draw_shortcut_page(Painter& pen, int left, int right);
    void shortcut_section(const wchar_t* zh, const wchar_t* en, int top, int count, int stride);
    Rect fit_form(Rect work, const RECT* suggested = nullptr) const;
    void place_form(const RECT& proposed);
    void change_dpi(int dpi, const RECT& proposed);
    void update_viewport();
    void set_offset(Point next);
    void reveal(HWND control);
    void scroll(int axis, int action);
    bool scroll_wheel(UINT message, WPARAM wp);
    static LRESULT CALLBACK follow_focus(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    LRESULT message(UINT msg, WPARAM wp, LPARAM lp);
    void build(bool keep_draft = true, const NamedTranslationProfile* fresh_service = nullptr);
    HWND child(const wchar_t* type, const wchar_t* text, Rect area, DWORD style, int id = 0, DWORD extended = 0);
    void label(const wchar_t* zh, const wchar_t* en, Rect area);
    void choice(int id, Rect area, std::initializer_list<const wchar_t*> names, int selected);
    void check(int id, const wchar_t* zh, const wchar_t* en, Rect area, bool selected);
    void button(int id, const wchar_t* zh, const wchar_t* en, Rect area);
    void capture_number(int top, int id, const wchar_t* title, const wchar_t* hint, const wchar_t* unit, const std::wstring& value);
    void paint(HDC print_dc = nullptr);
    void refresh_appearance();
    LRESULT control_colors(HWND control, HDC dc, bool input) const;
    bool draw_button(const NMCUSTOMDRAW& draw) const;
    bool draw_service_action(const NMCUSTOMDRAW& draw) const;
    struct ServiceRow {
        std::wstring title, detail;
        const wchar_t* state{};
        bool active{}, enabled{}, needs_setup{};
    };
    ServiceRow describe_service(size_t index) const;
    void draw_service_row(const DRAWITEMSTRUCT& item) const;
    void draw_navigation(HWND control, HDC dc) const;
    void build_header();
    void release_header();
    void layout_header();
    void refresh_header();
    bool header_command(int id);
    bool draw_header_button(const NMCUSTOMDRAW& draw, const UiTheme& theme) const;
    void draw_option(HWND control, HDC dc) const;
    void draw_field_frame(HWND control) const;
    void draw_shortcut(HWND control, HDC dc) const;
    static LRESULT CALLBACK paint_control(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    void update_level(bool active);
    void command(int id, WORD notice, HWND control);
    void transfer_preferences(bool exporting);
    struct ModelChoices {
        TranslationProfile connection;
        std::vector<std::wstring> models;
        bool same_endpoint(const TranslationProfile& profile) const;
        bool matches(const TranslationProfile& profile) const;
    };
    struct PendingModels {
        TranslationProfile connection;
        std::mutex mutex;
        std::optional<TranslationModelList> outcome;
        std::jthread worker;
    };
    struct TranslationTestResult {
        TranslateResult result;
        std::wstring sample;
        long long elapsed_ms{};
    };
    struct PendingTranslationTest {
        NamedTranslationProfile service;
        TranslationSecret key;
        std::mutex mutex;
        std::optional<TranslationTestResult> outcome;
        std::jthread worker;
    };
    struct PendingRecognitionTest {
        OcrMode mode{};
        std::wstring outcome;
        std::jthread worker;
    };
    static constexpr UINT translation_test_finished = WM_APP + 76;
    static constexpr UINT recognition_test_finished = WM_APP + 77;
    static constexpr UINT translation_models_finished = WM_APP + 68;
    static constexpr UINT_PTR shortcut_commit_timer = 95;
    static TranslationProtocol chosen_translation_protocol(HWND settings);
    static void read_webhook_fields(HWND settings, TranslationProfile& profile);
    TranslationProfile translation_form_connection() const;
    bool can_clear_translation_key(const TranslationProfile& profile) const;
    void build_translation_form(const NamedTranslationProfile& service, const wchar_t* key, const wchar_t* headers);
    void layout_translation_form(TranslationProtocol protocol);
    void reveal_translation_key(bool visible);
    bool read_translation_credential(const TranslationProfile& connection, TranslationSecret& credential);
    bool persist_translation_profiles(TranslationProfiles profiles);
    std::optional<NamedTranslationProfile> read_translation_form(bool enable);
    bool check_model_access(TranslationProfile& connection, std::wstring_view key = {}, bool sample = false);
    void save_translation_service(NamedTranslationProfile service, std::wstring_view key, std::wstring test_summary = {});
    void translation_command(int id);
    void start_translation_test();
    void finish_translation_test(WPARAM generation);
    void cancel_translation_test();
    bool model_settings_command(int id, int notice);
    const std::vector<std::wstring>* translation_model_choices(const TranslationProfile& profile) const;
    void refresh_service_heading(const TranslationProfile& profile);
    void refresh_translation_model_controls();
    void edit_translation_model_connection();
    void start_translation_model_fetch();
    void finish_translation_model_fetch();
    void pick_translation_model();
    void pick_llm_preset();
    void open_provider_console();
    void refresh_provider_console_button();
    void translation_status(const wchar_t* zh, const wchar_t* en);
    void close();
    void build_ocr_rules(int top);
    void build_formula_settings(int top);
    void build_recognition_test_status();
    void start_recognition_test(OcrMode mode);
    void finish_recognition_test(WPARAM generation);
    void cancel_recognition_test(bool announce = false);
    void refresh_recognition_test_controls();
    void set_recognition_test_status(std::wstring message);
    void load_recognition_engines(OcrMode mode);
    bool recognition_option_command(int id, int notice, HWND control);
    bool ocr_rule_command(int id, int notice, HWND control);
    void build_shortcuts();
    void refresh_shortcuts();
    bool shortcut_command(int id, int notice);
    void refresh_shortcut_field(HWND field);
    void record_shortcut(HWND field, Hotkey shortcut);
    void schedule_single_shortcut_commit(HWND field, Hotkey shortcut);
    void cancel_pending_shortcut_commit();
    void flush_pending_shortcut_commit();
    void apply_shortcuts(const Hotkeys& shortcuts, bool enabled);
    void audit_shortcuts();
    void build_canvas_shortcuts();
    void refresh_canvas_shortcuts();
    void record_canvas_shortcut(HWND field, UINT key);
    void apply_canvas_shortcuts(const CanvasKeys& keys);
    static LRESULT CALLBACK canvas_shortcut_input(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    static LRESULT CALLBACK shortcut_input(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    int units(int value) const;

    HWND host_{};
    HWND hwnd_{};
    HWND tab_{};
    struct Header {
        HWND tips{};
        TabStripState navigation;
        HFONT brand{}, version{};
        ComPtr<IAccPropServices> accessibility;
        mutable ComPtr<ID2D1PathGeometry> project_mark;
        std::array<std::wstring, 7> descriptions;
        std::wstring selection_help;
        HWND help_window{};
        bool help_pinned{}, help_tracking{};
        int base_width{}, padding{}, scroll_limit{};
        bool icons{}, compact{}, short_names{}, brief{}, maximized{};
    } header_;
    bool pinned_{};
    std::wstring available_update_;
    HWND folder_{};
    HWND watermark_{};
    std::vector<std::wstring> ocr_engine_keys_;
    std::vector<std::wstring> formula_engine_keys_;
    std::vector<std::wstring> speech_voices_;
    Preferences& prefs_;
    const HotkeyRegistrations& shortcut_registrations_;
    ApplySettings apply_settings_;
    std::function<void()> retry_shortcuts_;
    std::vector<Control> children_;
    std::vector<ServiceRow> service_rows_;
    Graphics graphics_;
    WindowSurface surface_;
    mutable UiControlPainter ui_painter_;
    UiTheme colors_{};
    HFONT font_{}, detail_font_{}, label_font_{};
    int selected_tab_{};
    size_t selected_service_{};
    GUID translation_draft_scope_{};
    bool model_details_{};
    bool saved_service_has_key_{};
    ModelChoices saved_models_, draft_models_;
    std::unique_ptr<PendingModels> pending_models_;
    std::unique_ptr<PendingTranslationTest> pending_test_;
    WPARAM translation_test_generation_{};
    std::unique_ptr<PendingRecognitionTest> pending_recognition_test_;
    WPARAM recognition_test_generation_{};
    std::wstring recognition_test_status_;
    int dpi_{96};
    Point offset_{};
    Point extent_{};
    Point wheel_{};
    bool updating_viewport_{};
    bool canvas_shortcuts_page_{};
    bool building_{};
    bool refreshing_appearance_{};
    bool above_results_{};
    bool closing_{};
    HotKeyDoubleTapDetector shortcut_recorder_{350, 440};
    HWND shortcut_recorder_field_{};
    HWND pending_shortcut_field_{};
    std::optional<Hotkey> pending_shortcut_;
};

} // namespace wsnip::win
