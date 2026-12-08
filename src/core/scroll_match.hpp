#pragma once

#include "core/image.hpp"

#include <optional>

namespace wsnip::scroll_detail {

constexpr int bands = 16;
struct Band {
    uint32_t hash{};
    uint16_t mean{};
    uint16_t range{};
};
using Fingerprint = std::array<Band, bands>;

struct Frame {
    explicit Frame(Image pixels);
    Image image;
    std::vector<Fingerprint> rows;
};

struct Margins {
    int top{};
    int bottom{};
};

struct Match {
    int displacement{};
    Margins fixed;
};

int scrollbar_start(int width);
std::optional<Match> match(const Frame& anchor, const Frame& incoming, Margins locked, int predicted, bool detect_fixed);
std::optional<int> infer_blank_displacement(const Frame& anchor, const Frame& incoming, Margins locked, int predicted);
void clean_scrollbar(uint32_t* stored, const uint32_t* incoming, int width, int& polarity);

} // namespace wsnip::scroll_detail
