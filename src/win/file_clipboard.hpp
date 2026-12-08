#pragma once

#include "win/graphics.hpp"

#include <filesystem>

namespace wsnip::win {

// Once created, the object and its streams share ownership of the temporary
// file. OleSetClipboard retains the data object after the editor closes.
HRESULT make_clipboard_file(const std::filesystem::path& temporary, const wchar_t* display_name,
                            ComPtr<IDataObject>& object);

} // namespace wsnip::win
