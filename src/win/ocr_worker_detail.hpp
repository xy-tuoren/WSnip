#pragma once

#include "win/ocr_engine.hpp"

#include <cstddef>

namespace wsnip::win::ocr_worker_detail {

enum class Operation : uint32_t { Text, Words, Sensitive };

struct Pixels {
    int width;
    int height;
    const uint32_t* data;

    Rect bounds() const { return {0, 0, width, height}; }
    const uint32_t* row(int y) const { return data + static_cast<size_t>(y) * width; }
};

struct Response {
    OcrResult text;
    std::vector<Rect> masks;
};

Response recognize_in_process(Pixels image, Rect area, Operation operation, std::wstring_view language, std::stop_token stop);
std::optional<Response> recognize_isolated(const Image& image, Rect area, Operation operation, std::wstring_view language,
                                          std::stop_token stop);

std::optional<size_t> write_response(std::span<std::byte> buffer, Operation operation, const Response& response);
std::optional<Response> read_response(std::span<const std::byte> buffer, Operation operation, OcrStatus status, Rect bounds);

} // namespace wsnip::win::ocr_worker_detail
