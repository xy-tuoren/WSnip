#include "core/color_text.hpp"
#include "core/pixel_caliper.hpp"
#include "win/annotation_view.hpp"
#include "win/capture_history.hpp"
#include "win/collage_sources.hpp"
#include "win/collage_decoration.hpp"
#include "win/color_card.hpp"
#include "win/control_probe.hpp"
#include "win/file_clipboard.hpp"
#include "win/image_clipboard.hpp"
#include "win/image_io.hpp"
#include "win/pin_layout.hpp"
#include "win/result_window_frame.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"
#include "core/formula.hpp"
#include "core/image_text.hpp"
#include "core/ocr_table.hpp"
#include "core/sensitive_text.hpp"
#include "core/translation_text.hpp"
#include "core/window_shadow.hpp"
#include "win/recording_compositor.hpp"
#include "win/shelf_items.hpp"
#include "win/text_note.hpp"

#include <array>
#include <cmath>
#include <shlobj.h>
#include <dwmapi.h>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>

using namespace wsnip;
using namespace wsnip::win;

namespace {
void check(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

void pin_text_selection() {
    ImageText text;
    text.load({{{12, 20, 95, 40}, L"First,  word!", {{{12, 20, 50, 40}, L"First"}, {{59, 20, 95, 40}, L"word"}}},
               {{12, 65, 74, 82}, L"原地划词", {{{12, 65, 43, 82}, L"原地"}, {{43, 65, 74, 82}, L"划词"}}}});
    check(text.size() == 4 && text.hit({76, 32}) == 1, "Pin OCR tracks word bounds in original pixels");
    check(!text.hit({54, 32}) && text.hit({55, 33}, true) == 1, "Blank space moves the pin unless selection is in progress");
    check(text.select(2, 1) && text.text() == L"word!\r\n原地", "Reverse drag preserves line breaks and original punctuation");
    check(text.extend(3) && text.text() == L"原地划词", "Extending selection preserves OCR spacing for CJK");
    check(text.select(0, 3) && text.text() == L"First,  word!\r\n原地划词", "Select all preserves the original recognized text");
    check(text.clear() && text.selected().empty(), "Cancel drops the range without dropping word hit targets");
    const Rect destination{-50, 100, 200, 225};
    const Point source{500, 250};
    check(image_text_placement({13, 19, 99, 38}, source, destination) == Rect{-44, 109, 0, 119},
          "A scaled pin draws the highlights at the displayed image, including negative positions");
    check(image_text_pixel({-13, 116}, destination, source) == Point{74, 32}, "Scaled hit testing uses the same transform");
    check(image_text_pixel({300, 300}, destination, source) == Point{498, 248}, "Dragging beyond a scaled pin stays in original bounds");
    text.load({{{20, 10, 120, 36}, L"New pin", {{{20, 11, 110, 30}, L"unmatched"}}}});
    check(!text.caret() && !text.hit({78, 40}) && text.select(0, 0) && text.text() == L"New pin",
          "Replacement invalidates the selection and a mismatched word falls back to its full line");
}

void isolated_window_shadow() {
    constexpr uint32_t color = 0xff2864c8;
    Image source(85, 57, color);
    source.row(0)[0] = 0x00223344;
    source.row(1)[1] = 0x80204060;
    const auto shadow = add_window_shadow(source, 96);
    const auto& result = shadow.image;
    const auto inset = shadow.content_origin;
    check(inset.x > 0 && inset.x == inset.y && result.width() == source.width() + 2 * inset.x &&
          result.height() > source.height() + 2 * inset.y, "The shadow retains a precise offset for pins");
    check(result.row(0)[0] == 0 && result.row(result.height() - 1)[result.width() - 1] == 0,
          "The export has a transparent margin");
    check(result.row(inset.y + 3)[inset.x + 3] == color, "The shadow preserves all opaque window pixels");
    const auto corner = result.row(inset.y)[inset.x];
    const auto antialiased = result.row(inset.y + 1)[inset.x + 1];
    check((corner & 0xffffff) == 0 && (corner >> 24) < 128 && (antialiased & 0xffffff) == 0x204060 &&
          (antialiased >> 24) > 128 && (antialiased >> 24) < 255, "The shadow composites behind the alpha edge");
    const auto below = result.row(inset.y + source.height())[inset.x + source.width() / 2];
    check((below & 0xffffff) == 0 && (below >> 24) > 0 && (below >> 24) < 255, "The bottom shadow is translucent black");
    check(add_window_shadow(source, 144).content_origin.x > inset.x, "The shadow thickness follows monitor DPI");
    std::stop_source stop;
    stop.request_stop();
    check(add_window_shadow(source, 96, stop.get_token()).image.empty(), "Canceled shadow has no partial result");
}

void formula_conversion() {
    check(formula_latex(L"α² + β₁₂ ≤ √(x+1)\r\n√16 + √2.25 = √y²") ==
          L"\\alpha^{2} + \\beta_{12} \\leq \\sqrt{x+1}\r\n\\sqrt{16} + \\sqrt{2.25} = \\sqrt{y^{2}}",
          "Formula OCR converts Greek, grouped scripts, operators, CRLF and complete roots");
    check(formula_latex(L"√\r\n√（x＋１） + 90°") == L"\\surd\r\n\\sqrt{x+1} + 90^{\\circ}",
          "An isolated radical keeps its own line and full-width symbols are normalized");
    check(formula_latex(std::wstring(formula_character_limit + 1, L'π')).empty() &&
          formula_latex(std::wstring(formula_character_limit, L'π')).empty(),
          "Oversized recognition is rejected before any lossy clipboard truncation");

    using Math = FormulaPart::Kind;
    const auto parsed = parse_formula(L"\\[ \\frac{x_1^{a+b}}{\\sqrt[3]{16}} \\\\\r\n\\int_a^b f(x)\\,dx \\]");
    check(parsed.kind == Math::Row && parsed.children.size() == 5 &&
          parsed.children[0].kind == Math::Fraction && parsed.children[2].kind == Math::Break &&
          parsed.children[3].kind == Math::Scripts,
          "A native preview separates display wrappers, a stacked fraction, and LaTeX row breaks");
    const auto& fraction = parsed.children[0];
    const auto& scripts = fraction.children[0].children[0];
    const auto& root = fraction.children[1].children[0];
    check(scripts.kind == Math::Scripts && scripts.children[1].children[0].text == L"a+b" &&
          scripts.children[2].text == L"1" && root.kind == Math::Radical && root.children[1].children[0].text == L"3",
          "Grouped powers and subscripts share a base and an indexed root retains its index");
    check(parse_formula(L"\\frac{a}").children.front().text == L"\\frac",
          "Incomplete formula edits show the unfinished command");
    const auto matrix = parse_formula(LR"(\begin{bmatrix}
        \frac{1}{2} & \sqrt{x} \\
        2 & \text{A \& B} \\
        \end{bmatrix} + y)");
    check(matrix.children.size() == 2 && matrix.children[0].kind == Math::Grid &&
          matrix.children[0].text == L"bmatrix" && matrix.children[0].children.size() == 2 && matrix.children[1].text == L" + y",
          "Matrix rows ignore source newlines and may be embedded within a larger expression");
    const auto& rows = matrix.children[0].children;
    check(rows[0].children.size() == 2 && rows[1].children.size() == 2 &&
          rows[0].children[0].children[0].kind == Math::Fraction && rows[0].children[1].children[0].kind == Math::Radical &&
          rows[1].children[1].children[0].children[0].text == L"A & B",
          "Cells retain nested math and escaped ampersands");
    const auto aligned = parse_formula(LR"(\begin{aligned} x &= \begin{pmatrix} a&b \\ c&d \end{pmatrix} \\ xyz &= 12 \end{aligned})");
    const auto& alignment = aligned.children[0].children;
    check(aligned.children[0].text == L"aligned" && alignment.size() == 2 && alignment[0].children.size() == 2 &&
          alignment[1].children.size() == 2 && alignment[0].children[1].children[1].text == L"pmatrix",
          "A nested matrix cannot end or split the outer aligned equation");
    const auto incomplete = parse_formula(LR"(\begin{cases} x&)");
    check(incomplete.children[0].kind == Math::Grid && incomplete.children[0].children.size() == 1 &&
          incomplete.children[0].children[0].children.size() == 2 && incomplete.children[0].children[0].children[1].children.empty(),
          "An unfinished cases environment displays the cells typed so far");
    check(wrap_formula(L"```latex\r\n$$\r\nx^2\r\n$$\r\n```", FormulaWrap::InlineDollar) == L"$x^2$" &&
          wrap_formula(L"$x^2$", FormulaWrap::DisplayBrackets) == L"\\[\r\nx^2\r\n\\]" &&
          wrap_formula(L" x^2 ", FormulaWrap::DisplayDollar) == L"$$\r\nx^2\r\n$$" &&
          wrap_formula(L" $$ $$ ", FormulaWrap::Raw).empty(), "Copy formats strip the existing fence and math delimiters");
}

void sensitive_regions() {
    const Rect region{10, 12, 620, 220};
    const std::array lines{
        OcrLine{{18, 13, 352, 30}, L"account dev2048@example.com public", {
            {{18, 13, 70, 30}, L"account"}, {{90, 13, 256, 30}, L"dev2048@example.com"},
            {{287, 13, 352, 30}, L"public"}}},
        OcrLine{{91, 14, 258, 30}, L"dev2048@example.com", {{{91, 14, 258, 30}, L"dev2048@example.com"}}},
        OcrLine{{90, 42, 248, 59}, L"dev2048xexample.com", {{{90, 42, 248, 59}, L"dev2048xexample.com"}}},
        OcrLine{{90, 67, 239, 82}, L"dev20480gmail.com", {{{90, 67, 239, 82}, L"dev20480gmail.com"}}},
        OcrLine{{90, 95, 248, 110}, L"dev2048 ＠ qq.com", {{{90, 95, 154, 110}, L"dev2048"},
            {{160, 95, 175, 110}, L"＠"}, {{183, 95, 248, 110}, L"qq.com"}}},
        OcrLine{{90, 117, 248, 132}, L"127.0.0.1 www.qq.com"},
    };
    auto boxes = sensitive_text_boxes(lines, region);
    check(boxes.size() == 4 && std::ranges::find(boxes, Rect{87, 12, 261, 32}) != boxes.end() &&
          std::ranges::find(boxes, Rect{87, 40, 251, 61}) != boxes.end() &&
          std::ranges::find(boxes, Rect{87, 65, 242, 84}) != boxes.end() &&
          std::ranges::find(boxes, Rect{87, 93, 251, 112}) != boxes.end(),
          "Redaction merges both OCR passes, covers email echoes, and uses clipped word bounds");
    const std::array categorized{
        OcrLine{{20, 20, 318, 36}, L"Bearer demo-0123456789abcdefghijkl"},
        OcrLine{{20, 48, 244, 63}, L"+86 138 0000 1234"},
        OcrLine{{20, 73, 244, 88}, L"11010519900307123X"},
        OcrLine{{20, 97, 244, 112}, L"4111-1111-1111-1111"},
        OcrLine{{20, 120, 119, 136}, L"192.0.2.88"},
    };
    check(sensitive_text_boxes(categorized, region).size() == categorized.size(), "All documented sensitive field types are recognized");
    const std::array fragmented{
        OcrLine{{18, 24, 412, 48}, L"host 192 . 0 , 2 。 17 public", {
            {{18, 24, 70, 48}, L"host"}, {{85, 24, 138, 48}, L"192"}, {{139, 41, 145, 48}, L"."},
            {{147, 24, 161, 48}, L"0"}, {{163, 41, 170, 48}, L","}, {{171, 24, 188, 48}, L"2"},
            {{189, 41, 196, 48}, L"。"}, {{197, 24, 223, 48}, L"17"}, {{249, 24, 412, 48}, L"public"}}},
        OcrLine{{20, 82, 436, 108}, L"4111 - 1111 — 1111 - 1111"},
        OcrLine{{20, 142, 250, 166}, L"１９８ ． ５１ ． １００ ． ４２"},
    };
    const auto recovered = sensitive_text_boxes(fragmented, region);
    check(recovered.size() == 3 && recovered[0].left > 70 && recovered[0].left <= 85 &&
          recovered[0].right >= 223 && recovered[0].right < 249,
          "Cover every split word of a numeric field without including neighboring labels");
    const std::array spaced{
        OcrLine{{90, 17, 291, 34}, L"dev 。 user 52 @ example 。 net"},
        OcrLine{{90, 67, 234, 85}, L"19 2 . 1 68 . 2 0 . 24"},
        OcrLine{{90, 107, 274, 131}, L"1 38 00 00 12 34"},
        OcrLine{{90, 151, 274, 176}, L"127 . 0 . 0 . 1"},
        OcrLine{{91, 152, 276, 174}, L"127 . 8 . 8 . 1"},
        OcrLine{{363, 153, 518, 174}, L"127 . 8 . 8 . 1"},
    };
    const auto rejoined = sensitive_text_boxes(spaced, region);
    check(rejoined.size() == 4 && rejoined[0].contains({90, 17}) && rejoined[1].contains({90, 67}) &&
          rejoined[2].contains({90, 107}) && rejoined[3].left > 300,
          "Recover fragmented fields without turning another reading of localhost into a mask");
    const std::array endpoints{
        OcrLine{{60, 16, 250, 36}, L"1 27.0.0.1:80"},
        OcrLine{{60, 66, 250, 86}, L"12 7 . 0 . 0 . 1 : 31 28"},
        OcrLine{{60, 116, 250, 136}, L"27.0.0.1:80"},
        OcrLine{{60, 166, 250, 186}, L"1 27.0.0.18:80"},
        OcrLine{{60, 199, 250, 218}, L"1 27.0.0.1:65536"},
    };
    const auto remote = sensitive_text_boxes(endpoints, region);
    check(remote.size() == 3 && remote[0].contains({96, 120}) && remote[1].contains({96, 170}) &&
          remote[2].contains({96, 208}), "Keep a split localhost with a valid port out of IPv4 suffix matches");
    const std::array columns{
        OcrLine{{10, 24, 316, 45}, L"build 2 311 324 2211"},
        OcrLine{{10, 72, 316, 93}, L"abc @ example"},
        OcrLine{{10, 126, 316, 147}, L"192 168 2 4"},
        OcrLine{{20, 178, 511, 202}, L"138 0000 0000", {
            {{20, 178, 78, 202}, L"138"}, {{246, 178, 308, 202}, L"0000"}, {{449, 178, 511, 202}, L"0000"}}},
    };
    check(sensitive_text_boxes(columns, region).empty(),
          "Do not join unrelated numeric columns, versions or incomplete email fragments");
    const OcrLine inline_address{{20, 19, 294, 39}, L"via alice@example.org today", {
        {{20, 19, 50, 39}, L"via"}, {{58, 19, 225, 39}, L"alice@example.org"},
        {{233, 19, 294, 39}, L"today"}}};
    const auto email_only = sensitive_text_boxes(std::span(&inline_address, 1), region);
    check(email_only.size() == 1 && email_only[0].left > 50 && email_only[0].right < 233,
          "Preserve adjacent words around an intact email address");
    const OcrLine label_dot{{20, 19, 294, 39}, L"Case . 17@work.example", {
        {{20, 19, 60, 39}, L"Case"}, {{63, 27, 66, 30}, L"."}, {{80, 19, 294, 39}, L"17@work.example"}}};
    const auto after_label = sensitive_text_boxes(std::span(&label_dot, 1), region);
    check(after_label.size() == 1 && after_label[0].left > 66 && after_label[0].left <= 80,
          "Keep a label bullet separated by a word space outside the email mask");
    const OcrLine interrupted_email{{20, 19, 294, 39}, L"qa 。 box + 17@example . org", {
        {{20, 19, 40, 39}, L"qa"}, {{44, 33, 50, 39}, L"。"}, {{53, 19, 79, 39}, L"box"},
        {{86, 20, 95, 35}, L"+"}, {{102, 19, 229, 39}, L"17@example"},
        {{231, 33, 239, 39}, L"."}, {{246, 19, 294, 39}, L"org"}}};
    const auto whole_email = sensitive_text_boxes(std::span(&interrupted_email, 1), region);
    check(whole_email.size() == 1 && whole_email[0].contains({20, 19}) && whole_email[0].contains({293, 38}),
          "Retain the mailbox prefix and plus tag when OCR separates the punctuation");
    const std::array split_fields{
        OcrLine{{42, 22, 427, 46}, L"sk 一 test - abcde 12345 fghij 6789"},
        OcrLine{{42, 85, 247, 109}, L"186 。 0000 — 1234"},
        OcrLine{{42, 145, 425, 168}, L"4111 1111 1111 1111", {
            {{42, 145, 106, 168}, L"4111"}, {{125, 145, 189, 168}, L"1111"},
            {{221, 145, 285, 168}, L"1111"}, {{320, 145, 384, 168}, L"1111"}}},
    };
    check(sensitive_text_boxes(split_fields, region).size() == split_fields.size(),
          "Recover a segmented key, phone punctuation and four printed groups of card digits");
    const std::array distorted_keys{
        OcrLine{{42, 22, 427, 46}, L"ghp — 01234 SAMPLE WORD 98765"},
        OcrLine{{42, 85, 427, 109}, L"ghr_01234 sam口le wo口d 98765"},
        OcrLine{{42, 145, 427, 168}, L"sk-test-ABCD 1234 口 xyZ 56"},
    };
    check(sensitive_text_boxes(distorted_keys, region).size() == distorted_keys.size(),
          "Recover isolated long mixed keys with a misread separator or glyph");
    const std::array plain_titles{
        OcrLine{{42, 22, 427, 46}, L"ghp-2026-12-30-documentation"},
        OcrLine{{42, 85, 427, 109}, L"ghp: 0123456789 document"},
        OcrLine{{42, 145, 427, 168}, L"ghp-abcde public release"},
    };
    check(sensitive_text_boxes(plain_titles, region).empty(), "Keep dated titles and short keys out of the masks");
    const std::array numeric_confusions{
        OcrLine{{43, 35, 295, 53}, L"52I4 - l1O2 - 5029 - 4I86"},
        OcrLine{{43, 84, 311, 108}, L"11O101199OO1O1001X"},
        OcrLine{{43, 120, 210, 140}, L"mail.tag@domain"}, OcrLine{{216, 120, 262, 140}, L". net"},
    };
    const auto restored_fields = sensitive_text_boxes(numeric_confusions, region);
    check(restored_fields.size() == 3 && restored_fields.back().contains({43, 121}) &&
          restored_fields.back().contains({261, 138}),
          "Recover OCR lookalikes in full numeric fields and nearby email suffixes");
    const std::array not_fields{
        OcrLine{{43, 35, 285, 53}, L"IIOO-IIIO-0012-8900"},
        OcrLine{{43, 63, 295, 81}, L"01I4017502953486"},
        OcrLine{{43, 85, 280, 104}, L"test@host"}, OcrLine{{315, 85, 354, 104}, L".net"},
        OcrLine{{43, 121, 225, 142}, L"mail@domain"}, OcrLine{{227, 121, 282, 142}, L"org"},
    };
    check(sensitive_text_boxes(not_fields, region).empty(), "Reject ambiguous codes and unrelated neighboring words");
    const OcrLine identity{{40, 45, 293, 67}, L"11010119900101123 X", {
        {{40, 45, 273, 67}, L"11010119900101123"}, {{277, 45, 293, 67}, L"X"}}};
    const auto identity_boxes = sensitive_text_boxes(std::span(&identity, 1), region);
    check(identity_boxes.size() == 1 && identity_boxes[0].contains({292, 66}),
          "Include a detached ID check character even if the numeric prefix matched another rule");
    Image small_id(354, 82, 0xffffffffu);
    for (int y = 34; y < 52; ++y) {
        for (int i = 0; i < 18; ++i) std::fill_n(small_id.row(y) + 40 + i * 15, 11, 0xff101010u);
        std::fill_n(small_id.row(y) + 325, 14, 0xff101010u);
    }
    const OcrLine dropped_end{{42, 34, 288, 51}, L"11010119900101123"};
    const auto complete_id = sensitive_text_boxes(std::span(&dropped_end, 1), region, {},
        {small_id.width(), small_id.height(), small_id.pixels().data()});
    check(complete_id.size() == 1 && complete_id[0].contains({305, 51}) && complete_id[0].right <= 325,
          "Cover a final glyph lost by OCR while keeping the next column intact");
    const std::array fragments{
        OcrLine{{210, 48, 250, 63}, L"0002"},
        OcrLine{{40, 122, 129, 140}, L"sk-test-ab"},
        OcrLine{{96, 48, 137, 63}, L"0000"},
        OcrLine{{40, 48, 82, 63}, L"4000"},
        OcrLine{{151, 47, 192, 63}, L"0000"},
        OcrLine{{140, 121, 217, 141}, L"cdefg_hij"},
        OcrLine{{222, 122, 297, 140}, L"klmn_5678"},
        OcrLine{{336, 120, 400, 144}, L"public"},
    };
    const auto assembled = sensitive_text_boxes(fragments, region);
    check(assembled.size() == 2 && std::ranges::any_of(assembled, [](Rect mask) {
              return mask.contains({40, 48}) && mask.contains({249, 62});
          }) && std::ranges::any_of(assembled, [](Rect mask) {
              return mask.contains({40, 122}) && mask.contains({296, 139}) && mask.right < 336;
          }), "Reassemble neighboring groups returned as separate OCR lines in column order");
    auto unrelated = fragments;
    unrelated[2].bounds = unrelated[2].bounds.offset(0, 39);
    unrelated[5].bounds = unrelated[5].bounds.offset(289, 0);
    check(sensitive_text_boxes(unrelated, region).empty(), "Never assemble a key or card across a different row or column");
    const std::array public_numbers{
        OcrLine{{20, 14, 300, 33}, L"127 . 0 . 0 . 1   0 。 0 。 0 。 0"},
        OcrLine{{20, 47, 300, 68}, L"version 3.5.2   999 . 1 . 2 . 3"},
        OcrLine{{20, 82, 300, 108}, L"1, 2, 3, 4    2026 - 12 - 29"},
        OcrLine{{20, 143, 300, 165}, L"12345 . 12 . 25 . 19 . 11"},
    };
    check(sensitive_text_boxes(public_numbers, region).empty(),
          "Keep local addresses, comma lists, dates and invalid addresses out of the masks");
    // The system OCR can return the two parts of a mailbox as separate
    // words and completely omit the low horizontal stroke between them.
    for (bool dark : {false, true}) {
        const auto read_mailbox = [&](Rect separator) {
            const uint32_t ink = dark ? 0xfffafafa : 0xff141414;
            Image paper(376, 96, dark ? 0xff141414 : 0xfffafafa);
            const OcrLine row{{14, 31, 338, 51}, L"via nam e 17@service.example", {
                {{14, 31, 43, 51}, L"via"}, {{70, 31, 92, 51}, L"nam"}, {{94, 31, 103, 51}, L"e"},
                {{114, 31, 338, 51}, L"17@service.example"}}};
            const auto draw = [&](Rect stroke) {
                for (int y = stroke.top; y < stroke.bottom; ++y)
                    std::fill_n(paper.row(y) + stroke.left, stroke.width(), ink);
            };
            for (const auto& word : row.words) draw(word.bounds);
            draw(separator);
            const auto masks = sensitive_text_boxes(std::span(&row, 1), paper.bounds(), {},
                                                    {paper.width(), paper.height(), paper.pixels().data()});
            check(masks.size() == 1 && masks[0].right >= 338, "Find the email separated from its prefix");
            return masks.front();
        };
        const auto joined = read_mailbox({103, 52, 114, 54});
        check(joined.left > 43 && joined.left <= 70 && joined.bottom >= 54,
              "Restore an omitted underscore and the entire split mailbox without hiding the label");
        for (Rect mark : {Rect{}, Rect{103, 39, 114, 41}, Rect{107, 52, 109, 54}, Rect{103, 46, 114, 54}})
            check(read_mailbox(mark).left > 103, "A space, dash, dot or block cannot connect an ordinary word to a mailbox");

        const auto separated = [&](const OcrLine& line, std::initializer_list<Rect> strokes) {
            Image field(376, 96, dark ? 0xff141414 : 0xfffafafa);
            const auto draw = [&](Rect rect) {
                for (int y = rect.top; y < rect.bottom; ++y)
                    std::fill_n(field.row(y) + rect.left, rect.width(), dark ? 0xfffafafa : 0xff141414);
            };
            for (const auto& word : line.words) draw(word.bounds);
            for (auto stroke : strokes) draw(stroke);
            return sensitive_text_boxes(std::span(&line, 1), field.bounds(), {},
                                         {field.width(), field.height(), field.pixels().data()});
        };
        const OcrLine multiple{{10, 31, 338, 51}, L"via lab us 71@project.net", {
            {{10, 31, 34, 51}, L"via"}, {{60, 31, 90, 51}, L"lab"}, {{102, 31, 122, 51}, L"us"},
            {{134, 31, 338, 51}, L"71@project.net"}}};
        const auto both = separated(multiple, {{90, 52, 102, 54}, {122, 52, 134, 54}});
        const auto last = separated(multiple, {{122, 52, 134, 54}});
        check(both.size() == 1 && both[0].left > 34 && both[0].left <= 60 && both[0].right >= 338,
              "Recover all visually verified underscores in a split mailbox");
        check(last.size() == 1 && last[0].left > 90 && last[0].left <= 102,
              "Stop recovering a mailbox prefix at the first unverified gap");
        const OcrLine labeled{{24, 32, 228, 49}, L"IP: 192.0.2.8:80", {
            {{24, 32, 74, 49}, L"IP:"}, {{80, 32, 228, 49}, L"192.0.2.8:80"}}};
        const auto host = separated(labeled, {});
        check(host.size() == 1 && host[0].left >= 74 && host[0].left <= 80,
              "Do not extend the host mask to the preceding label when correcting small type");
    }
    const auto field_from_pixels = [&](std::wstring text, std::wstring_view visible, bool dark,
                                       bool faint_dots = false, bool touching = false, std::wstring detail = {},
                                       bool cropped = false, int left_cut = 0) {
        const uint32_t paper = dark ? 0xff101010 : 0xfffafafa;
        const uint32_t color = dark ? 0xfffafafa : 0xff101010;
        const uint32_t faint = dark ? 0xff606060 : 0xffaaaaaa;
        const uint32_t fringe = dark ? 0xff808080 : 0xff8a8a8a;
        Image source(310, 98, paper);
        int x = 73;
        for (const auto c : visible) {
            if (c == L',') {
                for (int y = 58; y < 63; ++y) std::fill_n(source.row(y) + x, 2, color);
                x += 11;
                continue;
            }
            if (c == L'∗') {
                // One strong pixel sits under a faint letter. It stays
                // connected to the letter at the two lower thresholds.
                for (int y = 48; y < 60; ++y) source.row(y)[x] = fringe;
                source.row(60)[x] = color;
                x += 4;
                continue;
            }
            if (c == L'Ⅸ') {
                // An antialiased nine can split into two columns of ink.
                // Its left half has one tall stroke and a short tail.
                for (int y = 44; y < 61; ++y) {
                    if (y < 53 || y >= 59) std::fill_n(source.row(y) + x, 3, color);
                    std::fill_n(source.row(y) + x + 4, 3, color);
                }
                x += 10;
                continue;
            }
            if (c == L':') {
                for (int y : {48, 49, 57, 58}) std::fill_n(source.row(y) + x, 3, color);
                x += 6;
                continue;
            }
            if (c == L'＠' || c == L'○') {
                // A ring with and without the inner strokes of an at sign.
                for (int row = 0; row < 17; ++row) {
                    const int edge = std::min(row, 16 - row);
                    const int inset = std::max(0, 5 - edge);
                    auto* p = source.row(44 + row) + x;
                    if (!edge) std::fill(p + inset, p + 17 - inset, color);
                    else {
                        p[inset] = p[16 - inset] = color;
                        if (c == L'＠' && row >= 5 && row <= 11) {
                            p[5] = p[11] = color;
                            if (row == 5 || row == 11) std::fill(p + 5, p + 12, color);
                        }
                    }
                }
                x += 20;
                continue;
            }
            const bool dot = c == L'.';
            for (int y = dot ? 58 : 44; y < 61; ++y) {
                std::fill_n(source.row(y) + x, dot ? 3 : 7, dot && faint_dots ? faint : color);
                if ((c == L'ø' || c == L'8') && y > 45 && y < 59) {
                    std::fill_n(source.row(y) + x + 1, 5, paper);
                    if (y == 52) std::fill_n(source.row(y) + x + (c == L'ø' ? 3 : 1), c == L'ø' ? 1 : 5, color);
                }
            }
            if (!dot && touching) std::fill_n(source.row(57) + x + 7, 3, fringe);
            x += dot ? 6 : 10;
        }
        std::vector<OcrLine> reads{{{75 + left_cut, 46, x - 6, 63}, std::move(text)}};
        if (!detail.empty()) reads.push_back({{74, 45, x - 5, 63}, std::move(detail)});
        auto selection = region;
        if (cropped) selection.bottom = 61;
        return sensitive_text_boxes(reads, selection, {},
                                    {source.width(), source.height(), source.pixels().data()});
    };
    for (const auto dark : {true, false}) {
        const auto recovered_mail = field_from_pixels(L"team.sample.net", L"team＠sample.net", dark);
        check(recovered_mail.size() == 1 && recovered_mail[0].contains({73, 44}) && recovered_mail[0].contains({223, 60}),
              "Recover an at sign misread as punctuation when the original glyph and suffix agree");
        check(field_from_pixels(L"team.sample.net", L"team○sample.net", dark).empty() &&
              field_from_pixels(L"team.sample.net", L"team.sample.net", dark).empty() &&
              field_from_pixels(L"team.sample.net", L"team＠samplenet", dark).empty(),
              "A ring, a domain name or a missing suffix cannot recover a mailbox from pixels");
        const auto email = field_from_pixels(L"team@samplenet", L"team@sample.net", dark);
        check(field_from_pixels(L"dev@work. here", L"dev@work,here", dark).empty() &&
              field_from_pixels(L"dev@work. here", L"dev@work.here", dark).size() == 1,
              "Distinguish a low comma followed by a word gap from a period in a domain");
        check(field_from_pixels(L"team@samplenet", L"team@sample∗net", dark).empty(),
              "A single dark pixel still attached to a letter at normal contrast is not a domain period");
        check(email.size() == 1 && email.front().contains({73, 44}) && email.front().contains({214, 60}) &&
              field_from_pixels(L"team@samplenet", L"team@sample.net", dark, true).size() == 1,
              "Verify an omitted email dot against both light and dark source pixels");
        check(field_from_pixels(L"team@samplenet", L"team@samplenet", dark).empty() &&
              field_from_pixels(L"dev.team@server", L"dev.team@server", dark).empty() &&
              field_from_pixels(L"dev@work, here", L"dev@work.here", dark).empty() &&
              field_from_pixels(L"team@sample1", L"team@sample.1", dark).empty(),
              "Require a visible domain dot with a close alphabetic suffix and reject comma-separated prose");
        check(field_from_pixels(L"192 . 02 . 8", L"192.0.2.8", dark).size() == 1 &&
              field_from_pixels(L"12 . 70 . 01", L"12.70.0.1", dark).size() == 1 &&
              field_from_pixels(L"192028", L"192.0.2.8", dark).empty(),
              "Recover a short address only with all digits and some punctuation in the reading");
        check(field_from_pixels(L"192 . 02 . 8 : 80", L"192.0.2.8:80", dark).size() == 1 &&
              field_from_pixels(L"192028:443", L"192.0.2.8:443", dark, true).size() == 1 &&
              field_from_pixels(L"0 . 010:65535", L"0.0.1.0:65535", dark).size() == 1 &&
              field_from_pixels(L"127.88.1:80", L"127.8.8.1:80", dark).size() == 1 &&
              field_from_pixels(L"127.00.2:80", L"127.ø.ø.2:80", dark).size() == 1,
              "Check address periods and the port colon independently when recognition joins octets");
        for (const auto text : {L"IP: 192.02.8:80", L"IP: 192.0.2.8:80", L"IP:192.0.2.8:80"}) {
            const auto labeled = field_from_pixels(text, L"IP:192.0.2.8:80", dark);
            check(labeled.size() == 1 && labeled[0].left >= 96 && labeled[0].left <= 99 && labeled[0].right >= 174,
                  "Cover every address digit without obscuring the adjacent field label");
        }
        check(field_from_pixels(L"IP: 192.02.8:80", L"IP:192.0.2.8.80", dark).empty() &&
              field_from_pixels(L"IP: 192.02.8:80", L"IP:192.0.2.8:8", dark).empty() &&
              field_from_pixels(L"91.2345.67:42", L"01.23.45.67:42", dark, false, false, L"01.23.45.67 : 42").empty(),
              "Do not infer a host from a missing separator, unmatched port or confirmed padded number");
        const auto clipped_address = field_from_pixels(L"192.0.2.8:443", L"192.0.2.8:443", dark, false, false, {}, false, 22);
        check(clipped_address.size() == 1 && clipped_address.front().contains({73, 44}),
              "Include the missing leading digit when a recognized address has an offset word box");
        check(field_from_pixels(L"192.02.8:80", L"192.0.2.8.80", dark).empty() &&
              field_from_pixels(L"192.02.8:80", L"192.0.2.880", dark).empty() &&
              field_from_pixels(L"192.02.8:80", L"192.0.2.8:8", dark).empty() &&
              field_from_pixels(L"192.02.8:65536", L"192.0.2.8:65536", dark).empty() &&
              field_from_pixels(L"192.02.8:000080", L"192.0.2.8:000080", dark).empty() &&
              field_from_pixels(L"127.00.1:80", L"127.0.0.1:80", dark).empty() &&
              field_from_pixels(L"127.99.1:80", L"127.ø.ø.1:80", dark).empty() &&
              field_from_pixels(L"0000:8000", L"0.0.0.0:8000", dark).empty(),
              "Do not infer addresses from a missing colon, inconsistent port, local or wildcard field");
        check(field_from_pixels(L"127.9.9.1", L"127.ø.ø.1", dark).empty() &&
              field_from_pixels(L"127.9.9.1", L"127.ø.ø.1", dark, false, false, {}, true).size() == 1 &&
              field_from_pixels(L"127.9.9.1", L"127.8.8.1", dark).size() == 1 &&
              field_from_pixels(L"127.9.9.1", L"127.ø.8.1", dark).size() == 1 &&
              field_from_pixels(L"192.9.9.1", L"192.ø.ø.1", dark).size() == 1,
              "Require two visibly dotted zeroes at the localhost field before overriding an OCR guess");
        check(field_from_pixels(L"127.9.9.1:80", L"127.ø.ø.1:80", dark).empty() &&
              field_from_pixels(L"127.0.0.180", L"127.ø.ø.1:80", dark).empty() &&
              field_from_pixels(L"8.9.9.8", L"ø.ø.ø.ø", dark).empty() &&
              field_from_pixels(L"9.9.9.9:8080", L"ø.ø.ø.ø:8080", dark).empty(),
              "Verify dotted zeros and the printed port separator on loopback and wildcard fields");
        check(field_from_pixels(L"| 27.0.0.1", L"127.0.0.1", dark, false, false, L"127.0.0.1").empty() &&
              field_from_pixels(L"127.0.0.1:80", L"127.0.0.1:80", dark, false, false, L"l27.0.0.1:80").empty(),
              "Verify a confused leading one against the last digit and another reading of the same host");
        check(field_from_pixels(L"l27.0.0.1", L"127.0.0.1", dark).size() == 1 &&
              field_from_pixels(L"l27.0.0.1", L"27.0.0.1", dark, false, false, L"127.0.0.1").size() == 1 &&
              field_from_pixels(L"l27.0.0.1", L"827.0.0.1", dark, false, false, L"127.0.0.1").size() == 1 &&
              field_from_pixels(L"227.0.0.1", L"227.0.0.1", dark, false, false, L"127.0.0.1").size() == 1 &&
              field_from_pixels(L"l27.0.0.1:80", L"127.0.0.180", dark, false, false, L"127.0.0.1:80").size() == 1,
              "Never suppress a numeric conflict, uncorroborated field, missing digit or absent colon");
        check(field_from_pixels(L"127.0.0.180", L"127.ø.ø.180", dark).size() == 1 &&
              field_from_pixels(L"127.0.0.180", L"127.ø.ø.1Ⅸ0", dark).size() == 1 &&
              field_from_pixels(L"127.8.8.1:80", L"127.ø.ø.1Ⅸ0", dark).size() == 1 &&
              field_from_pixels(L"127.8.8.1:80", L"127.8.8.1:80", dark).size() == 1 &&
              field_from_pixels(L"127.9.9.1:80", L"127.ø.ø.1.80", dark).size() == 1 &&
              field_from_pixels(L"127.9.9.1:80", L"127.ø.ø.1:80", dark, false, false, {}, true).size() == 1 &&
              field_from_pixels(L"8.9.9.8:80", L"8.ø.ø.8:80", dark).size() == 1,
              "Preserve nearby nonlocal addresses with similar digits, cropped glyphs and ambiguous separators");
        const auto restored = field_from_pixels(L"10 . 23 . 30142", L"10.23.30.142", dark);
        check(restored.size() == 1 && restored[0].contains({73, 44}) && restored[0].contains({177, 60}),
              "Verify a lost address separator against the original light or dark image");
        check(field_from_pixels(L"10 . 23 . 30142", L"10.23.30.142", dark, true).size() == 1 &&
              field_from_pixels(L"10 . 23 . 30142", L"10.23.30.142", dark, false, true).size() == 1 &&
              field_from_pixels(L"2B3 . 0 113 157", L"203.0.113.157", dark).size() == 1,
              "Recover faint periods and separate anti-aliased digits before checking address groups");
        check(field_from_pixels(L"10 . 23 . 30142", L"10.23.30142", dark).empty() &&
              field_from_pixels(L"10 . 23 . 30142", L"10.23.30142", dark, true, true).empty() &&
              field_from_pixels(L"312 . 5 . 51204", L"312.5.5.1204", dark, true).empty() &&
              field_from_pixels(L"134 O9 O07.53", L"134.09.007.53", dark).empty() &&
              field_from_pixels(L"134 B9 Q07.53", L"134.09.007.53", dark, false, false, L"134.09.007,53").empty() &&
              field_from_pixels(L"99O.512 . 50 12", L"990.512.50.12", dark).empty() &&
              field_from_pixels(L"99O . 23 . 30142", L"990.23.30.142", dark).empty() &&
              field_from_pixels(L"512 . 512 . 512512", L"512.512.512.512", dark).empty() &&
              field_from_pixels(L"127 . 0 . 01", L"127.0.0.1", dark).empty(),
              "Do not infer an address with missing dots, out-of-range groups or a loopback number");
    }
    const std::array neighbors{
        OcrLine{{20, 18, 515, 50}, L"192.0.2.3, 198.51.100.6", {
            {{20, 18, 206, 50}, L"192.0.2.3"}, {{258, 18, 515, 50}, L"198.51.100.6"}}},
        OcrLine{{43, 106, 501, 138}, L"4111 · 1111 · 1111 · 1111"},
        OcrLine{{43, 167, 501, 199}, L"4111 - 1111 ． 1111 - 1111"},
    };
    const auto guarded = sensitive_text_boxes(neighbors, region);
    check(guarded.size() == 4 && guarded[0].right < guarded[1].left &&
          guarded[2].top <= 98 && guarded[2].right >= 508,
          "Separate adjacent addresses and cover large digit strokes beyond the Windows OCR boxes");
    const auto plain = plan_ocr_tiles({725, 449}, 2600).front();
    const auto detailed = redaction_detail_tile(plain, 2600);
    const auto wide = plan_ocr_tiles({1920, 1080}, 3000).front();
    const auto wide_detail = redaction_detail_tile(wide, 3000);
    const auto large = plan_ocr_tiles({2048, 1600}, 3000).front();
    check(wide_detail.raster == Point{2400, 1350} && wide_detail.sample == wide.sample && wide_detail.owned == wide.owned &&
          redaction_detail_tile(wide, 2400).raster == wide.raster && redaction_detail_tile(large, 3000).raster == large.raster,
          "Use a bounded intermediate detail pass for desktop captures, including the OCR engine border");
    check(detailed.raster == Point{1450, 898} && detailed.sample == plain.sample &&
          detailed.owned == plain.owned && redaction_detail_tile(plain, 1100).raster == plain.raster,
          "Keep the sharpened redaction pass in the original coordinates and within the engine limit");
    const std::array numeric_rows{
        OcrLine{{60, 76, 242, 94}, L"192 . 0 . 212"},
        OcrLine{{61, 74, 241, 95}, L"192 . 0 . 2 . 12"},
        OcrLine{{55, 164, 318, 182}, L"138 0000 1234"},
        OcrLine{{55, 205, 318, 218}, L"ordinary text"},
    };
    const auto crops = redaction_field_tiles(numeric_rows, region, 2600);
    check(crops.size() == 2 && intersect(crops[0].sample, region) == crops[0].sample &&
          crops[1].sample.contains({60, 176}) && crops[0].raster.x > crops[0].sample.width() &&
          redaction_field_tiles(numeric_rows, region, 300).empty(),
          "Reread small numeric regions once without crossing the selection or the engine bounds");
    Image form(620, 790, 0xffffffff);
    std::vector<OcrLine> candidates;
    for (int i = 0; i < 12; ++i) {
        const int y = 38 + i * 58;
        for (int j = y; j < y + 15; ++j) std::fill_n(form.row(j) + 62, 170, 0xff222222);
        candidates.push_back({{60, y - 2, 235, y + 17}, i ? L"192 . 0 . 212" : L"192.0.2.12"});
    }
    const OcrPixels pixels{form.width(), form.height(), form.pixels().data()};
    const auto field_plan = redaction_field_tiles(std::span(candidates).first(3), form.bounds(), 2600, pixels);
    check(field_plan.size() == 4 && field_plan[0].sample.contains({62, 96}) && field_plan[1].sample.contains({62, 154}) &&
          field_plan[0].sample == field_plan[2].sample && field_plan[1].sample == field_plan[3].sample &&
          field_plan[0].raster.y > field_plan[2].raster.y,
          "Skip a fully covered field and read distinct candidates before trying a different scale");
    const auto dense = redaction_field_tiles(candidates, form.bounds(), 2600, pixels);
    int raster_area = 0;
    for (const auto& tile : dense) raster_area += tile.raster.x * tile.raster.y;
    check(dense.size() <= 8 && raster_area <= 4 * 1024 * 1024, "Cap all close-ups together");
    auto late = candidates;
    for (size_t i = 0; i < 8; ++i) late[i].text = L"192.0.2.12";
    const auto remaining = redaction_field_tiles(late, form.bounds(), 2600, pixels);
    check(!remaining.empty() && remaining.front().sample.contains({62, 38 + 8 * 58}) && remaining.size() <= 8,
          "Fully recognized initial rows must leave room for unresolved fields farther down the form");
    std::stop_source stopped;
    stopped.request_stop();
    check(redaction_field_tiles(candidates, form.bounds(), 2600, pixels, stopped.get_token()).empty(),
          "Do not schedule further field OCR when canceled");
    check(sensitive_text_boxes(lines, region, stopped.get_token()).empty(), "Canceled analysis yields no masks");

    Document document;
    Mark first;
    first.to = {5, 5};
    document.push(first);
    std::vector<Mark> masks;
    for (const auto box : boxes) {
        Mark mask;
        mask.tool = Tool::Mosaic;
        mask.from = {box.left, box.top};
        mask.to = {box.right, box.bottom};
        masks.push_back(std::move(mask));
    }
    document.push_batch(std::move(masks));
    check(document.marks().size() == 5, "Redaction commits all masks");
    document.undo();
    check(document.marks().size() == 1, "Undo reverts the whole scan and keeps earlier annotations");
    document.redo();
    check(document.marks().size() == 5, "Redo restores all masks");
}

void capture_clipboard_formats() {
    Image source(38, 26, 0xff123456u);
    source.row(0)[0] = 0;
    ComPtr<IDataObject> offer;
    auto image = std::make_shared<const Image>(std::move(source));
    const std::weak_ptr<const Image> retained = image;
    check(SUCCEEDED(make_image_clipboard_data(std::move(image), offer)), "Build screenshot clipboard offer");
    check(!retained.expired(), "A delayed offer holds the original immutable pixels");
    const auto format = [](const wchar_t* name, LONG index = -1, DWORD medium = TYMED_HGLOBAL) {
        return FORMATETC{static_cast<CLIPFORMAT>(RegisterClipboardFormatW(name)), nullptr, DVASPECT_CONTENT, index, medium};
    };
    struct Data {
        STGMEDIUM value{};
        ~Data() { ReleaseStgMedium(&value); }
    } descriptor, png, file, bitmap;
    auto descriptor_format = format(CFSTR_FILEDESCRIPTORW);
    check(SUCCEEDED(offer->GetData(&descriptor_format, &descriptor.value)), "Expose a filename for Explorer");
    const auto* files = static_cast<const FILEGROUPDESCRIPTORW*>(GlobalLock(descriptor.value.hGlobal));
    check(files != nullptr, "Read the clipboard file descriptor");
    const bool names_png = files->cItems == 1 && std::wstring_view(files->fgd[0].cFileName).ends_with(L"-38x26.png");
    GlobalUnlock(descriptor.value.hGlobal);
    check(names_png, "Explorer gets one PNG with the original dimensions in its name");
    auto invalid_index = format(CFSTR_FILECONTENTS, 1, TYMED_ISTREAM);
    check(offer->QueryGetData(&invalid_index) == DV_E_LINDEX, "Reject a paste request for a second file");
    auto file_format = format(CFSTR_FILECONTENTS, 0, TYMED_ISTREAM);
    auto png_format = format(L"PNG");
    check(SUCCEEDED(offer->GetData(&file_format, &file.value)) && SUCCEEDED(offer->GetData(&png_format, &png.value)),
          "Offer independent file and image data to paste targets");
    STATSTG stat{};
    check(SUCCEEDED(file.value.pstm->Stat(&stat, STATFLAG_NONAME)) && stat.cbSize.QuadPart > 8 &&
          stat.cbSize.QuadPart <= 4096 && stat.cbSize.QuadPart <= GlobalSize(png.value.hGlobal), "Read PNG payload lengths");
    std::array<BYTE, 4096> bytes{};
    ULONG read{};
    const auto length = static_cast<ULONG>(stat.cbSize.QuadPart);
    check(SUCCEEDED(file.value.pstm->Read(bytes.data(), length, &read)) && read == length, "Read the virtual file from its beginning");
    const auto* png_bytes = static_cast<const BYTE*>(GlobalLock(png.value.hGlobal));
    check(png_bytes != nullptr, "Read the native PNG format");
    constexpr std::array<BYTE, 8> signature{137, 80, 78, 71, 13, 10, 26, 10};
    const bool same_png = std::equal(signature.begin(), signature.end(), bytes.begin()) &&
                          std::equal(bytes.begin(), bytes.begin() + length, png_bytes);
    GlobalUnlock(png.value.hGlobal);
    check(same_png, "File and image paste return the same PNG bytes");
    FORMATETC dib_format{CF_DIBV5, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    check(SUCCEEDED(offer->GetData(&dib_format, &bitmap.value)), "Continue to support DIBV5-only consumers");
    const auto* header = static_cast<const BITMAPV5HEADER*>(GlobalLock(bitmap.value.hGlobal));
    check(header != nullptr, "Read the DIBV5 format");
    const auto* pixels = reinterpret_cast<const uint32_t*>(header + 1);
    const bool dib_matches = header->bV5Width == 38 && header->bV5Height == -26 && pixels[0] == 0 && pixels[1] == 0xff123456u;
    GlobalUnlock(bitmap.value.hGlobal);
    check(dib_matches, "DIBV5 preserves source sizes, alpha and color");
    FORMATETC classic_dib_format{CF_DIB, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    Data classic_dib, gdi_bitmap;
    check(SUCCEEDED(offer->GetData(&classic_dib_format, &classic_dib.value)), "Support classic CF_DIB consumers (WinForms/WPF)");
    const auto* classic_hdr = static_cast<const BITMAPINFOHEADER*>(GlobalLock(classic_dib.value.hGlobal));
    const bool classic_ok = classic_hdr && classic_hdr->biSize == sizeof(BITMAPINFOHEADER) &&
                            classic_hdr->biWidth == 38 && classic_hdr->biHeight == 26 && classic_hdr->biBitCount == 32;
    if (classic_hdr) GlobalUnlock(classic_dib.value.hGlobal);
    check(classic_ok, "Classic CF_DIB exposes standard bottom-up 32bpp header");
    FORMATETC gdi_format{CF_BITMAP, nullptr, DVASPECT_CONTENT, -1, TYMED_GDI};
    check(SUCCEEDED(offer->GetData(&gdi_format, &gdi_bitmap.value)) && gdi_bitmap.value.tymed == TYMED_GDI &&
          gdi_bitmap.value.hBitmap != nullptr, "Support CF_BITMAP OLE consumers");
    BITMAP bm{};
    check(GetObjectW(gdi_bitmap.value.hBitmap, sizeof(bm), &bm) == sizeof(bm) && bm.bmWidth == 38 && bm.bmHeight == 26,
          "CF_BITMAP dimensions match source image");
    offer.Reset();
    check(retained.expired(), "Releasing an offer frees its source even when encoded data is still in use");
}

void screenshot_filename() {
    constexpr SYSTEMTIME local{2026, 12, 2, 8, 7, 2, 1, 37};
    constexpr Point size{1440, 900};
    check(image_filename({}, local, size, ImageFormat::PNG) == L"WSnip-20261208-070201-037-1440x900.png",
        "Preserve the original quick-save format");
    check(image_filename(L"截图-{yyyy}_{MM}_{dd}-{HH}_{mm}_{ss}-{w}x{h}", local, size, ImageFormat::TIFF, true) ==
        L"截图-2026_12_08-07_02_01-1440x900-037.tiff", "Expand timestamps, dimensions and format");
    check(image_filename(L"截图-{SSS}-{SSS}", local, size, ImageFormat::JPEG, true) == L"截图-037-037.jpg",
        "Repeat fields and append fractional seconds only when omitted");
    check(image_filename(L"  ..  ", local, size, ImageFormat::PNG) == L"WSnip-20261208-070201.png",
        "Keep default fallback for unusable filename");
    check(image_filename(L"..\\another/drive:name*? ", local, size, ImageFormat::BMP) == L"-another-drive-name--.bmp",
        "Keep generated names inside the selected directory");
    check(image_filename(L"cOm\u00b9.notes", local, size, ImageFormat::PNG) == L"WSnip-cOm\u00b9.notes.png" &&
        image_filename(L"nul .jpeg", local, size, ImageFormat::PNG) == L"WSnip-nul .jpeg.png", "Avoid DOS device names");

    GUID id{};
    wchar_t key[40]{};
    check(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, key, static_cast<int>(std::size(key))), "Create export test directory name");
    struct Scratch {
        std::filesystem::path directory;
        ~Scratch() { std::error_code error; std::filesystem::remove_all(directory, error); }
    } scratch{std::filesystem::temp_directory_path() / (std::wstring(L"WSnip-save-") + key)};
    const auto path = scratch.directory / L"collision.png";
    const Image first(2, 1, 0xff123456), second(2, 1, 0xff654321);
    std::filesystem::path receipt;
    check(save_image(first, ImageFormat::PNG, path, ExistingImage::KeepBoth, 96, &receipt) && receipt == path &&
        save_image(second, ImageFormat::PNG, path, ExistingImage::KeepBoth, 96, &receipt) &&
        receipt == scratch.directory / L"collision-2.png", "Quick save returns the actual path after a name collision");
    const auto original = load_image(path);
    const auto sibling = load_image(scratch.directory / L"collision-2.png");
    check(std::ranges::equal(original.pixels(), first.pixels()) && std::ranges::equal(sibling.pixels(), second.pixels()),
        "Collision handling preserves original and new pixels");
    check(std::distance(std::filesystem::directory_iterator(scratch.directory), std::filesystem::directory_iterator{}) == 2,
        "Release the image staging file after successful save");
    const Image captured(301, 181, 0xff406080);
    for (const auto format : {ImageFormat::PNG, ImageFormat::JPEG, ImageFormat::BMP, ImageFormat::TIFF}) {
        const auto scaled = scratch.directory / (std::wstring(L"logical.") + extension(format));
        check(save_image(captured, format, scaled, ExistingImage::Replace, 144), "Save a 150% capture at 100% scale");
        check(load_image(scaled).bounds() == Rect{0, 0, 201, 121}, "Image encoder writes the rounded logical dimensions");
    }
    const Image translucent(10, 8, 0x80604020);
    const auto scaled = scratch.directory / L"alpha.png";
    check(save_image(translucent, ImageFormat::PNG, scaled, ExistingImage::Replace, 192), "Downsample a transparent pin");
    const auto alpha = load_image(scaled);
    check(alpha.bounds() == Rect{0, 0, 5, 4} && std::ranges::all_of(alpha.pixels(), [](uint32_t px) { return px == 0x80604020; }),
          "PNG downsampling preserves premultiplied color and alpha");
    const auto native = scratch.directory / L"physical.png";
    check(save_image(captured, ImageFormat::PNG, native, ExistingImage::Replace, 96), "Save at 100% on a standard monitor");
    check(load_image(native).bounds() == captured.bounds(), "DPI alone never changes the original image or preview");
    check(quick_save_image(captured, ImageFormat::PNG, scratch.directory, L"capture-{w}x{h}", 144),
          "Quick save supports logical output dimensions");
    const auto saved = std::ranges::find_if(std::filesystem::directory_iterator(scratch.directory), std::filesystem::directory_iterator{},
        [](const auto& entry) { return entry.path().filename().native().starts_with(L"capture-301x181-"); });
    check(saved != std::filesystem::directory_iterator{} && load_image(saved->path()).bounds() == Rect{0, 0, 201, 121},
          "A scaled quick save names the original capture dimensions");

    const auto formats = image_export_formats();
    for (const auto base : {ImageFormat::PNG, ImageFormat::JPEG, ImageFormat::BMP, ImageFormat::TIFF}) {
        check(std::ranges::any_of(formats, [base](const auto& item) { return item.format == base; }),
              "Keep the four basic formats available");
    }
    const Image codec_sample(256, 256, 0xff4183da);
    for (const auto codec : {ImageFormat::HEIC, ImageFormat::AVIF}) {
        const bool present = std::ranges::any_of(formats, [codec](const auto& item) { return item.format == codec; });
        const auto selected = effective_image_format(codec);
        check(selected == (present ? codec : ImageFormat::PNG), "The format list matches actual encoding capability");
        std::filesystem::path output;
        check(quick_save_image(codec_sample, codec, scratch.directory, L"optional-codec-{w}-{SSS}", 96, &output),
              "Quick save uses the available system codec or falls back to PNG");
        check(output.extension() == (std::wstring(L".") + extension(selected)), "Write the actual format's extension");
        if (!present) {
            const auto explicit_path = scratch.directory / (std::wstring(L"unsupported.") + extension(codec));
            check(!save_image(codec_sample, codec, explicit_path) && !std::filesystem::exists(explicit_path),
                  "An explicit unsupported export cannot leave a misleading file on disk");
            const auto fallback = load_image(output);
            check(fallback.bounds() == codec_sample.bounds() && std::ranges::equal(fallback.pixels(), codec_sample.pixels()),
                  "Fallback outputs the original pixels as a standard PNG");
        }
    }
}

void translation_source_text() {
    check(merge_translation_lines(L"This is a broken\nline from a PDF.\r\n\r\nSecond para-\rgraph here.") ==
          L"This is a broken line from a PDF.\r\n\r\nSecond paragraph here.", "Reflow PDF lines and dehyphenate across line endings");
    check(merge_translation_lines(L"\ufeff\u00a0中文\u200b\n断行\u3000") == L"中文断行" &&
          merge_translation_lines(L" \ufeff  ").empty(), "Clean copied text before determining line boundaries");
    check(split_code_identifiers(L"fetchUserProfile_v2\r\nHTTPRequest-handler") == L"fetch User Profile v2\r\nHTTP Request handler",
          "Split code words, including acronym and number boundaries");
    const std::wstring sample = L"参数(JSON2XML, snake_case)\n\n__hello--world -42\r\t🐈 小猫";
    const std::wstring expected = L"参数(JSON2 XML, snake case)\n\nhello--world -42\r\t🐈 小猫";
    check(split_code_identifiers(sample) == expected && split_code_identifiers(expected) == expected,
          "Preserve indentation, paragraph breaks, punctuation and non-Latin text on repeated formatting");
}

void ocr_geometry() {
    const auto draft = ocr_source_counts(L"A\r\n\r\n B\n\u4e2d\u6587\rC\u2028\u2029");
    check(draft.lines == 4 && draft.characters == 12,
          "Count the current OCR draft including spaces and one character per line break");
    const auto emoji = ocr_source_counts({L"\xd83d\xde00\r\n\n", 5});
    check(emoji.lines == 1 && emoji.characters == 3 && ocr_source_counts({}).characters == 0,
          "Allow a UTF-16 pair and empty trailing lines in source counts");
    const auto tiles = plan_ocr_tiles({800, 8200}, 2600);
    check(tiles.size() > 1, "long text images are split to fit the engine");
    int bottom = 0;
    for (const auto& tile : tiles) {
        check(tile.owned.top == bottom && tile.owned.width() == 800, "OCR owns each full row exactly once");
        check(intersect(tile.sample, tile.owned) == tile.owned, "OCR reads every owned pixel");
        check(tile.raster.x + 2 * tile.border <= 2600 && tile.raster.y + 2 * tile.border <= 2600, "OCR padding fits the engine");
        bottom = tile.owned.bottom;
    }
    check(bottom == 8200 && tiles[0].sample.bottom > tiles[1].sample.top, "OCR samples overlap without leaving gaps in ownership");
    const auto enlarged_tile = plan_ocr_tiles({220, 82}, 2600).front();
    check(enlarged_tile.raster == Point{440, 164}, "small text is enlarged before recognition");
    const auto box = ocr_word_bounds(enlarged_tile, 32, 22, 80, 24);
    check(box == Rect{10, 5, 50, 17}, "OCR boxes map back through padding and scale");
    const auto& lower = tiles[2];
    check(ocr_word_bounds(lower, 12, 30, 40, 20).top == lower.sample.top + 18, "OCR boxes restore long-image offsets");
    check(ocr_word_bounds(enlarged_tile, std::numeric_limits<float>::quiet_NaN(), 0, 10, 10).empty(), "invalid word boxes are ignored");
    check(plan_ocr_tiles({800, 2'000'000}, 2600).empty(), "OCR refuses excessive numbers of tiles");
    check(plan_ocr_tiles({500, 0}, 2600).empty(), "OCR rejects an empty image");
    const auto wide = plan_ocr_tiles({3840, 2160}, 2600);
    check(wide.size() == 1 && wide.front().owned == Rect{0, 0, 3840, 2160}, "OCR keeps whole lines on a 4K desktop");
    const OcrLine mixed_lines[] = {{{}, L"第一行"}, {{}, L""}, {{}, L"Second line ☀"}};
    check(join_ocr_lines(mixed_lines) == L"第一行\r\nSecond line ☀",
        "OCR preserves Unicode and uses Windows clipboard line endings");
    check(normalize_ocr_line_text(L"你 好 世 界 wsnip 桌 面 截 图 测 试") == L"你好世界 wsnip 桌面截图测试",
        "OCR removes WinRT inter-character CJK spaces while keeping Latin word spacing");
    check(normalize_ocr_line_text(L"中 文 ， 标 点 ！ （ 测 试 ） Hello World 2026") == L"中文，标点！（测试） Hello World 2026",
        "OCR normalizes CJK punctuation spacing without altering English");
    const OcrLine paragraph_lines[] = {
        {{10, 10, 140, 30}, L"Wrapped"}, {{12, 35, 88, 55}, L"text."},
        {{10, 90, 140, 110}, L"中文"}, {{10, 118, 110, 138}, L"换行"},
        {{180, 118, 245, 138}, L"Next column"},
    };
    std::vector<size_t> offsets;
    const auto paragraphs = join_ocr_lines(paragraph_lines, OcrTextFlow::Paragraphs, &offsets);
    check(paragraphs == L"Wrapped text.\r\n\r\n中文换行\r\n\r\nNext column" && offsets.size() == std::size(paragraph_lines),
          "OCR merges wrapped prose and keeps paragraph and column breaks");
    for (size_t i = 0; i < offsets.size(); ++i) {
        check(paragraphs.substr(offsets[i], paragraph_lines[i].text.size()) == paragraph_lines[i].text,
              "Merged OCR keeps each original line selectable");
    }
    check(merge_ocr_transcript(L"A long wrapped para-\r\ngraph follows.\n\n中文\r换行\r\n1. Numbered item") ==
          L"A long wrapped paragraph follows.\r\n\r\n中文换行\r\n\r\n1. Numbered item",
          "Cloud OCR merges prose and keeps blank lines, list breaks and native newlines");
    const std::wstring literal = L"Name\tCount\r\nSample\t12\r\n```cpp\r\n    int x;\r\n\r\n    int y;\r\n```";
    check(merge_ocr_transcript(literal) == literal, "Cloud OCR keeps TSV and fenced code lines intact");
    const Point viewport{420, 400};
    check(ocr_preview_region({600, 8400}, viewport, {0, 0}) == Rect{0, 0, 600, 571}, "long preview starts at the top");
    const auto end = ocr_preview_region({600, 8400}, viewport, {300, 8399});
    check(end.bottom == 8400 && end.width() == 600 && end.contains({300, 8399}), "scrolling can reach the final OCR line");
    const auto panorama = ocr_preview_region({8400, 600}, viewport, {5600, 300});
    check(panorama.height() == 600 && panorama.width() == 630 && panorama.contains({5600, 300}), "wide preview follows OCR text on the horizontal axis");
    check(ocr_preview_region({640, 480}, viewport, {}) == Rect{0, 0, 640, 480}, "ordinary OCR images fit in the full preview");
    const Point screen{1920, 1080};
    OcrAutoReview policy;
    const auto decide = [&](Point image, int dpi = 96, bool alternate = false, bool scrolling = false,
                            OcrPresentation mode = OcrPresentation::Automatic) {
        return review_ocr(mode, image, dpi, screen, dpi, scrolling, alternate, policy);
    };
    check(!decide({300, 150}).opens_review && decide({300, 150}).review_result, "Small OCR selections copy and check the result");
    check(!decide({300, 400}).opens_review && decide({300, 401}).opens_review, "Only heights above 400 DIP open review");
    check(!decide({300, 600}, 144).opens_review && decide({300, 601}, 144).opens_review, "Height respects the source display DPI");
    check(!decide({1728, 400}).opens_review && decide({1729, 400}).opens_review, "Areas strictly above one third open review");
    const auto mixed_dpi = [&](Point image, int source_dpi, int target_dpi) {
        return review_ocr(OcrPresentation::Automatic, image, source_dpi, screen, target_dpi, false, false, policy).opens_review;
    };
    check(!mixed_dpi({768, 400}, 96, 144) && mixed_dpi({769, 400}, 96, 144) &&
          !mixed_dpi({1800, 400}, 144, 96), "Compare an image and its destination display in DIP area at mixed DPI");
    check(decide({300, 150}, 96, false, true).opens_review, "A short result from scrolling capture is still a long screenshot");
    check(decide({300, 150}, 96, true).opens_review && !decide({300, 1800}, 96, true).review_result &&
          !decide({300, 1800}, 96, true).opens_review, "Alt inverts the initial decision and never auto-promotes forced copy");
    check(!decide({300, 1800}, 96, true, false, OcrPresentation::Review).opens_review &&
          !decide({1920, 1080}, 96, false, true, OcrPresentation::Copy).opens_review,
          "Explicit modes override the automatic image checks");
    policy.open_on_large_region = false;
    check(!decide({1920, 1080}, 96, false, true).opens_review && decide({1920, 1080}, 96, false, true).review_result,
          "Disabling large capture review leaves the result checks in use");

    const std::array recognized{OcrLine{{}, L"A \U00020000"}, OcrLine{{}, L"\t\u00a0\u3000"}, OcrLine{{}, L"字"}};
    policy.max_silent_lines = 2;
    policy.max_silent_characters = 3;
    policy.open_on_table = false;
    check(!ocr_result_needs_review(recognized, true, policy), "Whitespace is ignored, surrogate pairs count once, and matching the limit copies");
    check(!ocr_transcript_needs_review(L"A \U00020000\r\n\u3000\n字", policy), "A cloud transcript at either limit stays silent");
    policy.max_silent_lines = 1;
    check(ocr_result_needs_review(recognized, false, policy), "Only nonempty OCR lines count toward an enabled limit");
    check(ocr_transcript_needs_review(L" First\r\n \u2028Next", {1, 0, false, false}), "Count nonempty lines in cloud OCR");
    policy.max_silent_lines = 0;
    policy.max_silent_characters = 2;
    check(ocr_result_needs_review(recognized, false, policy), "A character overflow opens review even with no line limit");
    policy.max_silent_characters = 0;
    check(!ocr_result_needs_review(recognized, true, policy) && !decide({300, 150}).review_result,
          "Disabling every result check keeps the result silent");
    policy.open_on_table = true;
    check(ocr_result_needs_review(recognized, true, policy) && decide({300, 150}).review_result,
          "Table review can remain enabled on its own");
}

void ocr_table_layout() {
    const auto row = [](int top, std::initializer_list<std::pair<int, std::wstring_view>> entries) {
        OcrLine line;
        for (const auto& [left, text] : entries) {
            const Rect bounds{left, top, left + static_cast<int>(text.size()) * 7, top + 14};
            line.bounds = unite(line.bounds, bounds);
            line.words.push_back({bounds, std::wstring(text)});
        }
        return line;
    };
    const std::vector<OcrLine> observations{
        row(0, {{8, L"Weekly report"}}),
        row(34, {{8, L"Full"}, {41, L"name"}, {151, L"Count"}, {251, L"Note"}}),
        row(58, {{9, L"Ada"}, {150, L"12"}, {252, L"A|B"}}),
        row(82, {{8, L"张"}, {18, L"三"}}),
        row(106, {{7, L"Grace"}, {152, L"7"}, {250, L"Ready"}}),
        row(135, {{8, L"Footer"}}),
    };
    const auto table = extract_ocr_table(observations);
    check(table && table->rows.size() == 4, "OCR finds table rows between heading and footer");
    check(table->rows[0] == std::vector<std::wstring>{L"Full name", L"Count", L"Note"}, "closely spaced words stay in one table cell");
    check(table->rows[2] == std::vector<std::wstring>{L"张三", L"", L""}, "sparse rows preserve blank cells and Unicode");
    check(table->gaps.size() == 2 && table->gaps.front().row == 2 && table->gaps.front().column == 1 &&
          table->gaps.front().search_bounds.contains({160, 86}), "missing-cell retries use only the inferred row and column");
    check(format_ocr_table(*table, OcrTableFormat::Markdown).find(L"| Ada | 12 | A\\|B |") != std::wstring::npos,
          "Markdown table escapes pipes");
    check(format_ocr_table(*table, OcrTableFormat::Tsv) == L"Full name\tCount\tNote\r\nAda\t12\tA|B\r\n张三\t\t\r\nGrace\t7\tReady",
          "TSV preserves column slots and Windows line endings");
    const std::vector prose{row(0, {{9, L"Words"}, {51, L"form"}, {87, L"normal"}, {135, L"sentences"}}),
                            row(18, {{9, L"Line"}, {43, L"two"}})};
    check(!extract_ocr_table(prose), "OCR does not convert ordinary prose into a table");
}

void capture_history() {
    GUID id{};
    wchar_t key[39]{};
    check(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, key, static_cast<int>(std::size(key))), "Name history fixture");
    struct Scratch {
        std::filesystem::path directory;
        ~Scratch() { std::error_code error; std::filesystem::remove_all(directory, error); }
    } scratch{std::filesystem::temp_directory_path() / (std::wstring(L"WSnip-history-") + key)};
    {
        CaptureHistory history(scratch.directory);
        check(!history.record_shared({}) && !history.record_shared(std::make_shared<const Image>()),
              "Missing and empty snapshots do not create history jobs");
        auto captured = std::make_shared<const Image>(256, 144, 0x80800000);
        const auto entry = history.record_shared(captured);
        const auto items = history.recent();
        check(entry && items.size() == 1 && items.front().size == Point{256, 144} && items.front().name == entry->name,
              "The capture receipt identifies the newly captured image before or after writing");
        if (auto pending = history.pending_image(*entry))
            check(pending == captured, "The history writer reads the same frozen snapshot as a pin");
        captured = std::make_shared<const Image>(256, 144, 0xff112233);
        auto snapshot = history.snapshot(*entry);
        check(snapshot && snapshot->row(0)[0] == 0x80800000, "Replacing the pin cannot change its old history entry");
        const auto preview = history.snapshot(items.front(), {128, 100});
        check(preview && preview->bounds() == Rect{0, 0, 128, 72} && preview->row(0)[0] == 0x80800000,
              "Pending history previews are scaled in premultiplied pixels");
    }
    {
        CaptureHistory reopened(scratch.directory);
        const auto items = reopened.recent();
        check(items.size() == 1, "History is restored from a previous WSnip instance");
        const auto thumb = reopened.thumbnail(items.front());
        check(thumb.width() == 212 && thumb.height() == 119 && thumb.row(12)[12] == 0x80800000,
              "The persisted thumbnail preserves aspect ratio and transparency");
        const auto preview = reopened.snapshot(items.front(), {128, 90});
        const auto original = reopened.snapshot(items.front());
        check(preview && preview->bounds() == Rect{0, 0, 128, 72} && preview->row(0)[0] == 0x80800000 &&
              original && original->bounds() == Rect{0, 0, 256, 144} && original->row(0)[0] == 0x80800000,
              "The preview decoder scales only the preview, leaving the original available for copying");
    }
    for (size_t i = 0; i < CaptureHistory::capacity; ++i) {
        CaptureHistory recorder(scratch.directory);
        const auto original = std::make_shared<const Image>(16, 9, 0xff000000u + static_cast<uint32_t>(i));
        check(recorder.record_shared(original) && !original->empty(), "A pinned frame remains available after recording");
    }
    CaptureHistory history(scratch.directory);
    const auto items = history.recent();
    check(items.size() == CaptureHistory::capacity && items.back().size == Point{16, 9}, "Older captures and thumbnails are evicted");
    check(std::distance(std::filesystem::directory_iterator(scratch.directory), std::filesystem::directory_iterator{}) ==
          2 * static_cast<ptrdiff_t>(CaptureHistory::capacity), "A pruned original leaves no orphaned thumbnail");
    check(history.set_limit(3), "Shrink the history retention limit");
    const auto trimmed = history.recent();
    check(trimmed.size() == 3 && trimmed.front().name == items.front().name && !history.snapshot(items.back()),
          "Lowering the limit keeps the newest captures and removes old originals");
    check(std::distance(std::filesystem::directory_iterator(scratch.directory), std::filesystem::directory_iterator{}) == 6,
          "Lowering the limit removes old thumbnails as well as originals");
    check(history.record(Image(320, 180)), "Queue a capture before disabling history");
    check(history.set_limit(0) && history.recent().empty() && !history.record(Image(8, 8)),
          "Zero clears the history and prevents new writes while disabled");
    check(history.set_limit(30) && history.recent().empty(), "Re-enabling history does not revive discarded entries");
    history.record(Image(320, 180));
    check(history.clear() && history.recent().empty(), "Clearing history discards in-progress writes too");
    history.record(Image(8, 8));
    const auto after_clear = history.recent();
    check(after_clear.size() == 1 && after_clear.front().size == Point{8, 8}, "New captures can be saved after clearing history");
    check(history.remove(after_clear.front()) && history.recent().empty(), "Remove a single capture while its write is pending");
}

void shelf_attachments() {
    GUID id{};
    wchar_t key[39]{};
    check(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, key, static_cast<int>(std::size(key))), "Name shelf fixture");
    struct Scratch {
        std::filesystem::path directory;
        ~Scratch() { std::error_code error; std::filesystem::remove_all(directory, error); }
    } scratch{std::filesystem::temp_directory_path() / (std::wstring(L"WSnip-shelf-") + key)};
    const auto store = scratch.directory / L"items.bin";
    constexpr auto note = L"第一行\r\n  Read the second line.";
    ShelfItems items(store);
    check(!items.add_text(L" \r\n\t"), "Empty clipboard text does not create a shelf card");
    check(items.add_text(note), "Store a multiline clipboard note");
    const std::array paths{scratch.directory / L"说明.txt", scratch.directory / L"photo.png"};
    std::ofstream(paths.front(), std::ios::binary) << "Existing file";
    check(items.add_files(paths), "Store a batch of file references");
    ShelfItems reopened(store);
    reopened.load();
    const auto& entries = reopened.attachments();
    check(entries.size() == 3 && entries[0].kind == AttachmentKind::File && entries[0].value == paths[0].native() &&
          entries[1].value == paths[1].native() && entries[2].kind == AttachmentKind::Text && entries[2].value == note,
          "Shelf restores drop order, Unicode file names, and exact note text");
    const auto first = entries.front();
    check(reopened.remove(first) && std::filesystem::exists(paths.front()), "Removing a shelf card preserves its source file");
    check(reopened.add_text(note) && reopened.attachments().size() == 2 && reopened.attachments().front().value == note,
          "Re-adding a note moves it to the front without duplicating it");

    const auto temporary = scratch.directory / L"recording.mp4";
    std::ofstream(temporary, std::ios::binary) << "Encoded clip";
    ComPtr<IDataObject> clipboard;
    check(SUCCEEDED(make_clipboard_file(temporary, L"Recording.mp4", clipboard)), "Create independent clipboard ownership");
    std::filesystem::path archived;
    check(reopened.add_recording_copy(temporary, false, &archived) && archived == reopened.attachments().front().value,
          "Put a clipboard recording into the shelf cache and return its durable path");
    clipboard.Reset();
    check(!std::filesystem::exists(temporary) && std::filesystem::file_size(archived) == 12,
          "Cached recording survives release of the clipboard file");
    ShelfItems restored(store);
    restored.load();
    check(restored.attachments().front().kind == AttachmentKind::Recording && restored.attachments().front().value == archived.native(),
          "Copied recordings survive a restart");
    for (size_t i = 0; i < ShelfItems::recording_capacity; ++i) {
        std::ofstream(temporary, std::ios::binary) << "Next clip";
        check(restored.add_recording_copy(temporary, true), "Add another recording copy");
        std::filesystem::remove(temporary);
    }
    const auto newest = restored.attachments().front();
    check(!std::filesystem::exists(archived) &&
          static_cast<size_t>(std::ranges::count_if(restored.attachments(), [](const ShelfAttachment& entry) {
              return entry.kind == AttachmentKind::Recording;
          })) == ShelfItems::recording_capacity, "Evict the oldest cached recording and delete its private file");
    check(restored.remove(newest) && !std::filesystem::exists(newest.value), "Removing a cached recording frees its private file");

    // Manual staged capture stored independently of Recent Captures.
    Image staged(64, 40, 0xff224466u);
    std::filesystem::path staged_path;
    check(restored.add_capture(staged, &staged_path) && !staged_path.empty() && std::filesystem::exists(staged_path) &&
          restored.attachments().front().kind == AttachmentKind::Capture &&
          restored.attachments().front().value == staged_path.native(),
          "Stage a manual capture PNG inside Shelf Captures");
    ShelfItems reloaded_capture(store);
    reloaded_capture.load();
    check(!reloaded_capture.attachments().empty() &&
          reloaded_capture.attachments().front().kind == AttachmentKind::Capture &&
          reloaded_capture.attachments().front().value == staged_path.native(),
          "Staged manual captures survive restart");
    const auto staged_entry = reloaded_capture.attachments().front();
    check(reloaded_capture.remove(staged_entry) && !std::filesystem::exists(staged_path),
          "Removing a staged manual capture frees its private PNG file");
}

void native_collage_sources() {
    GUID id{};
    wchar_t key[39]{};
    check(SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, key, static_cast<int>(std::size(key))), "Name collage fixture");
    struct Cleanup {
        std::filesystem::path directory;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(directory, error); }
    } scratch{std::filesystem::temp_directory_path() / (std::wstring(L"WSnip-collage-") + key)};
    const auto path = scratch.directory / L"透明试样.png";
    Image original(1024, 128, 0xff002200u);
    for (int y = 0; y < original.height(); ++y) std::fill_n(original.row(y) + 400, 200, 0x80800000u);
    check(save_image(original, ImageFormat::PNG, path), "Write a collage source with a Unicode name");
    const auto wic = imaging_factory();
    check(!!wic, "Open WIC for collage sources");
    const auto input = prepare_collage_source(*wic.Get(), {L"试样", path, {}});
    check(input.size == Point{1024, 128} && input.preview.bounds() == Rect{0, 0, 512, 64}, "Collage uses a bounded source preview");
    for (const bool preview : {false, true}) {
        const auto pixels = preview ? collage_preview_pixels(input, {400, 0, 600, 128}, {100, 64}) :
            collage_source_pixels(*wic.Get(), input, {400, 0, 600, 128}, {100, 64});
        check(pixels.bounds() == Rect{0, 0, 100, 64} && pixels.row(24)[50] == 0x80800000u,
              "WIC export and preview share the cropped portion and preserve its alpha");
    }
    const auto pending = prepare_collage_source(*wic.Get(), {L"Pending", {}, std::make_shared<const Image>(std::move(original))});
    check(pending.size == input.size && !collage_source_pixels(*wic.Get(), pending, {400, 0, 600, 128}, {200, 128}).empty(),
          "A capture can be composed while its file is still pending");
    check(save_image(Image(32, 32), ImageFormat::PNG, path) &&
          collage_source_pixels(*wic.Get(), input, {0, 0, 32, 32}, {32, 32}).empty(),
          "An export rejects a source replaced with different dimensions");
}

void clipboard_colors() {
    constexpr uint32_t blue = 0xff3388ffu;
    for (const auto text : {L"#38f", L" 38f\r\n", L"#3388FF", L"3388fF", L" RgB(51, 136, 255) \r\n"})
        check(parse_clipboard_color(text) == blue, "Short HEX, full HEX and RGB describe the same opaque color");
    check(parse_clipboard_color(L"rgb(0,255,0)") == 0xff00ff00u &&
          parse_clipboard_color(L"#000") == 0xff000000u, "Zero and maximum color channels are accepted");
    for (const auto text : {L"", L"#12", L"#1234", L"#12345678", L"#zzzzzz", L"0x3388ff", L"rgb(256, 0, 0)",
                            L"rgb(-1, 0, 0)", L"rgb(0, 1)", L"rgb(0,,1,2)", L"rgb(0,1,2,)", L"rgb(0,1,2,3)",
                            L"rgb(0, 1%, 2)", L"rgb(,1,2)", L"rgb(0,1,2) note", L"this is a note"})
        check(!parse_clipboard_color(text), "Non-colors stay available for ordinary text notes");
    check(format_color(blue, ColorFormat::Hex) == L"#3388FF" &&
          format_color(blue, ColorFormat::Rgb) == L"rgb(51, 136, 255)" &&
          format_color(blue, ColorFormat::Hsl) == L"hsl(215, 100%, 60%)" &&
          format_color(blue, ColorFormat::Hsv) == L"hsv(215, 80%, 100%)" &&
          format_color(blue, ColorFormat::RgbLabel) == L"RGB: 51, 136, 255" &&
          format_color(blue, ColorFormat::HslLabel) == L"HSL: 215\u00b0, 100%, 60%",
          "The picker and card share RGB and hue conversions");
}

void native_color_cards() {
    // Near-white magenta exercises three-digit channels and the widest HSL values.
    constexpr uint32_t swatch = 0xfffffeffu;
    for (const auto dpi : {96, 144}) {
        const auto scale = [dpi](int value) { return MulDiv(value, dpi, 96); };
        const auto card = render_color_card(swatch, dpi);
        check(card.bounds() == Rect{0, 0, scale(224), scale(92)}, "A color pin is rasterized at its display DPI");
        check(card.row(0)[0] == 0 && card.row(card.height() - 1)[card.width() - 1] == 0 &&
              (card.row(scale(8))[scale(110)] >> 24) == 245, "The matte and round corners preserve alpha");
        check(card.row(scale(46))[scale(46)] == swatch, "The center of the swatch preserves the sampled color exactly");
        const auto has_text = [&](Rect area) {
            const auto pixels = card.crop({scale(area.left), scale(area.top), scale(area.right), scale(area.bottom)});
            return std::ranges::any_of(pixels.pixels(), [](uint32_t pixel) { return (pixel & 255) > 142; });
        };
        check(has_text({92, 14, 212, 38}) && has_text({92, 41, 212, 59}) && has_text({92, 61, 212, 79}) &&
              !has_text({212, 14, 224, 79}), "All three labels fit with room before the right edge");
    }
}

void native_text_notes() {
    check(render_text_note(L" \t\r\n", false).empty(), "Blank text does not produce a pin");
    constexpr auto note = L"const auto message = \"中文\";\nPrint(message);";
    const auto card = render_text_note(note, true);
    const auto crlf = render_text_note(L"const auto message = \"中文\";\r\nPrint(message);", true);
    check(!card.empty() && card.bounds() == crlf.bounds() && std::ranges::equal(card.pixels(), crlf.pixels()),
          "DirectWrite note normalizes Windows line endings without changing the card");
    const auto ink = card.crop({36, 32, card.width() - 36, card.height() - 80});
    check(!ink.empty() && std::ranges::any_of(ink.pixels(), [](uint32_t pixel) { return (pixel & 0xff) > 200; }) &&
          std::ranges::all_of(card.pixels(), [](uint32_t pixel) { return (pixel >> 24) == 255; }),
          "Multiline note has visible text on an opaque background");
    const auto logical = render_text_note(note, true, 96);
    check(render_text_note(L"Native note", false, 96).bounds() == Rect{0, 0, 240, 82} &&
          logical.width() >= 240 && logical.width() <= 520 &&
          card.width() == 2 * logical.width() && card.height() == 2 * logical.height(),
          "A short note uses 240 DIPs, longer lines grow to fit, and the collage keeps a 2x raster");
    for (const int dpi : {120, 144, 192}) {
        const auto scaled = render_text_note(note, true, dpi);
        check(scaled.width() == MulDiv(logical.width(), dpi, 96) && scaled.height() == MulDiv(logical.height(), dpi, 96),
              "Scale a text note raster on the target display without changing logical line breaks or size");
        const auto body_pixels = scaled.crop({MulDiv(18, dpi, 96), MulDiv(16, dpi, 96),
                                             scaled.width() - MulDiv(18, dpi, 96), scaled.height() - MulDiv(40, dpi, 96)});
        check(!body_pixels.empty() && std::ranges::any_of(body_pixels.pixels(), [](uint32_t p) { return (p & 0xff) > 200; }),
              "Text ink reaches the body of the note at each display scale");
    }
    check(render_text_note(note, false, 0).empty() && render_text_note(note, false, INT_MAX).empty(),
          "Refuse invalid or oversized note rasters before allocating them");
    const auto long_card = render_text_note(std::wstring(16'000, L'W'), false);
    check(!long_card.empty() && long_card.pixels().size() <= text_note_pixel_budget, "Long clipboard notes have a pixel budget");

    const auto wic = imaging_factory();
    check(!!wic, "Open WIC for a text note source");
    const auto prepared = prepare_collage_source(*wic.Get(), {L"Note", {}, {}, note, true});
    check(prepared.size == Point{card.width(), card.height()} && !prepared.preview.empty() && prepared.source.note.empty(),
          "A collage note keeps its high-resolution source and a bounded preview");
    const auto rendered = collage_source_pixels(*wic.Get(), prepared, card.bounds(), prepared.size);
    check(std::ranges::equal(rendered.pixels(), card.pixels()), "Full-size collage note preserves text pixels");
}

void native_collage_text() {
    const auto wic = imaging_factory();
    check(!!wic, "Open WIC to render collage labels");
    CollageOptions options;
    options.background = CollageBackground::Transparent;
    options.alignment = CollageAlignment::Center;
    const auto plan = plan_collage(std::array{Point{320, 180}, Point{260, 200}}, options, 1);
    CollageText text{CollageBadge::Comparison, CollageWatermark::Corner, L"样张 WSnip", true};
    Image output(plan.size.x, plan.size.y, 0);
    check(decorate_collage(*wic.Get(), output, plan, options, text), "DirectWrite renders Chinese comparison labels and watermark");
    const auto has_ink = [&](Rect region) {
        const auto crop = output.crop(region);
        return std::ranges::any_of(crop.pixels(), [](uint32_t pixel) { return pixel >> 24 > 120; });
    };
    for (const auto& tile : plan.tiles) {
        const auto pos = tile.destination;
        check(has_ink({pos.left, pos.top, pos.left + 90, pos.top + 45}), "Each image has its own badge in the planned top-left corner");
    }
    check(has_ink({output.width() - 120, output.height() - 50, output.width(), output.height()}) && output.row(0)[0] == 0,
          "Corner watermark is composited without flattening canvas transparency");
    text.badge = CollageBadge::None;
    text.watermark = CollageWatermark::Tiled;
    const auto preview = fit_collage(plan, {240, 100});
    Image patterned(preview.size.x, preview.size.y, 0);
    check(decorate_collage(*wic.Get(), patterned, preview, options, text) &&
        std::ranges::any_of(patterned.pixels(), [](uint32_t p) { return p >> 24 > 0; }) &&
        std::ranges::all_of(patterned.pixels(), [](uint32_t p) { return p >> 24 <= 51; }),
        "A tiled watermark stays faint at preview resolution");
}

void geometry() {
    const Rect desktop{-1920, -1080, 2560, 1440};
    const auto region = between({2, 17}, {-3, -5});
    check(region == Rect{-3, -5, 2, 17} && region.width() == 5, "negative-desktop selection");
    check(intersect(region, desktop) == region, "selection intersects virtual desktop");
    check(!region.contains({region.right, region.bottom}), "selection is half-open");
    check(hit_handle(region, {-3, -5}, 3) == Handle::NW, "nearest resize handle");
    check(resize(region, Handle::NE, {20, -30}, desktop) == Rect{-3, -30, 20, 17}, "one-handle resize");
    check(move_inside(region, {-5000, 0}, desktop) == Rect{-1920, -5, -1915, 17}, "move clips at desktop edge");
    const Rect pin_work{-1920, 0, 1920, 1040};
    check(nudged_pin_frame({100, 200, 300, 320}, {1, -1}, pin_work, 48) == Rect{101, 199, 301, 319} &&
          nudged_pin_frame({100, 4, 300, 124}, {0, -10}, pin_work, 48) == Rect{100, 0, 300, 120} &&
          nudged_pin_frame({-2070, 200, -1870, 320}, {-20, 0}, pin_work, 48) == Rect{-2072, 200, -1872, 320} &&
          nudged_pin_frame({-5, 200, 195, 320}, {10, 0}, pin_work, 48) == Rect{5, 200, 205, 320},
          "Pin arrow-key nudging preserves exact offsets, clamps edges and crosses negative-coordinate monitors");
    constexpr Rect rounded{-500, 100, -200, 300};
    check(handle_point(rounded, Handle::NW, 100) == Point{-471, 129} &&
          hit_handle(rounded, {-471, 129}, 7, 100) == Handle::NW &&
          hit_handle(rounded, {-500, 100}, 7, 100) == Handle::None &&
          handle_point(rounded, Handle::W, 100) == Point{-500, 200},
          "Rounded selection shares diagonal grip positions and hit targets while keeping edge grips fixed");
}

void window_placement() {
    const Rect left_monitor{-2560, -60, 0, 1340};
    check(centered_window_frame(left_monitor, {850, 500}, 144) == Rect{-1918, 265, -643, 1015},
          "Center a window on a 150% display to the left of the primary screen");
    check(centered_window_frame({0, 0, 1920, 1040}, {1275, 750}, 96, 144) == Rect{535, 270, 1385, 770},
          "Moving a resized window back to 100% preserves its logical dimensions");
    check(centered_window_frame({32, 0, 832, 620}, {1050, 580}, 144) == Rect{32, 0, 832, 620},
          "A small work area can constrain both dimensions and reserve the taskbar");
    check(centered_window_frame({}, {865, 514}, 96).empty(), "An unavailable work area has no window frame");
    const ResultWindowFrame saved{{-2460, 0, -1260, 720}, 144};
    check(resolve_result_window_frame(left_monitor, 144, {920, 565}, {455, 300}, saved) == saved.bounds,
          "Reopen a result window at its prior position on a negative-coordinate display");
    const Rect primary{0, 0, 1920, 1040};
    check(resolve_result_window_frame(primary, 96, {920, 565}, {455, 300}, saved) == Rect{560, 280, 1360, 760},
          "Reopen on a different display at the saved logical dimensions");
    check(resolve_result_window_frame(primary, 96, {865, 514}, {645, 334}, saved, Point{30, 60}) == Rect{44, 74, 844, 554},
          "An unpinned text panel uses the invocation point and remembers its size");
    const ResultWindowFrame partly_offscreen{{1710, 850, 2540, 1420}, 96};
    check(resolve_result_window_frame(primary, 96, {920, 565}, {455, 300}, partly_offscreen) == Rect{1090, 470, 1920, 1040},
          "Clamp a remembered frame after the work area shrinks");
    check(resolve_result_window_frame({32, 0, 432, 340}, 144, {865, 514}, {645, 334}, saved) == Rect{32, 0, 432, 340},
          "A work area smaller than the panel minimum stays usable");
    check(selection_bubble_frame({120, 140}, primary, 96) == Rect{128, 110, 152, 134},
          "Place the 24-DIP translation badge above and to the right of the pointer");
    check(selection_bubble_frame({1912, 12}, primary, 96) == Rect{1880, 20, 1904, 44},
          "Flip the badge at both the top and the right edge of the work area");
    check(selection_bubble_frame({-2556, -49}, left_monitor, 144) == Rect{-2544, -37, -2508, -1},
          "Scale the badge and its offsets on a negative-coordinate 150% display");
    check(selection_bubble_frame({5, 9}, {4, 8, 17, 23}, 96) == Rect{4, 9, 17, 22},
          "Keep the badge circular inside a tiny work area");
    check(pin_original_size({601, 401}, 144, 144) == Point{601, 401} &&
          pin_original_size({600, 400}, 144, 96) == Point{400, 267}, "Restore pins at their source logical size on the target display");
    check(capture_dpi({}) == 0 && pin_original_size({601, 401}, 0, 144) == Point{601, 401} &&
          pin_original_size({600, 400}, 96, 144) == Point{900, 600},
          "Keep unscaled bitmap pixels distinct from a capture with a known 100% source display");
    check(fitted_pin_frame({2048, 1024}, {0, 0, 1024, 768}, 96) == Rect{36, 146, 988, 622},
          "Fit a wide pin with tool margins and keep its original aspect ratio");
    check(fitted_pin_frame({320, 200}, {-1800, -200, -600, 700}, 144) == Rect{-1360, 150, -1040, 350},
          "Center a small pin without upscaling on a negative-coordinate monitor");
    check(cropped_pin_frame({-770, 80, -450, 260}, {960, 540}, {120, 45, 780, 480}) == Rect{-730, 95, -510, 240} &&
          cropped_pin_frame({-8, 2, 0, 7}, {3000, 110}, {2999, 109, 3000, 110}) == Rect{-1, 6, 0, 7},
          "Preserve the cropped pixels' desktop position on a scaled pin, including the last subpixel");
    check(rotated_pin_frame({-600, 70, -360, 170}, {100, 240}, {-1100, 0, -100, 800}, 144) == Rect{-530, 0, -430, 240},
          "Rotate around the pin center on a negative-coordinate monitor");
    check(rotated_pin_frame({-500, 200, 1100, 300}, {40, 640}, {-600, 0, 1200, 860}, 96) == Rect{280, -70, 320, 570},
          "An oversized zoomed rotation fits the source's logical size without upscaling it");
    const auto fitted_rotation = rotated_pin_frame({-500, 200, 1100, 300}, {100, 1600}, {-600, 0, 1200, 860}, 96);
    check(fitted_rotation.height() == 756 && std::abs(fitted_rotation.left + fitted_rotation.right - 600) <= 1 &&
          std::abs(fitted_rotation.top + fitted_rotation.bottom - 500) <= 1, "Fit a long rotated image while preserving its center");
    check(resize_pin_at({-100, 20, 100, 120}, {400, 200}, {-50, 45}) == Rect{-150, -5, 250, 195} &&
          resize_pin_at({-100, 20, 100, 120}, {400, 200}, {100, 120}) == Rect{-200, -30, 200, 170},
          "Keep the point under the mouse stationary, or resize around the center if the mouse is outside");
}

void native_control_geometry() {
    const Rect front{-345, 150, -145, 360};
    const Rect nested{-320, 169, -196, 192};
    const Rect back{-510, 94, -121, 385};
    const WindowCandidate root{nullptr, {-621, 80, -56, 468}, {
        {front, 3}, {nested, 2}, {{-205, 340, -200, 345}, 3}, {back, 4},
    }};
    check(snap_native_control(root, {-260, 180}) == nested, "Pointer snaps to the deepest visible control on a negative-coordinate monitor");
    check(snap_native_control(root, {-202, 341}) == front, "An undersized child should fall back to its nearest visible container");
    check(snap_native_control(root, {-280, 220}) == front, "The foremost child hides overlapping sibling bounds");
    check(snap_native_control(root, {-400, 220}) == back, "A miss must skip the entire subtree and consider its next sibling");
    check(snap_native_control(root, {-570, 220}) == root.bounds, "A window with no control at the cursor is a valid snap target");
    check(snap_native_control(root, {-56, 220}).empty(), "Right edges stay exclusive at window and display seams");
}

void semantic_control_probe(bool show_fixture) {
    struct DpiContext {
        DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        ~DpiContext() { if (previous) SetThreadDpiAwarenessContext(previous); }
    } dpi_context;
    const auto instance = GetModuleHandleW(nullptr);
    constexpr auto name = L"WSnip.Tests.ControlProbe";
    WNDCLASSW registration{};
    registration.hInstance = instance;
    registration.lpszClassName = name;
    registration.lpfnWndProc = DefWindowProcW;
    check(RegisterClassW(&registration) != 0, "Register UI Automation fixture");
    const HWND parent = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, name, L"WSnip control fixture", WS_POPUP,
                                       25, 30, 328, 186, nullptr, nullptr, instance, nullptr);
    check(parent != nullptr, "Create UI Automation fixture");
    struct Fixture {
        HWND window;
        ~Fixture() { DestroyWindow(window); }
    } fixture{parent};
    const HWND button = CreateWindowExW(0, L"BUTTON", L"Fixture button", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                       54, 29, 88, 30, parent, nullptr, instance, nullptr);
    check(button != nullptr, "Create semantic button");
    if (show_fixture) {
        check(SetWindowPos(parent, HWND_TOPMOST, 0, 0, 0, 0, SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOMOVE),
              "Show the UI Automation fixture without changing focus");
        RedrawWindow(parent, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
        DwmFlush();
    }
    RECT window_bounds{}, button_bounds{};
    check(GetWindowRect(parent, &window_bounds) && GetWindowRect(button, &button_bounds), "Read fixture geometry");

    constexpr UINT reply_message = WM_APP + 91;
    ControlProbe probe;
    const auto query = [&](Point cursor) {
        const ControlProbeRequest request{parent, rect(window_bounds), cursor};
        check(probe.start(request, parent, reply_message), "Start one background geometry query");
        const auto deadline = GetTickCount64() + 2500;
        while (GetTickCount64() < deadline) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 25, QS_ALLINPUT);
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.hwnd == parent && message.message == reply_message) {
                    check(!probe.take(message.wParam + 1), "An unrelated reply cannot consume this query");
                    const auto reply = probe.take(message.wParam);
                    check(reply && reply->request == request, "A completed probe returns its original request");
                    return reply->bounds;
                }
                DispatchMessageW(&message);
            }
        }
        throw std::runtime_error("Timed out waiting for the background control probe");
    };
    const auto point = handle_point(rect(button_bounds), Handle::None);
    if (show_fixture) {
        check(WindowFromPoint({point.x, point.y}) == button, "The visible button receives hit tests on this desktop");
    }
    const auto hit = query(point);
    if (show_fixture) {
        if (hit != rect(button_bounds))
            std::cerr << "UI Automation bounds: " << hit.left << ',' << hit.top << ',' << hit.right << ',' << hit.bottom
                      << "; expected: " << button_bounds.left << ',' << button_bounds.top << ',' << button_bounds.right << ','
                      << button_bounds.bottom << '\n';
        check(hit == rect(button_bounds), "UI Automation returns the button's exact screen pixels");
    } else {
        check(hit.empty(), "The probe keeps the native fallback when the source window is hidden");
    }
    const auto bounds = rect(window_bounds);
    check(query({bounds.right - 5, bounds.bottom - 5}).empty(),
          "A location outside controls should keep the native fallback");
}

void pixels() {
    std::vector<uint32_t> packed{0x80504020u, 0xff302010u};
    const auto* source = packed.data();
    const auto adopted = Image::from_pixels(1, 2, std::move(packed));
    check(adopted.bounds() == Rect{0, 0, 1, 2} && adopted.row(0) == source && adopted.row(0)[0] == 0x80504020u,
          "packed BGRA storage is reused without changing alpha");
    bool rejected = false;
    try { (void)Image::from_pixels(2, 2, {1u, 2u}); }
    catch (const std::invalid_argument&) { rejected = true; }
    check(rejected, "a partial buffer cannot supply an image");
    Image image(3, 2);
    for (size_t i = 0; i < image.pixels().size(); ++i) image.pixels()[i] |= static_cast<uint32_t>(i + 1);
    const auto cropped = image.crop({1, 0, 3, 2});
    check(cropped.bounds() == Rect{0, 0, 2, 2}, "crop dimensions");
    check((cropped.row(0)[0] & 255) == 2 && (cropped.row(1)[1] & 255) == 6, "crop preserves exact pixels");
    auto strip = image.crop({-5, 1, 12, 3});
    check(strip.bounds() == Rect{0, 0, 3, 1} && std::equal(strip.pixels().begin(), strip.pixels().end(), image.row(1)),
          "full-width crops copy only the visible source rows");
    strip.row(0)[0] ^= 0xff;
    check(strip.row(0)[0] != image.row(1)[0] && image.crop({0, 2, 3, 8}).empty() && Image{}.crop({0, 0, 2, 1}).empty(),
          "contiguous strips have their own storage and preserve empty intersections");
    const auto rotated = image.rotated_right();
    check(rotated.bounds() == Rect{0, 0, 2, 3}, "physical-pixel rotation dimensions");
    check((rotated.row(0)[0] & 255) == 4 && (rotated.row(2)[1] & 255) == 3, "rotate clockwise");
    image.flip_horizontal();
    check((image.row(0)[0] & 255) == 3 && (image.row(1)[2] & 255) == 4, "flip horizontal");
    const auto uniform = Image(5, 6, 0xff123456);
    check(blur(uniform, uniform.bounds(), 9).row(3)[4] == 0xff123456, "blur preserves constant-color areas");
    const auto grid = mosaic(image, image.bounds(), 4);
    check(grid.row(0)[0] == 0xff000003 && grid.row(1)[2] == grid.row(0)[0], "mosaic handles partial blocks");
}

void pixel_caliper() {
    const Rect left_screen{-1920, -128, 0, 952}, right_screen{0, 0, 2560, 1440};
    const auto lines = crosshair_pixels(left_screen, {-1, -128});
    check(lines[0] == Rect{-1920, -128, 0, -127} && lines[1] == Rect{-1, -128, 0, 952},
          "One-pixel alignment guides reach the physical edges of the negative display");
    check(crosshair_pixels(left_screen, {0, 12}) == std::array<Rect, 2>{} &&
          crosshair_pixels(right_screen, {0, 12})[1] == Rect{0, 0, 1, 1440} &&
          crosshair_pixels(right_screen, {2559, 1439})[0] == Rect{0, 1439, 2560, 1440},
          "Only the display containing the pixel draws the guides, including the final row and column");
    Image sample(40, 32, 0xff293649);
    for (int y = 7; y < 26; ++y) std::fill_n(sample.row(y) + 8, 21, 0xffe6e6e6u);
    const auto center = Point{15, 13};
    check(measure_pixels(sample, sample.bounds(), center) == PixelMeasure{center, {8, 7, 29, 26}, true, true, true, true},
        "Caliper stops one pixel inside four contrasting boundaries");
    check(measure_pixels(sample, {12, 4, 26, 20}, center) == PixelMeasure{center, {12, 7, 26, 20}, false, false, true, false},
        "Caliper cannot cross physical display edges or treat them as contrasting pixels");
    check(!measure_pixels(sample, {18, 4, 26, 20}, center) && !measure_pixels(sample, sample.bounds(), {-1, 13}),
        "Caliper rejects cursor positions outside the valid capture area");
    Image gradient(6, 1, 0xff000000);
    gradient.row(0)[1] |= 10;
    gradient.row(0)[2] |= 20;
    gradient.row(0)[3] |= 30;
    check(measure_pixels(gradient, gradient.bounds(), {0, 0}) == PixelMeasure{{0, 0}, {0, 0, 3, 1}, false, true, false, false},
        "Caliper detects the cumulative color difference on a gradual edge");
}

Mark line_mark(Tool tool, Point from, Point to, uint32_t ink = 0xffff0000, float size = 3) {
    Mark mark;
    mark.tool = tool;
    mark.from = from;
    mark.to = to;
    mark.color = ink;
    mark.size = size;
    return mark;
}

void recording_composition() {
    RecordingCompositor composer;
    const Point source{160, 120};
    const Point output{80, 60};
    constexpr uint32_t desktop = 0xff123456;
    const Image clean(output.x, output.y, desktop);
    Mark spot = line_mark(Tool::Spotlight, {50, 38}, {100, 80});
    const auto layers = std::make_shared<InkMarks>();
    layers->push_back({std::make_shared<Mark>(std::move(spot)), 0});
    RecordingOverlay overlay{layers, {}, {{{25, 22}, false, 0}}, ShortcutBadge{L"Ctrl+C", 0}};
    check(composer.render(overlay, source, output, 144, 0, false), "render transparent recording layer at 150% DPI");
    auto first = clean;
    check(composer.blend(first), "composite recording layers on the latest capture");
    check(first.row(25)[38] == desktop && first.row(0)[0] != desktop, "spotlight preserves its scaled opening");
    check(std::ranges::any_of(first.pixels(), [desktop](auto value) { return ((value >> 16) & 255) > ((desktop >> 16) & 255); }),
          "recording contains the ripple and key badge together");
    RecordingOverlay ripple_only{{}, {}, {{{7, 7}, false, 0}}, {}};
    auto clipped = clean;
    check(composer.render(ripple_only, source, output, 144, 0, false) && composer.blend(clipped),
          "small effects lock only the affected region of the transparent layer");
    check(clipped.row(3)[3] != desktop && clipped.row(25)[38] == desktop, "partial overlay stays in its clip");
    check(composer.render(overlay, source, output, 144, laser_duration, false), "render first frame after fade expires");
    auto last = clean;
    check(composer.blend(last) && std::equal(last.pixels().begin(), last.pixels().end(), clean.pixels().begin()),
          "expiry restores exact desktop pixels without new desktop capture");
}

void annotations() {
    Document doc;
    auto stroke = line_mark(Tool::Pen, {2, 10}, {100, 10});
    stroke.path = {stroke.from, stroke.to};
    doc.push(stroke);
    check(doc.hit({50, 10}, 1) == 0, "freehand hit tests between samples");
    doc.erase({{51, 5}, {51, 17}}, 5);
    check(doc.marks().size() == 2 && !doc.hit({51, 10}, 0), "eraser preserves both sides of a stroke");
    doc.undo();
    check(doc.marks().size() == 1 && doc.hit({51, 10}, 0) == 0, "undo restores a segmented erase");
    doc.redo();
    check(doc.marks().size() == 2, "redo restores both surviving segments");
    doc.undo();
    doc.replace(0, doc.marks()[0]->moved({0, 50}));
    check(!doc.can_redo() && doc.hit({51, 60}, 0) == 0, "moving a mark drops the redo branch");
    check(!doc.hit({51, 10}, 0), "move removes old geometry");
    doc.push(line_mark(Tool::Arrow, {1, 3}, {10, 3}));
    const auto before_clear = doc.marks();
    doc.clear();
    doc.clear();
    check(doc.marks().empty(), "clear removes all annotations");
    doc.undo();
    check(doc.marks() == before_clear, "one undo restores every cleared annotation in order");
    doc.redo();
    check(doc.marks().empty(), "redo clears the annotations again");

    Document history;
    for (int i = 0; i < 117; ++i) history.push(line_mark(Tool::Line, {0, i}, {10, i}));
    int undos = 0;
    while (history.can_undo()) { history.undo(); ++undos; }
    check(undos == 100 && history.marks().size() == 17, "100 reversible edits and a stable oldest snapshot");
    for (int i = 0; i < 100; ++i) history.redo();
    check(history.marks().size() == 117, "redo restores latest document");
}

void layout() {
    for (const int dpi : {96, 120, 144, 192}) {
        const Rect monitor{850, 0, 2460, 900};
        const Rect selection{1110, 560, 2410, 890};
        const auto bar = layout_toolbar(selection, monitor, dpi, Tool::Pen, false);
        check(intersect(bar.main, monitor) == bar.main && intersect(bar.style, monitor) == bar.style,
              "bars stay inside the target monitor at each DPI");
        check(bar.main.bottom <= selection.top, "toolbar moves above a low selection");
        check(bar.hit(handle_point(bar.frame(Item::Copy), Handle::None)) == Item::Copy, "painted primary button hit target");
        check(bar.hit(handle_point(bar.frame(Item::Color4), Handle::None)) == Item::Color4, "style palette hit target");
        check(bar.frame(Item::Redact).empty(), "Redaction action appears only in a pixel effect toolbar");
        check(!bar.frame(Item::Eyedropper).empty() && bar.frame(Item::Thinner).empty() &&
              !bar.frame(Item::StrokeSmall).empty() && !bar.frame(Item::StrokeMedium).empty() &&
              !bar.frame(Item::StrokeLarge).empty(), "Show the three brush stops and the screen color picker");
        for (const auto item : {Item::StrokeSmall, Item::StrokeMedium, Item::StrokeLarge, Item::Thickness, Item::Eyedropper}) {
            const auto hit = bar.frame(item);
            check(!hit.empty() && intersect(hit, bar.style) == hit && bar.hit(handle_point(hit, Handle::None)) == item &&
                  !item_label(item, true, false, nullptr, false).empty() &&
                  item_label(item, true, false, nullptr, false) != item_label(item, false, false, nullptr, false),
                  "Every size control and eyedropper has a hit target and distinct localized name");
        }
        for (auto tool : {Tool::Pen, Tool::Rectangle, Tool::Mosaic, Tool::Blur, Tool::Text, Tool::Number}) {
            auto slider = layout_toolbar(selection, monitor, dpi, tool, false).frame(Item::Thickness);
            check(slider.width() == dip(86, dpi), "Use the reference size slider width on a wide display");
            slider = slider.offset(-3000, 0);
            const int limit = max_annotation_step(tool);
            check(slider_step(slider, dpi, tool, slider.left - 99) == 1 &&
                  slider_step(slider, dpi, tool, slider.right + 99) == limit,
                  "Clamp a drag outside the slider in either direction on a negative-coordinate display");
            for (int step = 1; step <= limit; ++step)
                check(slider_step(slider, dpi, tool, slider_thumb(slider, dpi, tool, step)) == step,
                      "Map each painted thumb back to the original size with no rounding drift");
        }
        check(toolbar_size_value(Tool::Mosaic, 3) == 9 && toolbar_size_value(Tool::Blur, 18) == 36 &&
              toolbar_size_value(Tool::Text, 18) == 64 && toolbar_size_value(Tool::Rectangle, 3) == 3,
              "Display the effective block and text sizes");
        const auto eraser = layout_toolbar(selection, monitor, dpi, Tool::Eraser, false);
        check(toolbar_size_value(Tool::Eraser, 3) == 9 && toolbar_size_value(Tool::Eraser, 18) == 36 &&
              max_annotation_step(Tool::Eraser) == 18 && !eraser.frame(Item::ClearAnnotations).empty() &&
              eraser.frame(Item::Color0).empty() && eraser.frame(Item::Eyedropper).empty() &&
              eraser.hit(handle_point(eraser.frame(Item::ClearAnnotations), Handle::None)) == Item::ClearAnnotations,
              "Give the eraser its own size and reversible clear action");
        AnnotationDefaults old;
        old.stroke.thickness = 24;
        check(old.style_for(Tool::Eraser).thickness == 18 && old.style_for(Tool::Pen).thickness == 24,
              "Showing an old wide stroke as an eraser keeps the pen setting intact");
        auto prior = bar.frame(Item::Record);
        for (const auto item : {Item::Ocr, Item::Formula, Item::Translate, Item::Pin}) {
            const auto action = bar.frame(item);
            check(!action.empty() && intersect(action, bar.main) == action && prior.right <= action.left &&
                  bar.hit(handle_point(action, Handle::None)) == item &&
                  std::ranges::count(bar.buttons, item, &ToolButton::item) == 1,
                  "Place OCR, formula and translation between recording and pinning on the main toolbar");
            prior = action;
        }
        if (dpi == 96) check(bar.main.width() == 588, "Match the default MSnip capture toolbar width");
        const auto save = bar.frame(Item::Save), cancel = bar.frame(Item::Cancel);
        const auto menu = bar.hit({save.right, handle_point(save, Handle::None).y});
        check(cancel.left - save.right == dip(13, dpi) && menu == Item::SaveMenu &&
              bar.hit({cancel.left - 1, save.top}) == menu && bar.hit({save.right - 1, save.top}) == Item::Save,
              "Reserve an independent dropdown next to quick save without moving the rest of the toolbar");
        check(!in_place_tool_enabled(*menu, false) && in_place_tool_enabled(*menu, true) &&
              item_label(*menu, true, false, nullptr, false).find(L"另存为") != std::wstring::npos &&
              item_label(*menu, false, false, nullptr, false).find(L"save as") != std::wstring::npos,
              "Give the save menu a bilingual name and keep it unavailable while translating");
        for (const auto tool : {Tool::Mosaic, Tool::Blur, Tool::SolidRedaction}) {
            const auto redact = layout_toolbar(selection, monitor, dpi, tool, false);
            const auto button = redact.frame(Item::Redact);
            check(button.width() == dip(96, dpi) && intersect(button, redact.style) == button &&
                  intersect(redact.style, monitor) == redact.style && !redact.frame(Item::SolidRedaction).empty() &&
                  redact.hit(handle_point(button, Handle::None)) == Item::Redact,
                  "All masking modes expose a labeled action and the solid variant within the monitor");
            const bool solid = tool == Tool::SolidRedaction;
            check(redact.frame(Item::Thickness).empty() == solid && redact.frame(Item::StrokeMedium).empty() == solid &&
                  redact.frame(Item::Eyedropper).empty() != solid &&
                  redact.frame(Item::Black).empty() != solid && redact.frame(Item::Color4).empty() != solid,
                  "Solid redaction uses opaque colors instead of a pixel-effect size");
        }
        const Rect studio{0, 0, dip(640, dpi), dip(450, dpi)};
        const Rect fitted{dip(28, dpi), dip(16, dpi), dip(600, dpi), dip(340, dpi)};
        const auto inline_bar = layout_toolbar(fitted, studio, dpi, Tool::Pen, false, ToolbarUse::CollageSource);
        check(!inline_bar.frame(Item::Thickness).empty() && inline_bar.frame(Item::StrokeSmall).empty() &&
              inline_bar.frame(Item::Eyedropper).empty() &&
              layout_toolbar(fitted, studio, dpi, Tool::Text, false, ToolbarUse::Pin).frame(Item::Eyedropper).empty(),
              "Keep the embedded size control compact and reserve screen picking for the capture canvas");
        check(intersect(inline_bar.main, studio) == inline_bar.main && intersect(inline_bar.style, studio) == inline_bar.style &&
              !inline_bar.frame(Item::Apply).empty() && !inline_bar.frame(Item::Cancel).empty() &&
              !inline_bar.frame(Item::Crop).empty() && !inline_bar.frame(Item::Rotate).empty() && !inline_bar.frame(Item::Flip).empty() &&
              inline_bar.frame(Item::Save).empty() && inline_bar.frame(Item::Pin).empty() && inline_bar.frame(Item::Record).empty(),
              "Embedded collage toolbar keeps annotation actions within the workspace");
        const auto collage_bar = layout_toolbar(fitted, studio, dpi, Tool::Pen, false, ToolbarUse::CollageResult);
        check(intersect(collage_bar.main, studio) == collage_bar.main && !collage_bar.frame(Item::Apply).empty() &&
              !collage_bar.frame(Item::Save).empty() && !collage_bar.frame(Item::Pin).empty() &&
              !collage_bar.frame(Item::Clipboard).empty() && collage_bar.frame(Item::LongShot).empty(),
              "Composition toolbar includes separate apply and export actions at both DPI values");

        // Left-edge anchoring and room for history are independent on narrow displays.
        const Rect narrow{-dip(320, dpi), 0, 0, dip(380, dpi)};
        const Rect left_selection{narrow.left, dip(20, dpi), narrow.left + dip(140, dpi), dip(180, dpi)};
        for (const auto use : {ToolbarUse::Capture, ToolbarUse::Pin, ToolbarUse::PinViewport,
                               ToolbarUse::CollageSource, ToolbarUse::CollageResult}) {
            for (const auto active : {Tool::Select, Tool::Ellipse, Tool::Highlight, Tool::Mosaic, Tool::SolidRedaction,
                                      Tool::Text, Tool::Eraser}) {
                const bool pin = use == ToolbarUse::Capture;
                const auto clean = layout_toolbar(left_selection, narrow, dpi, active, pin, use);
                const auto edited = layout_toolbar(left_selection, narrow, dpi, active, pin, use, true);
                const auto undo = edited.frame(Item::Undo);
                const auto redo = edited.frame(Item::Redo);
                check(clean.frame(Item::SaveMenu).empty() == (use != ToolbarUse::Capture),
                      "Only the screenshot toolbar offers a destination picker");
                check(clean.frame(Item::Undo).empty() && clean.frame(Item::Redo).empty() &&
                      edited.main.left < clean.main.left && !undo.empty() && undo.right == redo.left &&
                      redo.right < edited.frame(Item::Pointer).left &&
                      intersect(edited.main, narrow) == edited.main,
                      "History is absent from a fresh document and extends from the left when available");
                check(clean.style == edited.style && clean.side == edited.side && clean.main.right == edited.main.right,
                      "Adding history leaves the style bar and side bar anchored");
                for (const auto& [item, box] : clean.buttons) {
                    if (item == Item::MoveToolbar) {
                        const auto moved = edited.frame(item);
                        check(moved == box.offset(edited.main.left - clean.main.left, 0) &&
                              edited.hit(handle_point(moved, Handle::None)) == item,
                              "Drag grip follows the left edge when Undo and Redo appear");
                        continue;
                    }
                    check(edited.frame(item) == box && edited.hit(handle_point(box, Handle::None)) == item &&
                          intersect(box, narrow) == box, "Common tools and hit targets remain in place when history appears");
                }
                for (const auto item : {Item::ShapeGroup, Item::BrushGroup, Item::MaskGroup}) {
                    check(!clean.frame(item).empty(), "Compact toolbar includes all three group entry points");
                    for (const auto variant : group_variants(item)) {
                        const auto box = clean.frame(variant);
                        if (tool_group(active) == item) {
                            check(!box.empty() && intersect(box, clean.style) == box,
                                  "Only the active group's variants are reachable in the style bar");
                        } else check(box.empty(), "Inactive groups do not put variant controls on the canvas");
                    }
                }
                check(clean.frame(Item::Capsule).empty() == (active != Tool::Text),
                      "The text capsule control appears with the text tool");
            }
            const auto arrow_bar = layout_toolbar(left_selection, narrow, dpi, Tool::Arrow, true, use);
            check(!arrow_bar.frame(Item::ArrowClassic).empty() && !arrow_bar.frame(Item::ArrowTapered).empty() &&
                  !arrow_bar.frame(Item::ArrowOpenV).empty() && !arrow_bar.frame(Item::ArrowDouble).empty() &&
                  !arrow_bar.frame(Item::DashedLine).empty() && intersect(arrow_bar.style, narrow) == arrow_bar.style,
                  "Arrow style bar exposes all 4 arrow styles and dashed toggle cleanly on narrow screens");
            for (const auto tool : {Tool::Line, Tool::Arrow}) {
                const auto modes = layout_toolbar(left_selection, narrow, dpi, tool, true, use, true);
                const auto toggle = modes.frame(Item::PolylineMode);
                check(!toggle.empty() && modes.hit(handle_point(toggle, Handle::None)) == Item::PolylineMode &&
                      intersect(toggle, modes.style) == toggle && toggle.right <= modes.frame(Item::DashedLine).left,
                      "Polyline and dashed switches have distinct hit targets in every editor");
                for (const auto& [item, frame] : modes.buttons)
                    check(intersect(frame, narrow) == frame && modes.hit(handle_point(frame, Handle::None)) == item,
                          "Narrow polyline controls stay inside a negative-coordinate work area");
            }
            const auto rect_bar = layout_toolbar(left_selection, narrow, dpi, Tool::Rectangle, true, use);
            check(!rect_bar.frame(Item::ShapeStroke).empty() && !rect_bar.frame(Item::ShapeDashed).empty() &&
                  !rect_bar.frame(Item::ShapeFilled).empty() && intersect(rect_bar.style, narrow) == rect_bar.style,
                  "Shape style bar exposes solid, dashed, and tinted fill controls on narrow screens");
        }
        const Rect short_area{0, 0, dip(320, dpi), dip(190, dpi)};
        const Rect short_capture{dip(13, dpi), dip(6, dpi), dip(199, dpi), dip(71, dpi)};
        for (const auto tool : {Tool::Line, Tool::Arrow, Tool::Text, Tool::Rectangle}) {
            const auto short_bar = layout_toolbar(short_capture, short_area, dpi, tool, false, ToolbarUse::Capture, true, {}, true);
            for (const auto item : {Item::Ocr, Item::Formula, Item::Translate}) {
                const auto action = short_bar.frame(item);
                check(!action.empty() && intersect(action, short_bar.side) == action,
                      "Move the three recognition actions to the side on a narrow workspace");
            }
            check(intersect(short_bar.side, short_bar.main).empty() && intersect(short_bar.side, short_bar.style).empty() &&
                  intersect(short_bar.side, short_area) == short_bar.side, "Short selections avoid both rows of the toolbar");
            for (const auto& [item, frame] : short_bar.buttons)
                check(!frame.empty() && short_bar.hit(handle_point(frame, Handle::None)) == item,
                      "Every capture action remains reachable in a 320 by 190 DIP workspace");
        }
        const Rect work{-dip(1100, dpi), -dip(120, dpi), dip(120, dpi), dip(560, dpi)};
        const Rect region{-dip(680, dpi), dip(20, dpi), -dip(110, dpi), dip(240, dpi)};
        const auto original = layout_toolbar(region, work, dpi, Tool::Pen, false);
        // Park the bar across the sidebar, and separately in each extreme corner of the screen.
        for (const Point anchor : {Point{original.side.right, original.side.top}, Point{work.left, work.top},
                                   Point{work.right, work.bottom}}) {
            const auto movable = layout_toolbar(region, work, dpi, Tool::Pen, false, ToolbarUse::Capture, false, anchor);
            const auto edited = layout_toolbar(region, work, dpi, Tool::Pen, false, ToolbarUse::Capture, true, anchor);
            check(movable.frame(Item::Pointer) == edited.frame(Item::Pointer) && movable.style == edited.style &&
                  movable.side == edited.side, "The manually placed controls keep their positions when history appears");
            check(intersect(movable.main, movable.side).empty() && intersect(movable.style, movable.side).empty(),
                  "Other capture actions remain reachable when dragging over the sidebar");
            for (const auto& [item, frame] : movable.buttons) {
                check(intersect(frame, work) == frame && movable.hit(handle_point(frame, Handle::None)) == item,
                      "Manual placement keeps each painted control reachable inside the monitor");
            }
            if (anchor.y == work.bottom) check(movable.style.bottom < movable.main.top && movable.main.bottom == work.bottom,
                                              "A toolbar parked at the bottom opens its styles upwards");
        }
        check(inline_bar.frame(Item::MoveToolbar).empty() && collage_bar.frame(Item::MoveToolbar).empty(),
              "Collage studio owns its inline toolbar position");
    }
    ToolbarState state;
    check(!state.enabled(Item::Undo) && !state.enabled(Item::Redo), "Unusable history controls are disabled");
    check(!state.enabled(Item::ClearAnnotations), "Do not offer to clear an empty canvas");
    state.redacting = true;
    for (const auto output : {Item::Copy, Item::Pin, Item::Shelve, Item::Save, Item::SaveMenu, Item::Apply, Item::Clipboard,
                              Item::Ocr, Item::Formula, Item::Translate, Item::LongShot, Item::Record}) {
        check(!state.enabled(output), "While scanning, never offer an action that exports the unmasked image");
    }
    check(state.enabled(Item::Redact) && state.enabled(Item::Cancel), "Cancel remains available during scanning");
    state.redacting = false;
    state.undo = true;
    check(state.enabled(Item::Undo) && !state.enabled(Item::Redo), "Only available history can take keyboard focus");
    state.select_tool(Tool::Spotlight);
    state.select_tool(Tool::Line);
    state.select_tool(Tool::Blur);
    state.select_tool(Tool::Select);
    check(state.displayed_tool(Item::ShapeGroup) == Item::Spotlight && state.displayed_tool(Item::BrushGroup) == Item::Line &&
          state.displayed_tool(Item::MaskGroup) == Item::Blur, "Every group retains its most recently selected variant");
    state.select_tool(Tool::SolidRedaction);
    check(tool_for(state.displayed_tool(Item::MaskGroup)) == Tool::SolidRedaction &&
          annotation_swatch(Item::Black) == 0xff000000u, "Remember the solid variant and expose an opaque black swatch");
}

void contrast_toolbar() {
    Graphics graphics;
    check(graphics.open(), "Open graphics for the high contrast toolbar");
    BgraDib pixels;
    check(pixels.resize({150, 52}), "Allocate the toolbar's offscreen surface");
    ComPtr<ID2D1DCRenderTarget> target;
    const auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), 96, 96);
    check(SUCCEEDED(graphics.d2d->CreateDCRenderTarget(&properties, &target)), "Create the toolbar paint target");
    const RECT bounds{0, 0, 150, 52};
    check(SUCCEEDED(target->BindDC(pixels.dc(), &bounds)), "Bind the toolbar paint target");
    target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    const auto panel = color(0xff171d28), ink = color(0xfff3e9c2), highlight = color(0xff8ef2fc);
    const Palette contrast{panel, ink, ink, ink, panel, panel, highlight, highlight, panel, true};
    ToolbarLayout toolbar;
    toolbar.main = {4, 4, 146, 48};
    toolbar.buttons = {{Item::Rectangle, {12, 10, 48, 42}}, {Item::Arrow, {52, 10, 88, 42}},
                       {Item::Copy, {92, 10, 138, 42}}};
    ToolbarState state;
    state.select_tool(Tool::Rectangle);
    const auto render = [&] {
        target->BeginDraw();
        target->Clear(color(0xff000000));
        Painter pen(*target.Get(), graphics);
        paint_toolbar(pen, toolbar, state, contrast, false);
        check(SUCCEEDED(target->EndDraw()), "Paint the high contrast toolbar");
    };
    render();
    check(GetPixel(pixels.dc(), 20, 16) == RGB(142, 242, 252) &&
          GetPixel(pixels.dc(), 60, 16) == RGB(23, 29, 40) &&
          GetPixel(pixels.dc(), 116, 16) == RGB(142, 242, 252),
          "Fill the selected tool and primary action with the system highlight color");
    state.hover = Item::Arrow;
    state.focus = Item::Copy;
    render();
    const auto line_has_ink = [&](int x) {
        for (int y = 8; y <= 14; ++y)
            if (GetPixel(pixels.dc(), x, y) == RGB(243, 233, 194)) return true;
        return false;
    };
    check(line_has_ink(70), "Draw a visible hover outline on the high contrast panel");
    check(line_has_ink(116), "Draw a distinct keyboard focus ring around the highlighted primary action");

    for (const bool dark : {false, true}) {
        auto glass = UiTheme::load(dark ? Appearance::Dark : Appearance::Light, SurfaceStyle::Glass);
        // Exercise the glass painter even when desktop transparency is disabled on the build agent.
        glass.contrast = false;
        glass.surface = SurfaceStyle::Glass;
        glass.dark = dark;
        glass.porcelain_top = glass.porcelain_bottom = color(dark ? 0xd9242a38 : 0xdcf0f5fc);
        const auto channel = [&](uint32_t underneath) {
            target->BeginDraw();
            target->Clear(color(underneath));
            Painter pen(*target.Get(), graphics);
            paint_porcelain_panel(pen, toolbar.main, 9, glass, 1, false);
            check(SUCCEEDED(target->EndDraw()), "Composite the rounded glass material");
            check(GetRValue(GetPixel(pixels.dc(), 4, 4)) == GetRValue(underneath), "Do not fill the glass corners");
            return GetRValue(GetPixel(pixels.dc(), 40, 24));
        };
        const auto black = channel(0xff000000), white = channel(0xffffffff);
        check(white - black <= 15 && (dark ? white < 60 : black > 220),
              "Stabilize light and dark toolbar contrast over opposing capture backgrounds");
    }
}

void native_render() {
    Graphics graphics;
    check(graphics.open(), "Direct2D and DirectWrite factories");
    auto background = Image(160, 120, 0xffeeeeee);
    const Rect selected{20, 10, 130, 90};
    Document document;
    document.push(line_mark(Tool::Line, {30, 40}, {110, 40}, 0xffff0000, 6));
    const auto rendered = render_export(graphics, background, selected, document, {15, {}});
    check(rendered.bounds() == Rect{0, 0, 110, 80}, "offscreen export retains the selected physical pixels");
    check(rendered.row(30)[45] == 0xffff0000, "export renders annotation at crop-relative position");
    check(rendered.row(9)[30] == 0xffeeeeee, "untouched background pixel");
    check(rendered.row(0)[0] == 0 && rendered.row(79)[109] == 0, "rounded export has transparent corners");

    std::error_code ec;
    auto root = std::filesystem::temp_directory_path(ec);
    GUID id{};
    wchar_t key[40]{};
    check(!ec && SUCCEEDED(CoCreateGuid(&id)) && StringFromGUID2(id, key, 40), "temporary test directory");
    root /= std::wstring(L"WSnip-tests-") + key;
    struct Cleanup {
        std::filesystem::path directory;
        ~Cleanup() { std::error_code error; std::filesystem::remove_all(directory, error); }
    } cleanup{root};
    for (const auto format : {ImageFormat::PNG, ImageFormat::JPEG, ImageFormat::BMP, ImageFormat::TIFF}) {
        const auto file = root / (std::wstring(L"native.") + extension(format));
        check(save_image(rendered, format, file), "WIC encodes the selected output format");
        const auto decoded = load_image(file);
        check(decoded.bounds() == rendered.bounds(), "WIC reads the encoded physical dimensions");
        if (format == ImageFormat::PNG) {
            check(decoded.row(0)[0] == 0, "PNG preserves transparency");
            check(decoded.row(30)[45] == 0xffff0000, "PNG preserves annotation color");
        }
    }

    // Verify overlapping spotlights stay illuminated without even-odd dark inversion.
    Document spot_doc;
    spot_doc.push(line_mark(Tool::Spotlight, {20, 20}, {90, 90}));
    spot_doc.push(line_mark(Tool::Spotlight, {60, 20}, {130, 90}));
    const auto spot_img = render_export(graphics, Image(160, 120, 0xffffffff), {0, 0, 160, 120}, spot_doc);
    check(spot_img.row(5)[5] != 0xffffffff && spot_img.row(50)[40] == 0xffffffff &&
          spot_img.row(50)[75] == 0xffffffff && spot_img.row(50)[110] == 0xffffffff,
          "Overlapping spotlights illuminate their intersection without dark inversion");

    for (const auto tool : {Tool::Line, Tool::Arrow}) {
        for (const auto style : {ArrowStyle::Classic, ArrowStyle::Tapered, ArrowStyle::OpenV, ArrowStyle::Double}) {
            Document angular;
            auto elbow = line_mark(tool, {15, 25}, {140, 100}, 0xff113377, 4);
            elbow.arrow_style = style;
            elbow.polyline = true;
            elbow.anchors = {{140, 25}};
            angular.push(elbow);
            const auto rendered_line = render_export(graphics, Image(160, 120, 0xffffffff), {0, 0, 160, 120}, angular);
            check(!rendered_line.empty() && rendered_line.row(25)[75] != 0xffffffff &&
                  rendered_line.row(60)[140] != 0xffffffff && rendered_line.row(17)[75] == 0xffffffff,
                  "Polyline exports stay on both straight segments and never bow beyond a corner");
        }
    }

    // Verify curved tapered/double arrows, tinted filled shape, and text callout leader export cleanly.
    Document rich_doc;
    Mark filled = line_mark(Tool::Rectangle, {10, 10}, {70, 50}, 0xff0000ff, 3);
    filled.shape_style = ShapeStyle::Filled;
    rich_doc.push(filled);
    Mark curved = line_mark(Tool::Arrow, {10, 95}, {150, 95}, 0xff00aa00, 4);
    curved.arrow_style = ArrowStyle::Tapered;
    curved.anchors = {{80, 60}};
    rich_doc.push(curved);
    Mark callout;
    callout.tool = Tool::Text;
    callout.from = {90, 15};
    callout.text = L"A\r\nB";
    callout.color = 0xffff0000;
    callout.size = 14.0f;
    callout.callout_tail = Point{80, 35};
    rich_doc.push(callout);
    const auto rich_img = render_export(graphics, Image(160, 120, 0xffffffff), {0, 0, 160, 120}, rich_doc);
    check(rich_img.row(30)[40] != 0xffffffff, "Filled rectangle tints its interior");
    check(rich_img.row(60)[80] != 0xffffffff, "Curved tapered arrow renders through its apex anchor");
    check(rich_img.row(35)[80] != 0xffffffff, "Text callout renders anchor dot at callout_tail");
}

void tiled_annotation_export() {
    Graphics graphics;
    check(graphics.open(), "Open software renderer for an extra-wide annotated image");
    Image wide(17100, 52, 0x80603020);
    for (int y = 4; y < 46; ++y) {
        for (int x = 50; x < 16000; ++x) {
            wide.row(y)[x] = 0xff000000u | static_cast<uint32_t>((x * 37 + y * 51) & 255);
        }
    }
    const Rect clip{9, 2, 17090, 50};
    const Rect mosaic_area{55, 4, 15981, 22};
    const Rect blur_area{61, 25, 15917, 46};
    Document document;
    document.push(line_mark(Tool::Mosaic, {mosaic_area.left, mosaic_area.top}, {mosaic_area.right, mosaic_area.bottom}, 0, 7));
    document.push(line_mark(Tool::Blur, {blur_area.left, blur_area.top}, {blur_area.right, blur_area.bottom}, 0, 4));
    document.push(line_mark(Tool::Line, {15700, 14}, {17072, 14}, 0xffff0000u, 6));
    const auto rendered = render_export(graphics, wide, clip, document);
    check(rendered.width() == clip.width() && rendered.height() == clip.height(), "Capture dimensions can exceed one Direct2D bitmap");
    const auto expected_mosaic = mosaic(wide, mosaic_area, 21);
    const auto expected_blur = blur(wide, blur_area, 6);
    for (int x = 55; x < 15917; ++x) {
        check(rendered.row(7 - clip.top)[x - clip.left] == expected_mosaic.row(7 - mosaic_area.top)[x - mosaic_area.left],
              "Tiles share the mosaic grid of the original mark");
        if (x >= blur_area.left) {
            check(rendered.row(31 - clip.top)[x - clip.left] == expected_blur.row(31 - blur_area.top)[x - blur_area.left],
                  "Tiled blur keeps the neighborhood on both sides of every seam");
        }
    }
    check(rendered.row(14 - clip.top)[16400 - clip.left] == 0xffff0000u &&
          rendered.row(2)[17000 - clip.left] == 0x80603020u, "Tiled export preserves draw order and premultiplied alpha");
    std::stop_source cancel;
    cancel.request_stop();
    check(render_export(graphics, wide, clip, document, {}, cancel.get_token()).empty(), "Canceled export has no partial image");
}

void solid_redaction_export() {
    Graphics graphics;
    check(graphics.open(), "Open the renderer for solid redaction");
    const Rect selection{13, 2, 4221, 64};
    const Rect mask{4098, 8, 4117, 52}; // Cross the 4096-pixel tile edge at x = 4109.
    Image first(4230, 68, 0xffe8f0f2u);
    auto second = first;
    for (int y = mask.top; y < mask.bottom; ++y)
        std::fill_n(second.row(y) + mask.left, mask.width(), 0xff042738u);
    Document document;
    document.push(line_mark(Tool::SolidRedaction, {mask.right, mask.bottom}, {mask.left, mask.top}, 0x00123456u));
    document.push(line_mark(Tool::Mosaic, {4023, 5}, {4211, 26}, 0, 9));
    document.push(line_mark(Tool::Blur, {4031, 27}, {4211, 55}, 0, 4));
    document.push(line_mark(Tool::Line, {4070, 29}, {4150, 29}, 0xffff0000u, 3));
    document.push(line_mark(Tool::SolidRedaction, {0, 0}, {18, 11}, 0x11000000u));
    const auto a = render_export(graphics, first, selection, document);
    const auto b = render_export(graphics, second, selection, document);
    check(a.width() == selection.width() && a.height() == selection.height() &&
          std::ranges::equal(a.pixels(), b.pixels()), "Overlapping effects never sample pixels hidden by solid redaction");
    for (int y = mask.top; y < mask.bottom; ++y)
        for (int x = mask.left; x < mask.right; ++x)
            check(a.row(y - selection.top)[x - selection.left] == 0xff123456u,
                  "Opaque coverage survives later marks, transparent input colors and tile seams");
    check(a.row(0)[0] == 0xff000000u && a.row(8)[4] == 0xff000000u &&
          a.row(9)[4] == 0xffe8f0f2u && a.row(0)[5] == 0xffe8f0f2u &&
          second.row(mask.top)[mask.left] == 0xff042738u, "Clip solid coverage to half-open pixels and keep the source intact");
}

void capture_watermark() {
    SYSTEMTIME date{};
    date.wYear = 2026;
    date.wMonth = 1;
    date.wDay = 9;
    auto preset = WatermarkPreset{};
    preset.include_date = true;
    const auto dated = resolve_watermark(L"  测试\n图片  ", preset, date);
    check(dated.text == L"测试 图片 · 2026-01-09" && resolve_watermark(L"  ", {}, date).text == L"WSnip",
          "Capture watermark text and local date format");
    check(watermark_size_scale(40) == 1 && watermark_size_scale(0) == watermark_size_scale(1) &&
          watermark_size_scale(101) == watermark_size_scale(100), "Size scale keeps the default and clamps outliers");
    for (int level = 2; level <= 100; ++level)
        check(watermark_size_scale(level) > watermark_size_scale(level - 1), "Size slider levels are strictly increasing");

    Graphics graphics;
    check(graphics.open(), "Open watermark renderer");
    const Image light(400, 250, 0xffeeeeee);
    const Image dark(400, 250, 0xff111111);
    const Rect selection{13, 9, 386, 235};
    preset = {WatermarkMode::Corner, 60, 100, false};
    auto watermark = resolve_watermark(L"WSnip", preset, date);
    const auto corner = render_export(graphics, light, selection, {}, {0, watermark});
    check(corner.bounds() == Rect{0, 0, selection.width(), selection.height()} && corner.row(40)[40] == 0xffeeeeee,
          "Corner watermark stays near the bottom right without changing the crop");
    const auto darkest = std::ranges::min(corner.pixels());
    check((darkest & 255) < 90, "A bright capture uses dark watermark glyphs");
    const auto inverted = render_export(graphics, dark, selection, {}, {0, watermark});
    check(!inverted.empty() && (std::ranges::max(inverted.pixels()) & 255) > 190, "A dark capture uses light watermark glyphs");
    watermark.preset.opacity = 15;
    const auto faded = render_export(graphics, light, selection, {}, {0, watermark});
    check(!faded.empty() && (std::ranges::min(faded.pixels()) & 255) > 160 && !std::ranges::equal(faded.pixels(), corner.pixels()),
          "The opacity control changes the exported pixels");

    const Image wide(4300, 230, 0xffeeeeee);
    const Rect crop{17, 7, 4295, 225};
    watermark.preset = {WatermarkMode::Tiled, 55, 100, false};
    const auto layout = layout_watermark(graphics, wide, crop, watermark);
    const auto tiled = render_export(graphics, wide, crop, {}, {0, watermark});
    check(tiled.width() == crop.width() && tiled.height() == crop.height(), "Watermark preserves output across render tiles");
    const int step = std::max(48, layout.label.x + static_cast<int>(std::ceil(layout.size * 2.8f)));
    size_t marked{}, different{};
    for (int y = 0; y < tiled.height(); ++y) {
        for (int x = 4086; x < 4106; ++x) {
            const auto left = static_cast<int>(tiled.row(y)[x - step] & 255);
            const auto seam = static_cast<int>(tiled.row(y)[x] & 255);
            if (seam < 230) ++marked;
            if (std::abs(left - seam) > 6) ++different;
        }
    }
    check(marked > 30 && different < 12, "Diagonal watermark repeats carry their phase through the render seam");
}
} // namespace

int main(int argc, char** argv) {
    const bool probe_desktop = argc == 2 && std::string_view(argv[1]) == "--control-probe-desktop";
    if (probe_desktop) {
        wchar_t enabled[4]{};
        if (GetEnvironmentVariableW(L"WSNIP_DESKTOP_TESTS", enabled, 4) != 1 || enabled[0] != L'1') return 77;
    }
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(initialized)) return 2;
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
    try {
        if (probe_desktop) {
            semantic_control_probe(true);
            std::cout << "UI Automation control bounds matched the visible desktop fixture\n";
            return 0;
        }
        geometry();
        window_placement();
        native_control_geometry();
        semantic_control_probe(false);
        isolated_window_shadow();
        pin_text_selection();
        pixels();
        pixel_caliper();
        annotations();
        recording_composition();
        ocr_geometry();
        translation_source_text();
        ocr_table_layout();
        formula_conversion();
        sensitive_regions();
        capture_clipboard_formats();
        screenshot_filename();
        capture_history();
        shelf_attachments();
        native_collage_sources();
        clipboard_colors();
        native_color_cards();
        native_text_notes();
        native_collage_text();
        layout();
        contrast_toolbar();
        native_render();
        tiled_annotation_export();
        solid_redaction_export();
        capture_watermark();
        std::cout << "WSnip tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "WSnip tests failed: " << error.what() << '\n';
        return 1;
    }
}
