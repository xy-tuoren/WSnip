#include "win/speech_playback.hpp"

#include <elscore.h>
#include <elssrvc.h>
#include <sapi.h>

#include <algorithm>
#include <bit>
#include <cwchar>
#include <string>

namespace wsnip::win {
namespace {
using Microsoft::WRL::ComPtr;

std::wstring detect_language(std::wstring_view text) {
    struct Module {
        HMODULE handle{LoadLibraryExW(L"elscore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)};
        ~Module() { if (handle) FreeLibrary(handle); }
    } module;
    if (!module.handle) return {};
    const auto get_services = std::bit_cast<decltype(&MappingGetServices)>(GetProcAddress(module.handle, "MappingGetServices"));
    const auto free_services = std::bit_cast<decltype(&MappingFreeServices)>(GetProcAddress(module.handle, "MappingFreeServices"));
    const auto recognize = std::bit_cast<decltype(&MappingRecognizeText)>(GetProcAddress(module.handle, "MappingRecognizeText"));
    const auto free_bag = std::bit_cast<decltype(&MappingFreePropertyBag)>(GetProcAddress(module.handle, "MappingFreePropertyBag"));
    if (!get_services || !free_services || !recognize || !free_bag) return {};

    GUID detector = ELS_GUID_LANGUAGE_DETECTION;
    MAPPING_ENUM_OPTIONS options{};
    options.Size = sizeof(options);
    options.pGuid = &detector;
    struct Services {
        decltype(&MappingFreeServices) release;
        MAPPING_SERVICE_INFO* value{};
        ~Services() { if (value) release(value); }
    } services{free_services};
    DWORD count{};
    if (FAILED(get_services(&options, &services.value, &count)) || !count || services.value->OnlineOnly) return {};

    // The detector only needs a sample. Keep synthesis independent of detector availability.
    text = text.substr(0, 768);
    if (IS_HIGH_SURROGATE(text.back())) text.remove_suffix(1);
    if (text.empty()) return {};
    struct Bag {
        decltype(&MappingFreePropertyBag) release;
        MAPPING_PROPERTY_BAG value{};
        bool populated{};
        ~Bag() { if (populated) release(&value); }
    } bag{free_bag};
    bag.value.Size = sizeof(bag.value);
    bag.populated = recognize(services.value, text.data(), static_cast<DWORD>(text.size()), 0, nullptr, &bag.value) == S_OK;
    if (!bag.populated) return {};
    if (!bag.value.dwRangesCount) return {};
    const auto& range = bag.value.prgResultRanges[0];
    if (!range.pData || range.dwDataSize < sizeof(wchar_t)) return {};
    const std::wstring_view tags{static_cast<const wchar_t*>(range.pData), range.dwDataSize / sizeof(wchar_t)};
    return std::wstring(tags.substr(0, tags.find(L'\0')));
}

LANGID language_id(const wchar_t* tag) {
    if (wcscmp(tag, L"zh-Hans") == 0 || wcscmp(tag, L"zh") == 0 || wcscmp(tag, L"lzh") == 0) tag = L"zh-CN";
    if (wcscmp(tag, L"zh-Hant") == 0) tag = L"zh-TW";
    if (wcscmp(tag, L"yue-HK") == 0 || wcscmp(tag, L"yue") == 0) tag = L"zh-HK";
    return LANGIDFROMLCID(LocaleNameToLCID(tag, 0));
}

int voice_match(ISpObjectToken& token, LANGID requested) {
    ComPtr<ISpDataKey> attributes;
    if (FAILED(token.OpenKey(SPTOKENKEY_ATTRIBUTES, attributes.GetAddressOf()))) return 0;
    wchar_t* tags{};
    if (FAILED(attributes->GetStringValue(L"Language", &tags)) || !tags) return 0;
    int match = 0;
    const auto primary = PRIMARYLANGID(requested);
    for (const auto* cursor = tags; *cursor;) {
        wchar_t* end{};
        const auto value = std::wcstoul(cursor, &end, 16);
        if (end == cursor || (*end != L'\0' && *end != L';')) break;
        if (value == requested) { match = 2; break; }
        // Desktop Chinese voices can represent different scripts or spoken languages.
        if (value <= 0xffff && PRIMARYLANGID(static_cast<LANGID>(value)) == primary && primary != LANG_CHINESE) match = 1;
        cursor = *end ? end + 1 : end;
    }
    CoTaskMemFree(tags);
    return match;
}

std::wstring voice_display_name(ISpObjectToken& token) {
    wchar_t* desc{};
    if (SUCCEEDED(token.GetStringValue(nullptr, &desc)) && desc) {
        std::wstring result(desc);
        CoTaskMemFree(desc);
        return result;
    }
    ComPtr<ISpDataKey> attributes;
    if (SUCCEEDED(token.OpenKey(SPTOKENKEY_ATTRIBUTES, attributes.GetAddressOf())) &&
        SUCCEEDED(attributes->GetStringValue(L"Name", &desc)) && desc) {
        std::wstring result(desc);
        CoTaskMemFree(desc);
        return result;
    }
    return {};
}

ComPtr<ISpObjectToken> find_voice(ISpVoice& voice, LANGID language, std::wstring_view preferred_name) {
    ComPtr<ISpObjectTokenCategory> category;
    ComPtr<IEnumSpObjectTokens> tokens;
    const bool enumerated =
        SUCCEEDED(CoCreateInstance(__uuidof(SpObjectTokenCategory), nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(category.GetAddressOf()))) &&
        SUCCEEDED(category->SetId(SPCAT_VOICES, FALSE)) &&
        SUCCEEDED(category->EnumTokens(nullptr, nullptr, tokens.GetAddressOf()));

    if (!preferred_name.empty() && enumerated) {
        for (ComPtr<ISpObjectToken> candidate; tokens->Next(1, candidate.ReleaseAndGetAddressOf(), nullptr) == S_OK;) {
            if (_wcsicmp(voice_display_name(*candidate.Get()).c_str(), std::wstring(preferred_name).c_str()) == 0) {
                if (!language || voice_match(*candidate.Get(), language) > 0) return candidate;
                break;
            }
        }
        tokens->Reset();
    }
    if (!language) return nullptr;

    ComPtr<ISpObjectToken> best;
    voice.GetVoice(best.GetAddressOf());
    int rank = best ? voice_match(*best.Get(), language) : 0;
    if (rank == 2) return best;
    if (!rank) best.Reset();
    if (!enumerated) return best;
    for (ComPtr<ISpObjectToken> candidate; tokens->Next(1, candidate.ReleaseAndGetAddressOf(), nullptr) == S_OK;) {
        const int match = voice_match(*candidate.Get(), language);
        if (match > rank) { best = candidate; rank = match; }
        if (rank == 2) break;
    }
    return best;
}
} // namespace

std::vector<std::wstring> enumerate_speech_voices() {
    std::vector<std::wstring> names;
    ComPtr<ISpObjectTokenCategory> category;
    ComPtr<IEnumSpObjectTokens> tokens;
    if (FAILED(CoCreateInstance(__uuidof(SpObjectTokenCategory), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(category.GetAddressOf()))) ||
        FAILED(category->SetId(SPCAT_VOICES, FALSE)) ||
        FAILED(category->EnumTokens(nullptr, nullptr, tokens.GetAddressOf()))) {
        return names;
    }
    for (ComPtr<ISpObjectToken> token; tokens->Next(1, token.ReleaseAndGetAddressOf(), nullptr) == S_OK;) {
        auto name = voice_display_name(*token.Get());
        if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end()) {
            names.push_back(std::move(name));
        }
    }
    return names;
}

SpeechPlayback::SpeechPlayback() = default;
SpeechPlayback::~SpeechPlayback() { stop(); }

SpeechStart SpeechPlayback::start(HWND window, UINT event_message, std::wstring_view text, const wchar_t* language,
                                  std::wstring_view preferred_voice) {
    stop();
    const auto first = text.find_first_not_of(L" \t\r\n");
    if (first == text.npos) return SpeechStart::Empty;
    const std::wstring utterance(text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1));
    const auto detected = language ? std::wstring{} : detect_language(utterance);
    const auto preferred = language_id(language ? language : detected.c_str());

    ComPtr<ISpVoice> voice;
    if (FAILED(CoCreateInstance(__uuidof(SpVoice), nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(voice.GetAddressOf())))) return SpeechStart::Failed;
    if ((preferred && (!detected.empty() || language)) || !preferred_voice.empty()) {
        const LANGID target_lang = (!detected.empty() || language) ? preferred : 0;
        const auto token = find_voice(*voice.Get(), target_lang, preferred_voice);
        if (!token && target_lang) return SpeechStart::NoVoice;
        if (token && FAILED(voice->SetVoice(token.Get()))) return SpeechStart::Failed;
    }

    constexpr auto end_event = SPFEI(SPEI_END_INPUT_STREAM);
    if (FAILED(voice->SetNotifyWindowMessage(window, event_message, 0, 0)) ||
        FAILED(voice->SetInterest(end_event, end_event)) ||
        FAILED(voice->Speak(utterance.c_str(), SPF_ASYNC | SPF_IS_NOT_XML, &stream_))) return SpeechStart::Failed;
    voice_ = std::move(voice);
    return SpeechStart::Started;
}

SpeechEnd SpeechPlayback::receive_events() {
    if (!voice_) return SpeechEnd::Pending;
    SPEVENT event{};
    HRESULT result{};
    while ((result = voice_->GetEvents(1, &event, nullptr)) == S_OK) {
        if (event.elParamType == SPET_LPARAM_IS_POINTER || event.elParamType == SPET_LPARAM_IS_STRING)
            CoTaskMemFree(reinterpret_cast<void*>(event.lParam));
        if ((event.elParamType == SPET_LPARAM_IS_OBJECT || event.elParamType == SPET_LPARAM_IS_TOKEN) && event.lParam)
            reinterpret_cast<IUnknown*>(event.lParam)->Release();
        if (event.eEventId != SPEI_END_INPUT_STREAM || event.ulStreamNum != stream_) continue;
        SPVOICESTATUS status{};
        const bool failed = FAILED(voice_->GetStatus(&status, nullptr)) || FAILED(status.hrLastResult);
        voice_.Reset();
        return failed ? SpeechEnd::Failed : SpeechEnd::Complete;
    }
    if (FAILED(result)) { stop(); return SpeechEnd::Failed; }
    return SpeechEnd::Pending;
}

void SpeechPlayback::stop() noexcept {
    if (!voice_) return;
    voice_->Speak(nullptr, SPF_ASYNC | SPF_PURGEBEFORESPEAK, nullptr);
    voice_.Reset();
}

} // namespace wsnip::win
