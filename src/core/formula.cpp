#include "core/formula.hpp"

#include <algorithm>
#include <iterator>
#include <optional>
#include <utility>

namespace wsnip {
namespace {
struct Symbol {
    wchar_t glyph;
    std::wstring_view name;
};

constexpr Symbol symbols[] = {
    {L'∑', L"sum"}, {L'∏', L"prod"}, {L'∫', L"int"}, {L'∮', L"oint"}, {L'∞', L"infty"},
    {L'∂', L"partial"}, {L'∇', L"nabla"}, {L'≤', L"leq"}, {L'≥', L"geq"}, {L'≠', L"neq"},
    {L'≈', L"approx"}, {L'≡', L"equiv"}, {L'±', L"pm"}, {L'∓', L"mp"}, {L'×', L"times"},
    {L'÷', L"div"}, {L'·', L"cdot"}, {L'→', L"to"}, {L'←', L"leftarrow"}, {L'⇒', L"Rightarrow"},
    {L'⇔', L"Leftrightarrow"}, {L'∈', L"in"}, {L'∉', L"notin"}, {L'⊂', L"subset"}, {L'⊆', L"subseteq"},
    {L'∪', L"cup"}, {L'∩', L"cap"}, {L'∀', L"forall"}, {L'∃', L"exists"}, {L'∘', L"circ"},
    {L'α', L"alpha"}, {L'β', L"beta"}, {L'γ', L"gamma"}, {L'δ', L"delta"}, {L'ε', L"epsilon"},
    {L'ϵ', L"varepsilon"}, {L'ζ', L"zeta"}, {L'η', L"eta"}, {L'θ', L"theta"}, {L'ϑ', L"vartheta"},
    {L'ι', L"iota"}, {L'κ', L"kappa"}, {L'λ', L"lambda"}, {L'μ', L"mu"}, {L'ν', L"nu"},
    {L'ξ', L"xi"}, {L'π', L"pi"}, {L'ρ', L"rho"}, {L'σ', L"sigma"}, {L'τ', L"tau"},
    {L'υ', L"upsilon"}, {L'φ', L"phi"}, {L'ϕ', L"varphi"}, {L'χ', L"chi"}, {L'ψ', L"psi"},
    {L'ω', L"omega"}, {L'Γ', L"Gamma"}, {L'Δ', L"Delta"}, {L'Θ', L"Theta"}, {L'Λ', L"Lambda"},
    {L'Ξ', L"Xi"}, {L'Π', L"Pi"}, {L'Σ', L"Sigma"}, {L'Υ', L"Upsilon"}, {L'Φ', L"Phi"},
    {L'Ψ', L"Psi"}, {L'Ω', L"Omega"},
};

constexpr std::wstring_view upper_glyphs = L"⁰¹²³⁴⁵⁶⁷⁸⁹⁺⁻⁼⁽⁾ᵃᵇᶜᵈᵉᶠᵍʰⁱʲᵏˡᵐⁿᵒᵖʳˢᵗᵘᵛʷˣʸᶻ";
constexpr std::wstring_view upper_plain = L"0123456789+-=()abcdefghijklmnoprstuvwxyz";
constexpr std::wstring_view lower_glyphs = L"₀₁₂₃₄₅₆₇₈₉₊₋₌₍₎ₐₑₕᵢⱼₖₗₘₙₒₚᵣₛₜᵤᵥₓ";
constexpr std::wstring_view lower_plain = L"0123456789+-=()aehijklmnoprstuvx";
static_assert(upper_glyphs.size() == upper_plain.size() && lower_glyphs.size() == lower_plain.size());

wchar_t map_char(wchar_t c, std::wstring_view from, std::wstring_view to) {
    const auto index = from.find(c);
    return index == from.npos ? L'\0' : to[index];
}

bool ascii_letter(wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'); }
bool newline(wchar_t c) { return c == L'\r' || c == L'\n'; }
bool space(wchar_t c) { return c == L' ' || c == L'\t' || c == L'\u00a0' || c == L'\u3000' || newline(c); }
bool digit(wchar_t c) { return (c >= L'0' && c <= L'9') || (c >= L'０' && c <= L'９'); }

void append_symbol(std::wstring& out, wchar_t c) {
    for (const auto& symbol : symbols) {
        if (c != symbol.glyph) continue;
        out += L'\\';
        out += symbol.name;
        out += L' ';
        return;
    }
    if (c >= 0xff01 && c <= 0xff5e) c = static_cast<wchar_t>(c - 0xfee0);
    if (c == L'−') c = L'-';
    if (c == L'\\') { out += L"\\backslash "; return; }
    if (c == L'~') { out += L"\\sim "; return; }
    if (std::wstring_view(L"#$%&").find(c) != std::wstring_view::npos) out += L'\\';
    out += c;
}

void trim_right(std::wstring& text) {
    while (!text.empty() && space(text.back())) text.pop_back();
}

// A flat OCR string cannot reveal the extent of the overbar. Only infer it
// from a balanced group, a complete number, or one symbol.
struct RadicalExtent { size_t begin, end, next; };
std::optional<RadicalExtent> radical_extent(std::wstring_view text, size_t start) {
    while (start < text.size() && space(text[start]) && !newline(text[start])) ++start;
    if (start >= text.size() || newline(text[start])) return std::nullopt;
    const auto first = text[start];
    const wchar_t delimiter = first == L'(' ? L')' : first == L'（' ? L'）' : L'\0';
    if (delimiter) {
        int depth = 1;
        for (size_t i = start + 1; i < text.size() && !newline(text[i]); ++i) {
            if (text[i] == first) ++depth;
            if (text[i] == delimiter && --depth == 0) {
                if (i == start + 1) return std::nullopt;
                return RadicalExtent{start + 1, i, i + 1};
            }
        }
        return std::nullopt;
    }
    if (first == L'√' || std::wstring_view(L"=<>!+-−×÷/),.;:").find(first) != std::wstring_view::npos)
        return std::nullopt;
    size_t end = start + 1;
    if (digit(first)) {
        while (end < text.size() && digit(text[end])) ++end;
        if (end + 1 < text.size() && (text[end] == L'.' || text[end] == L'．') && digit(text[end + 1])) {
            do { ++end; } while (end < text.size() && digit(text[end]));
        }
    }
    while (end < text.size() && (upper_glyphs.find(text[end]) != upper_glyphs.npos ||
                                lower_glyphs.find(text[end]) != lower_glyphs.npos)) ++end;
    return RadicalExtent{start, end, end};
}

std::wstring convert(std::wstring_view recognized, int depth) {
    std::wstring out;
    for (size_t i = 0; i < recognized.size();) {
        const auto c = recognized[i];
        const bool upper = upper_glyphs.find(c) != upper_glyphs.npos;
        const bool lower = !upper && lower_glyphs.find(c) != lower_glyphs.npos;
        if (upper || lower) {
            const bool has_base = !out.empty() && !newline(out.back());
            if (has_base) trim_right(out);
            else out += L"{}";
            out += upper ? L"^{" : L"_{";
            const auto from = upper ? upper_glyphs : lower_glyphs;
            const auto to = upper ? upper_plain : lower_plain;
            while (i < recognized.size()) {
                const auto item = map_char(recognized[i], from, to);
                if (!item) break;
                out += item;
                ++i;
            }
            out += L'}';
            continue;
        }
        ++i;
        if (newline(c)) {
            if (c == L'\r' && i < recognized.size() && recognized[i] == L'\n') ++i;
            if (!out.empty() && out.back() == L' ') out.pop_back();
            if (!out.empty()) out += L"\r\n";
        } else if (space(c)) {
            if (!out.empty() && !space(out.back())) out += L' ';
        } else if (c == L'√') {
            const auto extent = depth < 12 ? radical_extent(recognized, i) : std::nullopt;
            if (extent) {
                out += L"\\sqrt{";
                out += convert(recognized.substr(extent->begin, extent->end - extent->begin), depth + 1);
                out += L'}';
                i = extent->next;
            } else out += L"\\surd ";
        } else if (c == L'°') {
            if (out.empty() || newline(out.back())) out += L"{}";
            out += L"^{\\circ}";
        } else if (c >= L' ') append_symbol(out, c);
    }
    trim_right(out);
    return out;
}

using Kind = FormulaPart::Kind;

constexpr std::wstring_view grid_environments[]{
    L"matrix", L"pmatrix", L"bmatrix", L"Bmatrix", L"vmatrix", L"Vmatrix", L"smallmatrix", L"cases", L"aligned", L"gathered",
};

bool end_command(std::wstring_view input) {
    return input.starts_with(L"\\end") && (input.size() == 4 || !ascii_letter(input[4]));
}

bool cell_boundary(std::wstring_view input) {
    return input.starts_with(L'&') || input.starts_with(L"\\\\") || end_command(input);
}

std::wstring_view environment_name(std::wstring_view& input) {
    if (!input.starts_with(L'{')) return {};
    const auto end = input.find(L'}');
    if (end == input.npos) return {};
    const auto name = input.substr(1, end - 1);
    input.remove_prefix(end + 1);
    return name;
}

FormulaPart literal(std::wstring_view value) { return {Kind::Text, std::wstring(value), {}}; }

FormulaPart with_children(Kind kind, FormulaPart first, FormulaPart second, std::optional<FormulaPart> third = std::nullopt) {
    FormulaPart result{kind, {}, {}};
    result.children.reserve(third ? 3 : 2);
    result.children.push_back(std::move(first));
    result.children.push_back(std::move(second));
    if (third) result.children.push_back(std::move(*third));
    return result;
}

class FormulaReader {
public:
    explicit FormulaReader(std::wstring_view input) : input_(input) {}

    FormulaPart row(int depth = 0, wchar_t delimiter = L'\0', bool grid_cell = false) {
        FormulaPart result{Kind::Row, {}, {}};
        while (!input_.empty()) {
            if (delimiter && input_.front() == delimiter) {
                input_.remove_prefix(1);
                break;
            }
            if (grid_cell) {
                if (cell_boundary(input_)) break;
                if (space(input_.front())) {
                    input_.remove_prefix(1);
                    continue;
                }
            }
            auto part = atom(depth);
            if (part.kind != Kind::Break && depth < 12) part = attach_scripts(std::move(part), depth);
            if (part.kind == Kind::Text && !result.children.empty() && result.children.back().kind == Kind::Text)
                result.children.back().text += part.text;
            else result.children.push_back(std::move(part));
        }
        return result;
    }

private:
    void skip_spaces() {
        while (!input_.empty() && !newline(input_.front()) && space(input_.front())) input_.remove_prefix(1);
    }

    std::optional<FormulaPart> grid(int depth) {
        auto body = input_;
        const auto name = environment_name(body);
        if (std::ranges::find(grid_environments, name) == std::end(grid_environments)) return {};
        input_ = body;
        FormulaPart result{Kind::Grid, std::wstring(name), {}};
        while (!input_.empty()) {
            while (!input_.empty() && space(input_.front())) input_.remove_prefix(1);
            if (input_.empty() || end_command(input_)) break;
            FormulaPart line{Kind::Row, {}, {}};
            for (;;) {
                line.children.push_back(row(depth + 1, L'\0', true));
                if (!input_.starts_with(L'&')) break;
                input_.remove_prefix(1);
            }
            result.children.push_back(std::move(line));
            if (!input_.starts_with(L"\\\\")) break;
            input_.remove_prefix(2);
        }
        if (end_command(input_)) {
            auto tail = input_.substr(4);
            while (!tail.empty() && space(tail.front())) tail.remove_prefix(1);
            if (environment_name(tail) == name) input_ = tail;
        }
        return result;
    }

    FormulaPart argument(int depth) {
        skip_spaces();
        if (input_.empty() || newline(input_.front()) || cell_boundary(input_) ||
            std::wstring_view(L"}^_").find(input_.front()) != std::wstring_view::npos)
            return {};
        return atom(depth + 1);
    }

    FormulaPart attach_scripts(FormulaPart base, int depth) {
        auto last_base = input_;
        skip_spaces();
        FormulaPart upper, lower;
        bool seen_upper = false, seen_lower = false;
        while (!input_.empty() && (input_.front() == L'^' || input_.front() == L'_')) {
            const bool up = input_.front() == L'^';
            auto& seen = up ? seen_upper : seen_lower;
            if (seen) break;
            input_.remove_prefix(1);
            auto value = argument(depth);
            if (value.kind == Kind::Text && value.text.empty()) break;
            (up ? upper : lower) = std::move(value);
            seen = true;
            last_base = input_;
            skip_spaces();
        }
        input_ = last_base;
        if (seen_upper || seen_lower) return with_children(Kind::Scripts, std::move(base), std::move(upper), std::move(lower));
        return base;
    }

    FormulaPart atom(int depth) {
        const auto c = input_.front();
        input_.remove_prefix(1);
        if (newline(c)) {
            if (c == L'\r' && !input_.empty() && input_.front() == L'\n') input_.remove_prefix(1);
            return {Kind::Break, {}, {}};
        }
        if (depth >= 12) return literal({&c, 1});
        if (c == L'{') return row(depth + 1, L'}');
        if (c == L'$') return {};
        if (c == L'\t') return literal(L" ");
        if (c >= 0xd800 && c <= 0xdbff && !input_.empty() && input_.front() >= 0xdc00 && input_.front() <= 0xdfff) {
            const wchar_t pair[] = {c, input_.front()};
            input_.remove_prefix(1);
            return literal({pair, 2});
        }
        if (c != L'\\' || input_.empty()) return literal({&c, 1});
        if (!ascii_letter(input_.front())) {
            const auto escaped = input_.front();
            input_.remove_prefix(1);
            if (escaped == L'\\') {
                if (!input_.empty() && input_.front() == L'\r') input_.remove_prefix(1);
                if (!input_.empty() && input_.front() == L'\n') input_.remove_prefix(1);
                return {Kind::Break, {}, {}};
            }
            if (std::wstring_view(L"[]()").find(escaped) != std::wstring_view::npos) return {};
            if (escaped == L',' || escaped == L';') return literal(L" ");
            if (escaped == L'!') return {};
            return literal({&escaped, 1});
        }
        size_t count = 0;
        while (count < input_.size() && ascii_letter(input_[count])) ++count;
        const auto command = input_.substr(0, count);
        input_.remove_prefix(count);
        skip_spaces();
        const auto rest = input_;
        if (command == L"frac" || command == L"dfrac" || command == L"tfrac") {
            auto top = argument(depth);
            auto bottom = argument(depth);
            if ((top.kind != Kind::Text || !top.text.empty()) && (bottom.kind != Kind::Text || !bottom.text.empty()))
                return with_children(Kind::Fraction, std::move(top), std::move(bottom));
        } else if (command == L"sqrt") {
            FormulaPart index;
            if (!input_.empty() && input_.front() == L'[' && input_.find(L']') != input_.npos) {
                input_.remove_prefix(1);
                index = row(depth + 1, L']');
            }
            auto body = argument(depth);
            if (body.kind != Kind::Text || !body.text.empty()) return with_children(Kind::Radical, std::move(body), std::move(index));
        } else if (command == L"begin") {
            if (auto table = grid(depth)) return std::move(*table);
        } else if (command == L"left" || command == L"right") {
            if (!input_.empty() && input_.front() == L'.') input_.remove_prefix(1);
            return {};
        } else if (command == L"text" || command == L"mathrm" || command == L"mathbf" || command == L"mathit" || command == L"operatorname") {
            if (!input_.empty() && input_.front() == L'{') return argument(depth);
        } else {
            if (command == L"quad" || command == L"qquad") return literal(L"  ");
            if (command == L"sim") return literal(L"∼");
            if (command == L"surd") return literal(L"√");
            if (command == L"backslash") return literal(L"\\");
            for (const auto& symbol : symbols) if (command == symbol.name) return literal({&symbol.glyph, 1});
        }
        input_ = rest;
        return literal(L"\\" + std::wstring(command));
    }

    std::wstring_view input_;
};
void trim_edges(std::wstring_view& text) {
    while (!text.empty() && space(text.front())) text.remove_prefix(1);
    while (!text.empty() && space(text.back())) text.remove_suffix(1);
}

std::wstring_view formula_body(std::wstring_view source) {
    trim_edges(source);
    if (source.starts_with(L"```")) {
        const auto body = source.find(L'\n');
        if (body != source.npos && source.ends_with(L"```") && source.size() > body + 4) {
            source = source.substr(body + 1, source.size() - body - 4);
            trim_edges(source);
        }
    }
    for (const auto& [first, last] : {std::pair{L"$$", L"$$"}, {L"\\[", L"\\]"}, {L"\\(", L"\\)"}, {L"$", L"$"}}) {
        const std::wstring_view prefix(first), suffix(last);
        if (source.size() < prefix.size() + suffix.size() || !source.starts_with(prefix) || !source.ends_with(suffix)) continue;
        if (suffix == L"$" || suffix == L"$$") {
            size_t offset = source.size() - suffix.size(), escapes = 0;
            while (offset > 0 && source[offset - 1] == L'\\') { --offset; ++escapes; }
            if (escapes % 2 != 0) continue;
        }
        source.remove_prefix(prefix.size());
        source.remove_suffix(suffix.size());
        trim_edges(source);
        break;
    }
    return source;
}
} // namespace

std::wstring wrap_formula(std::wstring_view source, FormulaWrap format) {
    const auto latex = formula_body(source);
    if (latex.empty()) return {};
    std::wstring result(latex);
    switch (format) {
    case FormulaWrap::Raw: return result;
    case FormulaWrap::InlineDollar: return L"$" + result + L"$";
    case FormulaWrap::DisplayDollar: return L"$$\r\n" + result + L"\r\n$$";
    case FormulaWrap::DisplayBrackets: return L"\\[\r\n" + result + L"\r\n\\]";
    }
    return result;
}

std::wstring formula_latex(std::wstring_view recognized) {
    if (recognized.size() > formula_character_limit) return {};
    auto result = convert(recognized, 0);
    return result.size() <= formula_character_limit ? std::move(result) : std::wstring{};
}

FormulaPart parse_formula(std::wstring_view latex) {
    if (latex.size() > formula_character_limit) return {};
    return FormulaReader(formula_body(latex)).row();
}

} // namespace wsnip
