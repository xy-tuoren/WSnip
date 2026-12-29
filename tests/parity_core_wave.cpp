#include "core/annotation_curve.hpp"
#include "core/annotation_edit.hpp"
#include "core/audio_timeline.hpp"
#include "core/backdrop_beautifier.hpp"
#include "core/clipboard_path.hpp"
#include "core/document.hpp"
#include "core/external_copy_guard.hpp"
#include "core/hotkey_double_tap.hpp"
#include "core/llm_presets.hpp"
#include "core/selection_action_bar.hpp"
#include "core/snap_glide.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>

namespace {

int failures = 0;

void check(bool condition, const char* label) {
    if (!condition) {
        std::cerr << "FAIL: " << label << "\n";
        ++failures;
    }
}

void test_snap_spring_and_glide() {
    using namespace wsnip;
    SnapSpring spring;
    spring.reset(Rect{-1920, -100, -1000, 600});
    const Rect target{-1600, 50, -800, 750};
    bool gliding = true;
    double prev_left = spring.rect.left;
    int steps = 0;
    while (gliding && steps < 120) {
        gliding = spring.step(target, 1.0 / 120.0);
        // Zero overshoot: left moves monotonically toward target.left (-1600).
        check(spring.rect.left >= prev_left - 0.01 && spring.rect.left <= target.left + 0.01,
              "SnapSpring moves monotonically without overshoot (negative desktop coords)");
        prev_left = spring.rect.left;
        ++steps;
    }
    check(!gliding, "SnapSpring settles within 1 second");
    check(spring.rect.to_rect() == target, "SnapSpring settles exactly on target rect");

    // Mid-flight retargeting preserves velocity continuity.
    spring.reset(Rect{0, 0, 200, 200});
    check(spring.step(Rect{400, 0, 600, 200}, 1.0 / 60.0), "mid-flight first step glides");
    const double vel_before = spring.v_left;
    check(vel_before > 0.0, "velocity builds toward first target");
    check(spring.step(Rect{500, 100, 750, 350}, 1.0 / 60.0), "retargeting continues gliding smoothly");

    // Glide duration policy.
    const RectF a{100, 100, 300, 260};
    const RectF b{160, 120, 420, 320};
    check(!snap_glide_duration(a, b, SnapGlideKind::Hover, true, 0.0).has_value(),
          "reduce_motion disables glide");
    check(!snap_glide_duration(a, b, SnapGlideKind::Hover, false, 600.0).has_value(),
          "fast pointer bypasses hover glide");
    const auto hover_dur = snap_glide_duration(a, b, SnapGlideKind::Hover, false, 120.0);
    check(hover_dur.has_value() && *hover_dur >= 0.042 && *hover_dur <= 0.068,
          "slow hover produces 42-68ms glide");
    const auto tier_dur = snap_glide_duration(a, b, SnapGlideKind::TierChange, false, 900.0);
    check(tier_dur.has_value() && *tier_dur >= 0.070 && *tier_dur <= 0.110,
          "tier change glides regardless of pointer speed");
    const auto mid = snap_glide_frame(a, b, 0.5);
    check(mid.left > (a.left + b.left) * 0.5, "quartic ease-out advances past midpoint at 0.5");
    check(snap_glide_frame(a, b, 1.0) == b, "glide frame at 1.0 equals exact target");
}

void test_backdrop_beautifier() {
    using namespace wsnip;
    check(next_backdrop_style(BackdropStyle::None) == BackdropStyle::OceanAurora, "next backdrop None -> OceanAurora");
    check(next_backdrop_style(BackdropStyle::NoirCarbon) == BackdropStyle::None, "next backdrop wraps to None");
    check(backdrop_is_light(BackdropStyle::CleanStudio) && !backdrop_is_light(BackdropStyle::OceanAurora),
          "CleanStudio is light backdrop");
    check(backdrop_padding_dip(100, 100) == 32, "small screenshot clamps padding to 32 DIP");
    check(backdrop_padding_dip(2000, 1200) == 68, "large screenshot clamps padding to 68 DIP");

    // Solid opaque green test card (BGRA: 0xff22cc44).
    Image src(120, 80, 0xff22cc44u);
    const auto none_res = apply_backdrop_beautifier(src, BackdropStyle::None, 96);
    check(none_res.image.width() == 120 && none_res.image.height() == 80, "BackdropStyle::None is pass-through");

    const auto aurora = apply_backdrop_beautifier(src, BackdropStyle::OceanAurora, 96);
    check(aurora.image.width() == 120 + 64 && aurora.image.height() == 80 + 64, "96 DPI balanced 32px padding");
    check(aurora.card_rect == Rect{32, 32, 152, 112}, "card rect centered inside padded canvas");
    // Top-left pixel matches OceanAurora stop 0 (0x4338CA -> 0xff4338ca).
    const uint32_t tl = aurora.image.row(0)[0];
    const uint32_t br = aurora.image.row(aurora.image.height() - 1)[aurora.image.width() - 1];
    check(tl == 0xff4338cau, "top-left corner matches OceanAurora start stop");
    check(br == 0xff0ea5e9u, "bottom-right corner matches OceanAurora end stop");
    // Center of card preserves original opaque green pixel verbatim.
    const uint32_t center = aurora.image.row(72)[92];
    check(center == 0xff22cc44u, "inner card pixels preserved verbatim");
    // Pixel right below card center is darkened by soft drop shadow compared to an unshadowed symmetric point.
    const uint32_t below = aurora.image.row(aurora.card_rect.bottom + 8)[aurora.image.width() / 2];
    const unsigned below_b = below & 0xffu;
    const unsigned br_b = br & 0xffu;
    check(below_b < br_b, "drop shadow darkens area beneath card");

    // 16:9 aspect expansion.
    const auto wide = apply_backdrop_beautifier(src, BackdropStyle::WarmSunset, 144, 0, BackdropAspectRatio::Ratio16x9);
    const double actual_ratio = static_cast<double>(wide.image.width()) / wide.image.height();
    check(std::abs(actual_ratio - 16.0 / 9.0) < 0.02, "16:9 aspect ratio expansion accurate");

    // Stop token cancels promptly.
    std::stop_source stop;
    stop.request_stop();
    const auto cancelled = apply_backdrop_beautifier(src, BackdropStyle::EmeraldMist, 96, 0, BackdropAspectRatio::Auto, stop.get_token());
    check(cancelled.image.width() == src.width(), "cancelled stop_token exits immediately");
}

void test_relative_paths_and_editor_jump() {
    using namespace wsnip;
    // Source location parsing (Unix, GitHub, MSVC formats).
    const auto loc1 = parse_source_location(L":42:10");
    check(loc1 && loc1->line == 42 && loc1->column == 10, "parse :line:col");
    const auto loc2 = parse_source_location(L"#L18-L25");
    check(loc2 && loc2->line == 18 && loc2->column == 1, "parse #L18-L25 range jumps to first line");
    const auto loc3 = parse_source_location(L"(108, 7)");
    check(loc3 && loc3->line == 108 && loc3->column == 7, "parse MSVC (line, col)");
    check(!parse_source_location(L":50-10").has_value(), "reject inverted range :50-10");

    // Split MSVC path(line,col)
    const auto msvc_split = split_source_location(L"src/win/overlay.cpp(128, 4)");
    check(msvc_split.path == L"src/win/overlay.cpp" && msvc_split.location == L"(128, 4)",
          "split_source_location handles MSVC (line, col)");

    // Editor URI construction & encoding.
    const auto vsc = editor_jump_url(L"C:\\Users\\Alice\\My Repo\\src\\app#1.cpp", {42, 7}, L"Code.exe");
    check(vsc == L"vscode://file/C:/Users/Alice/My%20Repo/src/app%231.cpp:42:7",
          "VS Code URI encodes spaces and # safely");
    const auto cur = editor_jump_url(L"D:\\work\\main.cpp", {10, 1}, L"C:\\App\\Cursor.exe");
    check(cur == L"cursor://file/D:/work/main.cpp:10:1", "Cursor URI from full exe path");
    const auto jb = editor_jump_url(L"C:\\repo\\foo.cpp", {99, 3}, L"clion64.exe");
    check(jb == L"clion://open?file=C:/repo/foo.cpp&line=99&column=3", "CLion JetBrains URI");
    check(editor_jump_url(L"\\\\server\\share\\a.cpp", {1, 1}, L"Code.exe").empty(),
          "UNC path rejected for editor jump");
    check(editor_jump_url(L"C:\\repo\\foo.cpp", {1, 1}, L"notepad.exe").empty(),
          "unknown editor returns empty jump URI");

    // Relative path parser.
    const auto r1 = parse_selection_relative_path(L"`src/win/app.cpp:42:5`,");
    check(r1 && r1->path == L"src/win/app.cpp" && r1->location == L":42:5",
          "relative path parses code path with location and wrappers");
    const auto r2 = parse_selection_relative_path(L"CMakeLists.txt");
    check(r2 && r2->path == L"CMakeLists.txt" && r2->location.empty(), "bare special filename accepted");
    const auto r3 = parse_selection_relative_path(L"overlay.hpp");
    check(r3 && r3->path == L"overlay.hpp", "bare allowlisted extension accepted");
    check(!parse_selection_relative_path(L"hello").has_value(), "plain word rejected");
    check(!parse_selection_relative_path(L"https://example.com/a.cpp").has_value(), "URL rejected");
    check(!parse_selection_relative_path(L"C:\\abs\\a.cpp").has_value(), "absolute path rejected as relative");
    check(!parse_selection_relative_path(L"src/../secret.txt").has_value(), "mid-path traversal rejected");

    // Relative path resolution against candidate workspace roots.
    const std::vector<std::wstring> roots{L"C:\\code\\WSnip"};
    const SelectionPathProbeFn mock_probe = [](std::wstring_view path) -> std::optional<SelectionPathProbe> {
        if (path == L"C:\\code\\WSnip\\src\\win\\app.cpp") {
            return SelectionPathProbe{false, false, std::wstring(path)};
        }
        if (path == L"C:\\code\\WSnip\\scripts\\run.ps1") {
            return SelectionPathProbe{false, false, std::wstring(path)};
        }
        return std::nullopt;
    };
    const auto resolved = resolve_selection_relative_path(*r1, roots, mock_probe);
    check(resolved && resolved->path == L"C:\\code\\WSnip\\src\\win\\app.cpp" &&
              resolved->source_location == L":42:5" && !resolved->is_executable_or_restricted,
          "relative path resolves against workspace root and keeps source_location");

    const auto actions = resolve_selection_actions(L"src/win/app.cpp:42:5", default_selection_actions(), resolved);
    check(!actions.empty() && actions[0].kind == ResolvedActionKind::OpenFile &&
              actions[0].source_location == L":42:5",
          "resolved OpenFile action preserves source_location");

    const auto r_ps1 = parse_selection_relative_path(L"scripts/run.ps1");
    check(r_ps1.has_value(), "ps1 relative path parsed");
    const auto resolved_ps1 = resolve_selection_relative_path(*r_ps1, roots, mock_probe);
    check(resolved_ps1 && resolved_ps1->is_executable_or_restricted && resolved_ps1->source_location.empty(),
          "restricted script marked restricted and clears source_location");
}

void test_double_tap_detector() {
    using namespace wsnip;
    HotKeyDoubleTapDetector det(300, 380);
    constexpr uint32_t vk_lshift = 0xA0u;
    constexpr uint32_t vk_lctrl = 0xA2u;
    constexpr uint32_t mod_shift = DoubleTapCombo::mod_shift;
    constexpr uint32_t mod_ctrl = DoubleTapCombo::mod_control;

    // The global hook gets the state BEFORE the event. The shortcut
    // recorder receives ordinary window messages with the new state.
    for (const auto key : {0xA0u, 0xA1u, 0xA2u, 0xA3u, 0xA4u, 0xA5u, 0x10u, 0x11u, 0x12u}) {
        HotKeyDoubleTapDetector hook;
        const auto mod = DoubleTapCombo::single_modifier_mask_for_vk(key);
        uint64_t time = 0;
        int count = 0;
        for (const bool down : {true, false, true, false}) {
            const auto after = DoubleTapCombo::modifiers_after_hook(key, down, [&](uint32_t vk) {
                check(vk != key, "never poll the key being delivered to the hook");
                return !down && (vk == key || (vk < 0xA0 && DoubleTapCombo::single_modifier_mask_for_vk(vk) == mod));
            });
            check(after == (down ? mod : 0u), "derive the new modifier state from the pending event");
            const auto step = hook.feed_modifier_event(key, down, after, time);
            if (step.kind == DoubleTapModifierResult::Kind::DoubleTapped) {
                ++count;
                check(!down && step.combo.modifiers == mod, "fire only on the final matching key release");
            }
            time += 50;
        }
        check(count == 1, "each supported left, right and generic modifier fires one global double tap");
        if (key >= 0xA0) check(DoubleTapCombo::modifiers_after_hook(key, false, [key](uint32_t vk) {
            return vk == (key ^ 1u);
        }) == mod, "releasing one side keeps the other side held");
    }
    check(DoubleTapCombo::modifiers_after_hook('C', true, [](uint32_t vk) { return vk == 0x11 || vk == 0x5B; }) ==
          (mod_ctrl | DoubleTapCombo::mod_win), "a Windows-key chord cannot trigger the Ctrl-only shortcut");

    // Clean double-tap Left Shift.
    auto r = det.feed_modifier_event(vk_lshift, true, mod_shift, 1000);
    check(r.kind == DoubleTapModifierResult::Kind::None, "first shift down");
    // Auto-repeat while holding shouldn't reset down_ms or cancel.
    r = det.feed_modifier_event(vk_lshift, true, mod_shift, 1080);
    check(r.kind == DoubleTapModifierResult::Kind::None, "auto-repeat ignored safely");
    r = det.feed_modifier_event(vk_lshift, false, 0, 1120);
    check(r.kind == DoubleTapModifierResult::Kind::FirstTapCompleted && r.modifier == mod_shift,
          "first shift tap completes");
    r = det.feed_modifier_event(vk_lshift, true, mod_shift, 1260);
    check(r.kind == DoubleTapModifierResult::Kind::None, "second shift down");
    r = det.feed_modifier_event(vk_lshift, false, 0, 1340);
    check(r.kind == DoubleTapModifierResult::Kind::DoubleTapped &&
              r.combo.is_modifier_only() && r.combo.modifiers == mod_shift && r.combo.double_tap,
          "second shift up fires modifier double-tap");

    // Third tap does not immediately double-fire (starts fresh).
    r = det.feed_modifier_event(vk_lshift, true, mod_shift, 1400);
    r = det.feed_modifier_event(vk_lshift, false, 0, 1450);
    check(r.kind == DoubleTapModifierResult::Kind::FirstTapCompleted, "triple-tap resets cleanly");

    // Hold too long (> 300ms) is rejected.
    det.cancel_pending();
    det.feed_modifier_event(vk_lctrl, true, mod_ctrl, 2000);
    r = det.feed_modifier_event(vk_lctrl, false, 0, 2400);
    check(r.kind == DoubleTapModifierResult::Kind::None, "long modifier hold rejected");

    // Chord double-tap: Ctrl+C x2 captures first-tap clipboard sequence.
    det.cancel_pending();
    auto c1 = det.feed_chord_key_down('C', mod_ctrl, false, 3000, 77);
    check(!c1.combo.has_value(), "first Ctrl+C arms pending chord");
    auto crep = det.feed_chord_key_down('C', mod_ctrl, true, 3050, 78);
    check(!crep.combo.has_value(), "repeat Ctrl+C ignored");
    auto c2 = det.feed_chord_key_down('C', mod_ctrl, false, 3220, 79);
    check(c2.combo.has_value() && c2.combo->vk == 'C' && c2.combo->modifiers == mod_ctrl &&
              c2.combo->double_tap && c2.first_tap_clipboard_seq == 77u,
          "second Ctrl+C fires double-tap chord with first clipboard sequence");

    // Interval too slow (> 380ms) does not trigger.
    det.feed_chord_key_down('C', mod_ctrl, false, 4000, 80);
    auto c_slow = det.feed_chord_key_down('C', mod_ctrl, false, 4500, 81);
    check(!c_slow.combo.has_value(), "slow interval does not double-tap");
}

void test_llm_presets_and_thinking_filter() {
    using namespace wsnip;
    const auto presets = llm_presets();
    check(presets.size() == 28, "all 28 curated LLM presets exist");
    const auto* deepseek = match_llm_preset(L"https://api.deepseek.com/v1/chat/completions");
    check(deepseek != nullptr && std::wstring_view(deepseek->default_model) == L"deepseek-chat",
          "reverse match DeepSeek preset");
    const auto* ollama = match_llm_preset(L"http://192.168.1.50:11434/v1");
    check(ollama != nullptr && ollama->group == LlmPresetGroup::Local,
          "reverse match Ollama preset by port");
    check(match_llm_preset(L"https://example.invalid/v1") == nullptr, "unknown host returns null preset");
    for (const auto endpoint : {L"https://relay.example:11434", L"https://api.openai.com.example/v1",
                                L"https://relay.example/api.openai.com", L"https://10.0.0.1.example:1234/v1",
                                L"https://relay.example/path?port=:8080", L"https://minimax-proxy.example",
                                L"https://notdeepseek.com", L"https://api.openai.com@relay.example/v1",
                                L"http://localhost:114340/", L"file:///tmp/api.openai.com"})
        check(!match_llm_preset(endpoint), "Never classify a relay from a provider substring, path or public port");
    for (const auto& preset : presets) {
        if (!*preset.endpoint) continue;
        check(match_llm_preset(preset.endpoint) == &preset, "Each provider matches its own canonical endpoint");
    }
    check(match_llm_preset(L"https://API.DEEPSEEK.COM.:443/v1") == deepseek &&
          match_llm_preset(L"api.deepseek.com/v1") == deepseek &&
          match_llm_preset(L"http://[::1]:11434/v1") == ollama &&
          match_llm_preset(L"https://api.moonshot.ai") == match_llm_preset(L"https://api.moonshot.cn"),
          "Respect host boundaries, IPv6 loopback, alternate provider hosts and explicit ports");

    check(is_private_lan_host(L"localhost"), "localhost is private");
    check(is_private_lan_host(L"127.0.0.1"), "127.0.0.1 is private");
    check(is_private_lan_host(L"10.0.0.5"), "10/8 is private");
    check(is_private_lan_host(L"172.16.0.1") && is_private_lan_host(L"172.31.255.254"), "172.16-31 is private");
    check(!is_private_lan_host(L"172.32.0.1") && !is_private_lan_host(L"172.15.0.1"), "172 outside /12 is public");
    check(is_private_lan_host(L"192.168.1.100"), "192.168/16 is private");
    check(is_private_lan_host(L"macbook.local") && is_private_lan_host(L"gpu.lan"), ".local/.lan are private");
    check(!is_private_lan_host(L"example.com") && !is_private_lan_host(L"8.8.8.8"), "public hosts rejected");

    check(normalize_llm_endpoint_path(LlmPresetProtocol::ChatCompletions, L"/v1") == L"/v1/chat/completions",
          "normalize chat /v1 path");
    check(normalize_llm_endpoint_path(LlmPresetProtocol::ChatCompletions, L"/") == L"/v1/chat/completions",
          "normalize chat root path");
    check(normalize_llm_endpoint_path(LlmPresetProtocol::Responses, L"/v1/") == L"/v1/responses",
          "normalize responses /v1/ path");
    check(normalize_llm_endpoint_path(LlmPresetProtocol::Anthropic, L"/v1") == L"/v1/messages",
          "normalize anthropic /v1 path");
    check(normalize_llm_endpoint_path(LlmPresetProtocol::ChatCompletions, L"/v1/chat/completions") == L"/v1/chat/completions",
          "already complete path stays unchanged");

    check(strip_llm_thinking_tags(L"<think>internal reasoning</think>\nHello world") == L"Hello world",
          "strip <think> block and leading whitespace");
    check(strip_llm_thinking_tags(L"<thought>plan A</thought>Answer") == L"Answer",
          "strip <thought> block");
    check(strip_llm_thinking_tags(L"orphan</think>Result") == L"orphanResult",
          "strip orphan closing tag");
    check(strip_llm_thinking_tags(L"a < b && c > d") == L"a < b && c > d",
          "preserve literal angle brackets");

    // Incremental split-chunk streaming across tag boundaries.
    ThinkingTagFilter stream;
    std::wstring acc;
    for (const auto* piece : {L"<thi", L"nk>sec", L"ret</th", L"ink>\n\nHi ", L"<3"}) {
        acc += stream.push(piece);
    }
    acc += stream.flush();
    check(acc == L"Hi <3", "incremental ThinkingTagFilter handles split tags and literal '<'");
}

void test_audio_timeline_headroom() {
    using namespace wsnip;
    AudioTimeline timeline;
    timeline.set_output_scale(0.55f);
    const std::array<int16_t, 4> a{20000, -20000, 30000, -30000};
    const std::array<int16_t, 4> b{20000, -20000, 30000, -30000};
    timeline.mix(0, a);
    timeline.mix(0, b);
    std::array<int16_t, 4> out{};
    check(timeline.read(2, out) == 4 && out[0] == 22000 && out[1] == -22000 && out[2] == 32767 && out[3] == -32768,
          "headroom scaling prevents clipping on dual loud audio streams");
}

void test_number_pointer_tail() {
    using namespace wsnip;
    Document doc;
    Mark badge;
    badge.tool = Tool::Number;
    badge.from = {100, 100};
    badge.to = {180, 140};
    badge.size = 14.0f;
    badge.number = 1;
    const auto b = badge.bounds();
    check(b.contains({100, 100}) && b.contains({180, 140}), "Number pointer tail expands mark bounds");
    doc.push(badge);
    check(doc.hit({100, 100}, 4) == 0, "Hit test catches number badge center");
    check(doc.hit({140, 120}, 4) == 0, "Hit test catches number pointer tail shaft");
    check(!doc.hit({50, 50}, 4).has_value(), "Hit test ignores points outside number badge & tail");
}

void test_pin_arrow_nudge() {
    using namespace wsnip;
    const Rect primary{0, 0, 1920, 1040};
    const Rect pin{100, 200, 300, 320};
    // 1px fine nudge and 10px coarse nudge.
    check(nudged_pin_frame(pin, {1, -1}, primary, 48) == Rect{101, 199, 301, 319},
          "1px pin arrow nudge lands exactly without snapping");
    check(nudged_pin_frame(pin, {-10, 10}, primary, 48) == Rect{90, 210, 290, 330},
          "Shift+arrow 10px nudge moves cleanly");
    // Top edge clamps to work area top; left/right/bottom keep 48px reachable strip.
    check(nudged_pin_frame({100, 4, 300, 124}, {0, -10}, primary, 48) == Rect{100, 0, 300, 120},
          "Pin nudging upward clamps at work area top");
    check(nudged_pin_frame({-150, 200, 50, 320}, {-20, 0}, primary, 48) == Rect{-152, 200, 48, 320},
          "Pin nudging left keeps at least 48px draggable strip");
    check(nudged_pin_frame({1870, 200, 2070, 320}, {20, 0}, primary, 48) == Rect{1872, 200, 2072, 320},
          "Pin nudging right keeps at least 48px draggable strip");
    check(nudged_pin_frame({100, 990, 300, 1110}, {0, 20}, primary, 48) == Rect{100, 992, 300, 1112},
          "Pin nudging down keeps at least 48px draggable strip");
    // Tiny pin smaller than min_visible_edge stays fully inside work area.
    check(nudged_pin_frame({2, 20, 26, 38}, {-10, 0}, primary, 48) == Rect{0, 20, 24, 38},
          "Tiny pin smaller than min_visible_edge clamps at work area edge");
    // Negative-coordinate dual monitor work-area union allows smooth seam crossing.
    const Rect dual = unite(Rect{-1920, -40, 0, 1040}, primary);
    check(nudged_pin_frame({-5, 200, 195, 320}, {10, 0}, dual, 48) == Rect{5, 200, 205, 320},
          "Pin nudging crosses negative-to-primary dual-monitor seam smoothly");
    check(nudged_pin_frame({-5, 200, 195, 320}, {-10, 0}, dual, 48) == Rect{-15, 200, 185, 320},
          "Pin nudging crosses into negative-coordinate monitor smoothly");
    // Empty inputs handled gracefully.
    check(nudged_pin_frame({}, {1, 0}, primary, 48).empty(), "Empty pin frame stays empty");
    check(nudged_pin_frame(pin, {5, -3}, {}, 48) == Rect{105, 197, 305, 317},
          "Empty work area falls back to unclamped offset");
}

void test_external_copy_guard_and_terminal_path() {
    using namespace wsnip;
    // 1. Terminal clipboard path quoting (MSnip #90).
    check(format_terminal_clipboard_path(LR"(C:\Users\alice\Temp\WSnip-2026-12-26-800x600.png)") ==
              LR"(C:\Users\alice\Temp\WSnip-2026-12-26-800x600.png)",
          "Plain terminal path without spaces or metacharacters stays unquoted");
    check(format_terminal_clipboard_path(LR"(C:\Users\alice\Temp\My Shot 800x600.png)") ==
              LR"("C:\Users\alice\Temp\My Shot 800x600.png")",
          "Terminal path with spaces is wrapped in double quotes");
    check(format_terminal_clipboard_path(LR"(C:\Temp\shot(1)&2.png)") == LR"("C:\Temp\shot(1)&2.png")",
          "Terminal path with shell metacharacters is wrapped in double quotes");
    check(format_terminal_clipboard_path(L"").empty(), "Empty terminal path stays empty");

    // 2. ExternalCopyGuard (MSnip #64, #95).
    ExternalCopyGuard guard;
    // Drag followed by injected Ctrl+C within 1s with rapid <40ms chord is swallowed.
    guard.on_mouse_down(false, false);
    guard.on_mouse_drag(1000, false);
    guard.on_mouse_up(1050, false);
    guard.on_ctrl_change(true, false, 1200);
    check(guard.should_ignore_copy(1208, true), "Ignore post-drag injected Ctrl+C rapid chord");
    check(!guard.should_ignore_copy(1208, false), "Always honor genuine physical keyboard Ctrl+C");

    // Injected Ctrl+C without prior Ctrl down within 1s is swallowed.
    guard.reset();
    guard.on_mouse_down(true, false); // double-click
    guard.on_mouse_up(2000, false);
    check(guard.should_ignore_copy(2350, true), "Ignore post-double-click injected Ctrl+C");
    // Single click shortly after drag does NOT clear previous selection timestamp.
    guard.on_mouse_down(false, false);
    guard.on_mouse_up(2400, false);
    check(guard.should_ignore_copy(2500, true), "Subsequent single click preserves active drag guard window");
    // After 1000 ms watch window expires, allow again.
    check(!guard.should_ignore_copy(3000, true), "Allow injected Ctrl+C after 1000 ms watch window");

    // Remapped C while physical Ctrl is held (even if held BEFORE mouseUp) MUST pass (#95).
    guard.reset();
    guard.on_ctrl_change(true, true, 900);
    guard.on_mouse_down(false, true);
    guard.on_mouse_drag(950, true);
    guard.on_mouse_up(1000, true);
    check(!guard.should_ignore_copy(1020, true), "Honor remapped copy while physical Ctrl key is held");
    // Mouse event without Ctrl clears stale physical Ctrl state.
    guard.on_mouse_down(false, false);
    guard.on_mouse_drag(1500, false);
    guard.on_mouse_up(1550, false);
    guard.on_ctrl_change(true, false, 1600);
    check(guard.should_ignore_copy(1605, true), "Cleared physical Ctrl allows guard to catch later synthetic copy");

    // Deliberate user-paced injected Ctrl held >= 40ms after mouseUp is allowed.
    guard.reset();
    guard.on_mouse_down(false, false);
    guard.on_mouse_drag(4000, false);
    guard.on_mouse_up(4100, false);
    guard.on_ctrl_change(true, false, 4150);
    check(!guard.should_ignore_copy(4220, true), "Allow deliberate >=40ms Ctrl+C chord after selection");
}

void test_next_gen_annotations_core() {
    using namespace wsnip;
    // 1. Catmull-Rom curve interpolation strictly passes through start, all anchors, and end.
    const std::vector<PointF> anchors{{100.0f, 40.0f}, {200.0f, 160.0f}};
    const auto segs = curve_segments({0.0f, 100.0f}, {300.0f, 100.0f}, anchors);
    check(segs.size() == 3, "2 anchors yield 3 cubic Bezier segments");
    check(segs[0].p0 == PointF{0.0f, 100.0f} && segs[0].p3 == anchors[0] &&
          segs[1].p3 == anchors[1] && segs[2].p3 == PointF{300.0f, 100.0f},
          "Centripetal Catmull-Rom segments pass exactly through endpoints and anchors");

    const auto poly = sample_curve_segments(segs, 16);
    const float len = polyline_arc_length(poly);
    check(len > 320.0f && len < 480.0f, "Curved polyline arc length exceeds straight chord");

    // 2. De Casteljau trimming shortens shaft cleanly by requested start/end lengths.
    const auto trimmed = trim_cubic_segments(segs, 15.0f, 20.0f);
    check(!trimmed.empty(), "Trimmed Bezier path remains non-empty");
    const float trimmed_len = polyline_arc_length(sample_curve_segments(trimmed, 16));
    check(std::abs(trimmed_len - (len - 35.0f)) < 6.0f, "Trimmed curve arc length matches start+end trim");

    // 3. Tapered arrow polygon builder works on both straight and curved paths.
    const auto tapered = build_tapered_arrow(poly, 4.0f);
    check(tapered.has_value() && !tapered->simple_head && tapered->tip == PointF{300.0f, 100.0f} &&
          tapered->left_rail.size() >= 2 && tapered->right_rail_reversed.size() == tapered->left_rail.size(),
          "Tapered arrow produces balanced left/right rails terminating at tip");
    const std::vector<PointF> tiny{{0.0f, 0.0f}, {3.5f, 0.0f}};
    const auto short_taper = build_tapered_arrow(tiny, 4.0f);
    check(short_taper.has_value() && short_taper->simple_head, "Very short tapered arrow degrades gracefully to swallowtail head");

    // 4. Callout box origin & leader line routing + hit testing.
    const Point origin_right = callout_box_origin({100, 100}, {180, 120}, {100, 30}, {0, 0, 500, 400});
    check(origin_right == Point{180, 105}, "Callout dragging right places box cleanly to the right");
    const Point origin_left = callout_box_origin({200, 100}, {140, 120}, {100, 30}, {0, 0, 500, 400});
    check(origin_left == Point{40, 105}, "Callout dragging left places box cleanly to the left");
    const Rect callout_box{200, 100, 320, 140};
    const auto leader = callout_leader_points(callout_box, {120, 160});
    check(leader.size() == 3 && leader.front().x == 200.0f && leader.back() == PointF{120.0f, 160.0f},
          "Callout leader adds crisp horizontal shoulder stub when angled to the side");
    check(hit_callout_leader({120, 160}, callout_box, {120, 160}, 6.0f) &&
          hit_callout_leader({160, 140}, callout_box, {120, 160}, 8.0f) &&
          !hit_callout_leader({50, 50}, callout_box, {120, 160}, 6.0f),
          "Callout leader hit test matches anchor dot and shaft while ignoring distant points");

    // 5. Document curve bounds, curved hit test, filled shape hit test, multiline text & layer reorder.
    Document doc;
    Mark curved_arrow;
    curved_arrow.tool = Tool::Arrow;
    curved_arrow.arrow_style = ArrowStyle::Tapered;
    curved_arrow.from = {20, 100};
    curved_arrow.to = {220, 100};
    curved_arrow.anchors = {{120, 20}};
    curved_arrow.size = 4.0f;
    check(curved_arrow.bounds().top <= 25, "Curved arrow bounds expand to encompass curve apex");
    doc.push(curved_arrow);
    check(doc.hit({120, 22}, 6) == 0 && !doc.hit({120, 100}, 6).has_value(),
          "Curved arrow hits on curved arc and misses straight chord");

    Mark filled_rect;
    filled_rect.tool = Tool::Rectangle;
    filled_rect.shape_style = ShapeStyle::Filled;
    filled_rect.from = {40, 40};
    filled_rect.to = {140, 140};
    doc.push(filled_rect);
    check(doc.hit({90, 90}, 4) == 1, "Filled rectangle hits anywhere inside tinted interior");

    Mark callout_text;
    callout_text.tool = Tool::Text;
    callout_text.from = {200, 100};
    callout_text.text = L"Line 1\r\nLine 2";
    callout_text.size = 16.0f;
    callout_text.callout_tail = Point{120, 160};
    doc.push(callout_text);
    check(doc.hit({120, 160}, 6) == 2, "Text callout hit test detects callout leader tail");
    const auto moved_callout = callout_text.moved({10, -5});
    check(moved_callout.from == Point{210, 95} && moved_callout.callout_tail == Point{130, 155},
          "Moving text callout translates both box origin and callout tail");

    // Layer reordering (Ctrl+[/] and Ctrl+Shift+[/]) with undo support.
    const auto idx_front = doc.reorder(0, true, true);
    check(idx_front == 2 && doc.marks()[2]->tool == Tool::Arrow, "Bring to front moves bottom layer to top");
    const auto idx_down = doc.reorder(2, false, false);
    check(idx_down == 1 && doc.marks()[1]->tool == Tool::Arrow, "Send backward steps layer down by one");
    doc.undo();
    check(doc.marks()[2]->tool == Tool::Arrow, "Layer reorder integrates cleanly with Document undo");

    // 6. Strict spotlight edge clamping & Shift axis-lock move.
    const Rect sel{100, 100, 500, 400};
    const Rect spot{120, 120, 220, 220};
    const Point clamped_spot = clamp_annotation_translation(spot, {-80, 300}, sel, true);
    check(clamped_spot == Point{-20, 180}, "Spotlight clamps flush inside selection edges");
    const Point clamped_normal = clamp_annotation_translation(spot, {-150, 0}, sel, false);
    check(spot.offset(clamped_normal.x, clamped_normal.y).right == sel.left + 24,
          "Regular mark allows partial overhang while preserving 24px grabbable strip");
    check(constrain_shift_move({42, 12}, true) == Point{42, 0} &&
          constrain_shift_move({12, -35}, true) == Point{0, -35},
          "Shift-move locks to dominant axis");
}

void test_annotation_defaults_and_polyline() {
    using namespace wsnip;
    check(resolve_capture_tool(no_capture_tool, Tool::Ellipse) == Tool::Select &&
          resolve_capture_tool(last_capture_tool, Tool::Select) == Tool::Select &&
          resolve_capture_tool(last_capture_tool, Tool::Eraser) == Tool::Select &&
          resolve_capture_tool(last_capture_tool, Tool::SolidRedaction) == Tool::SolidRedaction &&
          resolve_capture_tool(10, Tool::Line) == Tool::Select &&
          resolve_capture_tool(99, Tool::Line) == Tool::Select &&
          resolve_capture_tool(0, Tool::Line) == Tool::Text &&
          resolve_capture_tool(7, Tool::Line) == Tool::Number &&
          resolve_capture_tool(12, Tool::Line) == Tool::SolidRedaction,
          "Restore explicit capture tools by stable ID, never restore eraser on an empty canvas");
    for (const auto& option : capture_tool_choices) {
        check(capture_tool_choice(option.id) == &option && option.tool != Tool::Eraser,
              "Capture tool choices have distinct stable IDs and exclude eraser");
        if (option.tool != Tool::Select)
            check(resolve_capture_tool(last_capture_tool, option.tool) == option.tool,
                  "Recall each supported drawing tool");
    }
    AnnotationDefaults defaults;
    defaults.select(Tool::Ellipse);
    defaults.select(Tool::Line);
    defaults.select(Tool::Blur);
    defaults.select(Tool::Select);
    check(defaults.valid() && defaults.last_tool == Tool::Blur && defaults.shape == Tool::Ellipse &&
          defaults.brush == Tool::Line && defaults.mask == Tool::Blur, "Selection does not overwrite saved drawing tools");
    AnnotationStyle older;
    older.selected_color = 0xffacbcef;
    older.thickness = 12;
    older.polyline = true;
    defaults.change(StyleField::Size, Tool::Mosaic, older);
    older.thickness = 5;
    defaults.change(StyleField::Size, Tool::Text, older);
    check(defaults.style_for(Tool::Blur).thickness == 12 && defaults.style_for(Tool::Text).thickness == 5 &&
          defaults.style_for(Tool::Arrow).thickness == 3 && defaults.stroke.selected_color != older.selected_color &&
          !defaults.stroke.polyline, "Editing a selected mark remembers only the changed field and size family");
    defaults.change(StyleField::Color, Tool::Text, older);
    defaults.change(StyleField::Polyline, Tool::Line, older);
    check(defaults.style_for(Tool::Arrow).polyline && defaults.style_for(Tool::Pen).selected_color == older.selected_color &&
          annotation_text_size(5) == 25 && annotation_block_size(12) == 26, "Shared custom ink and per-tool steps");
    const auto normal = defaults.stroke;
    defaults.select(Tool::SolidRedaction);
    older.selected_color = 0x22223344u;
    defaults.change(StyleField::Color, Tool::SolidRedaction, older);
    defaults.change(StyleField::Size, Tool::SolidRedaction, older);
    check(defaults.valid() && defaults.mask == Tool::SolidRedaction && defaults.mask_step == 12 &&
          defaults.style_for(Tool::SolidRedaction).selected_color == 0xff223344u && defaults.stroke == normal,
          "Keep the solid masking color opaque and independent of ink and pixel effect size");
    defaults.brush = Tool::Mosaic;
    check(!defaults.valid(), "Reject tools from an unrelated group");

    const Rect bounds{-200, -100, 101, 101};
    check(snap_45_degrees({100, 0}, {100, -70}, bounds) == Point{100,-70} &&
          snap_45_degrees({50, 5}, {140, 100}, bounds) == Point{100, 55} &&
          snap_45_degrees({-180, -75}, {-220, -110}, bounds) == Point{-200, -95},
          "Snap along the entire ray, including negative coordinates and the last in-bounds pixel");
    PolylineDraft draft;
    draft.begin(Tool::Pen, {});
    check(!draft.active(), "Only lines and arrows start polylines");
    draft.begin(Tool::Arrow, {-150, -50});
    draft.add({-149, -49}, false, bounds);
    check(!draft.annotation({}) && draft.last() == Point{-150,-50}, "Reject one-pixel motion and one-point commits");
    draft.add({50,-50}, false, bounds);
    draft.add({50,50}, false, bounds);
    auto preview = draft.annotation({}, Point{90, 90}, true, bounds);
    auto mark = draft.annotation({});
    check(preview && preview->anchors.size() == 2 && preview->to == Point{90,90} &&
          mark && mark->anchors.size() == 1 && mark->to == Point{50,50} && mark->polyline &&
          mark->tool == Tool::Arrow, "Hover endpoint never enters the saved mark");
    if (!mark) return;
    Document document;
    document.push(*mark);
    check(document.hit({-40, -50}, 1) && !document.hit({-40, -60}, 1) &&
          mark->bounds() == Rect{-150, -50, 51, 51}, "Angular hit testing and bounds have no Catmull-Rom overshoot");
    for (int i = 1; i <= 17; ++i) draft.add({50 - i * 8, 50}, false, bounds);
    check(draft.annotation({})->anchors.size() == 18, "Polyline vertices are independent of the smooth insertion cap");
    for (int i = 0; i < 19; ++i) draft.undo_vertex();
    check(draft.active() && !draft.annotation({}) && document.marks().size() == 1, "Vertex undo leaves history alone");
    draft.undo_vertex();
    check(!draft.active(), "Undo removes the last point");
    draft.begin(Tool::Line, {0,0});
    draft.cancel();
    check(!draft.annotation({}) && !draft.active(), "Cancel discards only the draft");

    const std::array<PointF, 2> corners{{{60,0}, {60,4}}};
    const auto segments = curve_segments({0,0}, {60,4}, corners, true);
    const auto points = sample_curve_polyline({0,0}, {60,4}, corners, 16, true);
    check(segments.size() == 3 && cubic_midpoint(segments[0]) == PointF{30,0} &&
          cubic_midpoint(segments[1]) == PointF{60,2} && points.size() == 4 && polyline_arc_length(points) == 64,
          "Corner insertion uses true segment midpoints");
    const auto limit = endpoint_segment_length(points, false);
    const auto arrow = build_tapered_arrow(points, 6, limit);
    check(limit == 4 && endpoint_segment_length(points, true) == 60 && arrow &&
          arrow->left_wing.y == 0 && arrow->right_wing.y == 0,
          "Short arrow heads follow the final nonzero segment even when a vertex overlaps its tip");
}

} // namespace

int main() {
    test_snap_spring_and_glide();
    test_backdrop_beautifier();
    test_relative_paths_and_editor_jump();
    test_double_tap_detector();
    test_llm_presets_and_thinking_filter();
    test_audio_timeline_headroom();
    test_number_pointer_tail();
    test_pin_arrow_nudge();
    test_external_copy_guard_and_terminal_path();
    test_next_gen_annotations_core();
    test_annotation_defaults_and_polyline();
    if (failures == 0) {
        std::cout << "WSnipParityCoreWaveTests: ALL PASSED\n";
    }
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
