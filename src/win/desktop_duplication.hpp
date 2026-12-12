#pragma once

#include "core/recording_overlay.hpp"
#include "win/screen.hpp"

#include <d3d11.h>
#include <dxgi1_2.h>
#include <optional>

namespace wsnip::win {

struct DuplicationPointer {
    CursorShape shape;
    Point origin;
    bool visible{};
    uint64_t revision{};
};

struct RecordingTarget {
    Point size{};
    const Image* previous{}; // Clean output, borrowed for this call only.

    std::optional<Image> read_texture(const D3D11_MAPPED_SUBRESOURCE& mapped, Point source) const;
};

// Copies the selected rectangle out of the monitor texture after a desktop
// update. Owns its device and staging texture only for the active session.
class DesktopDuplication {
public:
    bool open(Rect region, bool without_cursor = false);
    enum class State { Changed, Unchanged, Unavailable };
    State read(Image& image, bool force, DuplicationPointer* pointer = nullptr, RecordingTarget recording = {});
    void close();

private:
    bool intersects_update(UINT bytes);
    void update_pointer(DuplicationPointer& pointer, const DXGI_OUTDUPL_FRAME_INFO& info);

    Rect crop_;
    Rect cursor_free_region_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGIOutputDuplication> duplication_;
    ComPtr<ID3D11Texture2D> staging_;
    std::vector<RECT> dirty_;
    std::vector<DXGI_OUTDUPL_MOVE_RECT> moved_;
    bool has_image_{};
    bool separate_cursor_{};
};

class RegionCaptureSource {
public:
    enum class Mode { Automatic, WithoutCursor, Gdi };
    explicit RegionCaptureSource(Rect region, Mode mode = Mode::Automatic);
    DesktopDuplication::State sample(Image& frame, bool force = false, DuplicationPointer* pointer = nullptr,
                                     RecordingTarget recording = {});
    bool last_from_gdi() const { return last_from_gdi_; }

private:
    Rect region_;
    DesktopDuplication duplication_;
    std::optional<ScreenGrabber> gdi_;
    bool use_duplication_;
    bool last_from_gdi_{};
};

} // namespace wsnip::win
