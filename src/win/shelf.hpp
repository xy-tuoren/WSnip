#pragma once

#include "win/capture_history.hpp"
#include "win/image_clipboard.hpp"
#include "win/collage_sources.hpp"
#include "win/preferences.hpp"
#include "win/shelf_items.hpp"

#include <commctrl.h>
#include <functional>
#include <variant>

namespace wsnip::win {

inline constexpr UINT shelf_closed = WM_APP + 40;

class Shelf {
public:
    using Pin = std::function<void(std::shared_ptr<const Image>, int source_dpi)>;
    using Recognize = std::function<bool(std::shared_ptr<const Image>, Point, bool)>;
    using OpenCollage = std::function<bool(std::vector<CollageSource>)>;
    using PreviewCapture = std::function<void(std::vector<CaptureEntry>, size_t)>;

    Shelf(HWND host, CaptureHistory& history, CaptureClipboard& clipboard, const Preferences& prefs,
          Pin pin, OpenCollage collage, Recognize recognize, PreviewCapture preview = {});
    ~Shelf();
    bool open(bool activate, bool persistent);
    void set_persistent(bool persistent);
    void history_changed();
    bool stay_open() const { return persistent_ || stay_open_; }
    bool interacting() const { return interacting_; }
    bool route(MSG& msg);
    bool track_file(const std::filesystem::path& file, bool copied = false, bool gif = false,
                    std::filesystem::path* saved = nullptr);
    bool stage_capture(const Image& image);
    bool stage_text(std::wstring text);
    HWND window() const { return window_; }
    void close();

private:
    enum Button : UINT { Add = 200, Copy, PinImage, Collage, StayOpen, Close };
    using Item = std::variant<CaptureEntry, ShelfAttachment>;
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK drop_target(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    static LRESULT CALLBACK button_proc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    LRESULT message(UINT msg, WPARAM wp, LPARAM lp);
    bool controls();
    void layout();
    void refresh();
    void fonts();
    void appearance();
    void paint_chrome();
    void draw_button(const DRAWITEMSTRUCT& item);
    LRESULT custom_draw_list(NMLVCUSTOMDRAW& draw);
    void preview_selected();
    void update_selection();
    const Item* selected_item() const;
    void command(Button button);
    void add_clipboard();
    void make_collage();
    void recognize_selected();
    void remove_selected();
    void begin_drag(int index);
    void context_menu(LPARAM position);
    void interaction_ended();
    void status(const wchar_t* zh, const wchar_t* en);
    int units(int dip_size) const;

    HWND host_;
    CaptureHistory& history_;
    CaptureClipboard& clipboard_;
    const Preferences& prefs_;
    ShelfItems attachments_;
    Pin pin_;
    OpenCollage collage_;
    Recognize recognize_;
    PreviewCapture preview_;
    HWND window_{};
    HWND list_{};
    HWND status_{};
    std::array<HWND, Close - Add + 1> buttons_{};
    HWND hovered_button_{};
    int hovered_card_{-1};
    Graphics graphics_;
    ComPtr<ID2D1DCRenderTarget> button_target_;
    ComPtr<ID2D1StrokeStyle> round_stroke_;
    HIMAGELIST images_{};
    HFONT font_{};
    HFONT status_font_{};
    HBRUSH panel_{};
    Palette palette_{};
    std::vector<Item> entries_;
    std::vector<std::wstring> labels_;
    std::vector<size_t> selection_order_;
    int dpi_{96};
    bool persistent_{};
    bool stay_open_{};
    bool closing_{};
    bool refreshing_{};
    bool interacting_{};
    bool history_changed_{};
};

} // namespace wsnip::win
