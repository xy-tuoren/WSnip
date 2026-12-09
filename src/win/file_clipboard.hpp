#pragma once

#include "win/graphics.hpp"

#include <filesystem>
#include <string>

namespace wsnip::win {

std::wstring recording_file_name(bool gif);

// Once created, the object and its streams share ownership of the temporary
// file. OleSetClipboard retains the data object after the editor closes.
HRESULT make_clipboard_file(const std::filesystem::path& temporary, const wchar_t* display_name,
                            ComPtr<IDataObject>& object);
// Leaves the source in place on failure. Keep object alive while archiving.
HRESULT put_recording_on_clipboard(const std::filesystem::path& temporary, bool gif, ComPtr<IDataObject>& object);
HRESULT drag_copy(IDataObject& object);

} // namespace wsnip::win
