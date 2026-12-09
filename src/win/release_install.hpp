#pragma once

#include "win/release_check.hpp"

#include <filesystem>
#include <memory>

namespace wsnip::win {

class StagedUpdate {
public:
    StagedUpdate(std::filesystem::path installed, std::filesystem::path directory, ReleaseAsset asset);
    ~StagedUpdate();
    StagedUpdate(const StagedUpdate&) = delete;
    StagedUpdate& operator=(const StagedUpdate&) = delete;

    const std::filesystem::path& payload() const { return payload_; }
    bool replace_and_restart();

private:
    std::filesystem::path installed_, directory_, payload_, backup_;
    ReleaseAsset asset_;
    bool keep_directory_{};
};

enum class UpdateInstallStatus { Unavailable, UseReleasePage, DownloadFailed, InvalidPackage, Ready, ReplaceFailed };
struct UpdatePreparation {
    UpdateInstallStatus status{UpdateInstallStatus::Unavailable};
    std::unique_ptr<StagedUpdate> staged;
};

UpdatePreparation prepare_release_update(const StableRelease& release, std::stop_token stop);
// Called before single-instance routing. True means normal application startup may continue.
std::optional<bool> finish_release_restart(std::wstring_view command_line);

} // namespace wsnip::win
