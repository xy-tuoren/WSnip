#pragma once

#include "win/graphics.hpp"

#include <memory>
#include <optional>
#include <stop_token>

namespace wsnip::win {

struct ControlProbeRequest {
    HWND source{};
    Rect scope;
    Point point;
    bool operator==(const ControlProbeRequest&) const = default;
};

// A background query uses screen pixels, including on monitors left of the primary one.
Rect semantic_control_at(const ControlProbeRequest& request, std::stop_token stop = {});

class ControlProbe {
public:
    struct Reply { ControlProbeRequest request; Rect bounds; };

    ControlProbe() = default;
    ControlProbe(const ControlProbe&) = delete;
    ControlProbe& operator=(const ControlProbe&) = delete;
    ~ControlProbe() { cancel(); }
    bool start(ControlProbeRequest request, HWND recipient, UINT message);
    std::optional<Reply> take(WPARAM serial);
    bool busy() const { return work_ != nullptr; }
    void cancel();

private:
    struct Work;
    std::shared_ptr<Work> work_;
};

} // namespace wsnip::win
