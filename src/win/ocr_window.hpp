#pragma once

#include "core/barcode.hpp"
#include "win/formula_preview.hpp"
#include "win/formula_service.hpp"
#include "win/ocr_service.hpp"
#include "win/result_window_pin.hpp"

#include <optional>
#include <thread>
#include <variant>

namespace wsnip::win {

inline constexpr UINT ocr_window_closed = WM_APP + 46;

class OcrWindow {
public:
    OcrWindow(HWND host, const Preferences& prefs, BriefNotice& notice, OcrMode mode = OcrMode::Text);
    ~OcrWindow();
    bool open(Image image, Point anchor, bool alternate);
    bool route(MSG& message);
    HWND window() const { return window_; }
    void reload_pin();

private:
    static constexpr UINT recognition_ready = WM_APP + 47;
    static constexpr UINT_PTR progress_timer = 2;
    using RemoteEngine = std::variant<TranslationProfile, FormulaService, OcrServiceSelection>;
    struct RecognitionResult {
        OcrResult offline;
        VisionResult remote;
        std::vector<BarcodeHit> codes;
        bool scanned_codes{};
    };

    static LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK preview_proc(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR custom);
    static LRESULT CALLBACK text_proc(HWND window, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR custom);
    LRESULT message(UINT message, WPARAM wp, LPARAM lp);
    void layout();
    void appearance();
    void show_review();
    void layout_preview();
    void paint_preview();
    void select_line(Point cursor);
    void select_text_line();
    void pan_preview(int steps);
    void refresh_engines();
    const RemoteEngine* selected_engine() const;
    void engine_changed();
    void update_engine_button();
    void recognize_again();
    void start_recognition(std::optional<RemoteEngine> remote = std::nullopt);
    void show_progress();
    void ready();
    void set_text_result(std::wstring text, OcrResult result = {});
    void finish_offline(OcrResult result);
    void finish_remote(VisionResult result);
    void copy_result(bool selection);
    void copy_table();
    void finish_copy(const wchar_t* zh, const wchar_t* en);
    void update_formula_preview();
    void show_codes(std::optional<size_t> index = std::nullopt);
    void close();
    void status(const wchar_t* zh, const wchar_t* en);

    HWND host_;
    const Preferences& prefs_;
    BriefNotice& notice_;
    OcrMode mode_;
    ResultWindowPin pin_;
    HWND window_{};
    HWND engine_label_{};
    HWND engine_{};
    HWND recognize_{};
    HWND source_label_{};
    HWND preview_{};
    HWND text_label_{};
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
    HFONT font_{};
    HBRUSH background_{};
    HBRUSH field_{};
    Graphics graphics_;
    FormulaPreview math_;
    WindowSurface surface_;
    Palette palette_{};
    Image source_;
    Image proxy_;
    Rect preview_region_;
    Rect proxy_region_;
    Rect drawn_;
    Rect placement_frame_;
    Point preview_center_;
    std::vector<size_t> line_offsets_;
    std::wstring recognized_;
    OcrResult result_;
    std::vector<BarcodeHit> codes_;
    std::vector<RemoteEngine> engines_;
    RecognitionResult pending_;
    std::optional<size_t> active_line_;
    std::jthread worker_;
    ULONGLONG started_{};
    int dpi_{96};
    int wheel_remainder_{};
    bool panoramic_{};
    bool table_ready_{};
    bool codes_ready_{};
    bool codes_scanned_{};
    bool using_remote_{};
    bool review_long_{};
    bool reviewing_{};
    bool closing_{};
};

} // namespace wsnip::win
