#pragma once

#include <array>
#include <filesystem>
#include <string>
#include <vector>

namespace wsnip::win {

using RecentSaveFolders = std::array<std::filesystem::path, 4>;
enum class SaveSymbol { Preferred, Desktop, Downloads, Pictures, Documents, Folder, SaveAs };
struct SaveFolder {
    std::filesystem::path path;
    std::wstring label;
    SaveSymbol symbol{SaveSymbol::Folder};
};

// Only successful explicit choices enter this list. Quick save retains its default.
bool record_save_folder(RecentSaveFolders& recent, const std::filesystem::path& folder);
std::vector<SaveFolder> save_folder_options(const std::filesystem::path& preferred,
                                            const RecentSaveFolders& recent, bool chinese);
std::filesystem::path save_dialog_folder(const std::filesystem::path& preferred, const RecentSaveFolders& recent);

} // namespace wsnip::win
