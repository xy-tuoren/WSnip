#pragma once

#include "core/barcode.hpp"

#include <windows.h>
#include <string>
#include <string_view>

namespace wsnip::win {

enum class BarcodeContent { Text, Web, Wifi, Email, Phone };

struct BarcodePayload {
    BarcodeContent kind{BarcodeContent::Text};
    std::wstring raw;
    std::wstring primary_copy;
    std::wstring preview;
    std::wstring link;
};

BarcodePayload parse_barcode_payload(std::string_view utf8);
const wchar_t* barcode_copy_label(const BarcodePayload& payload, bool chinese);
const wchar_t* barcode_open_label(const BarcodePayload& payload, bool chinese);

enum class BarcodeCommand { None, Copy, Open, Dismiss };

struct BarcodeChoice {
    BarcodeCommand command{BarcodeCommand::None};
    size_t index{};
    std::wstring value;
};

BarcodeChoice choose_barcode_action(HWND owner, Point screen_anchor, std::span<const BarcodeHit> codes,
                                    bool chinese, bool allow_dismiss = false);
bool run_barcode_action(HWND owner, const BarcodeChoice& choice);

} // namespace wsnip::win
