#pragma once

#include "win/capture_history.hpp"
#include "win/preferences.hpp"

#include <functional>

namespace wsnip::win {

struct QuickPreviewItem {
    Rect region;
    Point pixels;
    int dpi{};
    std::optional<CaptureEntry> entry;
    std::weak_ptr<const Image> pin_image;
    std::filesystem::path file;
    uint64_t clipboard_ticket{};
    bool recording{};
    bool copied{};
};

Image quick_preview_thumbnail(const Image& image) noexcept;

class QuickPreview {
public:
    enum class Action { Copy = 1, Annotate, Pin, Ocr, SaveOrReveal, Dismiss, Drag };
    using HandleAction = std::function<void(Action, QuickPreviewItem&)>;

    QuickPreview(const Preferences& preferences, HandleAction action);
    ~QuickPreview();
    void present(QuickPreviewItem item, Image thumbnail, Point where) noexcept;
    void close();
    void focus();
    void refresh_appearance();
    bool visible() const { return window_ != nullptr; }
    bool route(MSG& message);

private:
    struct MediaWork;
    static LRESULT CALLBACK dispatch(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK button_proc(HWND, UINT, WPARAM, LPARAM, UINT_PTR, DWORD_PTR);
    LRESULT message(HWND window, UINT msg, WPARAM wp, LPARAM lp);
    HWND button(Action action, const wchar_t* label);
    void place();
    void draw(HDC dc, RECT area, int id, UINT state);
    bool pointer_inside() const;
    void pause();
    void dismiss_after(ULONGLONG delay);
    void invoke(Action action);
    void load_media_thumbnail();
    std::wstring status() const;

    const Preferences& preferences_;
    HandleAction action_;
    QuickPreviewItem item_;
    Image thumbnail_;
    Point where_;
    Graphics graphics_;
    ComPtr<ID2D1DCRenderTarget> target_;
    ComPtr<ID2D1Bitmap> bitmap_;
    std::shared_ptr<MediaWork> media_;
    std::weak_ptr<MediaWork> pending_media_;
    UINT_PTR media_ticket_{};
    HWND window_{};
    HWND hovered_{};
    std::optional<Point> drag_start_;
    ULONGLONG deadline_{};
    ULONGLONG dwell_{};
    int dpi_{96};
    bool dragging_{};
};

} // namespace wsnip::win
