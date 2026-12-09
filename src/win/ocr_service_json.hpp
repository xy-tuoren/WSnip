#pragma once

#include "win/ocr_service.hpp"
#include "win/service_json.hpp"

namespace wsnip::win {

bool custom_ocr_headers(std::wstring_view json_text, std::wstring& output);
bool valid_ocr_response_path(std::wstring_view path);
std::wstring parse_ocr_response(OcrService service, std::string_view bytes, std::wstring_view path);

} // namespace wsnip::win
