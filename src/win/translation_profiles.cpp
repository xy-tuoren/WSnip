#include "win/translation_profiles.hpp"
#include "win/translation_credentials.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <thread>

namespace wsnip::win {
namespace {
constexpr auto path = L"Software\\WSnip";
constexpr auto value_name = L"TranslationProfiles";
constexpr DWORD version = 6;
constexpr DWORD max_bytes = 128 * 1024;

class Reader {
public:
    explicit Reader(std::span<const BYTE> data) : data_(data) {}

    template<class T> bool read(T& value) { return copy(&value, sizeof(value)); }

    bool read(std::wstring& text, size_t limit) {
        DWORD length{};
        if (!read(length) || length > limit || length * sizeof(wchar_t) > data_.size()) return false;
        text.resize(length);
        return copy(text.data(), length * sizeof(wchar_t)) && text.find(L'\0') == text.npos;
    }

    bool empty() const { return data_.empty(); }

private:
    bool copy(void* target, size_t length) {
        if (length > data_.size()) return false;
        if (length) std::memcpy(target, data_.data(), length);
        data_ = data_.subspan(length);
        return true;
    }
    std::span<const BYTE> data_;
};

void append(std::vector<BYTE>& data, const void* value, size_t bytes) {
    const auto* begin = static_cast<const BYTE*>(value);
    data.insert(data.end(), begin, begin + bytes);
}

void append(std::vector<BYTE>& data, DWORD value) { append(data, &value, sizeof(value)); }

void append(std::vector<BYTE>& data, std::wstring_view text) {
    append(data, static_cast<DWORD>(text.size()));
    append(data, text.data(), text.size() * sizeof(wchar_t));
}

bool valid_entry(const NamedTranslationProfile& entry) {
    const auto& profile = entry.connection;
    return entry.name.size() <= translation_name_limit && profile.endpoint.size() <= translation_endpoint_limit &&
        profile.model.size() <= translation_model_limit && profile.region.size() <= translation_region_limit &&
        profile.app_id.size() <= translation_app_id_limit &&
        profile.webhook_body.size() <= webhook_body_limit && profile.webhook_path.size() <= webhook_path_limit &&
        profile.keyless_check.size() <= 64 && profile.protocol < TranslationProtocol::Count &&
        entry.name.find_first_of(L"\r\n") == entry.name.npos &&
        (entry.name.empty() || entry.name.find_first_not_of(L" \t") != entry.name.npos) &&
        (!profile.enabled || valid_translation_profile(profile));
}
} // namespace

std::optional<TranslationProfiles> load_translation_profiles() {
    DWORD bytes{};
    const auto read = RegGetValueW(HKEY_CURRENT_USER, path, value_name, RRF_RT_REG_BINARY, nullptr, nullptr, &bytes);
    if (read == ERROR_FILE_NOT_FOUND || read == ERROR_PATH_NOT_FOUND) return std::nullopt;
    if (read != ERROR_SUCCESS || !bytes || bytes > max_bytes) return TranslationProfiles{};
    std::vector<BYTE> data(bytes);
    if (RegGetValueW(HKEY_CURRENT_USER, path, value_name, RRF_RT_REG_BINARY, nullptr, data.data(), &bytes) != ERROR_SUCCESS)
        return TranslationProfiles{};

    Reader input{std::span(data).first(bytes)};
    DWORD format{}, count{}, primary{};
    if (!input.read(format) || format < 1 || format > version || !input.read(count) || count == 0 || count > translation_service_limit ||
        !input.read(primary) || primary >= count) return TranslationProfiles{};
    TranslationProfiles profiles;
    profiles.entries.clear();
    profiles.entries.reserve(count);
    profiles.primary = primary;
    if (format >= 5) {
        DWORD has_backup{};
        if (!input.read(has_backup) || has_backup > 1) return TranslationProfiles{};
        if (has_backup && !input.read(profiles.backup.emplace())) return TranslationProfiles{};
    }
    for (DWORD i = 0; i < count; ++i) {
        NamedTranslationProfile entry;
        auto& profile = entry.connection;
        DWORD enabled{}, protocol{};
        if (!input.read(enabled) || enabled > 1 || !input.read(protocol) || protocol >= static_cast<DWORD>(TranslationProtocol::Count) ||
            !input.read(profile.credential_scope) || !input.read(entry.name, translation_name_limit) ||
            !input.read(profile.endpoint, translation_endpoint_limit) || !input.read(profile.model, translation_model_limit) ||
            (format >= 2 && !input.read(profile.region, translation_region_limit)) ||
            (format >= 3 && !input.read(profile.app_id, translation_app_id_limit)) ||
            (format >= 4 && (!input.read(profile.webhook_body, webhook_body_limit) || !input.read(profile.webhook_path, webhook_path_limit))) ||
            (format >= 6 && !input.read(profile.keyless_check, 64)))
            return TranslationProfiles{};
        if (std::ranges::any_of(profiles.entries, [&](const auto& saved) {
                return IsEqualGUID(saved.connection.credential_scope, profile.credential_scope);
            })) return TranslationProfiles{};
        profile.enabled = enabled != 0;
        profile.protocol = static_cast<TranslationProtocol>(protocol);
        if (!valid_entry(entry)) return TranslationProfiles{};
        profiles.entries.push_back(std::move(entry));
    }
    if (!input.empty()) return TranslationProfiles{};
    if (profiles.backup && (IsEqualGUID(profiles.default_service().connection.credential_scope, *profiles.backup) ||
        std::ranges::none_of(profiles.entries, [&](const auto& entry) {
            return IsEqualGUID(entry.connection.credential_scope, *profiles.backup);
        }))) profiles.backup.reset();
    return profiles;
}

bool save_translation_profiles(const TranslationProfiles& profiles) {
    if (profiles.entries.empty() || profiles.entries.size() > translation_service_limit || profiles.primary >= profiles.entries.size())
        return false;
    std::vector<BYTE> data;
    // Keep profiles without keyless approvals readable by older builds.
    const DWORD format = std::ranges::any_of(profiles.entries, [](const auto& entry) {
        return !entry.connection.keyless_check.empty();
    }) ? version : 5;
    append(data, format);
    append(data, static_cast<DWORD>(profiles.entries.size()));
    append(data, static_cast<DWORD>(profiles.primary));
    append(data, profiles.backup ? DWORD{1} : DWORD{0});
    if (profiles.backup) append(data, &*profiles.backup, sizeof(GUID));
    for (const auto& entry : profiles.entries) {
        if (!valid_entry(entry)) return false;
        const auto& profile = entry.connection;
        append(data, profile.enabled ? DWORD{1} : DWORD{0});
        append(data, static_cast<DWORD>(profile.protocol));
        append(data, &profile.credential_scope, sizeof(profile.credential_scope));
        append(data, entry.name);
        append(data, profile.endpoint);
        append(data, profile.model);
        append(data, profile.region);
        append(data, profile.app_id);
        append(data, profile.webhook_body);
        append(data, profile.webhook_path);
        if (format >= 6) append(data, profile.keyless_check);
    }

    if (data.size() > max_bytes) return false;
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, path, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return false;
    const bool saved = RegSetValueExW(key, value_name, 0, REG_BINARY, data.data(), static_cast<DWORD>(data.size())) == ERROR_SUCCESS;
    RegCloseKey(key);
    return saved;
}

bool translation_profile_ready(const TranslationProfile& profile) {
    return profile.enabled && valid_translation_profile(profile) && model_access(profile) == ModelAccess::Ready;
}

const NamedTranslationProfile* TranslationProfiles::backup_for(const NamedTranslationProfile& service, TextTask task) const {
    if (!backup || IsEqualGUID(service.connection.credential_scope, *backup)) return nullptr;
    const auto match = std::ranges::find_if(entries, [&](const auto& entry) {
        return IsEqualGUID(entry.connection.credential_scope, *backup);
    });
    if (match == entries.end() || !supports_text_task(match->connection.protocol, task) ||
        !translation_profile_ready(match->connection)) return nullptr;
    return &*match;
}

RoutedTranslation translate_with_backup(const NamedTranslationProfile& primary, const NamedTranslationProfile* backup,
    std::stop_token stop, const std::function<TranslateResult(const TranslationProfile&)>& attempt,
    const std::function<void()>& reset) {
    const auto run = [&](const TranslationProfile& profile) {
        if (stop.stop_requested()) return TranslateResult{TranslateStatus::Canceled};
        TranslateResult result;
        try {
            result = attempt(profile);
        } catch (...) {}
        return stop.stop_requested() ? TranslateResult{TranslateStatus::Canceled} : result;
    };
    const auto first = run(primary.connection);
    if (!backup || first.status == TranslateStatus::Complete || first.status == TranslateStatus::Canceled ||
        first.status == TranslateStatus::Disabled ||
        (first.status == TranslateStatus::InvalidProfile && !valid_translation_profile(primary.connection))) return {first};
    reset();
    const auto second = run(backup->connection);
    if (second.status == TranslateStatus::Complete) return {second, true};
    reset();
    return {second.status == TranslateStatus::Canceled ? second : first};
}

void TranslationUpdateBatch::receive(TranslationRequestEvent event, bool chinese) {
    if (event.reset) {
        text.clear();
        reset = true;
    }
    if (event.result) result = event.result;
    if (event.completed_backup) {
        backup_name = event.completed_backup->display_name(chinese);
        backup_id = event.completed_backup->connection.credential_scope;
    }
    if (!event.text.empty()) text.append(event.text);
}

void run_translation_requests(std::span<const NamedTranslationProfile> services, std::wstring_view text,
    std::wstring_view from, std::wstring_view to, TextTask task, std::stop_token stop, const TranslationRequestUpdate& update,
    const NamedTranslationProfile* backup, std::wstring_view style, PolishTone tone) {
    const auto translate = [&](size_t index, const NamedTranslationProfile* alternate) {
        const auto routed = translate_with_backup(services[index], alternate, stop, [&](const auto& profile) {
            return translate_text(profile, text, from, translation_request_target(profile.protocol, to, style), stop,
                [&](std::wstring_view piece) { update(index, {.text = piece}); }, task, {}, tone);
        }, [&] { update(index, {.reset = true}); });
        update(index, {.result = routed.result, .completed_backup = routed.used_backup ? alternate : nullptr});
    };
    if (services.size() == 1) { translate(0, backup); return; }
    std::array<std::jthread, translation_service_limit> requests;
    for (size_t i = 0; i < std::min(services.size(), requests.size()); ++i) {
        try { requests[i] = std::jthread([&, i] { translate(i, nullptr); }); }
        catch (...) { update(i, {.result = TranslateResult{}}); }
    }
}

std::optional<std::wstring> unready_default_service_reason(const TranslationProfiles& profiles, bool chinese, TextTask task) {
    if (profiles.entries.empty()) {
        return chinese ? L"请先在「模型与服务」中添加并启用默认翻译服务。"
                       : L"Add and enable a default translation service in Models and services.";
    }
    const auto& entry = profiles.default_service();
    const auto& profile = entry.connection;
    const std::wstring name = entry.display_name(chinese);
    if (!profile.enabled) {
        return chinese ? (L"默认服务「" + name + L"」未启用，请在「模型与服务」中开启。")
                       : (L"Default service \"" + name + L"\" is disabled. Enable it in Models and services.");
    }
    if (!supports_text_task(profile.protocol, task)) {
        return chinese ? (L"默认服务「" + name + L"」仅支持翻译，当前任务请选择模型服务。")
                       : (L"Default service \"" + name + L"\" only translates. Choose a model service for this task.");
    }
    if (!valid_translation_profile(profile)) {
        if (translation_uses_model(profile.protocol) && profile.model.empty()) {
            return chinese ? (L"默认服务「" + name + L"」缺少模型名称，请检查服务设置。")
                           : (L"Default service \"" + name + L"\" is missing a model name. Check Models and services.");
        }
        if (translation_uses_app_id(profile.protocol) && profile.app_id.empty()) {
            return chinese ? (L"默认服务「" + name + L"」缺少应用 ID，请检查服务设置。")
                           : (L"Default service \"" + name + L"\" is missing an App ID. Check Models and services.");
        }
        return chinese ? (L"默认服务「" + name + L"」配置不完整（请核对接口地址或参数）。")
                       : (L"Default service \"" + name + L"\" is incomplete. Check its endpoint and settings.");
    }
    switch (model_access(profile)) {
    case ModelAccess::NeedsTest:
        return chinese ? L"默认接口尚未验证，请在「模型与服务」中点击“测试并启用”。"
                       : L"Choose Test and enable in Models and services to verify the default API.";
    case ModelAccess::RequiresKey:
        return chinese ? L"默认服务需要 API 密钥，请在「模型与服务」中填写。"
                       : L"Add an API key for the default service in Models and services.";
    case ModelAccess::CredentialsUnavailable:
        return chinese ? L"无法读取默认服务的凭据，请检查凭据管理器。"
                       : L"Couldn't read the default service credentials. Check Credential Manager.";
    case ModelAccess::Ready: break;
    }
    return std::nullopt;
}

} // namespace wsnip::win
