#include "win/save_folders.hpp"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <memory>

namespace wsnip::win {
namespace {
using Path = std::filesystem::path;

Path normalized(const Path& folder) {
    if (!folder.is_absolute() || folder.native().find(L'\0') != std::wstring::npos) return {};
    auto path = folder.lexically_normal();
    if (!path.has_filename() && path != path.root_path()) path = path.parent_path();
    return path;
}

bool same(const Path& a, const Path& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

// Don't contact servers or spin up removable media when a menu opens.
bool available(const Path& folder) {
    if (!folder.is_absolute() || folder.root_name().native().size() != 2 ||
        GetDriveTypeW(folder.root_path().c_str()) != DRIVE_FIXED) return false;
    const auto attrs = GetFileAttributesW(folder.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) && !(attrs & FILE_ATTRIBUTE_OFFLINE);
}

std::wstring name(const Path& path) {
    auto label = path.has_filename() ? path.filename().native() : path.native();
    // Keep a long directory name from widening the popup beyond a narrow monitor.
    if (label.size() > 32) {
        size_t cut = 18, start = label.size() - 12;
        if (IS_HIGH_SURROGATE(label[cut - 1])) --cut;
        if (IS_LOW_SURROGATE(label[start])) ++start;
        label.replace(cut, start - cut, L"…");
    }
    return label;
}
} // namespace

bool record_save_folder(RecentSaveFolders& recent, const Path& folder) {
    auto path = normalized(folder);
    if (path.empty() || path.native().size() > 32767 || path == recent.front()) return false;
    auto pos = std::ranges::find_if(recent, [&](const Path& entry) { return same(path, entry); });
    if (pos == recent.end()) --pos;
    std::move_backward(recent.begin(), pos, pos + 1);
    recent.front() = std::move(path);
    return true;
}

std::vector<SaveFolder> save_folder_options(const Path& preferred, const RecentSaveFolders& recent, bool chinese) {
    std::vector<SaveFolder> folders;
    const auto add = [&](const Path& path, std::wstring label, SaveSymbol symbol) {
        if (!available(path) || std::ranges::any_of(folders, [&](const SaveFolder& entry) {
                return same(entry.path, path);
            })) return false;
        folders.push_back({path, std::move(label), symbol});
        return true;
    };
    // The preferred directory may be created by the first successful save.
    if (const auto path = normalized(preferred); !path.empty())
        folders.push_back({path, (chinese ? L"默认 · " : L"Default · ") + name(path), SaveSymbol::Preferred});
    const auto known = [&](REFKNOWNFOLDERID id, const wchar_t* zh, const wchar_t* en, SaveSymbol symbol) {
        PWSTR value{};
        if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &value))) {
            const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> owner(value, CoTaskMemFree);
            add(normalized(value), chinese ? zh : en, symbol);
        }
    };
    known(FOLDERID_Desktop, L"桌面", L"Desktop", SaveSymbol::Desktop);
    known(FOLDERID_Downloads, L"下载", L"Downloads", SaveSymbol::Downloads);
    known(FOLDERID_Pictures, L"图片", L"Pictures", SaveSymbol::Pictures);
    known(FOLDERID_Documents, L"文档", L"Documents", SaveSymbol::Documents);
    int extras = 0;
    for (const auto& entry : recent) {
        const auto path = normalized(entry);
        if (add(path, name(path), SaveSymbol::Folder) && ++extras == 3) break;
    }
    return folders;
}

Path save_dialog_folder(const Path& preferred, const RecentSaveFolders& recent) {
    const auto it = std::ranges::find_if(recent, available);
    return it == recent.end() ? preferred : *it;
}
} // namespace wsnip::win
