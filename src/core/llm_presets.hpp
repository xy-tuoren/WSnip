#pragma once

#include <span>
#include <string>
#include <string_view>

namespace wsnip {

enum class LlmPresetGroup { Domestic, International, Local };

// Matches TranslationProtocol ordinals (ChatCompletions=0, Responses=1, Anthropic=2, Gemini=3).
enum class LlmPresetProtocol { ChatCompletions = 0, Responses = 1, Anthropic = 2, Gemini = 3 };

struct LlmPreset {
    LlmPresetGroup group;
    LlmPresetProtocol protocol;
    const wchar_t* name_zh;
    const wchar_t* name_en;
    const wchar_t* endpoint;
    const wchar_t* default_model;
    const wchar_t* console_url; // nullptr for local engines
    const wchar_t* host_hint;   // DNS suffix or local port including the colon
    const wchar_t* alternate_host{};
    const wchar_t* short_zh{};
    const wchar_t* short_en{};

    // The preset picker is narrower than the menu. Never shorten a saved
    // service name, the menu entry or the accessible name.
    constexpr const wchar_t* short_name(bool chinese) const {
        if (chinese) return short_zh ? short_zh : name_zh;
        return short_en ? short_en : name_en;
    }
};

// All 28 curated LLM presets matching MSnip's LLMQuickPreset catalog.
std::span<const LlmPreset> llm_presets();

// Reverse-match a configured endpoint URL to a known preset (e.g. for "Get API key").
const LlmPreset* match_llm_preset(std::wstring_view endpoint);

// Returns true for loopback, RFC1918 private LAN IPs (10/8, 172.16/12, 192.168/16),
// 0.0.0.0, and local-network host suffixes (.local, .lan, .internal).
bool is_private_lan_host(std::wstring_view host);

// Auto-complete standard base paths when a user enters a provider base URL
// (e.g. "/v1" -> "/v1/chat/completions", "/v1/responses", or "/v1/messages").
std::wstring normalize_llm_endpoint_path(LlmPresetProtocol protocol, std::wstring_view path);

// Strip <think>...</think>, <thought>...</thought>, and orphan closing tags from final LLM text.
std::wstring strip_llm_thinking_tags(std::wstring_view text);

// Streaming-safe incremental filter that strips <think>...</think> and <thought>...</thought>
// blocks while emitting visible text as early as safely possible.
class ThinkingTagFilter {
public:
    std::wstring push(std::wstring_view chunk);
    std::wstring flush();

private:
    std::wstring buffer_;
    bool inside_think_{};
    bool emitted_visible_{};
};

} // namespace wsnip
