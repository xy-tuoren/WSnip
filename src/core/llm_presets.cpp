#include "core/llm_presets.hpp"

#include <algorithm>
#include <array>
#include <cwctype>

namespace wsnip {
namespace {

constexpr std::array<LlmPreset, 28> kPresets{{
    // Domestic (12)
    {LlmPresetGroup::Domestic, LlmPresetProtocol::ChatCompletions,
     L"DeepSeek 官方", L"DeepSeek", L"https://api.deepseek.com/v1/chat/completions",
     L"deepseek-chat", L"https://platform.deepseek.com/api_keys", L"deepseek.com", nullptr, L"DeepSeek"},
    {LlmPresetGroup::Domestic, LlmPresetProtocol::ChatCompletions,
     L"智谱 BigModel · GLM", L"Zhipu BigModel (GLM)", L"https://open.bigmodel.cn/api/paas/v4/chat/completions",
     L"glm-4-flash", L"https://open.bigmodel.cn/usercenter/apikeys", L"bigmodel.cn", L"api.z.ai", L"智谱 GLM", L"Zhipu GLM"},
    {LlmPresetGroup::Domestic, LlmPresetProtocol::ChatCompletions,
     L"阿里云百炼 · 通义千问", L"Alibaba DashScope (Qwen)", L"https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions",
     L"qwen-turbo", L"https://bailian.console.aliyun.com/?apiKey=1", L"aliyuncs.com", nullptr, L"通义千问", L"Qwen"},
    {LlmPresetGroup::Domestic, LlmPresetProtocol::ChatCompletions,
     L"火山方舟 · 豆包", L"Volcengine Ark (Doubao)", L"https://ark.cn-beijing.volces.com/api/v3/chat/completions",
     L"doubao-1-5-lite-32k-250115", L"https://console.volcengine.com/ark/region:ark+cn-beijing/apiKey", L"volces.com", nullptr, L"豆包 · 火山方舟", L"Doubao"},
    {LlmPresetGroup::Domestic, LlmPresetProtocol::ChatCompletions,
     L"Kimi · 月之暗面", L"Kimi (Moonshot)", L"https://api.moonshot.cn/v1/chat/completions",
     L"moonshot-v1-8k", L"https://platform.moonshot.cn/console/api-keys", L"moonshot.cn", L"moonshot.ai", L"Kimi", L"Kimi"},
    {LlmPresetGroup::Domestic, LlmPresetProtocol::ChatCompletions,
     L"腾讯混元大模型", L"Tencent Hunyuan", L"https://api.hunyuan.cloud.tencent.com/v1/chat/completions",
     L"hunyuan-lite", L"https://console.cloud.tencent.com/hunyuan/api-key", L"hunyuan.cloud.tencent.com", L"hunyuan.tencentcloudapi.com", L"腾讯混元", L"Hunyuan"},
    {LlmPresetGroup::Domestic, LlmPresetProtocol::ChatCompletions,
     L"百度千帆 · 文心", L"Baidu Qianfan (ERNIE)", L"https://qianfan.baidubce.com/v2/chat/completions",
     L"ernie-speed-128k", L"https://console.bce.baidu.com/iam/#/iam/apikey/list", L"qianfan.baidubce.com", nullptr, L"百度千帆", L"Qianfan"},
    {LlmPresetGroup::Domestic, LlmPresetProtocol::ChatCompletions,
     L"MiniMax · 海螺 AI", L"MiniMax", L"https://api.minimaxi.com/v1/chat/completions",
     L"MiniMax-Text-01", L"https://platform.minimaxi.com/user-center/basic-information/interface-key", L"minimaxi.com", L"minimax.io", L"MiniMax"},
    {LlmPresetGroup::Domestic, LlmPresetProtocol::ChatCompletions,
     L"讯飞星火大模型", L"iFlytek Spark", L"https://spark-api-open.xf-yun.com/v1/chat/completions",
     L"lite", L"https://console.xfyun.cn/services/bm35", L"xf-yun.com", nullptr, L"讯飞星火"},
    {LlmPresetGroup::Domestic, LlmPresetProtocol::ChatCompletions,
     L"阶跃星辰 StepFun", L"StepFun", L"https://api.stepfun.com/v1/chat/completions",
     L"step-2-mini", L"https://platform.stepfun.com/interface-key", L"stepfun.com", nullptr, L"阶跃星辰"},
    {LlmPresetGroup::Domestic, LlmPresetProtocol::ChatCompletions,
     L"硅基流动 SiliconFlow", L"SiliconFlow", L"https://api.siliconflow.cn/v1/chat/completions",
     L"Qwen/Qwen3-8B", L"https://cloud.siliconflow.cn/account/ak", L"siliconflow.cn", L"siliconflow.com", L"硅基流动"},
    {LlmPresetGroup::Domestic, LlmPresetProtocol::ChatCompletions,
     L"魔搭社区 ModelScope", L"ModelScope", L"https://api-inference.modelscope.cn/v1/chat/completions",
     L"Qwen/Qwen2.5-72B-Instruct", L"https://modelscope.cn/my/myaccesstoken", L"modelscope.cn", nullptr, L"魔搭社区"},

    // International (13)
    {LlmPresetGroup::International, LlmPresetProtocol::ChatCompletions,
     L"OpenAI 官方", L"OpenAI", L"https://api.openai.com/v1/chat/completions",
     L"gpt-4o-mini", L"https://platform.openai.com/api-keys", L"api.openai.com", nullptr, L"OpenAI"},
    {LlmPresetGroup::International, LlmPresetProtocol::Anthropic,
     L"Anthropic Claude", L"Anthropic Claude", L"https://api.anthropic.com/v1/messages",
     L"claude-3-5-haiku-latest", L"https://console.anthropic.com/settings/keys", L"anthropic.com", nullptr, L"Claude", L"Claude"},
    {LlmPresetGroup::International, LlmPresetProtocol::Gemini,
     L"Google Gemini", L"Google Gemini", L"https://generativelanguage.googleapis.com/v1beta",
     L"gemini-2.5-flash", L"https://aistudio.google.com/app/apikey", L"generativelanguage.googleapis.com"},
    {LlmPresetGroup::International, LlmPresetProtocol::ChatCompletions,
     L"xAI Grok", L"xAI Grok", L"https://api.x.ai/v1/chat/completions",
     L"grok-3-mini", L"https://console.x.ai/", L"api.x.ai"},
    {LlmPresetGroup::International, LlmPresetProtocol::ChatCompletions,
     L"Groq", L"Groq", L"https://api.groq.com/openai/v1/chat/completions",
     L"llama-3.3-70b-versatile", L"https://console.groq.com/keys", L"api.groq.com"},
    {LlmPresetGroup::International, LlmPresetProtocol::ChatCompletions,
     L"Cerebras", L"Cerebras", L"https://api.cerebras.ai/v1/chat/completions",
     L"llama-3.3-70b", L"https://cloud.cerebras.ai/", L"api.cerebras.ai"},
    {LlmPresetGroup::International, LlmPresetProtocol::ChatCompletions,
     L"Mistral AI", L"Mistral AI", L"https://api.mistral.ai/v1/chat/completions",
     L"mistral-small-latest", L"https://console.mistral.ai/api-keys", L"api.mistral.ai"},
    {LlmPresetGroup::International, LlmPresetProtocol::ChatCompletions,
     L"OpenRouter", L"OpenRouter", L"https://openrouter.ai/api/v1/chat/completions",
     L"google/gemini-2.5-flash", L"https://openrouter.ai/settings/keys", L"openrouter.ai"},
    {LlmPresetGroup::International, LlmPresetProtocol::ChatCompletions,
     L"Together AI", L"Together AI", L"https://api.together.xyz/v1/chat/completions",
     L"meta-llama/Llama-3.3-70B-Instruct-Turbo", L"https://api.together.xyz/settings/api-keys", L"api.together.xyz"},
    {LlmPresetGroup::International, LlmPresetProtocol::ChatCompletions,
     L"Fireworks AI", L"Fireworks AI", L"https://api.fireworks.ai/inference/v1/chat/completions",
     L"accounts/fireworks/models/deepseek-v3", L"https://fireworks.ai/account/api-keys", L"api.fireworks.ai"},
    {LlmPresetGroup::International, LlmPresetProtocol::ChatCompletions,
     L"GitHub Models", L"GitHub Models", L"https://models.inference.ai.azure.com/chat/completions",
     L"gpt-4o-mini", L"https://github.com/settings/tokens", L"models.inference.ai.azure.com"},
    {LlmPresetGroup::International, LlmPresetProtocol::ChatCompletions,
     L"NVIDIA NIM", L"NVIDIA NIM", L"https://integrate.api.nvidia.com/v1/chat/completions",
     L"meta/llama-3.3-70b-instruct", L"https://build.nvidia.com/explore/discover", L"integrate.api.nvidia.com"},
    {LlmPresetGroup::International, LlmPresetProtocol::ChatCompletions,
     L"自定义 / 中转站", L"Custom / Proxy", L"",
     L"", nullptr, L""},

    // Local (3)
    {LlmPresetGroup::Local, LlmPresetProtocol::ChatCompletions,
     L"本地 Ollama", L"Local Ollama", L"http://127.0.0.1:11434/v1/chat/completions",
     L"qwen2.5:7b", nullptr, L":11434"},
    {LlmPresetGroup::Local, LlmPresetProtocol::ChatCompletions,
     L"本地 LM Studio", L"Local LM Studio", L"http://127.0.0.1:1234/v1/chat/completions",
     L"local-model", nullptr, L":1234"},
    {LlmPresetGroup::Local, LlmPresetProtocol::ChatCompletions,
     L"本地 vLLM / OpenAI 兼容", L"Local vLLM / OpenAI-compatible", L"http://127.0.0.1:8080/v1/chat/completions",
     L"default_model", nullptr, L":8080", nullptr, L"本地 vLLM", L"Local vLLM"},
}};

std::wstring lower_ascii(std::wstring_view text) {
    std::wstring out;
    out.reserve(text.size());
    for (wchar_t ch : text) {
        out.push_back(ch >= L'A' && ch <= L'Z' ? static_cast<wchar_t>(ch + (L'a' - L'A')) : ch);
    }
    return out;
}

bool parse_ipv4(std::wstring_view host, std::array<int, 4>& octets) {
    size_t pos = 0;
    for (int part = 0; part < 4; ++part) {
        if (pos >= host.size()) return false;
        int val = 0;
        int digits = 0;
        while (pos < host.size() && host[pos] >= L'0' && host[pos] <= L'9') {
            val = val * 10 + (host[pos] - L'0');
            if (val > 255) return false;
            ++digits;
            ++pos;
        }
        if (digits == 0 || digits > 3) return false;
        octets[static_cast<size_t>(part)] = val;
        if (part < 3) {
            if (pos >= host.size() || host[pos] != L'.') return false;
            ++pos;
        }
    }
    return pos == host.size();
}

bool starts_with_ci(std::wstring_view text, std::wstring_view prefix) {
    if (text.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        wchar_t a = text[i];
        wchar_t b = prefix[i];
        if (a >= L'A' && a <= L'Z') a = static_cast<wchar_t>(a + (L'a' - L'A'));
        if (b >= L'A' && b <= L'Z') b = static_cast<wchar_t>(b + (L'a' - L'A'));
        if (a != b) return false;
    }
    return true;
}

bool ends_with_ci(std::wstring_view text, std::wstring_view suffix) {
    if (text.size() < suffix.size()) return false;
    return starts_with_ci(text.substr(text.size() - suffix.size()), suffix);
}

size_t find_ci(std::wstring_view haystack, std::wstring_view needle, size_t from = 0) {
    if (needle.empty() || from + needle.size() > haystack.size()) return std::wstring_view::npos;
    for (size_t i = from; i + needle.size() <= haystack.size(); ++i) {
        if (starts_with_ci(haystack.substr(i, needle.size()), needle)) return i;
    }
    return std::wstring_view::npos;
}

std::wstring trim_leading_ws(std::wstring_view text) {
    size_t i = 0;
    while (i < text.size() && (text[i] == L' ' || text[i] == L'\t' || text[i] == L'\r' || text[i] == L'\n')) ++i;
    return std::wstring(text.substr(i));
}

} // namespace

std::span<const LlmPreset> llm_presets() { return kPresets; }

const LlmPreset* match_llm_preset(std::wstring_view endpoint) {
    const auto value = lower_ascii(endpoint);
    std::wstring_view url(value);
    while (!url.empty() && std::iswspace(url.front())) url.remove_prefix(1);
    while (!url.empty() && std::iswspace(url.back())) url.remove_suffix(1);
    if (url.starts_with(L"https://")) url.remove_prefix(8);
    else if (url.starts_with(L"http://")) url.remove_prefix(7);
    const auto authority = url.substr(0, url.find_first_of(L"/?#"));
    if (authority.empty() || authority.find_first_of(L"@\\ \t\r\n") != authority.npos) return nullptr;
    const auto close = authority.starts_with(L'[') ? authority.find(L']') : 0;
    if (close == authority.npos) return nullptr;
    const auto colon = authority.find(L':', close);
    auto host = authority.substr(0, colon);
    if (host.ends_with(L'.')) host.remove_suffix(1);
    if (host.empty() || host.starts_with(L'.') || host.find(L"..") != host.npos) return nullptr;
    std::wstring_view local_port;
    if (colon != authority.npos) {
        const auto port = authority.substr(colon + 1);
        if (port.empty() || port.size() > 5 ||
            !std::ranges::all_of(port, [](wchar_t c) { return c >= L'0' && c <= L'9'; }) ||
            (port.size() == 5 && port > L"65535")) return nullptr;
        if (is_private_lan_host(host)) local_port = authority.substr(colon);
    }
    const auto matches = [&](std::wstring_view suffix) {
        return host == suffix || (host.size() > suffix.size() && host.ends_with(suffix) &&
            host[host.size() - suffix.size() - 1] == L'.');
    };
    for (const auto& preset : kPresets) {
        if (!preset.host_hint || !*preset.host_hint) continue;
        if (preset.group == LlmPresetGroup::Local) {
            if (local_port == preset.host_hint) return &preset;
        } else if (matches(preset.host_hint) || (preset.alternate_host && matches(preset.alternate_host))) return &preset;
    }
    return nullptr;
}

bool is_private_lan_host(std::wstring_view host) {
    if (host.empty()) return false;
    const auto low = lower_ascii(host);
    if (low == L"localhost" || low == L"127.0.0.1" || low == L"::1" || low == L"[::1]" || low == L"0.0.0.0") {
        return true;
    }
    if (ends_with_ci(low, L".local") || ends_with_ci(low, L".lan") || ends_with_ci(low, L".internal")) {
        return low.size() > 5;
    }
    std::array<int, 4> ip{};
    if (parse_ipv4(low, ip)) {
        if (ip[0] == 127) return true;
        if (ip[0] == 10) return true;
        if (ip[0] == 192 && ip[1] == 168) return true;
        if (ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) return true;
    }
    return false;
}

std::wstring normalize_llm_endpoint_path(LlmPresetProtocol protocol, std::wstring_view path) {
    if (protocol == LlmPresetProtocol::Gemini) return std::wstring(path);
    std::wstring clean(path);
    if (clean.empty()) clean = L"/";
    // Strip trailing slashes except root.
    while (clean.size() > 1 && clean.back() == L'/') clean.pop_back();
    if (clean.find(L'?') != std::wstring::npos) return clean;

    const auto low = lower_ascii(clean);
    const bool ends_version = (low == L"/") || ends_with_ci(low, L"/v1") || ends_with_ci(low, L"/v2") ||
                              ends_with_ci(low, L"/v3") || ends_with_ci(low, L"/v4") || ends_with_ci(low, L"/openai/v1");
    if (!ends_version) return clean;

    const bool root = (clean == L"/");
    switch (protocol) {
    case LlmPresetProtocol::ChatCompletions:
        return root ? L"/v1/chat/completions" : (clean + L"/chat/completions");
    case LlmPresetProtocol::Responses:
        return root ? L"/v1/responses" : (clean + L"/responses");
    case LlmPresetProtocol::Anthropic:
        return root ? L"/v1/messages" : (clean + L"/messages");
    case LlmPresetProtocol::Gemini:
        break;
    }
    return clean;
}

std::wstring strip_llm_thinking_tags(std::wstring_view text) {
    ThinkingTagFilter filter;
    auto out = filter.push(text);
    out += filter.flush();
    return out;
}

std::wstring ThinkingTagFilter::push(std::wstring_view chunk) {
    buffer_.append(chunk);
    std::wstring out;

    while (!buffer_.empty()) {
        if (inside_think_) {
            const size_t close_think = find_ci(buffer_, L"</think>");
            const size_t close_thought = find_ci(buffer_, L"</thought>");
            size_t close_pos = std::wstring_view::npos;
            size_t close_len = 0;
            if (close_think != std::wstring_view::npos && (close_thought == std::wstring_view::npos || close_think < close_thought)) {
                close_pos = close_think;
                close_len = 8;
            } else if (close_thought != std::wstring_view::npos) {
                close_pos = close_thought;
                close_len = 10;
            }
            if (close_pos != std::wstring_view::npos) {
                buffer_.erase(0, close_pos + close_len);
                inside_think_ = false;
                if (!emitted_visible_) buffer_ = trim_leading_ws(buffer_);
                continue;
            }
            // Keep only a possible partial closing tag tail (at most 9 chars for "</thought").
            if (buffer_.size() > 9) buffer_.erase(0, buffer_.size() - 9);
            break;
        }

        // Not inside thinking block: scan for opening <think>/<thought> or orphan closing tags.
        const size_t lt = buffer_.find(L'<');
        if (lt == std::wstring::npos) {
            out.append(buffer_);
            if (!buffer_.empty()) emitted_visible_ = true;
            buffer_.clear();
            break;
        }
        if (lt > 0) {
            out.append(buffer_, 0, lt);
            emitted_visible_ = true;
            buffer_.erase(0, lt);
        }

        const auto rem = std::wstring_view(buffer_);
        if (starts_with_ci(rem, L"<think>")) {
            buffer_.erase(0, 7);
            inside_think_ = true;
            continue;
        }
        if (starts_with_ci(rem, L"<thought>")) {
            buffer_.erase(0, 9);
            inside_think_ = true;
            continue;
        }
        if (starts_with_ci(rem, L"</think>")) {
            buffer_.erase(0, 8);
            if (!emitted_visible_) buffer_ = trim_leading_ws(buffer_);
            continue;
        }
        if (starts_with_ci(rem, L"</thought>")) {
            buffer_.erase(0, 10);
            if (!emitted_visible_) buffer_ = trim_leading_ws(buffer_);
            continue;
        }

        // Could `rem` be an incomplete prefix of one of the 4 tags?
        constexpr std::array<std::wstring_view, 4> tags{L"<think>", L"<thought>", L"</think>", L"</thought>"};
        bool maybe_prefix = false;
        for (const auto tag : tags) {
            if (rem.size() < tag.size() && starts_with_ci(tag, rem)) {
                maybe_prefix = true;
                break;
            }
        }
        if (maybe_prefix) break;

        // Literal '<' that cannot start any think tag.
        out.push_back(buffer_.front());
        emitted_visible_ = true;
        buffer_.erase(0, 1);
    }
    return out;
}

std::wstring ThinkingTagFilter::flush() {
    std::wstring out;
    if (!inside_think_ && !buffer_.empty()) {
        out = std::move(buffer_);
    }
    buffer_.clear();
    inside_think_ = false;
    return out;
}

} // namespace wsnip
