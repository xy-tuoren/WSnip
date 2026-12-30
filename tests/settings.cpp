#include "language_picker_fixture.hpp"

#include "core/llm_presets.hpp"
#include "win/ocr_worker.hpp"
#include "win/ocr_service.hpp"
#include "win/settings.hpp"
#include "win/settings_control_ids.hpp"
#include "win/translation_model_cache.hpp"

#include <commctrl.h>
#include <oleacc.h>

#include <cstdio>

using namespace wsnip;
using namespace wsnip::tests;
using namespace wsnip::win;

void settings_presentation(bool chinese);
void hosted_settings_views();
void settings_header_tests(bool chinese);
void tray_glyph_tests();

namespace {
struct IsolatedPreferences {
    std::wstring path = L"Software\\WSnip-TranslationSettingsTest-" + std::to_wstring(GetCurrentProcessId());
    HKEY key{};
    ~IsolatedPreferences() {
        RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
        if (key) RegCloseKey(key);
        RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
    }
    void open() {
        check(RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, &key, nullptr) == ERROR_SUCCESS &&
              RegOverridePredefKey(HKEY_CURRENT_USER, key) == ERROR_SUCCESS, "Isolate the settings registry");
    }
};

std::wstring caption(HWND hwnd) {
    std::wstring value(static_cast<size_t>(GetWindowTextLengthW(hwnd)) + 1, L'\0');
    value.resize(GetWindowTextW(hwnd, value.data(), static_cast<int>(value.size())));
    return value;
}

std::wstring accessible_name(HWND hwnd) {
    ComPtr<IAccessible> accessible;
    if (FAILED(AccessibleObjectFromWindow(hwnd, static_cast<DWORD>(OBJID_CLIENT), IID_IAccessible,
              reinterpret_cast<void**>(accessible.GetAddressOf())))) return {};
    VARIANT self{};
    self.vt = VT_I4;
    self.lVal = CHILDID_SELF;
    BSTR label{};
    accessible->get_accName(self, &label);
    std::wstring name = label ? label : L"";
    SysFreeString(label);
    return name;
}

bool until(auto condition, HWND dialog = nullptr, Settings* settings = nullptr) {
    const auto deadline = GetTickCount64() + 4500;
    do {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (settings ? settings->route(message) : (dialog && IsDialogMessageW(dialog, &message))) continue;
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (condition()) return true;
        Sleep(5);
    } while (GetTickCount64() < deadline);
    return false;
}

void click(HWND window, int id) {
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), reinterpret_cast<LPARAM>(GetDlgItem(window, id)));
}

void choose_service(HWND window, size_t index) {
    const auto combo = GetDlgItem(window, TranslationServiceId);
    check(SendMessageW(combo, CB_SETCURSEL, index, 0) == static_cast<LRESULT>(index), "Choose the service");
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(TranslationServiceId, CBN_SELCHANGE), reinterpret_cast<LPARAM>(combo));
}

void press(WORD key) {
    INPUT events[2]{};
    events[0].type = events[1].type = INPUT_KEYBOARD;
    events[0].ki.wVk = events[1].ki.wVk = key;
    events[1].ki.dwFlags = KEYEVENTF_KEYUP;
    check(SendInput(2, events, sizeof(INPUT)) == 2, "Send native keyboard input");
}

bool sample_request(std::string_view request) {
    return request.starts_with("POST /v1/chat/completions HTTP/") &&
        request.find("\r\nAuthorization: Bearer draft-key\r\n") != request.npos &&
        request.find(R"("model":"draft-model")") != request.npos &&
        request.find("Simplified Chinese") != request.npos && request.find("source language is English") != request.npos &&
        request.find(R"({"role":"user","content":"Screenshot translation is ready."})") != request.npos;
}

void reply_sample(SOCKET client) {
    write_all(client, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n");
    write_all(client, R"({"choices":[{"message":{"content":"\u622a\u56fe\u7ffb\u8bd1\u5df2\u5c31\u7eea & OK"}}]})");
}

void use_draft(HWND window) {
    SetDlgItemTextW(window, TranslationModel, L"draft-model");
    SetDlgItemTextW(window, TranslationKey, L"draft-key");
}

struct ScopedCredential {
    TranslationProfile profile;
    explicit ScopedCredential(const std::wstring& origin)
        : ScopedCredential(TranslationProfile{false, origin + L"/v1/chat/completions", L"saved-model"}) {}
    explicit ScopedCredential(TranslationProfile connection) : profile(std::move(connection)) {
        check(SUCCEEDED(CoCreateGuid(&profile.credential_scope)), "Generate an isolated credential scope");
        check(save_translation_key(profile, L"saved-key"), "Store an isolated test credential");
    }
    ~ScopedCredential() { clear_translation_key(profile); }
    bool key_is(std::wstring_view expected) const {
        TranslationSecret key;
        load_translation_key(profile, key);
        return key.value == expected;
    }
};

void wait_for_service(HWND window) {
    choose_service(window, 1);
    check(until([&] { return caption(GetDlgItem(window, TranslationName)) == L"Fixture"; }), "Show the selected service form");
}

void service_editor_feedback(bool chinese) {
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    prefs.translation_profiles.entries.front().name = L"Fixture";
    const HotkeyRegistrations registered{};
    Settings settings(nullptr, prefs, registered, [](Preferences) { return PreferenceChange{}; }, [] {});
    check(settings.open(3), "Open a model editor with one saved service");
    const auto window = settings.window();
    const auto field = [window](int id) { return GetDlgItem(window, id); };
    const auto saved_status = caption(field(TranslationServiceSubtitle));
    SetDlgItemTextW(window, TranslationName, L"Changed");
    check(caption(field(TranslationServiceHeading)) == L"Changed" && prefs.translation_profiles.entries.front().name == L"Fixture" &&
          caption(field(TranslationServiceSubtitle)).starts_with(prefs.label(L"未保存", L"Unsaved")),
          "Preview the current draft title without changing the saved service");
    SetDlgItemTextW(window, TranslationName, L"Fixture");
    check(caption(field(TranslationServiceSubtitle)) == saved_status, "Restore the original status after a reverted edit");
    RECT frame{}, client{};
    GetWindowRect(window, &frame);
    GetClientRect(window, &client);
    const auto dpi = static_cast<int>(GetDpiForWindow(window));
    const auto u = [dpi](int n) { return MulDiv(n, dpi, 96); };
    check(SetWindowPos(window, nullptr, 0, 0, frame.right - frame.left - client.right + u(600), frame.bottom - frame.top,
                       SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) != FALSE, "Use the narrowest side-by-side service editor");
    const auto fits = [&](int id, int font_id, int padding) {
        const auto value = caption(field(id));
        const auto dc = GetDC(field(id));
        check(dc != nullptr, "Measure the service label");
        const auto font = reinterpret_cast<HFONT>(SendMessageW(field(font_id), WM_GETFONT, 0, 0));
        const auto old = SelectObject(dc, font);
        SIZE size{};
        const auto ok = GetTextExtentPoint32W(dc, value.c_str(), static_cast<int>(value.size()), &size);
        if (old) SelectObject(dc, old);
        ReleaseDC(field(id), dc);
        RECT area{};
        return !value.empty() && ok && GetClientRect(field(id), &area) && size.cx + padding <= area.right;
    };
    check(fits(ServiceTemplateFirst, TranslationServiceHeading, u(19) + u(24)), "Fit the offline shortcut between its icons");
    check(fits(ModelAdvanced, TranslationPrivacy, u(19) + u(4)), "Fit the collapsed disclosure beside the credential action");
    click(window, AddTranslationService);
    const auto name = field(TranslationName);
    check(name && IsWindowVisible(name), "Start a named model draft");
    SetWindowTextW(name, L" fixture ");
    for (const int action : {SaveTranslation, TestTranslation}) {
        click(window, ModelAdvanced);
        check(!IsWindowVisible(name), "Collapse the duplicate service name");
        click(window, action);
        check(IsWindowVisible(name) && GetFocus() == name && caption(name) == L" fixture " &&
              prefs.translation_profiles.entries.size() == 1, "Reveal an invalid name without dropping the service draft");
    }

    const auto preset = field(LlmPresetMenu), console = field(OpenProviderConsole);
    SetWindowTextW(name, L"New alias");
    check(caption(field(TranslationServiceHeading)) == L"New alias", "Use the edited name in the new service heading");
    const auto endpoint = field(TranslationEndpoint);
    const auto right = [](HWND control) { RECT r{}; GetWindowRect(control, &r); return r.right; };
    const auto full_right = right(endpoint);
    for (const auto& service : llm_presets()) {
        SetWindowTextW(endpoint, service.endpoint);
        const bool has_console = service.console_url && *service.console_url;
        check(fits(LlmPresetMenu, TranslationServiceHeading, u(30) + u(24)), "Fit the provider title between its icons");
        check(!!IsWindowVisible(console) == has_console && !!IsWindowEnabled(console) == has_console &&
              (has_console ? right(preset) < full_right : right(preset) == full_right),
              "Reserve key-console space only for providers with a console");
        if (*service.endpoint)
            check(caption(preset) == service.short_name(chinese) &&
                  accessible_name(preset) == prefs.label(service.name_zh, service.name_en),
                  "Expose the full provider name for a compact preset");
    }
    SetWindowTextW(endpoint, L"https://relay.example/api.openai.com/v1");
    check(!IsWindowVisible(console) && right(preset) == full_right &&
          accessible_name(preset) == caption(preset), "Remove stale provider actions and names when returning to a relay");
    check(prefs.translation_profiles.entries.size() == 1 && !IsWindowEnabled(field(DefaultTranslationService)),
          "Editing a preset must never activate the draft");
}

void pending_model_service(bool chinese) {
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    TranslationProfile draft{false, L"https://relay.example:11434/api.openai.com/v1", L"sample"};
    check(SUCCEEDED(CoCreateGuid(&draft.credential_scope)), "Isolate the draft service identity");
    prefs.translation_profiles.entries.push_back({L"Fixture", draft});
    check(save_translation_profiles(prefs.translation_profiles), "Store a disabled custom service");
    const HotkeyRegistrations registered{};
    Settings settings(nullptr, prefs, registered, [](Preferences) { return PreferenceChange{}; }, [] {});
    check(settings.open(3), "Open the service editor");
    const auto window = settings.window();
    wait_for_service(window);
    check(!IsWindowEnabled(GetDlgItem(window, ClearTranslationKey)), "A blank service has no saved key to clear");
    CheckDlgButton(window, TranslationEnabled, BST_CHECKED);
    click(window, SaveTranslation);
    const auto saved = load_translation_profiles();
    check(saved && !saved->entries.at(1).connection.enabled &&
          !prefs.translation_profiles.entries.at(1).connection.enabled,
          "Saving a blank key must not activate an untested public relay");
    check(caption(GetDlgItem(window, TranslationStatus)).find(prefs.label(L"测试并启用", L"Test and enable")) !=
          std::wstring::npos, "Offer the verification action instead of requesting a key from every relay");
    click(window, DefaultTranslationService);
    check(prefs.translation_profiles.primary == 0, "A pending profile cannot replace the current service");
    SetDlgItemTextW(window, TranslationEndpoint, L"https://api.openai.com/v1");
    CheckDlgButton(window, TranslationEnabled, BST_CHECKED);
    click(window, SaveTranslation);
    check(!prefs.translation_profiles.entries.at(1).connection.enabled &&
          caption(GetDlgItem(window, TranslationStatus)).find(prefs.label(L"密钥", L"key")) != std::wstring::npos,
          "Require credentials for the official provider");
    SetDlgItemTextW(window, TranslationEndpoint, L"http://127.0.0.1:11434/v1");
    CheckDlgButton(window, TranslationEnabled, BST_CHECKED);
    click(window, SaveTranslation);
    check(prefs.translation_profiles.entries.at(1).connection.enabled && prefs.translation_profiles.primary == 0,
          "An existing local model can be enabled without a network test");
}

void connection_status(bool chinese, bool desktop) {
    LoopbackHttp server({
        {[](SOCKET client) { write_all(client, "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"); }, sample_request},
        {reply_sample, sample_request},
        {reply_sample, sample_request},
    });
    ScopedCredential credentials(server.origin());
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    prefs.translation_profiles.entries.push_back({L"Fixture", credentials.profile});
    prefs.translation_profiles.backup = credentials.profile.credential_scope;
    check(save_translation_profiles(prefs.translation_profiles), "Store the original configuration");
    const HotkeyRegistrations registered{};
    Settings settings(nullptr, prefs, registered, [](Preferences) { return PreferenceChange{}; }, [] {});
    check(settings.open(3), "Open the native translation settings");
    const auto window = settings.window();
    wait_for_service(window);
    if (chinese) {
        RECT bounds{};
        GetWindowRect(window, &bounds);
        const auto dpi = static_cast<int>(GetDpiForWindow(window));
        check(dpi > 0, "Read the native settings DPI");
        bounds.right = bounds.left + MulDiv(bounds.right - bounds.left, 144, dpi);
        bounds.bottom = bounds.top + MulDiv(bounds.bottom - bounds.top, 144, dpi);
        SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(144, 144), reinterpret_cast<LPARAM>(&bounds));
    }
    const auto test = GetDlgItem(window, TestTranslation);
    check(accessible_name(test) == (chinese ? L"测试并启用" : L"Test and enable"), "Expose the localized test action");
    use_draft(window);
    const auto advanced = GetDlgItem(window, ModelAdvanced);
    const auto name = GetDlgItem(window, TranslationName);
    const auto headers = GetDlgItem(window, ModelHeaders);
    check(advanced && !(GetWindowLongPtrW(headers, GWL_STYLE) & WS_VISIBLE) && !accessible_name(advanced).empty(),
          "Collapse optional model details initially and name their disclosure");
    if (desktop) {
        SetForegroundWindow(window);
        SetFocus(advanced);
        press(VK_SPACE);
        check(until([&] { return IsWindowVisible(headers); }, window), "Expand model details with Space");
    } else click(window, ModelAdvanced);
    check((GetWindowLongPtrW(name, GWL_STYLE) & WS_VISIBLE) && (GetWindowLongPtrW(headers, GWL_STYLE) & WS_VISIBLE) &&
          GetNextDlgTabItem(window, name, FALSE) == headers &&
          GetNextDlgTabItem(window, headers, FALSE) == test, "Reach custom headers and connection test in tab order");
    if (desktop) {
        SetFocus(name);
        press(VK_TAB);
        check(until([&] { return GetFocus() == headers; }, window), "Tab reaches the model headers edit");
        press(VK_TAB);
        check(until([&] { return GetFocus() == test; }, window), "Tab reaches the test button");
        press(VK_SPACE);
    } else click(window, TestTranslation);
    check(until([&] { return caption(GetDlgItem(window, TranslationStatus)).find(L"HTTP 401") != std::wstring::npos; },
                desktop ? window : nullptr), "Surface the HTTP failure without using the backup");
    const auto after_failure = load_translation_profiles();
    check(server.request_count() == 1 && after_failure && after_failure->primary == 0 && after_failure->backup &&
          after_failure->entries[1].connection.model == L"saved-model" && !after_failure->entries[1].connection.enabled &&
          credentials.key_is(L"saved-key"), "The failed probe must leave the saved profile and credential intact");
    check(GetWindowTextLengthW(GetDlgItem(window, TranslationKey)) != 0, "Keep failed draft credentials available for correction");
    if (!chinese) {
        click(window, TestTranslation);
        prefs.translation_profiles.entries[0].name = L"Invalid\nservice name";
        check(until([&] { return caption(GetDlgItem(window, TranslationStatus)) == L"Couldn't save the translation services."; }),
              "Report a settings write rejected after the network test succeeds");
        check(credentials.key_is(L"saved-key") && prefs.translation_profiles.primary == 0,
              "Restore the previous credential if the tested configuration cannot be saved");
        prefs.translation_profiles.entries[0].name.clear();
    }
    click(window, TestTranslation);
    check(until([&] { return caption(GetDlgItem(window, TranslationStatus)).find(L"截图翻译已就绪 & OK") != std::wstring::npos; }),
          "Display the completed sample translation and latency");
    const auto stored = load_translation_profiles();
    check(server.request_count() == (chinese ? 2u : 3u) && stored && stored->primary == 1 && !stored->backup &&
          stored->entries[1].connection.enabled && stored->entries[1].connection.model == L"draft-model" &&
          credentials.key_is(L"draft-key"), "Save the tested form, promote the service and clear its backup slot");
    check(accessible_name(GetDlgItem(window, TestTranslation)) == (chinese ? L"测试连接" : L"Test connection") &&
          caption(GetDlgItem(window, TranslationStatus)).find(L" ms") != std::wstring::npos &&
          !GetWindowTextLengthW(GetDlgItem(window, TranslationKey)), "Refresh the default action, include latency and clear the key edit");
}

void model_headers() {
    const auto authenticated = [](std::string_view request) {
        return request.find("\r\nAuthorization: Bearer saved-key\r\n") != request.npos &&
               request.find("\r\nx-project: sample-tenant\r\n") != request.npos;
    };
    LoopbackHttp server({
        {[](SOCKET client) {
            write_all(client, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n");
            write_all(client, R"({"data":[{"id":"saved-model"}]})");
        }, [=](auto request) { return request.starts_with("GET /v1/models HTTP/") && authenticated(request); }},
        {reply_sample, [=](auto request) {
            return request.starts_with("POST /v1/chat/completions HTTP/") && authenticated(request) &&
                   request.find("Screenshot translation is ready.") != request.npos;
        }},
    });
    ScopedCredential credentials(server.origin());
    Preferences prefs;
    prefs.language = Language::English;
    prefs.translation_profiles.entries.push_back({L"Fixture", credentials.profile});
    const HotkeyRegistrations registered{};
    Settings settings(nullptr, prefs, registered, [](Preferences) { return PreferenceChange{}; }, [] {});
    check(settings.open(3), "Edit the model credentials");
    const auto window = settings.window();
    wait_for_service(window);
    const auto status = [&] { return caption(GetDlgItem(window, TranslationStatus)); };
    check((GetWindowLongPtrW(GetDlgItem(window, ModelHeaders), GWL_STYLE) & ES_PASSWORD) != 0, "Mask custom headers");
    const auto key_edit = GetDlgItem(window, TranslationKey);
    const auto reveal = GetDlgItem(window, RevealTranslationKey);
    const auto paste = GetDlgItem(window, PasteTranslationKey);
    check(reveal && paste && !IsWindowEnabled(reveal) && !GetWindowTextLengthW(key_edit) &&
          !accessible_name(reveal).empty() && !accessible_name(paste).empty() &&
          GetNextDlgTabItem(window, key_edit, FALSE) == paste, "Never expose a stored credential in the edit");
    SetWindowTextW(key_edit, L"test-only");
    const auto masked = [&] { return SendMessageW(key_edit, EM_GETPASSWORDCHAR, 0, 0) != 0; };
    const auto masked_title = accessible_name(reveal);
    check(masked() && IsWindowEnabled(reveal), "Mask a new draft until the explicit reveal action");
    click(window, RevealTranslationKey);
    check(!masked() && accessible_name(reveal) != masked_title, "Reveal only the typed draft and update the action");
    SendMessageW(window, WM_ACTIVATE, WA_INACTIVE, 0);
    check(masked() && caption(key_edit) == L"test-only" && credentials.key_is(L"saved-key"),
          "Mask the uncommitted draft on deactivation without touching stored credentials");
    SetDlgItemTextW(window, TranslationKey, std::wstring(translation_key_limit + 1, L'a').c_str());
    click(window, SaveTranslation);
    check(credentials.key_is(L"saved-key"), "Never save the truncated prefix of an oversized key");
    SetDlgItemTextW(window, TranslationKey, L"");
    click(window, ModelAdvanced);
    SetDlgItemTextW(window, ModelHeaders, LR"({"Host":"wrong.invalid"})");
    click(window, ModelAdvanced);
    check(!(GetWindowLongPtrW(GetDlgItem(window, ModelHeaders), GWL_STYLE) & WS_VISIBLE),
          "Collapse the edited model details without erasing the draft");
    click(window, TestTranslation);
    check((GetWindowLongPtrW(GetDlgItem(window, ModelHeaders), GWL_STYLE) & WS_VISIBLE) &&
          status().find(L"JSON") != std::wstring::npos && !server.request_count() && credentials.key_is(L"saved-key"),
          "Reject a forbidden header before sending or saving a sample");
    SetDlgItemTextW(window, ModelHeaders, LR"({"X-Project":"sample-tenant"})");
    RECT bounds{};
    GetWindowRect(window, &bounds);
    SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(144, 144), reinterpret_cast<LPARAM>(&bounds));
    check((GetWindowLongPtrW(GetDlgItem(window, ModelHeaders), GWL_STYLE) & WS_VISIBLE) &&
          GetWindowTextLengthW(GetDlgItem(window, ModelHeaders)) != 0, "Keep unsaved headers across DPI changes");
    click(window, FetchTranslationModels);
    check(until([&] { return server.request_count() == 1 && IsWindowEnabled(GetDlgItem(window, PickTranslationModel)); }),
          "Fetch the model list with saved key and draft headers");
    check(read_cached_translation_models(credentials.profile).empty(), "Keep unsaved account models out of the saved cache");
    click(window, TestTranslation);
    check(until([&] { return server.request_count() == 2 && prefs.translation_profiles.primary == 1; }),
          "Test and save the combined model credential");
    TranslationSecret active;
    check(!GetWindowTextLengthW(GetDlgItem(window, ModelHeaders)) && add_model_auth_headers(credentials.profile, {}, active) &&
          active.value.find(L"x-project: sample-tenant\r\n") != std::wstring::npos &&
          !read_cached_translation_models(credentials.profile).empty(), "Persist the tested credential and model list");
    const auto can_clear = [&] { return IsWindowEnabled(GetDlgItem(window, ClearTranslationKey)); };
    check(can_clear(), "Allow clearing the saved model credential");
    SetDlgItemTextW(window, TranslationEndpoint, (server.origin() + L"/unrelated").c_str());
    const bool protected_draft = !can_clear();
    click(window, ClearTranslationKey); // Even a queued command must check its target.
    check(!read_cached_translation_models(credentials.profile).empty() &&
          status().find(L"cleared") == std::wstring::npos && protected_draft,
          "An edited endpoint must not invalidate the saved cache or report a successful deletion");
    SetDlgItemTextW(window, TranslationEndpoint, credentials.profile.endpoint.c_str());
    check(can_clear() && IsWindowEnabled(GetDlgItem(window, PickTranslationModel)),
          "Restoring the saved endpoint restores its model list and clear action");
    SetDlgItemTextW(window, TranslationKey, L"new-key");
    check(!IsWindowEnabled(GetDlgItem(window, PickTranslationModel)), "Do not show the saved list to an edited account");
    click(window, SaveTranslation);
    TranslationSecret replaced;
    check(add_model_auth_headers(credentials.profile, {}, replaced) && replaced.value.find(L"new-key") != replaced.value.npos &&
          replaced.value.find(L"sample-tenant") != replaced.value.npos && read_cached_translation_models(credentials.profile).empty(),
          "Keep headers on a key-only edit and expire the previous account's model list");
    SetDlgItemTextW(window, ModelHeaders, L"{}");
    click(window, SaveTranslation);
    check(credentials.key_is(L"new-key"), "Remove headers independently of a saved key");
    SetDlgItemTextW(window, ModelHeaders, LR"({"X-Project":"draft"})");
    SetDlgItemTextW(window, TranslationEndpoint, (server.origin() + L"/other").c_str());
    check(!GetWindowTextLengthW(GetDlgItem(window, ModelHeaders)) &&
          !SendDlgItemMessageW(window, ModelHeaders, EM_CANUNDO, 0, 0), "Do not migrate a secret to a different endpoint");
    SetDlgItemTextW(window, TranslationEndpoint, credentials.profile.endpoint.c_str());
    click(window, ClearTranslationKey);
    check(credentials.key_is(L"") && !can_clear(), "Disable the action once the saved credential is gone");
}

void clear_signed_credential() {
    TranslationProfile service;
    service.protocol = TranslationProtocol::Baidu;
    service.app_id = L"sample-id";
    ScopedCredential credentials(service);
    Preferences prefs;
    prefs.translation_profiles.entries.push_back({L"Fixture", credentials.profile});
    const HotkeyRegistrations registered{};
    Settings settings(nullptr, prefs, registered, [](Preferences) { return PreferenceChange{}; }, [] {});
    check(settings.open(3), "Edit a signed service in isolation");
    const auto window = settings.window();
    wait_for_service(window);
    const auto can_clear = [&] { return IsWindowEnabled(GetDlgItem(window, ClearTranslationKey)); };
    check(can_clear(), "An account with a saved key has a clear action");
    SetDlgItemTextW(window, TranslationAppId, L"another-id");
    click(window, ClearTranslationKey);
    check(!can_clear() && credentials.key_is(L"saved-key"), "Changing app ID protects the saved key");
    SetDlgItemTextW(window, TranslationAppId, service.app_id.c_str());
    check(can_clear(), "Restoring the saved account restores its clear action");
    click(window, ClearTranslationKey);
    check(!can_clear() && credentials.key_is(L""), "Clear the saved key only once");
}

void cancel_connection_test() {
    constexpr size_t actions = 5;
    std::atomic_size_t released{};
    std::vector<LoopbackHttp::Exchange> replies;
    for (size_t i = 0; i < actions; ++i) {
        replies.push_back({[&, i](SOCKET client) {
            const auto deadline = GetTickCount64() + 4800;
            while (released <= i && GetTickCount64() < deadline) Sleep(5);
            reply_sample(client);
        }, sample_request});
    }
    LoopbackHttp server(std::move(replies));
    ScopedCredential credentials(server.origin());
    Preferences prefs;
    prefs.language = Language::English;
    prefs.translation_profiles.entries.push_back({L"Fixture", credentials.profile});
    check(save_translation_profiles(prefs.translation_profiles), "Store the test profile");
    const HotkeyRegistrations registered{};
    Settings settings(nullptr, prefs, registered, [](Preferences) { return PreferenceChange{}; }, [] {});
    check(settings.open(3), "Open the settings for cancellation");
    const auto window = settings.window();
    wait_for_service(window);
    for (size_t action = 0; action < actions; ++action) {
        use_draft(window);
        click(window, TestTranslation);
        check(until([&] { return server.request_count() == action + 1; }), "Start the loopback request before canceling it");
        check(caption(GetDlgItem(window, TestTranslation)) == L"Cancel test", "Offer an explicit cancellation action");
        if (action == 0) click(window, TestTranslation);
        if (action == 1) {
            // Let the success message reach the queue while the form still contains the tested draft.
            released = action + 1;
            MSG queued{};
            const auto deadline = GetTickCount64() + 4500;
            while (!PeekMessageW(&queued, window, WM_APP, 0xbfff, PM_NOREMOVE)) {
                check(GetTickCount64() < deadline, "The connection result reached the window queue");
                Sleep(5);
            }
            SetDlgItemTextW(window, TranslationModel, L"newly-edited-model");
            until([] { return true; });
        }
        if (action == 2) choose_service(window, 0);
        if (action == 3) check(settings.open(0), "Switch away from Models & services");
        if (action == 4) SendMessageW(window, WM_CLOSE, 0, 0);
        released = action + 1;
        const auto stored = load_translation_profiles();
        check(stored && stored->primary == 0 && !stored->entries[1].connection.enabled &&
              stored->entries[1].connection.model == L"saved-model" && credentials.key_is(L"saved-key"),
              "Cancel and discard the in-flight result without saving it");
        if (action == 2) {
            check(until([&] { return caption(GetDlgItem(window, TranslationName)).empty(); }), "Finish switching services");
            wait_for_service(window);
        }
        if (action == 3) check(settings.open(3), "Return to Models & services");
        if (action + 1 < actions) check(caption(GetDlgItem(window, TestTranslation)) == L"Test and enable", "Restore the test action");
    }
    server.join();
}
void ocr_rules(bool chinese, bool desktop) {
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    const HotkeyRegistrations registered{};
    Settings settings(nullptr, prefs, registered, [](Preferences) { return PreferenceChange{}; }, [] {});
    check(settings.open(2), "Open OCR & translation settings");
    const auto window = settings.window();
    if (chinese) {
        RECT bounds{};
        GetWindowRect(window, &bounds);
        const auto dpi = static_cast<int>(GetDpiForWindow(window));
        bounds.right = bounds.left + MulDiv(bounds.right - bounds.left, 144, dpi);
        bounds.bottom = bounds.top + MulDiv(bounds.bottom - bounds.top, 144, dpi);
        SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(144, 144), reinterpret_cast<LPARAM>(&bounds));
    }
    const auto lines_combo = GetDlgItem(window, OcrAutoLineLimit);
    const auto chars_combo = GetDlgItem(window, OcrAutoCharacterLimit);
    check(lines_combo && chars_combo && accessible_name(lines_combo) == (chinese ? L"超过此行数打开双栏" : L"Review above (lines)") &&
          accessible_name(chars_combo) == (chinese ? L"超过此字数打开双栏" : L"Review above (characters)"),
          "Expose localized names for the editable OCR thresholds");
    check(caption(lines_combo) == L"15" && caption(chars_combo) == L"300", "Show the default OCR limits");
    const auto choose = [&](int id, int index, int notice) {
        const auto combo = GetDlgItem(window, id);
        check(SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(index), 0) == index, "Choose a native combo item");
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(id, notice), reinterpret_cast<LPARAM>(combo));
    };
    choose(OcrAutoLineLimit, 2, CBN_SELENDOK);
    check(prefs.ocr_auto_review.max_silent_lines == 10, "Save a preset as soon as it is selected");
    COMBOBOXINFO info{};
    info.cbSize = sizeof(info);
    check(GetComboBoxInfo(chars_combo, &info) && SetWindowTextW(info.hwndItem, L"480"), "Edit an OCR limit in its native field");
    check(settings.commit_ocr_limit(info.hwndItem) && prefs.ocr_auto_review.max_silent_characters == 480,
          "Commit a custom limit from the keyboard route");
    if (desktop) {
        SetForegroundWindow(window);
        SetFocus(info.hwndItem);
        check(GetForegroundWindow() == window && GetFocus() == info.hwndItem, "Focus the editable limit on the desktop");
    }
    check(SetWindowTextW(info.hwndItem, L""), "Clear an OCR limit");
    if (desktop) {
        press(VK_TAB);
        check(until([&] { return !prefs.ocr_auto_review.max_silent_characters && GetFocus() != info.hwndItem; }, window),
              "Save the edited limit when Tab moves focus");
    } else {
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(OcrAutoCharacterLimit, CBN_KILLFOCUS), reinterpret_cast<LPARAM>(chars_combo));
    }
    check(!prefs.ocr_auto_review.max_silent_characters && caption(chars_combo) == (chinese ? L"不限" : L"Unlimited"),
          "An empty limit disables its rule and displays Unlimited");
    for (const int id : {OcrAutoTable, OcrAutoLargeRegion}) {
        SendDlgItemMessageW(window, id, BM_SETCHECK, BST_UNCHECKED, 0);
        click(window, id);
    }
    Preferences reloaded;
    reloaded.load();
    check(reloaded.ocr_auto_review == OcrAutoReview{10, 0, false, false}, "Store all four OCR auto review rules");
    choose(OcrPresentationId, 1, CBN_SELCHANGE);
    check(until([&] { return GetDlgItem(window, OcrAutoLineLimit) == nullptr; }), "Hide auto controls in explicit Copy mode");
    choose(OcrPresentationId, 0, CBN_SELCHANGE);
    check(until([&] { return caption(GetDlgItem(window, OcrAutoLineLimit)) == L"10"; }), "Restore the saved controls in Automatic mode");
}

void default_ocr_engine_settings(bool chinese, bool desktop) {
    OcrServiceConfig custom;
    custom.endpoint = L"http://127.0.0.1:9/ocr";
    check(save_ocr_service_config(OcrService::Custom, custom), "Configure an isolated custom OCR engine");
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    const HotkeyRegistrations registered{};
    Settings settings(nullptr, prefs, registered, [](Preferences) { return PreferenceChange{}; }, [] {});
    check(settings.open(2), "Open default OCR engine settings");
    const auto window = settings.window();
    const auto combo = GetDlgItem(window, DefaultOcrEngine);
    check(combo && accessible_name(combo) == (chinese ? L"默认识字引擎" : L"Default OCR engine"), "Expose the default OCR engine name");
    check(SendMessageW(combo, CB_GETCOUNT, 0, 0) == 2 && prefs.default_ocr_engine.empty() &&
          SendMessageW(combo, CB_GETCURSEL, 0, 0) == 0, "Start offline and list only the configured remote engine");
    if (desktop && !chinese) {
        SetForegroundWindow(window);
        SetFocus(combo);
        check(GetForegroundWindow() == window && GetFocus() == combo, "Focus the default engine combo on the desktop");
        press(VK_F4);
        check(until([&] { return SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0) != 0; }, window, &settings), "Open the OCR engine list with the keyboard");
        press(VK_DOWN);
        press(VK_ESCAPE);
        check(until([&] { return SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0) == 0; }, window, &settings) &&
              prefs.default_ocr_engine.empty(), "Cancel a cloud choice without opting in");
        press(VK_F4);
        check(until([&] { return SendMessageW(combo, CB_GETDROPPEDSTATE, 0, 0) != 0; }, window, &settings), "Reopen the engine list");
        press(VK_END);
        press(VK_RETURN);
        check(until([&] { return prefs.default_ocr_engine == L"custom"; }, window, &settings), "Select the remote default with the keyboard");
    } else {
        SendMessageW(combo, CB_SETCURSEL, 1, 0);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(DefaultOcrEngine, CBN_SELENDOK), reinterpret_cast<LPARAM>(combo));
    }
    Preferences reloaded;
    reloaded.load();
    check(reloaded.default_ocr_engine == L"custom", "Persist the selected OCR engine on this device");
    check(clear_ocr_service_config(OcrService::Custom), "Remove the isolated configuration");
    check(settings.open(0) && settings.open(2), "Reopen default OCR settings after removing the engine");
    const auto missing = GetDlgItem(window, DefaultOcrEngine);
    check(caption(missing) == (chinese ? L"引擎不可用 · 使用离线" : L"Unavailable · using offline"), "Explain the offline fallback for a missing engine");
    SendMessageW(missing, CB_SETCURSEL, 0, 0);
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(DefaultOcrEngine, CBN_SELENDOK), reinterpret_cast<LPARAM>(missing));
    reloaded.load();
    check(reloaded.default_ocr_engine.empty(), "Switch back to offline OCR and clear cloud opt-in");
}

void default_formula_settings(bool chinese, bool desktop) {
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    auto& service = prefs.translation_profiles.entries.front();
    service.name = L"Fixture";
    service.connection = {true, L"http://127.0.0.1:9/v1/chat/completions", L"vision-model"};
    check(SUCCEEDED(CoCreateGuid(&service.connection.credential_scope)), "Assign a unique formula model ID");
    wchar_t expected_key[39]{};
    check(StringFromGUID2(service.connection.credential_scope, expected_key, 39) == 39, "Format the formula model ID");
    const HotkeyRegistrations registered{};
    Settings settings(nullptr, prefs, registered, [](Preferences) { return PreferenceChange{}; }, [] {});
    check(settings.open(2), "Open formula settings");
    const auto window = settings.window();
    if (chinese) {
        RECT bounds{};
        GetWindowRect(window, &bounds);
        const auto dpi = static_cast<int>(GetDpiForWindow(window));
        bounds.right = bounds.left + MulDiv(bounds.right - bounds.left, 144, dpi);
        bounds.bottom = bounds.top + MulDiv(bounds.bottom - bounds.top, 144, dpi);
        SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(144, 144), reinterpret_cast<LPARAM>(&bounds));
    }
    const auto engine = GetDlgItem(window, DefaultFormulaEngine);
    const auto format = GetDlgItem(window, FormulaWrapId);
    check(engine && format && accessible_name(engine) == (chinese ? L"默认公式引擎" : L"Default formula engine") &&
          accessible_name(format) == (chinese ? L"默认复制格式" : L"Default LaTeX copy format"),
          "Expose localized formula settings names");
    check(SendMessageW(engine, CB_GETCURSEL, 0, 0) == 0 && prefs.default_formula_engine.empty() &&
          SendMessageW(engine, CB_GETCOUNT, 0, 0) >= 2 &&
          SendMessageW(format, CB_GETCOUNT, 0, 0) == 4 && SendMessageW(format, CB_GETCURSEL, 0, 0) == 2,
          "Use offline by default and show all four LaTeX formats");
    const auto test = GetDlgItem(window, TestFormula);
    const auto presentation = GetDlgItem(window, ScreenshotTranslationReviewId);
    const auto replace = GetDlgItem(window, InputTranslationTarget);
    check(test && GetNextDlgTabItem(window, format, FALSE) == test &&
          GetNextDlgTabItem(window, test, FALSE) == GetDlgItem(window, SpeechVoiceId) &&
          replace && GetNextDlgTabItem(window, GetDlgItem(window, DefaultTargetId), FALSE) == replace &&
          presentation && GetNextDlgTabItem(window, replace, FALSE) == presentation &&
          GetNextDlgTabItem(window, presentation, FALSE) == GetDlgItem(window, TranslateWindowPositionId),
          "Keep the formula and translation settings in the native Tab order");
    check(accessible_name(presentation) == (chinese ? L"截图翻译展示方式" : L"Screenshot translation") &&
          SendMessageW(presentation, CB_GETCOUNT, 0, 0) == 2 && SendMessageW(presentation, CB_GETCURSEL, 0, 0) == 0,
          "Screen readers can name the presentation control, which defaults to in-place translation");
    const auto input_target = GetDlgItem(window, InputTranslationTarget);
    const auto arabic = chinese ? L"阿拉伯语" : L"Arabic";
    check(SendMessageW(input_target, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1), reinterpret_cast<LPARAM>(arabic)) == 16 &&
          SendMessageW(input_target, CB_SETCURSEL, 16, 0) == 16, "Select Arabic for translation in an input field");
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(InputTranslationTarget, CBN_SELCHANGE), reinterpret_cast<LPARAM>(input_target));
    Preferences input_settings;
    input_settings.load();
    check(input_settings.input_translation_target == 16 && input_settings.translation_target == 0,
          "Persist the replacement language independently of the text and screenshot target");
    search_from_combo(input_target, chinese ? L"希伯来语" : L"he", L"he", true, chinese ? L"搜索所有语种…" : L"Search all languages…");
    input_settings.load();
    const int chosen = input_settings.input_translation_target - 1;
    check(chosen >= common_translation_language_count && chosen < automatic_translation_target &&
          std::wstring_view(translation_languages[chosen].tag) == L"he" && input_settings.translation_target == 0,
          "Save an extended replacement target without changing the screenshot or text target");
    const auto style = chinese ? L"地道学术英文" : L"Academic English";
    search_from_combo(input_target, style, nullptr, true, chinese ? L"搜索所有语种…" : L"Search all languages…");
    input_settings.load();
    check(input_settings.input_translation_target == 2 && input_settings.input_translation_style == style && input_settings.translation_style.empty(),
          "Reload a custom replacement style separately from screenshot and text translation");
    const auto reverse_label = chinese ? L"按上次译文反译" : L"Reverse last translation";
    const auto reverse_row = SendMessageW(input_target, CB_FINDSTRINGEXACT, static_cast<WPARAM>(-1), reinterpret_cast<LPARAM>(reverse_label));
    check(reverse_row == 17 && SendMessageW(input_target, CB_SETCURSEL, reverse_row, 0) == reverse_row,
          "Select Reverse last translation in the replacement language dropdown");
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(InputTranslationTarget, CBN_SELCHANGE), reinterpret_cast<LPARAM>(input_target));
    input_settings.load();
    check(input_settings.input_translation_target == reverse_last_translation_target && input_settings.input_translation_style.empty(),
          "Persist Reverse last translation and clear any previous custom style");
    const auto win_pos = GetDlgItem(window, TranslateWindowPositionId);
    check(win_pos && SendMessageW(win_pos, CB_GETCOUNT, 0, 0) == 2 && SendMessageW(win_pos, CB_GETCURSEL, 0, 0) == 0,
          "Default the translate window position to Follow cursor");
    SendMessageW(win_pos, CB_SETCURSEL, 1, 0);
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(TranslateWindowPositionId, CBN_SELCHANGE), reinterpret_cast<LPARAM>(win_pos));
    input_settings.load();
    check(input_settings.translate_window_position == TranslateWindowPosition::FixedPosition,
          "Persist Fixed position for the text translation window");
    const auto post_combo_key = [](HWND combo, WPARAM key) {
        check(PostMessageW(combo, WM_KEYDOWN, key, 1) && PostMessageW(combo, WM_KEYUP, key, 0xc0000001),
              "Send a key to the focused combo");
    };
    if (desktop && !chinese) {
        SetForegroundWindow(window);
        SetFocus(presentation);
        check(GetFocus() == presentation, "Focus the screenshot translation presentation dropdown");
        post_combo_key(presentation, VK_F4);
        check(until([&] { return SendMessageW(presentation, CB_GETDROPPEDSTATE, 0, 0) != 0; }, window, &settings),
              "Open the screenshot translation dropdown with F4");
        post_combo_key(presentation, VK_DOWN);
        post_combo_key(presentation, VK_RETURN);
        check(until([&] { return prefs.screenshot_translation_review; }, window, &settings), "Choose review with the keyboard");
    } else {
        SendMessageW(presentation, CB_SETCURSEL, 1, 0);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(ScreenshotTranslationReviewId, CBN_SELCHANGE), reinterpret_cast<LPARAM>(presentation));
    }
    Preferences updated_presentation;
    updated_presentation.load();
    check(updated_presentation.screenshot_translation_review, "Persist the selected screenshot translation presentation");
    const auto pick = [&](HWND control, int selected) {
        check(SendMessageW(control, CB_SETCURSEL, selected, 0) == selected, "Choose an item from the formula list");
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(control), CBN_SELENDOK), reinterpret_cast<LPARAM>(control));
    };
    if (desktop && !chinese) {
        SetForegroundWindow(window);
        SetFocus(engine);
        check(GetFocus() == engine, "Focus the default formula engine dropdown");
        post_combo_key(engine, VK_F4);
        check(until([&] { return SendMessageW(engine, CB_GETDROPPEDSTATE, 0, 0) != 0; }, window, &settings),
              "Open the formula engine dropdown with F4");
        post_combo_key(engine, VK_DOWN);
        post_combo_key(engine, VK_RETURN);
        check(until([&] { return prefs.default_formula_engine == expected_key; }, window, &settings),
              "Choose a formula model through the native keyboard message route");
    } else pick(engine, 1);
    pick(format, 3);
    Preferences reloaded;
    reloaded.load();
    check(reloaded.default_formula_engine == expected_key && reloaded.default_ocr_engine.empty() &&
          reloaded.formula_wrap == FormulaWrap::DisplayBrackets, "Persist formula choices independently of text OCR");
    service.connection.enabled = false;
    check(settings.open(0) && settings.open(2), "Reopen settings after disabling the default model");
    const auto missing = GetDlgItem(window, DefaultFormulaEngine);
    check(caption(missing) == (chinese ? L"引擎不可用 · 使用离线" : L"Unavailable · using offline"), "Show the fallback for a disabled model");
    pick(missing, 0);
    reloaded.load();
    check(reloaded.default_formula_engine.empty(), "Switch back to local formula recognition");
}

bool has_recognition_sample(std::string_view request, std::string_view field) {
    // PNG signature, IHDR and the 320 x 88 dimensions, encoded as Base64.
    constexpr auto sample_header = "iVBORw0KGgoAAAANSUhEUgAAAUAAAABY";
    const auto at = request.find(field);
    return at != request.npos && request.substr(at + field.size()).starts_with(sample_header);
}

void reply_ocr_sample(SOCKET client) {
    write_all(client, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n"
                      R"({"data":{"text":"WSnip OCR\n123 & OK"}})");
}

bool is_custom_ocr_sample(std::string_view request) {
    return request.starts_with("POST /ocr HTTP/") && has_recognition_sample(request, R"({"image":")");
}

void configure_sample_ocr(const LoopbackHttp& server) {
    OcrServiceConfig custom;
    custom.endpoint = server.origin() + L"/ocr";
    custom.body = LR"({"image":"{{image_base64}}"})";
    custom.response_path = L"data.text";
    check(save_ocr_service_config(OcrService::Custom, custom), "Configure the loopback OCR service");
}

void recognition_samples(bool chinese, bool desktop) {
    Preferences prefs;
    prefs.language = chinese ? Language::Chinese : Language::English;
    const HotkeyRegistrations registered{};
    Settings settings(nullptr, prefs, registered, [](Preferences) { return PreferenceChange{}; }, [] {});
    check(settings.open(2), "Open the recognition sample tests");
    const auto window = settings.window();
    if (chinese) {
        RECT bounds{};
        GetWindowRect(window, &bounds);
        const auto dpi = static_cast<int>(GetDpiForWindow(window));
        bounds.right = bounds.left + MulDiv(bounds.right - bounds.left, 144, dpi);
        bounds.bottom = bounds.top + MulDiv(bounds.bottom - bounds.top, 144, dpi);
        SendMessageW(window, WM_DPICHANGED, MAKEWPARAM(144, 144), reinterpret_cast<LPARAM>(&bounds));
    }
    const auto ocr = GetDlgItem(window, TestOcr);
    const auto formula = GetDlgItem(window, TestFormula);
    const auto services = GetDlgItem(window, CloudOcrSettings);
    check(ocr && formula && accessible_name(ocr) == (chinese ? L"测试识字" : L"Test OCR") &&
          accessible_name(formula) == (chinese ? L"测试公式" : L"Test formula") &&
          services && GetNextDlgTabItem(window, GetDlgItem(window, OcrLanguageId), FALSE) == services &&
          GetNextDlgTabItem(window, services, FALSE) == ocr,
          "Expose localized sample tests and include OCR in the native Tab order");
    const auto status = [&] { return caption(GetDlgItem(window, RecognitionTestStatus)); };
    const auto see = [&](std::wstring_view text) {
        return until([&] { return status().find(text) != std::wstring::npos; }, window, &settings);
    };
    if (desktop) {
        until([] { return true; }, window, &settings);
        const auto action = GetDlgItem(window, TestOcr);
        SetFocus(action);
        check(GetFocus() == action, "Focus the OCR sample test");
        check(PostMessageW(action, WM_KEYDOWN, VK_SPACE, 1) && PostMessageW(action, WM_KEYUP, VK_SPACE, 0xc0000001),
              "Activate the focused OCR sample test through the native keyboard message route");
    } else click(window, TestOcr);
    const auto local_ready = chinese ? L"离线就绪" : L"Offline ready";
    const auto missing_pack = chinese ? L"OCR 语言包" : L"Windows OCR language pack";
    const auto local_finished = [&](const wchar_t* prefix) {
        const bool finished = until([&] {
            const auto text = status();
            return text.starts_with(prefix) &&
                (text.find(local_ready) != text.npos || (!desktop && text.find(missing_pack) != text.npos));
        }, window, &settings);
        if (!finished) std::fwprintf(stderr, L"Unexpected local sample status: %ls\n", status().c_str());
        return finished;
    };
    check(local_finished(chinese ? L"识字测试" : L"OCR test"), "Use the Windows profile's OCR engine or offer the installed-language remedy");
    click(window, TestFormula);
    check(local_finished(chinese ? L"公式测试" : L"Formula test"), "Use the Windows profile's offline formula engine");

    LoopbackHttp server({
        {[](SOCKET client) { write_all(client, "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"); },
         is_custom_ocr_sample},
        {reply_ocr_sample, is_custom_ocr_sample},
        {[](SOCKET client) {
             write_all(client, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n"
                               R"({"choices":[{"message":{"content":"$$x^{2}+y^{2}=1$$"}}]})");
         }, [](std::string_view request) {
             return request.starts_with("POST /v1/chat/completions HTTP/") &&
                 request.find("Transcribe the visible mathematical notation as LaTeX") != request.npos &&
                 has_recognition_sample(request, "data:image/png;base64,");
         }},
    });
    configure_sample_ocr(server);
    auto& model = prefs.translation_profiles.entries.front().connection;
    model = {true, server.origin() + L"/v1/chat/completions", L"vision-sample"};
    check(SUCCEEDED(CoCreateGuid(&model.credential_scope)), "Assign an isolated sample model ID");
    wchar_t model_key[39]{};
    check(StringFromGUID2(model.credential_scope, model_key, 39) == 39, "Format the sample model ID");
    prefs.default_ocr_engine = L"custom";
    prefs.default_formula_engine = model_key;
    click(window, TestOcr);
    check(see(L"HTTP 401") && server.request_count() == 1, "Report a cloud OCR failure without falling back to offline");
    click(window, TestOcr);
    check(see(L"WSnip OCR 123 & OK") && status().find(L" ms") != std::wstring::npos,
          "Show cloud OCR latency and a single-line preview with the ampersand intact");
    click(window, TestFormula);
    check(see(L"x^{2}+y^{2}=1") && status().find(L"$$") == std::wstring::npos && server.request_count() == 3,
          "Send the formula sample to the model and show raw LaTeX");
    model.enabled = false;
    click(window, TestFormula);
    check(see(chinese ? L"引擎不可用" : L"Engine unavailable") && server.request_count() == 3,
          "Report that the selected model was disabled without sending an image");
    server.join();
}

void cancel_recognition_samples() {
    std::atomic_size_t release{};
    std::vector<LoopbackHttp::Exchange> exchanges;
    for (size_t i = 0; i < 3; ++i) {
        exchanges.push_back({[&, i](SOCKET client) {
            const auto deadline = GetTickCount64() + 4800;
            while (release <= i && GetTickCount64() < deadline) Sleep(5);
            reply_ocr_sample(client);
        }, is_custom_ocr_sample});
    }
    LoopbackHttp server(std::move(exchanges));
    configure_sample_ocr(server);
    Preferences prefs;
    prefs.language = Language::English;
    prefs.default_ocr_engine = L"custom";
    const HotkeyRegistrations registered{};
    Settings settings(nullptr, prefs, registered, [](Preferences) { return PreferenceChange{}; }, [] {});
    check(settings.open(2), "Open recognition settings for cancellation");
    const auto window = settings.window();
    const auto status = [&] { return caption(GetDlgItem(window, RecognitionTestStatus)); };
    for (size_t i = 0; i < 3; ++i) {
        click(window, TestOcr);
        check(until([&] { return server.request_count() == i + 1; }) &&
              caption(GetDlgItem(window, TestOcr)) == L"Cancel test" && !IsWindowEnabled(GetDlgItem(window, TestFormula)),
              "Offer cancellation and keep the other test from replacing a running test");
        if (i == 0) {
            click(window, TestOcr);
            check(status().find(L"Canceled") != std::wstring::npos && IsWindowEnabled(GetDlgItem(window, TestFormula)),
                  "Cancel the test and restore both actions");
        } else if (i == 1) {
            const auto engine = GetDlgItem(window, DefaultOcrEngine);
            SendMessageW(engine, CB_SETCURSEL, 0, 0);
            SendMessageW(window, WM_COMMAND, MAKEWPARAM(DefaultOcrEngine, CBN_SELENDOK), reinterpret_cast<LPARAM>(engine));
            check(prefs.default_ocr_engine.empty() && caption(GetDlgItem(window, TestOcr)) == L"Test OCR",
                  "Cancel the old request on engine change");
            prefs.default_ocr_engine = L"custom";
        } else {
            check(settings.open(0) && settings.open(2), "Switch away and return without retaining the recognition test");
        }
        release = i + 1;
    }
    server.join();
    until([] { return true; });
    check(status() == L"Recognition tests use a built-in image.", "Do not display a late sample reply after switching tabs");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 3) return run_ocr_worker(std::wstring(argv[1]) + L" " + argv[2]).value_or(2);
    enable_ocr_worker();
    const bool desktop = GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", nullptr, 0) != 0;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(OleInitialize(nullptr))) return 2;
    struct Ole { ~Ole() { OleUninitialize(); } } ole;
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 2;
    struct Network { ~Network() { WSACleanup(); } } network;
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_WIN95_CLASSES | ICC_TAB_CLASSES};
    if (!InitCommonControlsEx(&controls)) return 2;
    try {
        IsolatedPreferences isolation;
        isolation.open();
        const auto suite = argc == 2 ? std::wstring_view(argv[1]) : std::wstring_view{};
        if (suite == L"--hosted-views") {
            hosted_settings_views();
            return 0;
        }
        if (suite == L"--header-only") {
            tray_glyph_tests();
            settings_header_tests(false);
            settings_header_tests(true);
            std::puts("Bilingual native settings header and keyboard routing passed");
            return 0;
        }
        if (suite != L"--services-only") {
            settings_presentation(false);
            settings_presentation(true);
        }
        if (suite == L"--layout-only") {
            std::puts("Bilingual settings page layouts and service forms passed");
            return 0;
        }
        service_editor_feedback(false);
        service_editor_feedback(true);
        model_headers();
        clear_signed_credential();
        pending_model_service(false);
        pending_model_service(true);
        connection_status(false, desktop);
        connection_status(true, desktop);
        cancel_connection_test();
        ocr_rules(false, desktop);
        ocr_rules(true, desktop);
        default_ocr_engine_settings(false, desktop);
        default_ocr_engine_settings(true, desktop);
        default_formula_settings(false, desktop);
        default_formula_settings(true, desktop);
        recognition_samples(false, desktop);
        recognition_samples(true, desktop);
        cancel_recognition_samples();
        std::puts("Bilingual translation service and recognition settings, including sample tests, passed at 100% and simulated 150% DPI");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
