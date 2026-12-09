#pragma once

#include "win/vision_service.hpp"

namespace wsnip::win {

enum class FormulaService { SimpleTex, Mathpix };
inline constexpr int formula_account_limit = 200;
inline constexpr int formula_token_limit = 1000;

const wchar_t* formula_service_name(FormulaService service);
bool formula_service_configured(FormulaService service);
bool save_formula_credentials(FormulaService service, std::wstring_view account, std::wstring_view key);
bool clear_formula_credentials(FormulaService service);

VisionResult recognize_with_formula_service(FormulaService service, const Image& image, std::stop_token stop);

// Explicit credentials allow the protocol to be exercised against a loopback server.
// Saved credentials are read only by recognize_with_formula_service with the fixed endpoints.
VisionResult request_formula(FormulaService service, const ServiceUrl& url, std::wstring_view account,
                             std::wstring_view key, const Image& image, std::stop_token stop);

} // namespace wsnip::win
