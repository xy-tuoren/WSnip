#include "core/formula.hpp"
#include "win/annotation_view.hpp"
#include "win/ocr_engine.hpp"

#include <iostream>

using namespace wsnip;
using namespace wsnip::win;

int main() {
    std::stop_source stopped;
    stopped.request_stop();
    if (recognize_text({}, stopped.get_token()).status != OcrStatus::Canceled ||
        recognize_formula({}, stopped.get_token()).status != OcrStatus::Canceled) return 1;
    if (scan_sensitive_text({}, {}, stopped.get_token()).status != OcrStatus::Canceled) return 1;

    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 2;
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
    Graphics graphics;
    if (!graphics.open()) return 2;
    Image blank(640, 8250, 0xffffffffu);
    Document labels;
    constexpr int count = 24;
    constexpr int row_spacing = 337;
    for (int i = 0; i < count; ++i) {
        Mark text;
        text.tool = Tool::Text;
        text.from = text.to = {48, 110 + i * row_spacing};
        text.text = L"WINDOWS SCREEN CAPTURE";
        text.size = 37;
        text.color = 0xff141414u;
        labels.push(std::move(text));
    }
    const auto image = render_export(graphics, blank, blank.bounds(), labels);
    if (image.empty()) return 2;
    if (recognize_text(image, {}, L"zxx").status != OcrStatus::Unavailable) {
        std::cerr << "An absent explicit OCR language must report Unavailable\n";
        return 3;
    }
    auto result = recognize_text(image, {}, L"en-US");
    if (result.status == OcrStatus::Unavailable) result = recognize_text(image);
    if (result.status == OcrStatus::Unavailable) {
        std::cout << "The Windows OCR engine has no installed language pack\n";
        return 77;
    }
    if (result.status != OcrStatus::Complete || result.lines.size() != count) {
        std::cerr << "Long-image recognition returned " << result.lines.size() << " of " << count
                  << " lines with status " << static_cast<int>(result.status) << '\n';
        return 4;
    }
    for (int i = 0; i < count; ++i) {
        const auto& line = result.lines[i];
        const int expected_top = 110 + i * row_spacing;
        if (line.text.find(L"SCREEN CAPTURE") == std::wstring::npos ||
            line.bounds.left < 47 || line.bounds.left > 80 ||
            line.bounds.top < expected_top || line.bounds.bottom > expected_top + 80) {
            std::wcerr << L"Unexpected text or original-image bounds on line " << i << L": " << line.text
                       << L" at " << line.bounds.left << L", " << line.bounds.top << L"–" << line.bounds.bottom << L'\n';
            return 5;
        }
    }
    if (result.table) {
        std::cerr << "Long prose was incorrectly interpreted as a table\n";
        return 6;
    }
    Document grid;
    constexpr std::array cells{
        std::array{L"NAME", L"COUNT", L"STATUS"}, std::array{L"ALPHA", L"", L"READY"}, std::array{L"BRAVO", L"27", L"OPEN"},
    };
    for (int row = 0; row < 3; ++row) for (int col = 0; col < 3; ++col) {
        Mark cell;
        cell.tool = Tool::Text;
        cell.text = cells[row][col];
        cell.from = cell.to = {35 + col * 180, 24 + row * 53};
        cell.size = 28;
        cell.color = 0xff141414u;
        grid.push(std::move(cell));
    }
    const auto sheet = render_export(graphics, blank, {0, 0, 640, 210}, grid);
    auto table = recognize_text(sheet, {}, L"en-US");
    if (table.status == OcrStatus::Unavailable) table = recognize_text(sheet);
    if (!table.table || format_ocr_table(*table.table, OcrTableFormat::Tsv) !=
        L"NAME\tCOUNT\tSTATUS\r\nALPHA\t\tREADY\r\nBRAVO\t27\tOPEN") {
        std::cerr << "Windows OCR could not reconstruct a three-column table\n";
        for (const auto& line : table.lines) {
            std::wcerr << line.text << L'\n';
            for (const auto& word : line.words) std::wcerr << L"  " << word.text << L" (" << word.bounds.left << L','
                << word.bounds.top << L',' << word.bounds.right << L',' << word.bounds.bottom << L")\n";
        }
        if (table.table) std::wcerr << format_ocr_table(*table.table, OcrTableFormat::Tsv) << L'\n';
        return 7;
    }
    std::cout << "Windows OCR recognized a three-column table and aligned all " << count << " lines of a long image\n";

    Document receipts;
    for (const Point origin : {Point{123, 160}, Point{123, 55}}) {
        Mark field;
        field.tool = Tool::Text;
        field.from = field.to = origin;
        field.text = L"dev2048@gmail.com";
        field.size = 37;
        field.color = 0xff141414u;
        receipts.push(std::move(field));
    }
    const auto screenshot = render_export(graphics, blank, {0, 0, 640, 240}, receipts);
    const Rect selected{98, 141, 585, 225};
    auto filtered = scan_sensitive_text(screenshot, selected, {}, L"en-US");
    if (filtered.status == OcrStatus::Unavailable) filtered = scan_sensitive_text(screenshot, selected);
    if (filtered.status != OcrStatus::Complete || filtered.boxes.size() != 1 ||
        intersect(filtered.boxes.front(), selected) != filtered.boxes.front() ||
        filtered.boxes.front().left < 116 || filtered.boxes.front().left > 130 || filtered.boxes.front().right < 376) {
        std::cerr << "Offline redaction did not cover the email at its original position inside the selection\n";
        return 8;
    }
    std::cout << "Windows OCR aligned one privacy mask inside an offset selection\n";

    Document equation;
    Mark expression;
    expression.tool = Tool::Text;
    expression.text = L"12 + 34 = 46";
    expression.from = expression.to = {24, 24};
    expression.size = 48;
    expression.color = 0xff141414u;
    equation.push(std::move(expression));
    const auto formula_image = render_export(graphics, blank, {0, 0, 450, 115}, equation);
    auto formula = recognize_formula(formula_image, {}, L"en-US");
    if (formula.status == OcrStatus::Unavailable) formula = recognize_formula(formula_image);
    const auto latex = formula_latex(join_ocr_lines(formula.lines));
    if (formula.status != OcrStatus::Complete || formula.table || latex != L"12 + 34 = 46") {
        std::wcerr << L"Expected a local formula with no table pass, got '" << latex << L"'\n";
        return 9;
    }
    std::cout << "Offline formula OCR returned LaTeX source without table recovery\n";
}
