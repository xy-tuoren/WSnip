#include "win/release_install.hpp"

#include "win/worker_process.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <objbase.h>
#include <softpub.h>
#include <wintrust.h>
#include <cstring>
#include <vector>

namespace wsnip::win {
namespace {
constexpr auto staging_prefix = L".wsnip-update-";
constexpr auto backup_name = L"previous.exe";
constexpr std::wstring_view restart_flag = L"--release-restart ";
using Handle = std::unique_ptr<void, decltype([](HANDLE handle) { CloseHandle(handle); })>;
using Certificate = std::unique_ptr<const CERT_CONTEXT, decltype([](PCCERT_CONTEXT cert) { CertFreeCertificateContext(cert); })>;

Handle open_file(const std::filesystem::path& path, DWORD access, DWORD sharing, DWORD creation,
                 SECURITY_ATTRIBUTES* security = nullptr) {
    const auto handle = CreateFileW(path.c_str(), access, sharing, security, creation, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return {};
    Handle file(handle);
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.get(), &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return {};
    return file;
}

Certificate trusted_signer(const std::filesystem::path& path, HANDLE handle) {
    WINTRUST_FILE_INFO file{};
    file.cbStruct = sizeof(file);
    file.pcwszFilePath = path.c_str();
    file.hFile = handle;
    WINTRUST_DATA trust{};
    trust.cbStruct = sizeof(trust);
    trust.dwUIChoice = WTD_UI_NONE;
    trust.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
    trust.dwProvFlags = WTD_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT;
    trust.dwUnionChoice = WTD_CHOICE_FILE;
    trust.pFile = &file;
    trust.dwStateAction = WTD_STATEACTION_VERIFY;
    GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const auto verified = WinVerifyTrust(nullptr, &policy, &trust);
    Certificate result;
    if (verified == ERROR_SUCCESS) {
        const auto data = WTHelperProvDataFromStateData(trust.hWVTStateData);
        const auto signer = data ? WTHelperGetProvSignerFromChain(data, 0, FALSE, 0) : nullptr;
        const auto cert = signer ? WTHelperGetProvCertFromChain(signer, 0) : nullptr;
        if (cert && cert->pCert) result.reset(CertDuplicateCertificateContext(cert->pCert));
    }
    trust.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &policy, &trust);
    return result;
}

bool check_digest(std::string_view bytes, const ReleaseAsset& asset) {
    if (bytes.size() != asset.bytes || bytes.empty() || bytes.size() > release_asset_limit) return false;
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return false;
    const auto input = reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data()));
    ReleaseDigest digest{};
    const auto hashed = BCryptHash(algorithm, nullptr, 0, input, static_cast<ULONG>(bytes.size()), digest.data(),
                                   static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return hashed == 0 && asset.sha256 == digest;
}

bool check_installed_digest(HANDLE file, const ReleaseAsset& asset) {
    LARGE_INTEGER size{};
    if (!file || !GetFileSizeEx(file, &size) || size.QuadPart != static_cast<LONGLONG>(asset.bytes)) return false;
    std::string bytes(asset.bytes, '\0');
    DWORD read{};
    return ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) &&
           read == bytes.size() && check_digest(bytes, asset);
}

bool matches_architecture(std::string_view bytes) {
    const auto read = [&]<class T>(size_t offset, T& value) {
        if (offset > bytes.size() || sizeof(value) > bytes.size() - offset) return false;
        std::memcpy(&value, bytes.data() + offset, sizeof(value));
        return true;
    };
    IMAGE_DOS_HEADER dos{};
    if (!read(0, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < static_cast<LONG>(sizeof(dos))) return false;
    const auto offset = static_cast<size_t>(dos.e_lfanew);
    DWORD signature{};
    IMAGE_FILE_HEADER header{};
    WORD magic{};
    constexpr WORD machine =
#if defined(_M_ARM64) || defined(__aarch64__)
        IMAGE_FILE_MACHINE_ARM64;
#else
        IMAGE_FILE_MACHINE_AMD64;
#endif
    return read(offset, signature) && signature == IMAGE_NT_SIGNATURE && read(offset + sizeof(signature), header) &&
        header.Machine == machine && (header.Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE) &&
        !(header.Characteristics & IMAGE_FILE_DLL) && header.SizeOfOptionalHeader >= sizeof(IMAGE_OPTIONAL_HEADER64) &&
        read(offset + sizeof(signature) + sizeof(header), magic) && magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC;
}

bool matches_version(const std::filesystem::path& path, const ReleaseVersion& version) {
    const DWORD length = GetFileVersionInfoSizeW(path.c_str(), nullptr);
    if (!length || length > 64 * 1024) return false;
    std::vector<std::byte> info(length);
    if (!GetFileVersionInfoW(path.c_str(), 0, length, info.data())) return false;
    void* raw{};
    UINT bytes{};
    if (!VerQueryValueW(info.data(), L"\\", &raw, &bytes) || bytes < sizeof(VS_FIXEDFILEINFO)) return false;
    const auto& version_info = *static_cast<const VS_FIXEDFILEINFO*>(raw);
    const auto high = static_cast<DWORD>(MAKELONG(version[1], version[0]));
    const auto low = static_cast<DWORD>(MAKELONG(0, version[2]));
    if (version_info.dwSignature != 0xfeef04bd || version_info.dwFileType != VFT_APP ||
        version_info.dwFileVersionMS != high || version_info.dwFileVersionLS != low ||
        version_info.dwProductVersionMS != high || version_info.dwProductVersionLS != low) return false;
    constexpr std::wstring_view original = L"WSnip.exe";
    return VerQueryValueW(info.data(), L"\\StringFileInfo\\040904b0\\OriginalFilename", &raw, &bytes) &&
           bytes == original.size() + 1 && std::wstring_view(static_cast<const wchar_t*>(raw), bytes - 1) == original;
}

std::filesystem::path create_staging_directory(const std::filesystem::path& app) {
    GUID guid{};
    wchar_t name[39]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, name, static_cast<int>(std::size(name)))) return {};
    auto folder = app.parent_path() / (std::wstring(staging_prefix) + name);
    return CreateDirectoryW(folder.c_str(), nullptr) ? folder : std::filesystem::path{};
}

bool start_successor(const std::filesystem::path& installed, HANDLE backup) {
    Handle parent(OpenProcess(SYNCHRONIZE, TRUE, GetCurrentProcessId()));
    if (!parent || !backup) return false;
    SIZE_T bytes{};
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    if (!bytes) return false;
    std::vector<std::byte> attributes(bytes);
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes)) return false;
    struct AttributeList {
        LPPROC_THREAD_ATTRIBUTE_LIST value;
        ~AttributeList() { DeleteProcThreadAttributeList(value); }
    } list{startup.lpAttributeList};
    HANDLE inherited[]{parent.get(), backup};
    if (!UpdateProcThreadAttribute(list.value, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited), nullptr, nullptr)) return false;
    auto command = L"\"" + installed.wstring() + L"\" " + std::wstring(restart_flag) +
        std::to_wstring(reinterpret_cast<uintptr_t>(parent.get())) + L" " + std::to_wstring(reinterpret_cast<uintptr_t>(backup));
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(installed.c_str(), command.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT,
                        nullptr, nullptr, &startup.StartupInfo, &child)) return false;
    CloseHandle(child.hThread);
    CloseHandle(child.hProcess);
    return true;
}

std::filesystem::path file_path(HANDLE file) {
    std::wstring value(32768, L'\0');
    const auto length = GetFinalPathNameByHandleW(file, value.data(), static_cast<DWORD>(value.size()), FILE_NAME_NORMALIZED);
    if (!length || length >= value.size()) return {};
    value.resize(length);
    return value;
}
} // namespace

StagedUpdate::StagedUpdate(std::filesystem::path installed, std::filesystem::path directory, ReleaseAsset asset)
    : installed_(std::move(installed)), directory_(std::move(directory)), payload_(directory_ / L"download.exe"),
      backup_(directory_ / backup_name), asset_(std::move(asset)) {}

StagedUpdate::~StagedUpdate() {
    if (keep_directory_) return;
    DeleteFileW(payload_.c_str());
    RemoveDirectoryW(directory_.c_str());
}

bool StagedUpdate::replace_and_restart() {
    // On a partial ReplaceFile failure Windows can move the original to the backup path.
    // Preserve it until the replacement has a live successor or the old file is restored.
    keep_directory_ = true;
    const auto restore = [&] {
        if (GetFileAttributesW(backup_.c_str()) == INVALID_FILE_ATTRIBUTES) {
            keep_directory_ = GetLastError() != ERROR_FILE_NOT_FOUND;
            return;
        }
        if (MoveFileExW(backup_.c_str(), installed_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            keep_directory_ = false;
    };
    if (!ReplaceFileW(installed_.c_str(), payload_.c_str(), backup_.c_str(), 0, nullptr, nullptr)) {
        restore();
        return false;
    }
    try {
        SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
        auto previous = open_file(backup_, DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  OPEN_EXISTING, &inherit);
        // Keep the installed image read-locked through CreateProcess, and check the
        // complete downloaded bytes again after the swap.
        auto installed = open_file(installed_, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
        if (previous && check_installed_digest(installed.get(), asset_) && start_successor(installed_, previous.get())) return true;
    } catch (...) {}
    restore();
    return false;
}

UpdatePreparation prepare_release_update(const StableRelease& release, std::stop_token stop) {
    if (!release.asset || stop.stop_requested()) return {};
    const auto installed = std::filesystem::path(current_executable());
    Certificate current;
    {
        auto file = open_file(installed, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, OPEN_EXISTING);
        if (file) current = trusted_signer(installed, file.get());
    }
    if (stop.stop_requested()) return {};
    if (!current) return {UpdateInstallStatus::UseReleasePage, {}};
    auto folder = create_staging_directory(installed);
    if (folder.empty()) return {UpdateInstallStatus::UseReleasePage, {}};
    auto update = std::make_unique<StagedUpdate>(installed, folder, *release.asset);

    const auto& asset = *release.asset;
    constexpr auto headers = L"Accept: application/octet-stream\r\n";
    auto reply = get_service(parse_service_url(asset.url), headers, asset.bytes, stop);
    if (reply.result.status == ServiceStatus::HttpError && (reply.result.http_status == 302 || reply.result.http_status == 307)) {
        const auto destination = release_download_redirect(reply.location);
        if (destination.host.empty()) return {UpdateInstallStatus::DownloadFailed, {}};
        reply = get_service(destination, headers, asset.bytes, stop);
    }
    if (stop.stop_requested()) return {};
    if (reply.result.status != ServiceStatus::Complete || reply.result.http_status != 200)
        return {UpdateInstallStatus::DownloadFailed, {}};
    if (!check_digest(reply.body, asset) || !matches_architecture(reply.body)) return {UpdateInstallStatus::InvalidPackage, {}};
    const auto path = update->payload();
    {
        const auto file = open_file(path, GENERIC_WRITE, 0, CREATE_NEW);
        DWORD written{};
        if (!file || !WriteFile(file.get(), reply.body.data(), static_cast<DWORD>(reply.body.size()), &written, nullptr) ||
            written != reply.body.size() || !FlushFileBuffers(file.get())) return {UpdateInstallStatus::UseReleasePage, {}};
    }
    if (stop.stop_requested()) return {};
    const auto file = open_file(path, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
    if (!file || !matches_version(path, release.version)) return {UpdateInstallStatus::InvalidPackage, {}};
    const auto next = trusted_signer(path, file.get());
    if (stop.stop_requested()) return {};
    if (!next || !CertComparePublicKeyInfo(X509_ASN_ENCODING, &current->pCertInfo->SubjectPublicKeyInfo,
                                          &next->pCertInfo->SubjectPublicKeyInfo)) return {UpdateInstallStatus::InvalidPackage, {}};
    return {UpdateInstallStatus::Ready, std::move(update)};
}

std::optional<bool> finish_release_restart(std::wstring_view command_line) {
    if (!command_line.starts_with(restart_flag)) return {};
    const auto arguments = command_line.substr(restart_flag.size());
    const auto separator = arguments.find(L' ');
    if (separator == arguments.npos) return false;
    Handle parent(reinterpret_cast<HANDLE>(read_inherited_handle(arguments.substr(0, separator))));
    Handle backup(reinterpret_cast<HANDLE>(read_inherited_handle(arguments.substr(separator + 1))));
    if (!parent || !backup || WaitForSingleObject(parent.get(), 30'000) != WAIT_OBJECT_0) return false;
    const auto old_path = file_path(backup.get());
    const auto folder = old_path.parent_path();
    const auto running = open_file(current_executable(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ, OPEN_EXISTING);
    const auto installed = running ? file_path(running.get()) : std::filesystem::path{};
    if (!installed.empty() && installed.parent_path() == folder.parent_path() && old_path.filename() == backup_name &&
        folder.filename().native().starts_with(staging_prefix)) {
        FILE_DISPOSITION_INFO disposition{TRUE};
        if (SetFileInformationByHandle(backup.get(), FileDispositionInfo, &disposition, sizeof(disposition))) {
            backup.reset();
            RemoveDirectoryW(folder.c_str());
        }
    }
    return true;
}

} // namespace wsnip::win
