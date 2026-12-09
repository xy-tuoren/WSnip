#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace wsnip {

inline constexpr int formula_character_limit = 4096;

struct FormulaPart {
    enum class Kind { Text, Row, Fraction, Radical, Scripts, Break };
    Kind kind{Kind::Text};
    std::wstring text;
    // Children are {numerator, denominator}, {radicand, index}, or {base, upper, lower}.
    std::vector<FormulaPart> children;
};

enum class FormulaWrap { Raw, InlineDollar, DisplayDollar, DisplayBrackets };

std::wstring wrap_formula(std::wstring_view source, FormulaWrap format);
std::wstring formula_latex(std::wstring_view recognized);
FormulaPart parse_formula(std::wstring_view latex);

} // namespace wsnip
