#pragma once

#include "win/capture_history.hpp"
#include "win/image_clipboard.hpp"
#include "win/image_text_scan.hpp"
#include "win/overlay.hpp"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <thread>
#include <unordered_map>

namespace wsnip::win {

inline constexpr UINT history_preview_closed = WM_APP + 44;

class HistoryPreview {
public:
    using Recognize = std::function<bool(std::shared_ptr<const Image>, Point, bool)>;
    using PinImage = std::function<bool(std::shared_ptr<const Image>, Point)>;
    using EditImage = std::function<bool(std::shared_ptr<const Image>, Point)>;
    using StageImage = std::function<bool(std::shared_ptr<const Image>, Point)>;

    HistoryPreview(HWND host, CaptureHistory& history, CaptureClipboard& clipboard, const Preferences& prefs,
                   Recognize recognize, PinImage pin = {}, EditImage edit = {}, StageImage stage = {});
    ~HistoryPreview();
    bool present(std::vector<CaptureEntry> entries, size_t index);
    bool route(MSG& message);
    void refresh_appearance();
    HWND window() const { return window_; }
    bool closing() const { return closing_; }

private:
    enum class Job { Idle, Preview, Copy, Ocr, Pin, Edit, Save, SaveAs, Stage };
    enum Button { Previous, Next, Zoom, Pin, Edit, Save, Ocr, Copy, Topmost, Close, Count };
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK button_proc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    LRESULT message(UINT, WPARAM, LPARAM);
    void layout();
    void layout_filmstrip(int width, int edge, int footer);
    std::optional<size_t> filmstrip_hit(Point point) const;
    void clear_filmstrip_cache();
    void paint_filmstrip(Painter& painter, const UiTheme& theme, float scale);
    void paint_status_toast(Painter& painter, const UiTheme& theme, float scale);
    void fonts();
    void paint();
    void draw_button(const DRAWITEMSTRUCT& item);
    void select(size_t index);
    void step(int direction);
    void request(Job job);
    void start_pending();
    void settle();
    void update();
    void close();
    bool enter_inline_edit(std::shared_ptr<const Image> base, std::optional<AnnotationCanvas> existing = {});
    void settle_inline_edit();
    void update_preview_from_edited(std::shared_ptr<const Image> full);
    void reset_zoom();
    void set_zoom(float factor, std::optional<Point> focus = {});
    void toggle_actual_size();
    void toggle_topmost();
    void transform_preview(int quarter_turns, bool flip_h);
    void revert_edits();
    void show_context_menu(POINT screen_pt);
    void begin_png_drag();
    void apply_long_image_fit();
    float fit_scale() const;
    Rect placement() const;
    std::optional<size_t> text_hit(Point point, bool nearest = false) const;
    void start_text_scan(bool select_all);
    void finish_text_scan(WPARAM ticket);
    void clear_text();
    void text_changed(bool announce);
    void focus_text();

    HWND host_;
    CaptureHistory& history_;
    CaptureClipboard& clipboard_;
    const Preferences& prefs_;
    Recognize recognize_;
    PinImage pin_;
    EditImage edit_;
    StageImage stage_;
    HWND window_{};
    HWND status_{};
    std::array<HWND, Count> buttons_{};
    HWND hovered_button_{};
    HFONT font_{};
    int dpi_{96};
    Rect viewport_;
    Graphics graphics_;
    WindowSurface surface_;
    ComPtr<ID2D1DCRenderTarget> button_target_;
    ComPtr<ID2D1StrokeStyle> round_stroke_;
    std::vector<CaptureEntry> entries_;
    struct FilmstripSlot {
        size_t entry_index{};
        Rect bounds;
    };
    std::vector<FilmstripSlot> filmstrip_slots_;
    std::unordered_map<std::wstring, ComPtr<ID2D1Bitmap>> thumb_bitmaps_;
    std::optional<size_t> hovered_thumb_;
    bool tracking_hover_{};
    size_t index_{};
    std::jthread worker_;
    uint64_t request_id_{};
    uint64_t running_id_{};
    Job pending_{Job::Idle};
    Job running_{Job::Idle};
    struct SessionEdit {
        std::shared_ptr<const Image> image;
        std::optional<AnnotationCanvas> canvas;
    };
    std::shared_ptr<const Image> decoded_;
    std::shared_ptr<const Image> preview_;
    std::shared_ptr<const Image> edited_image_;
    std::optional<AnnotationCanvas> edited_canvas_;
    std::unordered_map<std::wstring, SessionEdit> session_edits_;
    int save_dpi() const { return prefs_.save_at_100_percent ? dpi_ : 96; }
    std::unique_ptr<Preferences> editor_prefs_;
    std::unique_ptr<Overlay> annotator_;
    bool copy_and_close_{};
    std::shared_ptr<ImageTextScan> text_scan_;
    ImageText text_;
    ImageTextAccessibility text_accessibility_;
    OcrLanguage text_language_{};
    bool text_attempted_{};
    bool text_select_all_{};
    bool text_dragging_{};
    bool manual_zoom_{};
    float zoom_{1.0f};
    Point pan_{};
    bool panning_{};
    Point pan_anchor_{};
    Point pan_start_{};
    bool topmost_{true};
    std::optional<bool> checkerboard_override_;
    const wchar_t* status_message_{};
    bool ocr_alternate_{};
    bool closing_{};
};

} // namespace wsnip::win
