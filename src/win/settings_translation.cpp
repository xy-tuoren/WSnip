#include "win/settings.hpp"
#include "win/settings_tools.hpp"

#include "core/llm_presets.hpp"
#include "win/clipboard_memory.hpp"
#include "win/messages.hpp"
#include "win/model_picker.hpp"
#include "win/msaa_properties.hpp"
#include "win/settings_control_ids.hpp"
#include "win/translation_model_cache.hpp"
#include "win/webhook_translation.hpp"

#include <algorithm>
#include <chrono>
#include <commctrl.h>
#include <cwchar>
#include <objbase.h>
#include <oleacc.h>
#include <shellapi.h>
#include <utility>

namespace wsnip::win {
namespace {
enum class PasteResult { Ready, Busy, Invalid };

PasteResult read_key_draft(HWND owner, TranslationSecret& draft) {
    // A reader may briefly have the clipboard open immediately after a copy.
    // Wait only for that same offer. Do not modify the edit while waiting.
    const auto sequence = GetClipboardSequenceNumber();
    const OpenedClipboard clipboard(owner, OpenedClipboard::Access::Read);
    if (!clipboard.open || !ClipboardRetry::unchanged(sequence)) return PasteResult::Busy;
    const auto handle = GetClipboardData(CF_UNICODETEXT);
    if (!handle) return PasteResult::Invalid;
    const auto text = static_cast<const wchar_t*>(GlobalLock(handle));
    if (!text) return PasteResult::Invalid;
    struct Unlock { HGLOBAL handle; ~Unlock() { GlobalUnlock(handle); } } unlock{handle};
    // Allow a final CRLF copied from a text file, but never truncate a
    // credential or accidentally combine lines from different fields.
    const size_t units = std::min<size_t>(GlobalSize(handle) / sizeof(wchar_t), translation_key_limit + 3);
    const auto end = std::wmemchr(text, L'\0', units);
    if (!end) return PasteResult::Invalid;
    std::wstring_view value(text, static_cast<size_t>(end - text));
    if (value.ends_with(L'\n')) value.remove_suffix(1);
    if (value.ends_with(L'\r')) value.remove_suffix(1);
    if (value.empty() || value.size() > translation_key_limit || value.find_first_of(L"\r\n") != value.npos)
        return PasteResult::Invalid;
    draft.value.assign(value);
    return PasteResult::Ready;
}

constexpr auto deepl_api = L"https://api-free.deepl.com/v2/translate";
constexpr auto azure_api = L"https://api.cognitive.microsofttranslator.com/translate";
struct ServiceTemplate {
    const wchar_t* zh;
    const wchar_t* en;
    TranslationProtocol protocol;
    const wchar_t* endpoint{L""};
};
constexpr ServiceTemplate templates[]{
    {L"离线翻译", L"Offline translation", TranslationProtocol::Offline},
    {L"Google 翻译", L"Google Translate", TranslationProtocol::GoogleDirect},
    {L"腾讯云翻译", L"Tencent Cloud", TranslationProtocol::Tencent},
    {L"百度翻译", L"Baidu Translate", TranslationProtocol::Baidu},
    {L"微软翻译", L"Azure Translator", TranslationProtocol::Microsoft, azure_api},
    {L"DeepL", L"DeepL", TranslationProtocol::DeepL, deepl_api},
};
static_assert(std::size(templates) == ServiceTemplateLast - ServiceTemplateFirst + 1);

bool same_model_endpoint(const TranslationProfile& a, const TranslationProfile& b) {
    return a.protocol == b.protocol && a.endpoint == b.endpoint;
}

void set_protocol_fields(HWND settings, const Preferences& prefs, TranslationProtocol protocol) {
    constexpr std::array hints{L"https://…/v1/chat/completions", L"https://…/v1/responses", L"https://…/v1/messages",
                               L"https://generativelanguage.googleapis.com/v1beta", deepl_api, azure_api, L"",
                               L"https://fanyi-api.baidu.com/api/trans/vip/translate", L"https://openapi.youdao.com/v2/api",
                               L"https://tmt.tencentcloudapi.com/", caiyun_translation_endpoint, niutrans_translation_endpoint,
                               L"https://…/translate", google_direct_endpoint, L"https://…/translate"};
    static_assert(hints.size() == static_cast<size_t>(TranslationProtocol::Count));
    const bool app_id = translation_uses_app_id(protocol);
    const bool tencent = protocol == TranslationProtocol::Tencent;
    const bool caiyun = protocol == TranslationProtocol::Caiyun;
    const bool niutrans = protocol == TranslationProtocol::NiuTrans;
    const bool webhook = protocol == TranslationProtocol::Webhook;
    const bool google = protocol == TranslationProtocol::GoogleDirect;
    const bool deeplx = protocol == TranslationProtocol::DeepLX;
    const auto label = protocol == TranslationProtocol::Gemini ? prefs.label(L"API 基础地址", L"API base URL")
        : (app_id || caiyun || niutrans || google) ? prefs.label(L"可选接口地址", L"Optional URL")
        : prefs.label(L"接口地址", L"Endpoint");
    SetDlgItemTextW(settings, TranslationEndpointLabel, label);
    SetDlgItemTextW(settings, TranslationAppIdLabel, tencent ? L"SecretId" : prefs.label(L"应用 ID", L"App ID"));
    const auto key_label = tencent ? L"SecretKey" : app_id ? prefs.label(L"应用密钥", L"App secret")
        : caiyun ? prefs.label(L"访问令牌", L"Access token")
        : niutrans ? prefs.label(L"API 密钥", L"API key") : webhook ? prefs.label(L"令牌或请求头", L"Token/headers")
        : deeplx ? prefs.label(L"Bearer 令牌", L"Bearer token")
        : prefs.label(L"API 密钥", L"API key");
    SetDlgItemTextW(settings, TranslationKeyLabel, key_label);
    const bool model = translation_uses_model(protocol);
    SetDlgItemTextW(settings, ClearTranslationKey, webhook || model ? prefs.label(L"清除已存凭据", L"Clear saved")
                                                                  : prefs.label(L"清除已存密钥", L"Clear key"));
    const auto key_hint = translation_uses_model(protocol)
        ? prefs.label(L"接口无需密钥时可留空", L"Optional for keyless APIs")
        : prefs.label(L"留空保留该接口的凭据", L"Blank keeps key");
    SendDlgItemMessageW(settings, TranslationKey, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(key_hint));
    SendDlgItemMessageW(settings, TranslationEndpoint, EM_SETCUEBANNER, FALSE,
                        reinterpret_cast<LPARAM>(hints[static_cast<size_t>(protocol)]));
    const bool azure = protocol == TranslationProtocol::Microsoft;
    const bool offline = protocol == TranslationProtocol::Offline;
    for (const auto id : {TranslationEndpointLabel, TranslationEndpoint})
        ShowWindow(GetDlgItem(settings, id), offline ? SW_HIDE : SW_SHOWNA);
    for (const auto id : {TranslationKeyLabel, TranslationKey, PasteTranslationKey, RevealTranslationKey, ClearTranslationKey})
        ShowWindow(GetDlgItem(settings, id), offline || google ? SW_HIDE : SW_SHOWNA);
    for (const auto id : {TranslationModelLabel, TranslationModel, FetchTranslationModels, PickTranslationModel})
        ShowWindow(GetDlgItem(settings, id), model ? SW_SHOWNA : SW_HIDE);
    for (const auto id : {TranslationRegionLabel, TranslationRegion}) ShowWindow(GetDlgItem(settings, id), azure ? SW_SHOWNA : SW_HIDE);
    for (const auto id : {TranslationTmtRegionLabel, TranslationTmtRegion}) ShowWindow(GetDlgItem(settings, id), tencent ? SW_SHOWNA : SW_HIDE);
    for (const auto id : {TranslationAppIdLabel, TranslationAppId}) ShowWindow(GetDlgItem(settings, id), app_id ? SW_SHOWNA : SW_HIDE);
    ShowWindow(GetDlgItem(settings, OfflineSetupHint), offline ? SW_SHOWNA : SW_HIDE);
    for (const auto id : {ModelPresetLabel, LlmPresetMenu, ModelAdvanced})
        ShowWindow(GetDlgItem(settings, id), model ? SW_SHOWNA : SW_HIDE);
    for (const auto id : {WebhookBodyLabel, WebhookBody, WebhookPathLabel, WebhookPath, WebhookPrivacy})
        ShowWindow(GetDlgItem(settings, id), webhook ? SW_SHOWNA : SW_HIDE);
    ShowWindow(GetDlgItem(settings, TranslationPrivacy), webhook ? SW_HIDE : SW_SHOWNA);
    const auto privacy = offline ? prefs.label(L"翻译在本机完成。", L"Translation runs on this PC.")
        : model ? prefs.label(L"查询模型、翻译原文或图片时，请求头会发给此服务。",
             L"This API gets headers with model queries, text and images.")
        : prefs.label(L"翻译时会将原文发送给选中的服务。", L"Translation sends source text to the selected service.");
    SetDlgItemTextW(settings, TranslationPrivacy, privacy);
    EnableWindow(GetDlgItem(settings, TranslationModel), translation_uses_model(protocol));
    EnableWindow(GetDlgItem(settings, TranslationRegion), azure);
    EnableWindow(GetDlgItem(settings, TranslationTmtRegion), tencent);
}

void clear_key_edit(HWND settings) {
    for (const auto id : {TranslationKey, ModelHeaders}) {
        SetDlgItemTextW(settings, id, L"");
        SendDlgItemMessageW(settings, id, EM_EMPTYUNDOBUFFER, 0, 0);
    }
}

bool has_credential_edits(HWND settings) {
    return GetWindowTextLengthW(GetDlgItem(settings, TranslationKey)) ||
           GetWindowTextLengthW(GetDlgItem(settings, ModelHeaders));
}

void populate_backup_choice(HWND combo, const Preferences& prefs) {
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    const auto none = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(prefs.label(L"不使用", L"None")));
    if (none < 0) return;
    SendMessageW(combo, CB_SETITEMDATA, none, 0);
    auto selected = none;
    const auto& profiles = prefs.translation_profiles;
    for (size_t i = 0; i < profiles.entries.size(); ++i) {
        if (i == profiles.primary) continue;
        const auto& service = profiles.entries[i];
        std::wstring title = service.display_name(prefs.chinese());
        if (!service.connection.enabled) title += prefs.label(L"（已停用）", L" (disabled)");
        const auto row = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(title.c_str()));
        if (row < 0) continue;
        SendMessageW(combo, CB_SETITEMDATA, row, i + 1);
        if (profiles.backup && IsEqualGUID(*profiles.backup, service.connection.credential_scope)) selected = row;
    }
    SendMessageW(combo, CB_SETCURSEL, selected, 0);
}

} // namespace

TranslationProtocol Settings::chosen_translation_protocol(HWND settings) {
    const auto index = SendDlgItemMessageW(settings, TranslationProtocolId, CB_GETCURSEL, 0, 0);
    return index >= 0 && index < static_cast<LPARAM>(TranslationProtocol::Count)
        ? static_cast<TranslationProtocol>(index) : TranslationProtocol::ChatCompletions;
}

bool Settings::ModelChoices::same_endpoint(const TranslationProfile& profile) const {
    return same_model_endpoint(connection, profile);
}

bool Settings::ModelChoices::matches(const TranslationProfile& profile) const {
    return same_endpoint(profile) && IsEqualGUID(connection.credential_scope, profile.credential_scope);
}

void Settings::read_webhook_fields(HWND settings, TranslationProfile& profile) {
    const auto read = [&](int id, std::wstring& value, int limit) {
        const auto field = GetDlgItem(settings, id);
        value.resize(static_cast<size_t>(std::min(GetWindowTextLengthW(field), limit)) + 1);
        value.resize(GetWindowTextW(field, value.data(), static_cast<int>(value.size())));
    };
    read(WebhookBody, profile.webhook_body, webhook_body_limit);
    read(WebhookPath, profile.webhook_path, webhook_path_limit);
}

void Settings::reveal_translation_key(bool visible) {
    if (!hwnd_) return;
    const auto edit = GetDlgItem(hwnd_, TranslationKey);
    const auto toggle = GetDlgItem(hwnd_, RevealTranslationKey);
    if (!edit || !toggle) return;
    // Only the uncommitted edit can be shown. Do not fetch a saved secret.
    const bool entered = GetWindowTextLengthW(edit) > 0;
    visible = visible && entered;
    const bool changed = visible != (SendMessageW(edit, EM_GETPASSWORDCHAR, 0, 0) == 0);
    if (changed) {
        SendMessageW(edit, EM_SETPASSWORDCHAR, visible ? 0 : L'\u25cf', 0);
        InvalidateRect(edit, nullptr, TRUE);
        SetWindowTextW(toggle, visible ? prefs_.label(L"隐藏", L"Hide") : prefs_.label(L"显示", L"Show"));
    }
    if (header_.accessibility && (building_ || changed)) {
        const auto action = visible ? prefs_.label(L"隐藏输入的密钥", L"Hide typed key")
                                    : prefs_.label(L"显示输入的密钥", L"Show typed key");
        header_.accessibility->SetHwndPropStr(toggle, msaa::client_id, CHILDID_SELF, msaa::name, action);
    }
    EnableWindow(toggle, entered);
}

void Settings::layout_translation_form(TranslationProtocol protocol) {
    const bool model = translation_uses_model(protocol);
    set_protocol_fields(hwnd_, prefs_, protocol);
    const auto advanced = GetDlgItem(hwnd_, ModelAdvanced);
    SetWindowTextW(advanced, model_details_ ? prefs_.label(L"收起高级设置", L"Hide advanced")
        : prefs_.label(L"高级设置", L"Advanced"));
    for (const auto id : {ModelHeadersLabel, ModelHeaders})
        ShowWindow(GetDlgItem(hwnd_, id), model && model_details_ ? SW_SHOWNA : SW_HIDE);

    // Keep the same edits through disclosure and protocol changes. Native
    // providers have no model preset and may need an app ID before the key.
    for (auto& control : children_) {
        if (control.column != Column::Details) continue;
        int top{};
        switch (GetDlgCtrlID(control.window)) {
        case TranslationNameLabel: case TranslationName:
            ShowWindow(control.window, !model || model_details_ ? SW_SHOWNA : SW_HIDE);
            top = model ? 310 : 88;
            break;
        case TranslationKeyLabel: case TranslationKey: case PasteTranslationKey: case RevealTranslationKey:
            top = model ? 199 : 236;
            break;
        case TranslationPrivacy:
            top = model && model_details_ ? 376 : 310;
            break;
        default: continue;
        }
        control.bounds = control.bounds.offset(0, top - control.bounds.top);
    }
    const auto label = GetDlgItem(hwnd_, TranslationNameLabel);
    constexpr auto flags = SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOMOVE;
    SetWindowPos(label, GetDlgItem(hwnd_, model ? ClearTranslationKey : DefaultTranslationService), 0, 0, 0, 0, flags);
    SetWindowPos(GetDlgItem(hwnd_, TranslationName), label, 0, 0, 0, 0, flags);
    reveal_translation_key(false);
    refresh_provider_console_button();
    if (!building_) layout_controls(true);
}

void Settings::build_translation_form(const NamedTranslationProfile& service, const wchar_t* key, const wchar_t* headers) {
    const auto& profiles = prefs_.translation_profiles;
    const bool saved_service = selected_service_ < profiles.entries.size();
    const auto& profile = service.connection;

    page_height_ = 528;
    column_ = Column::Services;
    // Hidden compatibility selector kept synchronized with the left service list for automated/accessibility consumers.
    const auto selector = child(WC_COMBOBOXW, L"", {8, 20, 20, 40}, CBS_DROPDOWNLIST | WS_VSCROLL, TranslationServiceId);
    ShowWindow(selector, SW_HIDE);

    // Reordering and fallback selection stay in the service column.
    button(MoveTranslationServiceUp, L"↑", L"↑", {-74, 23, -46, 51});
    button(MoveTranslationServiceDown, L"↓", L"↓", {-40, 23, -12, 51});
    const auto count = profiles.entries.size() + (saved_service ? 0 : 1);
    // Presets occupy unused list space. They are actions, never entries in the
    // saved-service, default or fallback selectors.
    const int room = 298 - static_cast<int>(count) * 44;
    const int presets = saved_service ? std::clamp((room - 32) / 36, 0, static_cast<int>(std::size(templates))) : 0;
    const int list_bottom = presets ? 362 - presets * 36 - 32 : 362;
    const auto list = child(L"LISTBOX", L"", {6, 64, -6, list_bottom},
                            LBS_OWNERDRAWFIXED | LBS_HASSTRINGS | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP,
                            TranslationServiceListId);
    if (list) SendMessageW(list, LB_SETITEMHEIGHT, 0, units(44));
    // The selection denotes the item being edited. Only the stored default can be in use.
    service_rows_.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        auto& row = service_rows_.emplace_back(describe_service(i));
        if (!saved_service && i == selected_service_ && !service.name.empty()) row.title = service.name;
        auto name = row.title;
        if (i == profiles.primary) name += prefs_.label(L"（默认）", L" (default)");
        SendMessageW(selector, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
        if (list) {
            name += L" · ";
            name += row.state;
            SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
        }
    }
    SendMessageW(selector, CB_SETCURSEL, static_cast<WPARAM>(selected_service_), 0);
    if (list) SendMessageW(list, LB_SETCURSEL, static_cast<WPARAM>(selected_service_), 0);
    if (presets) {
        child(WC_STATICW, prefs_.label(L"快速添加", L"Quick setup"), {14, list_bottom, -12, list_bottom + 32},
              SS_CENTERIMAGE | SS_NOPREFIX, FormDetailId);
        for (int i = 0; i < presets; ++i) {
            const int y = list_bottom + 32 + i * 36;
            button(ServiceTemplateFirst + i, templates[i].zh, templates[i].en, {6, y + 1, -6, y + 35});
        }
    }
    button(AddTranslationService, L"新增", L"Add", {0, 480, -84, 512});
    button(RemoveTranslationService, L"移除", L"Remove", {-76, 480, -1, 512});
    EnableWindow(GetDlgItem(hwnd_, MoveTranslationServiceUp), saved_service && selected_service_ > 0);
    EnableWindow(GetDlgItem(hwnd_, MoveTranslationServiceDown), saved_service && selected_service_ + 1 < profiles.entries.size());
    EnableWindow(GetDlgItem(hwnd_, AddTranslationService), saved_service && profiles.entries.size() < translation_service_limit);
    EnableWindow(GetDlgItem(hwnd_, RemoveTranslationService), !saved_service || profiles.entries.size() > 1);
    ComPtr<IAccPropServices> acc;
    if (SUCCEEDED(msaa::create(acc.GetAddressOf()))) {
        if (list) acc->SetHwndPropStr(list, msaa::client_id, CHILDID_SELF, msaa::name, prefs_.label(L"翻译服务列表", L"Translation services"));
        if (const auto up = GetDlgItem(hwnd_, MoveTranslationServiceUp))
            acc->SetHwndPropStr(up, msaa::client_id, CHILDID_SELF, msaa::name, prefs_.label(L"上移服务", L"Move service up"));
        if (const auto dn = GetDlgItem(hwnd_, MoveTranslationServiceDown))
            acc->SetHwndPropStr(dn, msaa::client_id, CHILDID_SELF, msaa::name, prefs_.label(L"下移服务", L"Move service down"));
    }

    column_ = Column::Details;
    const auto heading = child(WC_STATICW, L"", {18, 20, -142, 47},
                               SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS, TranslationServiceHeading);
    SendMessageW(heading, WM_SETFONT, reinterpret_cast<WPARAM>(label_font_), FALSE);
    child(WC_STATICW, L"", {18, 49, -142, 70}, SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS, TranslationServiceSubtitle);
    button(DefaultTranslationService, L"设为默认", L"Set as default", {-134, 31, -16, 61});
    EnableWindow(GetDlgItem(hwnd_, DefaultTranslationService), saved_service && selected_service_ != profiles.primary);

    child(WC_STATICW, prefs_.label(L"服务预设", L"Preset"), {16, 88, 110, 116}, SS_CENTERIMAGE, ModelPresetLabel);
    button(LlmPresetMenu, L"自定义 / 中转站", L"Custom / relay", {116, 88, -16, 116});
    button(OpenProviderConsole, L"获取密钥", L"Get API key", {-104, 88, -16, 116});
    label(L"接口格式", L"API format", {16, 125, 110, 153});
    choice(TranslationProtocolId, {116, 125, -16, 359},
           {L"OpenAI Chat Completions", L"OpenAI Responses", L"Anthropic Messages", L"Google Gemini", L"DeepL", L"Azure Translator",
            prefs_.label(L"离线翻译", L"Offline translation"), prefs_.label(L"百度翻译", L"Baidu Translate"),
            prefs_.label(L"有道批量翻译", L"Youdao Batch Translation"), prefs_.label(L"腾讯云机器翻译 TMT", L"Tencent Cloud TMT"),
            prefs_.label(L"彩云小译", L"Caiyun Lingocloud"), prefs_.label(L"小牛翻译", L"NiuTrans"),
            prefs_.label(L"自定义 HTTP 翻译", L"Custom HTTP translation"),
            prefs_.label(L"Google 翻译（网页直连）", L"Google Translate (web)"),
            prefs_.label(L"DeepLX（自建服务）", L"DeepLX (self-hosted)")},
           static_cast<int>(profile.protocol));
    child(L"STATIC", L"", {16, 162, 110, 190}, SS_CENTERIMAGE, TranslationEndpointLabel);
    const auto url = child(L"EDIT", profile.endpoint.c_str(), {116, 162, -16, 190}, WS_TABSTOP | ES_AUTOHSCROLL,
        TranslationEndpoint, WS_EX_CLIENTEDGE);
    SendMessageW(url, EM_SETLIMITTEXT, translation_endpoint_limit, 0);
    child(L"STATIC", prefs_.label(L"Azure 区域", L"Azure region"), {16, 199, 110, 227}, SS_CENTERIMAGE, TranslationRegionLabel);
    const auto region = child(L"EDIT", profile.protocol == TranslationProtocol::Microsoft ? profile.region.c_str() : L"",
        {116, 199, -16, 227}, WS_TABSTOP | ES_AUTOHSCROLL,
        TranslationRegion, WS_EX_CLIENTEDGE);
    SendMessageW(region, EM_SETLIMITTEXT, translation_region_limit, 0);
    SendMessageW(region, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(L"eastus"));
    child(L"STATIC", prefs_.label(L"应用 ID", L"App ID"), {16, 199, 110, 227}, SS_CENTERIMAGE, TranslationAppIdLabel);
    const auto app_id = child(L"EDIT", profile.app_id.c_str(), {116, 199, -180, 227}, WS_TABSTOP | ES_AUTOHSCROLL,
        TranslationAppId, WS_EX_CLIENTEDGE);
    SendMessageW(app_id, EM_SETLIMITTEXT, translation_app_id_limit, 0);
    child(L"STATIC", prefs_.label(L"地域", L"Region"), {-172, 199, -122, 227}, SS_CENTERIMAGE, TranslationTmtRegionLabel);
    const auto tmt_region = child(L"EDIT", profile.protocol == TranslationProtocol::Tencent ? profile.region.c_str() : L"",
        {-118, 199, -16, 227}, WS_TABSTOP | ES_AUTOHSCROLL, TranslationTmtRegion, WS_EX_CLIENTEDGE);
    SendMessageW(tmt_region, EM_SETLIMITTEXT, translation_region_limit, 0);
    SendMessageW(tmt_region, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(L"ap-guangzhou"));
    child(L"STATIC", prefs_.label(L"JSON 模板", L"JSON template"), {16, 199, 110, 227}, SS_CENTERIMAGE, WebhookBodyLabel);
    const auto body = child(L"EDIT", profile.webhook_body.c_str(), {116, 199, -16, 227}, WS_TABSTOP | ES_AUTOHSCROLL,
        WebhookBody, WS_EX_CLIENTEDGE);
    SendMessageW(body, EM_SETLIMITTEXT, webhook_body_limit, 0);
    SendMessageW(body, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(webhook_default_body));
    child(L"STATIC", prefs_.label(L"API 密钥", L"API key"),
          {16, 199, 110, 227}, SS_CENTERIMAGE, TranslationKeyLabel);
    const auto key_edit = child(L"EDIT", key, {116, 199, -126, 227}, WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL,
        TranslationKey, WS_EX_CLIENTEDGE);
    // Keep an overflow character so a long paste cannot turn into a
    // truncated but otherwise valid credential.
    SendMessageW(key_edit, EM_SETLIMITTEXT, translation_key_limit + 1, 0);
    button(PasteTranslationKey, L"粘贴", L"Paste", {-118, 199, -66, 227});
    button(RevealTranslationKey, L"显示", L"Show", {-60, 199, -16, 227});
    child(L"STATIC", prefs_.label(L"模型名称", L"Model"), {16, 236, 110, 264}, SS_CENTERIMAGE, TranslationModelLabel);
    const auto model_edit = child(L"EDIT", profile.model.c_str(), {116, 236, -172, 264}, WS_TABSTOP | ES_AUTOHSCROLL,
        TranslationModel, WS_EX_CLIENTEDGE);
    SendMessageW(model_edit, EM_SETLIMITTEXT, translation_model_limit, 0);
    button(FetchTranslationModels, L"拉取", L"Fetch", {-164, 236, -96, 264});
    button(PickTranslationModel, L"选择…", L"Pick…", {-88, 236, -16, 264});
    button(ModelAdvanced, L"高级设置", L"Advanced", {106, 273, -128, 301});
    if (header_.accessibility)
        header_.accessibility->SetHwndPropStr(GetDlgItem(hwnd_, ModelAdvanced), msaa::client_id, CHILDID_SELF,
                                             msaa::description, prefs_.label(L"服务名称和请求头", L"Service name and request headers"));
    button(ClearTranslationKey, L"清除已存密钥", L"Clear key", {-116, 273, -16, 301});
    child(WC_STATICW, prefs_.label(L"服务名称", L"Service name"), {16, 310, 110, 338}, SS_CENTERIMAGE, TranslationNameLabel);
    const auto name_edit = child(L"EDIT", service.name.c_str(), {116, 310, -16, 338}, WS_TABSTOP | ES_AUTOHSCROLL,
        TranslationName, WS_EX_CLIENTEDGE);
    SendMessageW(name_edit, EM_SETLIMITTEXT, translation_name_limit, 0);
    SendMessageW(name_edit, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(prefs_.label(L"为服务命名", L"Name this service")));
    child(WC_STATICW, prefs_.label(L"请求头 JSON", L"JSON headers"), {16, 347, 114, 375}, SS_CENTERIMAGE, ModelHeadersLabel);
    const auto extra = child(WC_EDITW, headers, {116, 347, -16, 375}, WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL,
                             ModelHeaders, WS_EX_CLIENTEDGE);
    SendMessageW(extra, EM_SETLIMITTEXT, translation_key_limit + 1, 0);
    SendMessageW(extra, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(
        prefs_.label(L"留空保留，输入 {} 清除", L"Blank keeps headers, {} clears them")));
    child(L"STATIC", prefs_.label(L"响应路径", L"Response path"), {16, 310, 110, 338}, SS_CENTERIMAGE, WebhookPathLabel);
    const auto path = child(L"EDIT", profile.webhook_path.c_str(), {116, 310, -16, 338}, WS_TABSTOP | ES_AUTOHSCROLL,
        WebhookPath, WS_EX_CLIENTEDGE);
    SendMessageW(path, EM_SETLIMITTEXT, webhook_path_limit, 0);
    SendMessageW(path, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(L"data.*.text"));
    child(L"STATIC", prefs_.label(L"支持简体中文、英语、日语和韩语。将离线组件解压到 WSnip 程序旁，再安装所需语言包。",
          L"Supports English, Simplified Chinese, Japanese, and Korean. Extract the component beside WSnip and install the language packs you need."),
          {16, 162, -16, 264}, SS_LEFT, OfflineSetupHint);
    child(L"STATIC", L"", {16, 376, -16, 404}, SS_CENTERIMAGE, TranslationPrivacy);
    child(L"STATIC", prefs_.label(L"翻译时会发送原文。{{texts}} 将每段作为数组元素提交。",
        L"Translation sends source text. {{texts}} submits the blocks as a JSON array."),
        {16, 351, -16, 444}, SS_LEFT | SS_NOPREFIX, WebhookPrivacy);
    button(TestTranslation, L"测试连接", L"Test connection", {16, 467, 138, 497});
    check(TranslationEnabled, L"启用", L"Enabled", {148, 466, 250, 498}, profile.enabled);
    button(SaveTranslation, L"保存服务", L"Save service", {-124, 467, -16, 497});
    // The two-line status includes setup and recovery instructions. An ellipsis
    // style forces a single line and hides the action at the end of the message.
    child(L"STATIC", L"", {16, 404, -16, 448}, SS_LEFT | SS_NOPREFIX, TranslationStatus);
    layout_translation_form(profile.protocol);

    column_ = Column::Services;
    label(L"备用翻译服务", L"Backup service", {14, 376, -12, 400});
    const auto backup = child(WC_COMBOBOXW, L"", {12, 402, -12, 582}, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                              TranslationBackupId);
    populate_backup_choice(backup, prefs_);
    child(WC_STATICW, prefs_.label(L"首选服务失败时接收原文", L"Receives source on failure"),
          {14, 434, -10, 462}, SS_CENTERIMAGE | SS_ENDELLIPSIS, FormDetailId);
    saved_service_has_key_ = false;
    if (saved_service) {
        const auto& saved = profiles.entries[selected_service_].connection;
        // Read once when opening the form, never on each edit or to prefill a field.
        TranslationSecret secret;
        saved_service_has_key_ = load_translation_key(saved, secret) && !secret.value.empty();
        if (!saved_models_.matches(saved)) saved_models_ = {saved, read_cached_translation_models(saved)};
    }
    refresh_translation_model_controls();
    if (pending_models_) translation_status(L"正在拉取模型…", L"Fetching models…");
    else if (pending_test_) translation_status(L"正在测试连接…", L"Testing connection…");
    else translation_status(L"", L"");
}

void Settings::translation_status(const wchar_t* zh, const wchar_t* en) {
    const auto text = prefs_.label(zh, en);
    const auto status = GetDlgItem(hwnd_, TranslationStatus);
    const bool webhook_hint = !*text && chosen_translation_protocol(hwnd_) == TranslationProtocol::Webhook;
    ShowWindow(GetDlgItem(hwnd_, WebhookPrivacy), webhook_hint ? SW_SHOWNA : SW_HIDE);
    ShowWindow(status, webhook_hint ? SW_HIDE : SW_SHOWNA);
    SetWindowTextW(status, text);
    if (*text) NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, status, OBJID_CLIENT, CHILDID_SELF);
}

bool Settings::persist_translation_profiles(TranslationProfiles profiles) {
    if (!save_translation_profiles(profiles)) return false;
    prefs_.translation_profiles = std::move(profiles);
    SendMessageW(host_, translation_profiles_changed, 0, 0);
    return true;
}

void Settings::translation_command(int id) {
    if (selected_tab_ != 3 || closing_) return;
    if (id == ClearTranslationKey && !can_clear_translation_key(translation_form_connection())) return;
    cancel_translation_test();
    if (id == SaveTranslation) {
        if (auto service = read_translation_form(false)) {
            TranslationSecret key;
            if (read_translation_credential(service->connection, key))
                save_translation_service(std::move(*service), key.value);
        }
        return;
    }
    auto profiles = prefs_.translation_profiles;
    const auto count = profiles.entries.size();
    const bool existing = selected_service_ < count;
    if (id == TranslationBackupId) {
        const auto combo = GetDlgItem(hwnd_, TranslationBackupId);
        const auto selected = SendMessageW(combo, CB_GETCURSEL, 0, 0);
        if (selected < 0) return;
        const auto item = SendMessageW(combo, CB_GETITEMDATA, selected, 0);
        if (item < 0 || static_cast<size_t>(item) > count) return;
        if (!item) profiles.backup.reset();
        else {
            auto& chosen = profiles.entries[item - 1].connection;
            if (!check_model_access(chosen)) {
                populate_backup_choice(combo, prefs_);
                return;
            }
            profiles.backup = chosen.credential_scope;
        }
        if (!persist_translation_profiles(std::move(profiles))) {
            populate_backup_choice(combo, prefs_);
            translation_status(L"无法保存备用翻译服务。", L"Couldn't save the backup translation service.");
        } else translation_status(L"备用翻译服务设置已保存。", L"Backup translation setting saved.");
        return;
    }
    if (id == MoveTranslationServiceUp || id == MoveTranslationServiceDown) {
        if (!existing || count < 2) return;
        const bool up = id == MoveTranslationServiceUp;
        if ((up && selected_service_ == 0) || (!up && selected_service_ + 1 >= count)) return;
        const size_t target = up ? selected_service_ - 1 : selected_service_ + 1;
        std::swap(profiles.entries[selected_service_], profiles.entries[target]);
        if (profiles.primary == selected_service_) profiles.primary = target;
        else if (profiles.primary == target) profiles.primary = selected_service_;
        if (!persist_translation_profiles(std::move(profiles))) {
            translation_status(L"无法保存翻译服务顺序。", L"Couldn't save translation service order.");
            return;
        }
        selected_service_ = target;
        build(true);
        const int next_focus = (up && target > 0) || (!up && target + 1 < count) ? id : TranslationServiceListId;
        SetFocus(GetDlgItem(hwnd_, next_focus));
        translation_status(L"已更新翻译服务顺序。", L"Translation service order updated.");
        return;
    }
    if (id == AddTranslationService || service_template_button(id)) {
        if (!existing || count >= translation_service_limit) return;
        if (FAILED(CoCreateGuid(&translation_draft_scope_))) {
            translation_status(L"无法新增翻译服务。", L"Couldn't add the translation service.");
            return;
        }
        selected_service_ = count;
        clear_key_edit(hwnd_);
        NamedTranslationProfile draft;
        if (service_template_button(id)) {
            const auto& preset = templates[id - ServiceTemplateFirst];
            draft.name = prefs_.label(preset.zh, preset.en);
            draft.connection.protocol = preset.protocol;
            draft.connection.endpoint = preset.endpoint;
        }
        build(false, &draft);
        SetFocus(GetDlgItem(hwnd_, TranslationName));
        return;
    }
    if (id == RemoveTranslationService || id == DefaultTranslationService) {
        if (id == DefaultTranslationService) {
            if (!existing || selected_service_ == profiles.primary) return;
            if (!check_model_access(profiles.entries[selected_service_].connection)) return;
            profiles.primary = selected_service_;
        }
        std::optional<GUID> removed;
        if (id == RemoveTranslationService && existing) {
            if (count <= 1) return;
            removed = profiles.entries[selected_service_].connection.credential_scope;
            profiles.entries.erase(profiles.entries.begin() + static_cast<ptrdiff_t>(selected_service_));
            if (profiles.primary == selected_service_) profiles.primary = 0;
            else if (profiles.primary > selected_service_) --profiles.primary;
        }
        if (profiles.backup && (IsEqualGUID(*profiles.backup, profiles.default_service().connection.credential_scope) ||
            (removed && IsEqualGUID(*profiles.backup, *removed)))) profiles.backup.reset();
        const auto next = profiles.primary;
        if (existing && !persist_translation_profiles(std::move(profiles))) {
            translation_status(L"无法保存翻译服务配置。", L"Couldn't save the translation services.");
            return;
        }
        if (removed) clear_cached_translation_models(*removed);
        selected_service_ = next;
        if (id == RemoveTranslationService) clear_key_edit(hwnd_);
        build(id == DefaultTranslationService);
        SetFocus(GetDlgItem(hwnd_, TranslationServiceListId));
        if (id == DefaultTranslationService)
            translation_status(L"已切换默认翻译服务。", L"Default translation service changed.");
        return;
    }

    if (id != ClearTranslationKey || !existing) return;
    const auto& connection = profiles.entries[selected_service_].connection;
    if (clear_translation_key(connection)) {
        saved_service_has_key_ = false;
        pending_models_.reset();
        clear_key_edit(hwnd_);
        if (translation_uses_model(connection.protocol)) {
            clear_cached_translation_models(connection.credential_scope);
            draft_models_ = saved_models_ = {};
            // Refresh the list, subtitle and accessible names without
            // discarding model and endpoint edits.
            build(true);
            SetFocus(GetDlgItem(hwnd_, TranslationKey));
        } else refresh_translation_model_controls();
        if (translation_uses_model(connection.protocol))
            translation_status(L"已清除保存的密钥和请求头。", L"Saved key and headers cleared.");
        else translation_status(L"已清除翻译密钥。", L"The saved translation key was cleared.");
    } else translation_status(L"无法从凭据管理器清除密钥。", L"Couldn't clear the key from Credential Manager.");
}

std::optional<NamedTranslationProfile> Settings::read_translation_form(bool enable) {
    const auto& profiles = prefs_.translation_profiles;
    const auto count = profiles.entries.size();
    const bool existing = selected_service_ < count;
    auto connection = translation_form_connection();
    if (connection.protocol == TranslationProtocol::Offline) connection.endpoint.clear();
    wchar_t name[translation_name_limit + 1]{};
    GetDlgItemTextW(hwnd_, TranslationName, name, static_cast<int>(std::size(name)));
    const std::wstring_view caption(name);
    const auto first = caption.find_first_not_of(L" \t");
    const auto cleaned = first == caption.npos ? std::wstring_view{} : caption.substr(first, caption.find_last_not_of(L" \t") - first + 1);
    const auto reveal_name = [&] {
        if (translation_uses_model(connection.protocol) && !model_details_) {
            model_details_ = true;
            layout_translation_form(connection.protocol);
        }
        const auto edit = GetDlgItem(hwnd_, TranslationName);
        SetFocus(edit);
        SendMessageW(edit, EM_SETSEL, 0, -1);
    };
    if (!existing && cleaned.empty()) {
        translation_status(L"请填写服务名称。", L"Enter a service name.");
        reveal_name();
        return {};
    }
    const std::wstring title(cleaned);
    for (size_t i = 0; i < count; ++i) {
        if (i == selected_service_) continue;
        if (_wcsicmp(profiles.entries[i].display_name(prefs_.chinese()), title.c_str()) == 0) {
            translation_status(L"请输入不同的服务名称。", L"Choose a different service name.");
            reveal_name();
            return {};
        }
    }
    connection.enabled = enable || IsDlgButtonChecked(hwnd_, TranslationEnabled) == BST_CHECKED;
    if (connection.enabled && (!valid_translation_profile(connection) ||
        (connection.protocol == TranslationProtocol::Webhook && !valid_webhook_template(connection)))) {
        if (translation_uses_model(connection.protocol))
            translation_status(L"请输入有效的接口地址和模型名称。", L"Enter a valid endpoint URL and model name.");
        else if (connection.protocol == TranslationProtocol::Microsoft)
            translation_status(L"请核对接口地址和 Azure 区域。", L"Check the endpoint URL and Azure region.");
        else if (connection.protocol == TranslationProtocol::Tencent)
            translation_status(L"请核对接口地址、SecretId 和地域。", L"Check the endpoint URL, SecretId, and region.");
        else if (translation_uses_app_id(connection.protocol))
            translation_status(L"请核对接口地址和应用 ID。", L"Check the endpoint URL and app ID.");
        else if (connection.protocol == TranslationProtocol::Webhook)
            translation_status(L"请核对接口地址、JSON 模板和响应路径。", L"Check the URL, JSON template and response path.");
        else translation_status(L"请输入有效的接口地址。", L"Enter a valid endpoint URL.");
        return {};
    }
    if (!existing && (count >= translation_service_limit || IsEqualGUID(connection.credential_scope, GUID{}))) {
        translation_status(L"无法新增翻译服务。", L"Couldn't add the translation service.");
        return {};
    }
    return NamedTranslationProfile{title, std::move(connection)};
}

bool Settings::read_translation_credential(const TranslationProfile& connection, TranslationSecret& credential) {
    const auto read = [&](int id, TranslationSecret& field) {
        field.value.resize(translation_key_limit + 2);
        field.value.resize(GetDlgItemTextW(hwnd_, id, field.value.data(), static_cast<int>(field.value.size())));
    };
    if (!translation_uses_model(connection.protocol)) {
        read(TranslationKey, credential);
        if (credential.value.size() <= translation_key_limit) return true;
        translation_status(L"凭据过长，请核对后再试。", L"The credential is too long.");
        return false;
    }
    TranslationSecret key, extra;
    read(TranslationKey, key);
    if (!valid_translation_key(key.value)) {
        translation_status(L"请核对 API 密钥。", L"Check the API key.");
        return false;
    }
    read(ModelHeaders, extra);
    if (compose_model_credential(connection, key.value, extra.value, credential)) return true;
    model_details_ = true;
    layout_translation_form(connection.protocol);
    SetFocus(GetDlgItem(hwnd_, ModelHeaders));
    translation_status(L"请核对已存凭据和请求头 JSON。键和值须为字符串，密钥和请求头合计最多 1199 个字符。",
                       L"Check saved credentials and JSON headers. Use string values and up to 1199 characters with the key.");
    return false;
}

bool Settings::check_model_access(TranslationProfile& connection, std::wstring_view key, bool sample) {
    if (!translation_uses_model(connection.protocol)) return true;
    switch (model_access(connection, key)) {
    case ModelAccess::Ready:
        return true;
    case ModelAccess::RequiresKey:
        translation_status(L"此服务需要 API 密钥。", L"This service requires an API key.");
        return false;
    case ModelAccess::NeedsTest:
        if (!sample) {
            translation_status(L"此接口尚未验证。请点击“测试并启用”，仅发送示例文本。",
                               L"Choose Test and enable to verify this API with sample text.");
            return false;
        }
        // This copy belongs only to the pending fixed-text request. It is
        // stored only after a usable reply and a successful profile save.
        connection.keyless_check = keyless_model_check(connection, key);
        if (!connection.keyless_check.empty()) return true;
        break;
    case ModelAccess::CredentialsUnavailable: break;
    }
    translation_status(L"暂时无法验证凭据，请检查凭据管理器。", L"Couldn't verify credentials. Check Credential Manager.");
    return false;
}

void Settings::save_translation_service(NamedTranslationProfile service, std::wstring_view key, std::wstring test_summary) {
    const bool make_primary = !test_summary.empty();
    if (!key.empty() && !service.connection.keyless_check.empty() &&
        service.connection.keyless_check != keyless_model_check(service.connection, key))
        service.connection.keyless_check.clear();
    if (service.connection.enabled && !check_model_access(service.connection, key)) return;
    auto profiles = prefs_.translation_profiles;
    const auto connection = service.connection;
    const bool existing = selected_service_ < profiles.entries.size();
    const bool connection_changed = existing && !same_model_endpoint(profiles.entries[selected_service_].connection, connection);
    if (existing) profiles.entries[selected_service_] = std::move(service);
    else profiles.entries.push_back(std::move(service));
    if (make_primary) {
        profiles.primary = selected_service_;
        if (profiles.backup && IsEqualGUID(*profiles.backup, connection.credential_scope)) profiles.backup.reset();
    }

    TranslationSecret previous_key;
    if (!key.empty()) {
        if (!load_translation_key(connection, previous_key) || !save_translation_key(connection, key)) {
            if (connection.protocol == TranslationProtocol::Webhook)
                translation_status(L"请核对地址和令牌或 JSON 请求头。", L"Check the URL and the token or JSON headers.");
            else translation_status(L"无法保存密钥，请核对地址和密钥。", L"Couldn't save the key. Check the endpoint and API key.");
            SetFocus(GetDlgItem(hwnd_, TranslationKey));
            return;
        }
    }
    if (!persist_translation_profiles(std::move(profiles))) {
        const bool restored = key.empty() || (previous_key.value.empty() ? clear_translation_key(connection)
            : save_translation_key(connection, previous_key.value));
        if (restored) translation_status(L"无法保存翻译服务配置。", L"Couldn't save the translation services.");
        else translation_status(L"保存服务失败，无法恢复上一份密钥。", L"Couldn't save the service or restore its previous key.");
        return;
    }
    const bool had_draft_models = draft_models_.matches(connection) && !draft_models_.models.empty();
    if (connection_changed || (!key.empty() && previous_key.value != key)) {
        clear_cached_translation_models(connection.credential_scope);
        saved_models_ = {};
    }
    const bool models_saved = !had_draft_models || store_cached_translation_models(connection, draft_models_.models);
    const auto focus = GetFocus();
    const auto focus_id = focus && GetParent(focus) == hwnd_ ? GetDlgCtrlID(focus) : 0;
    build(false);
    if (GetActiveWindow() == hwnd_) {
        const auto preferred = GetDlgItem(hwnd_, make_primary ? (focus_id ? focus_id : TestTranslation) : SaveTranslation);
        SetFocus(preferred && IsWindowEnabled(preferred) ? preferred : GetDlgItem(hwnd_, TestTranslation));
    }
    if (make_primary) {
        if (!models_saved) test_summary += prefs_.label(L" · 未缓存模型列表", L" · Model list wasn't cached");
        translation_status(test_summary.c_str(), test_summary.c_str());
    } else if (models_saved) translation_status(L"翻译服务已保存。", L"Translation service saved.");
    else translation_status(L"服务已保存。模型列表未写入缓存。", L"Service saved. The model list couldn't be cached.");
}

TranslationProfile Settings::translation_form_connection() const {
    wchar_t endpoint[translation_endpoint_limit + 1]{};
    GetDlgItemTextW(hwnd_, TranslationEndpoint, endpoint, static_cast<int>(std::size(endpoint)));
    TranslationProfile connection;
    connection.protocol = chosen_translation_protocol(hwnd_);
    connection.endpoint = endpoint;
    const auto& services = prefs_.translation_profiles.entries;
    connection.credential_scope = selected_service_ < services.size()
        ? services[selected_service_].connection.credential_scope : translation_draft_scope_;
    if (translation_uses_app_id(connection.protocol)) {
        wchar_t app_id[translation_app_id_limit + 1]{};
        GetDlgItemTextW(hwnd_, TranslationAppId, app_id, static_cast<int>(std::size(app_id)));
        connection.app_id = app_id;
    }
    if (translation_uses_region(connection.protocol)) {
        wchar_t region[translation_region_limit + 1]{};
        const auto region_id = connection.protocol == TranslationProtocol::Tencent ? TranslationTmtRegion : TranslationRegion;
        GetDlgItemTextW(hwnd_, region_id, region, static_cast<int>(std::size(region)));
        connection.region = region;
    }
    if (connection.protocol == TranslationProtocol::Webhook) read_webhook_fields(hwnd_, connection);
    if (translation_uses_model(connection.protocol)) {
        wchar_t model[translation_model_limit + 1]{};
        GetDlgItemTextW(hwnd_, TranslationModel, model, static_cast<int>(std::size(model)));
        connection.model = model;
        if (selected_service_ < services.size()) {
            const auto& prior = services[selected_service_].connection;
            if (same_model_endpoint(prior, connection) && prior.model == connection.model)
                connection.keyless_check = prior.keyless_check;
        }
    }
    return connection;
}

bool Settings::can_clear_translation_key(const TranslationProfile& profile) const {
    const auto& services = prefs_.translation_profiles.entries;
    if (!saved_service_has_key_ || selected_service_ >= services.size()) return false;
    const auto& saved = services[selected_service_].connection;
    return saved.protocol == profile.protocol && IsEqualGUID(saved.credential_scope, profile.credential_scope) &&
           effective_translation_endpoint(saved) == effective_translation_endpoint(profile) &&
           (!translation_uses_app_id(saved.protocol) || saved.app_id == profile.app_id);
}

const std::vector<std::wstring>* Settings::translation_model_choices(const TranslationProfile& profile) const {
    if (draft_models_.matches(profile) && !draft_models_.models.empty()) return &draft_models_.models;
    if (has_credential_edits(hwnd_)) return nullptr;
    if (saved_models_.matches(profile) && !saved_models_.models.empty()) return &saved_models_.models;
    return nullptr;
}

void Settings::refresh_service_heading(const TranslationProfile& profile) {
    // The list shows saved services. The card describes the current edit,
    // including a preset selected while the name field is collapsed.
    if (selected_service_ >= service_rows_.size()) return;
    const auto& row = service_rows_[selected_service_];
    const auto& entries = prefs_.translation_profiles.entries;
    const auto* saved = selected_service_ < entries.size() ? &entries[selected_service_] : nullptr;
    wchar_t name[translation_name_limit + 1]{};
    GetDlgItemTextW(hwnd_, TranslationName, name, static_cast<int>(std::size(name)));
    const bool editing = !saved || saved->name != name || !same_model_endpoint(saved->connection, profile) ||
        (translation_uses_model(profile.protocol) && saved->connection.model != profile.model) ||
        (translation_uses_app_id(profile.protocol) && saved->connection.app_id != profile.app_id) ||
        (translation_uses_region(profile.protocol) && saved->connection.region != profile.region) ||
        (profile.protocol == TranslationProtocol::Webhook && (saved->connection.webhook_body != profile.webhook_body ||
                                                              saved->connection.webhook_path != profile.webhook_path)) ||
        saved->connection.enabled != (IsDlgButtonChecked(hwnd_, TranslationEnabled) == BST_CHECKED) || has_credential_edits(hwnd_);
    const auto fallback = saved ? prefs_.label(L"自定义接口", L"Custom API") : prefs_.label(L"新服务", L"New service");
    SetDlgItemTextW(hwnd_, TranslationServiceHeading, !editing ? row.title.c_str() : *name ? name : fallback);
    std::wstring subtitle;
    if (editing) {
        wchar_t protocol[96]{};
        GetDlgItemTextW(hwnd_, TranslationProtocolId, protocol, static_cast<int>(std::size(protocol)));
        subtitle = prefs_.label(L"未保存", L"Unsaved");
        subtitle += L"  ·  ";
        subtitle += profile.model.empty() ? protocol : profile.model.c_str();
    } else subtitle = row.detail + L"  ·  " + row.state;
    SetDlgItemTextW(hwnd_, TranslationServiceSubtitle, subtitle.c_str());
}

void Settings::refresh_translation_model_controls() {
    const auto profile = translation_form_connection();
    refresh_service_heading(profile);
    EnableWindow(GetDlgItem(hwnd_, ClearTranslationKey), can_clear_translation_key(profile));
    const bool supports_models = translation_uses_model(profile.protocol);
    const bool busy = pending_models_ || pending_test_;
    EnableWindow(GetDlgItem(hwnd_, FetchTranslationModels), supports_models && !busy);
    EnableWindow(GetDlgItem(hwnd_, PickTranslationModel), supports_models && !busy && translation_model_choices(profile));
    const auto& profiles = prefs_.translation_profiles;
    const auto& saved = profiles.default_service().connection;
    const bool active = selected_service_ == profiles.primary && saved.enabled &&
        (!supports_models || (!has_credential_edits(hwnd_) && same_model_endpoint(saved, profile) && saved.model == profile.model &&
                              model_access(profile) == ModelAccess::Ready));
    const auto title = pending_test_ ? prefs_.label(L"取消测试", L"Cancel test") : active
        ? prefs_.label(L"测试连接", L"Test connection") : prefs_.label(L"测试并启用", L"Test and enable");
    SetDlgItemTextW(hwnd_, TestTranslation, title);
    EnableWindow(GetDlgItem(hwnd_, TestTranslation), !pending_models_);
}

void Settings::edit_translation_model_connection() {
    pending_models_.reset();
    refresh_translation_model_controls();
    translation_status(L"", L"");
}

void Settings::cancel_translation_test() {
    if (!pending_test_) return;
    pending_test_.reset();
    refresh_translation_model_controls();
    translation_status(L"", L"");
}

void Settings::start_translation_test() {
    if (pending_models_) return;
    auto service = read_translation_form(true);
    if (!service) return;
    try {
        auto job = std::make_unique<PendingTranslationTest>();
        job->service = std::move(*service);
        if (!read_translation_credential(job->service.connection, job->key)) return;
        if (!check_model_access(job->service.connection, job->key.value, true)) return;
        const auto generation = ++translation_test_generation_;
        job->worker = std::jthread([window = hwnd_, state = job.get(), generation](std::stop_token stop) {
            TranslationTestResult outcome;
            const auto begin = std::chrono::steady_clock::now();
            try {
                outcome.result = translate_text(state->service.connection, L"Screenshot translation is ready.",
                    L"English", L"Simplified Chinese", stop, [&](std::wstring_view piece) { outcome.sample.append(piece); },
                    TextTask::Translate, state->key.value);
            } catch (...) {}
            if (stop.stop_requested()) return;
            outcome.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
            {
                std::lock_guard lock(state->mutex);
                state->outcome = std::move(outcome);
            }
            PostMessageW(window, translation_test_finished, generation, 0);
        });
        pending_test_ = std::move(job);
        translation_status(L"正在测试连接…", L"Testing connection…");
    } catch (...) {
        translation_status(L"暂时无法测试连接，请重试。", L"Couldn't start the test. Try again.");
    }
    refresh_translation_model_controls();
}

void Settings::finish_translation_test(WPARAM generation) {
    if (!pending_test_ || generation != translation_test_generation_ || selected_tab_ != 3 || closing_) return;
    TranslationTestResult outcome;
    {
        std::lock_guard lock(pending_test_->mutex);
        if (!pending_test_->outcome) return;
        outcome = std::move(*pending_test_->outcome);
    }
    auto job = std::move(pending_test_);
    refresh_translation_model_controls();
    const auto selected = SendDlgItemMessageW(hwnd_, TranslationServiceId, CB_GETCURSEL, 0, 0);
    if (selected < 0 || static_cast<size_t>(selected) != selected_service_) {
        translation_status(L"", L"");
        return;
    }
    switch (outcome.result.status) {
    case TranslateStatus::Complete: {
        const auto preview = service_test_excerpt(std::move(outcome.sample), 120);
        if (preview.empty()) {
            translation_status(L"服务未返回可用的示例译文。", L"The service returned no usable sample translation.");
            return;
        }
        const auto current = translation_form_connection();
        const auto& tested = job->service.connection;
        if (translation_uses_model(tested.protocol)) {
            TranslationSecret key;
            if (!read_translation_credential(current, key)) return;
            if (!same_model_endpoint(current, tested) || current.model != tested.model ||
                !IsEqualGUID(current.credential_scope, tested.credential_scope) || key.value != job->key.value) {
                translation_status(L"配置已更改，请重新测试。", L"Settings changed. Test again.");
                return;
            }
        }
        const auto& profiles = prefs_.translation_profiles;
        const auto& saved = profiles.default_service().connection;
        const bool was_active = selected_service_ == profiles.primary && saved.enabled &&
            (!translation_uses_model(tested.protocol) || (same_model_endpoint(current, saved) &&
             current.model == saved.model && model_access(saved) == ModelAccess::Ready));
        std::wstring summary = was_active ? prefs_.label(L"连通正常（", L"Connected (")
                                          : prefs_.label(L"已启用并设为默认（", L"Enabled as default (");
        summary += std::to_wstring(outcome.elapsed_ms) + prefs_.label(L" ms） · ", L" ms) · ") + preview;
        save_translation_service(std::move(job->service), job->key.value, std::move(summary));
        return;
    }
    case TranslateStatus::HttpError: {
        const auto code = std::to_wstring(outcome.result.http_status);
        if (translation_uses_model(job->service.connection.protocol) &&
            (outcome.result.http_status == 401 || outcome.result.http_status == 403)) {
            const auto zh = L"鉴权失败（HTTP " + code + L"），请检查 API 密钥或访问权限。";
            const auto en = L"Authentication failed (HTTP " + code + L"). Check your API key or access.";
            translation_status(zh.c_str(), en.c_str());
            return;
        }
        const auto zh = L"测试失败（HTTP " + code + L"）。";
        const auto en = L"Test failed (HTTP " + code + L").";
        translation_status(zh.c_str(), en.c_str());
        return;
    }
    case TranslateStatus::InvalidProfile: case TranslateStatus::Disabled:
        translation_status(L"请核对服务配置和密钥。", L"Check the service configuration and credentials.");
        return;
    case TranslateStatus::InvalidResponse:
        translation_status(L"服务未返回完整的示例译文。", L"The service returned no complete sample translation.");
        return;
    case TranslateStatus::Limit:
        translation_status(L"示例译文超出长度限制。", L"The sample translation exceeded the size limit.");
        return;
    case TranslateStatus::OfflineUnavailable:
        translation_status(L"请安装离线翻译组件和英语到简体中文的语言包。", L"Install offline translation and its English to Simplified Chinese pack.");
        return;
    case TranslateStatus::UnsupportedLanguage:
        translation_status(L"服务不支持从英语翻译到简体中文。", L"The service doesn't translate English to Simplified Chinese.");
        return;
    case TranslateStatus::Canceled:
        translation_status(L"测试已取消。", L"Test canceled.");
        return;
    case TranslateStatus::Network:
        translation_status(L"无法连接翻译服务。", L"Couldn't reach the translation service.");
        return;
    }
}

void Settings::start_translation_model_fetch() {
    if (pending_models_ || pending_test_) return;
    auto connection = translation_form_connection();
    if (!translation_uses_model(connection.protocol)) return;
    auto key = std::make_unique<TranslationSecret>();
    if (!read_translation_credential(connection, *key)) return;
    try {
        auto job = std::make_unique<PendingModels>();
        job->connection = std::move(connection);
        job->worker = std::jthread([window = hwnd_, state = job.get(), key = std::move(key)](std::stop_token stop) mutable {
            TranslationModelList outcome;
            try { outcome = fetch_translation_models(state->connection, key->value, stop); }
            catch (...) {}
            key.reset();
            if (stop.stop_requested()) return;
            {
                std::lock_guard lock(state->mutex);
                state->outcome = std::move(outcome);
            }
            PostMessageW(window, translation_models_finished, 0, 0);
        });
        pending_models_ = std::move(job);
        translation_status(L"正在拉取模型…", L"Fetching models…");
    } catch (...) {
        translation_status(L"暂时无法拉取模型，请重试。", L"Couldn't fetch models. Try again.");
    }
    refresh_translation_model_controls();
}

void Settings::finish_translation_model_fetch() {
    if (!pending_models_ || selected_tab_ != 3 || closing_) return;
    TranslationModelList outcome;
    {
        std::lock_guard lock(pending_models_->mutex);
        if (!pending_models_->outcome) return;
        outcome = std::move(*pending_models_->outcome);
    }
    auto connection = pending_models_->connection;
    pending_models_.reset();
    const auto profile = translation_form_connection();
    if (!same_model_endpoint(connection, profile) || !IsEqualGUID(profile.credential_scope, connection.credential_scope)) {
        refresh_translation_model_controls();
        return;
    }
    bool cached = true;
    if (outcome.result.status == ServiceStatus::Complete) {
        const auto& services = prefs_.translation_profiles.entries;
        // An unsaved header or key may select a different account on
        // the same server. Its list stays in the draft until Save.
        if (!has_credential_edits(hwnd_) && selected_service_ < services.size() &&
            same_model_endpoint(connection, services[selected_service_].connection)) {
            cached = store_cached_translation_models(connection, outcome.models);
            if (draft_models_.matches(connection)) draft_models_ = {};
            saved_models_ = {std::move(connection), std::move(outcome.models)};
        } else {
            draft_models_ = {std::move(connection), std::move(outcome.models)};
        }
    }
    refresh_translation_model_controls();
    switch (outcome.result.status) {
    case ServiceStatus::Complete:
        if (cached) translation_status(L"模型已拉取，可以打开选择列表。", L"Models fetched. Open the list to choose one.");
        else translation_status(L"模型已拉取，本次未写入缓存。", L"Models fetched. Couldn't save the list for next time.");
        break;
    case ServiceStatus::InvalidProfile:
        translation_status(L"请核对接口地址和 API Key。", L"Check the endpoint URL and API key.");
        break;
    case ServiceStatus::HttpError: {
        const auto code = std::to_wstring(outcome.result.http_status);
        const auto zh = L"拉取模型失败（HTTP " + code + L"）。可手填模型名。";
        const auto en = L"Couldn't fetch models (HTTP " + code + L"). Enter a model name manually.";
        translation_status(zh.c_str(), en.c_str());
        break;
    }
    case ServiceStatus::InvalidResponse:
        translation_status(L"未得到可用的模型列表，可手填模型名。", L"No usable model list. Enter a model name manually.");
        break;
    case ServiceStatus::Limit:
        translation_status(L"模型列表超过上限，可手填模型名。", L"Model list is too large. Enter a model name manually.");
        break;
    case ServiceStatus::Canceled: translation_status(L"", L""); break;
    default:
        translation_status(L"无法连接服务，可重试拉取模型。", L"Couldn't reach the service. Try fetching again.");
        break;
    }
}

void Settings::refresh_provider_console_button() {
    const auto btn = GetDlgItem(hwnd_, OpenProviderConsole);
    const auto picker = GetDlgItem(hwnd_, LlmPresetMenu);
    if (!btn || !picker) return;
    wchar_t url[translation_endpoint_limit + 1]{};
    GetDlgItemTextW(hwnd_, TranslationEndpoint, url, static_cast<int>(std::size(url)));
    const auto* preset = translation_uses_model(chosen_translation_protocol(hwnd_)) ? match_llm_preset(url) : nullptr;
    const auto custom = prefs_.label(L"自定义 / 中转站", L"Custom / relay");
    SetWindowTextW(picker, preset ? preset->short_name(prefs_.chinese()) : custom);
    if (header_.accessibility)
        header_.accessibility->SetHwndPropStr(picker, msaa::client_id, CHILDID_SELF, msaa::name,
                                             preset ? prefs_.label(preset->name_zh, preset->name_en) : custom);
    const bool link = preset && preset->console_url && *preset->console_url;
    EnableWindow(btn, link);
    ShowWindow(btn, link ? SW_SHOWNA : SW_HIDE);
    // Changing the endpoint can add or remove the key link while a draft
    // is being typed. Resize the picker without rebuilding any edits.
    const auto item = std::ranges::find(children_, picker, &Control::window);
    const int right = link ? -112 : -16;
    if (item != children_.end() && item->bounds.right != right) {
        item->bounds.right = right;
        if (!building_) layout_controls(true);
    }
}

void Settings::pick_llm_preset() {
    const auto btn = GetDlgItem(hwnd_, LlmPresetMenu);
    const auto menu = CreatePopupMenu();
    if (!menu) return;
    const auto domestic = CreatePopupMenu();
    const auto intl = CreatePopupMenu();
    const auto local = CreatePopupMenu();
    const auto presets = llm_presets();
    for (size_t i = 0; i < presets.size(); ++i) {
        const auto& p = presets[i];
        HMENU group_menu = p.group == LlmPresetGroup::Domestic ? domestic
                         : p.group == LlmPresetGroup::International ? intl : local;
        if (!group_menu) continue;
        AppendMenuW(group_menu, MF_STRING, static_cast<UINT_PTR>(i + 1), prefs_.chinese() ? p.name_zh : p.name_en);
    }
    if (domestic) AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(domestic), prefs_.label(L"国内主流模型", L"China providers"));
    if (intl) AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(intl), prefs_.label(L"国际主流与聚合网关", L"Global && gateways"));
    if (local) AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(local), prefs_.label(L"本地离线推理", L"Local inference"));
    RECT anchor{};
    if (btn) GetWindowRect(btn, &anchor);
    const auto choice = TrackPopupMenuEx(menu, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_NONOTIFY,
                                         anchor.left, anchor.bottom, hwnd_, nullptr);
    DestroyMenu(menu);
    if (choice == 0 || static_cast<size_t>(choice - 1) >= presets.size()) return;
    const auto& preset = presets[static_cast<size_t>(choice - 1)];
    cancel_translation_test();
    SetDlgItemTextW(hwnd_, TranslationName, prefs_.chinese() ? preset.name_zh : preset.name_en);
    SendDlgItemMessageW(hwnd_, TranslationProtocolId, CB_SETCURSEL, static_cast<WPARAM>(preset.protocol), 0);
    layout_translation_form(static_cast<TranslationProtocol>(preset.protocol));
    SetDlgItemTextW(hwnd_, TranslationEndpoint, preset.endpoint);
    SetDlgItemTextW(hwnd_, TranslationModel, preset.default_model);
    CheckDlgButton(hwnd_, TranslationEnabled, BST_CHECKED);
    clear_key_edit(hwnd_);
    edit_translation_model_connection();
    refresh_provider_console_button();
    SetFocus(GetDlgItem(hwnd_, preset.group == LlmPresetGroup::Local ? TranslationModel : TranslationKey));
    if (preset.group == LlmPresetGroup::Local)
        translation_status(L"已填入本地预设。请核对模型名称，本地服务无需密钥时可留空。",
                           L"Check the local model name. Leave the key blank if the server does not require one.");
    else if (!*preset.endpoint)
        translation_status(L"请填写接口地址和模型名称，按服务要求填写密钥。",
                           L"Enter the endpoint, model name and any key required by the service.");
    else translation_status(L"已填入预设，填写 API 密钥后点「保存服务」或「测试并启用」。",
                            L"Preset applied. Enter the API key, then choose Save service or Test and enable.");
}

void Settings::open_provider_console() {
    wchar_t url[translation_endpoint_limit + 1]{};
    GetDlgItemTextW(hwnd_, TranslationEndpoint, url, static_cast<int>(std::size(url)));
    if (const auto* preset = match_llm_preset(url); preset && preset->console_url && *preset->console_url) {
        ShellExecuteW(nullptr, L"open", preset->console_url, nullptr, nullptr, SW_SHOWNORMAL);
    }
}

void Settings::pick_translation_model() {
    if (pending_models_ || pending_test_) return;
    const auto profile = translation_form_connection();
    if (!translation_uses_model(profile.protocol)) return;
    const auto* models = translation_model_choices(profile);
    if (!models) return;
    wchar_t current[translation_model_limit + 1]{};
    GetDlgItemTextW(hwnd_, TranslationModel, current, static_cast<int>(std::size(current)));
    if (const auto model = choose_translation_model(hwnd_, prefs_, *models, current); !model.empty()) {
        SetDlgItemTextW(hwnd_, TranslationModel, model.c_str());
        SetFocus(GetDlgItem(hwnd_, TranslationModel));
        translation_status(L"已选模型。请保存服务。", L"Model selected. Save the service to use it.");
    }
}

bool Settings::model_settings_command(int id, int notice) {
    if (selected_tab_ != 3 || closing_) return false;
    switch (id) {
    case TranslationName: case TranslationEndpoint: case TranslationModel: case TranslationKey: case ModelHeaders:
    case TranslationAppId: case TranslationRegion: case TranslationTmtRegion: case WebhookBody: case WebhookPath:
        if (notice == EN_CHANGE) cancel_translation_test();
        break;
    case TranslationProtocolId:
        if (notice == CBN_SELCHANGE) cancel_translation_test();
        break;
    case TranslationEnabled:
        if (notice == BN_CLICKED) cancel_translation_test();
        break;
    default: break;
    }
    if ((id == TranslationEndpoint || id == TranslationAppId) && notice == EN_CHANGE) {
        clear_key_edit(hwnd_);
        edit_translation_model_connection();
        if (id == TranslationEndpoint) refresh_provider_console_button();
        return true;
    }
    if ((id == TranslationKey || id == ModelHeaders) && notice == EN_CHANGE) {
        if (id == TranslationKey) reveal_translation_key(false);
        draft_models_ = {};
        edit_translation_model_connection();
        return true;
    }
    if (id == TranslationModel && notice == EN_CHANGE) {
        refresh_translation_model_controls();
        translation_status(L"", L"");
        return true;
    }
    if ((notice == EN_CHANGE && (id == TranslationName || id == TranslationRegion || id == TranslationTmtRegion ||
                                 id == WebhookBody || id == WebhookPath)) ||
        (id == TranslationEnabled && notice == BN_CLICKED)) {
        refresh_service_heading(translation_form_connection());
        return true;
    }
    if (id == TranslationProtocolId && notice == CBN_SELCHANGE) {
        clear_key_edit(hwnd_);
        layout_translation_form(chosen_translation_protocol(hwnd_));
        edit_translation_model_connection();
        return true;
    }
    if (id == TranslationBackupId && notice == CBN_SELCHANGE) { translation_command(id); return true; }
    if (notice != BN_CLICKED) return false;
    if (service_template_button(id)) { translation_command(id); return true; }
    switch (id) {
    case ModelAdvanced:
        model_details_ = !model_details_;
        layout_translation_form(chosen_translation_protocol(hwnd_));
        return true;
    case PasteTranslationKey: {
        const auto edit = GetDlgItem(hwnd_, TranslationKey);
        reveal_translation_key(false);
        SetFocus(edit);
        TranslationSecret draft;
        switch (read_key_draft(hwnd_, draft)) {
        case PasteResult::Busy:
            translation_status(L"剪贴板正忙或内容已变，请重试。", L"Clipboard busy or changed. Try again.");
            break;
        case PasteResult::Invalid:
            translation_status(L"请复制一行长度合适的密钥。", L"Copy a single key within the length limit.");
            break;
        case PasteResult::Ready:
            SendMessageW(edit, EM_SETSEL, 0, -1);
            SendMessageW(edit, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(draft.value.c_str()));
            break;
        }
        return true;
    }
    case RevealTranslationKey:
        reveal_translation_key(SendDlgItemMessageW(hwnd_, TranslationKey, EM_GETPASSWORDCHAR, 0, 0) != 0);
        return true;
    case TestTranslation:
        if (pending_test_) {
            cancel_translation_test();
            translation_status(L"测试已取消。", L"Test canceled.");
        } else start_translation_test();
        return true;
    case FetchTranslationModels: start_translation_model_fetch(); return true;
    case PickTranslationModel: pick_translation_model(); return true;
    case LlmPresetMenu: pick_llm_preset(); return true;
    case OpenProviderConsole: open_provider_console(); return true;
    case MoveTranslationServiceUp: case MoveTranslationServiceDown:
    case AddTranslationService: case RemoveTranslationService: case DefaultTranslationService:
    case SaveTranslation: case ClearTranslationKey: translation_command(id); return true;
    default: return false;
    }
}

} // namespace wsnip::win
