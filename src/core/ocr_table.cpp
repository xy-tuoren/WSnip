#include "core/ocr_table.hpp"

#include <cmath>
#include <utility>
#include <string_view>

namespace wsnip {
namespace {
struct Cell {
    Rect bounds;
    std::wstring text;
};

struct VisualRow {
    Rect bounds;
    std::vector<const OcrWord*> words;
    std::vector<Cell> cells;
};

int middle_y(Rect box) { return box.top + box.height() / 2; }

bool asian_text(wchar_t ch) {
    return (ch >= 0x2e80 && ch <= 0x9fff) || (ch >= 0xac00 && ch <= 0xd7af) ||
           (ch >= 0xf900 && ch <= 0xfaff) || (ch >= 0xff00 && ch <= 0xffef);
}

void append_word(std::wstring& text, std::wstring_view word) {
    if (word.empty()) return;
    if (!text.empty()) {
        const wchar_t tail = text.back();
        const wchar_t head = word.front();
        const bool closes_phrase = std::wstring_view(L",.;:!?%)]}").find(head) != std::wstring_view::npos;
        const bool opens_phrase = std::wstring_view(L"([{￥$").find(tail) != std::wstring_view::npos;
        if (!closes_phrase && !opens_phrase && !(asian_text(tail) && asian_text(head))) text += L' ';
    }
    text += word;
}

std::vector<VisualRow> visual_rows(std::span<const OcrLine> lines) {
    std::vector<const OcrWord*> words;
    for (const auto& line : lines) for (const auto& word : line.words)
        if (!word.text.empty() && !word.bounds.empty()) words.push_back(&word);
    std::ranges::sort(words, [](auto a, auto b) {
        const auto y = middle_y(a->bounds) - middle_y(b->bounds);
        return y ? y < 0 : a->bounds.left < b->bounds.left;
    });
    std::vector<VisualRow> rows;
    for (const auto* word : words) {
        const auto box = word->bounds;
        if (!rows.empty()) {
            auto& row = rows.back();
            const int overlap = std::min(row.bounds.bottom, box.bottom) - std::max(row.bounds.top, box.top);
            if (overlap > 0 && overlap * 2 >= std::min(row.bounds.height(), box.height()) &&
                std::abs(middle_y(row.bounds) - middle_y(box)) * 2 <= std::max(row.bounds.height(), box.height())) {
                row.bounds = unite(row.bounds, box);
                row.words.push_back(word);
                continue;
            }
        }
        rows.push_back({box, {word}, {}});
    }
    for (auto& row : rows) {
        std::ranges::sort(row.words, [](auto a, auto b) { return a->bounds.left < b->bounds.left; });
        for (const auto* word : row.words) {
            if (!row.cells.empty()) {
                auto& last = row.cells.back();
                const int gap = word->bounds.left - last.bounds.right;
                const int glyph_height = std::min(last.bounds.height(), word->bounds.height());
                if (gap < std::max(4, glyph_height * 5 / 4)) {
                    const auto latin_letter = [](wchar_t c) { return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z'); };
                    const bool tight_fragment = last.text.size() == 1 && latin_letter(last.text.front()) &&
                        word->text.size() > 1 && latin_letter(word->text.front()) && gap <= std::max(1, glyph_height / 5);
                    last.bounds = unite(last.bounds, word->bounds);
                    if (tight_fragment) last.text += word->text;
                    else append_word(last.text, word->text);
                    continue;
                }
            }
            row.cells.push_back({word->bounds, word->text});
        }
        row.words.clear();
    }
    return rows;
}

struct Column {
    double x;
    size_t observations{1};
    size_t support{};
    size_t last_row{static_cast<size_t>(-1)};
};

size_t nearest_column(const std::vector<Column>& columns, int x) {
    const auto after = std::lower_bound(columns.begin(), columns.end(), x,
        [](const auto& column, int left) { return column.x < left; });
    if (after == columns.begin()) return 0;
    if (after == columns.end() || x - (after - 1)->x <= after->x - x)
        return static_cast<size_t>(after - columns.begin() - 1);
    return static_cast<size_t>(after - columns.begin());
}

void find_gaps(OcrTable& table, std::span<const VisualRow> band, const std::vector<Column>& columns, int glyph_height) {
    std::vector<Rect> column_bounds(columns.size());
    for (const auto& row : band) for (const auto& cell : row.cells) {
        auto& box = column_bounds[nearest_column(columns, cell.bounds.left)];
        box = unite(box, cell.bounds);
    }
    const int padding = std::max(4, glyph_height / 2);
    for (size_t row = 0; row < table.rows.size() && table.gaps.size() < 24; ++row) {
        const auto ink = band[row].bounds;
        const int top = row ? std::max(ink.top - padding, (band[row - 1].bounds.bottom + ink.top) / 2) : ink.top - padding;
        const int bottom = row + 1 < band.size() ? std::min(ink.bottom + padding, (ink.bottom + band[row + 1].bounds.top) / 2)
                                                 : ink.bottom + padding;
        for (size_t col = 0; col < columns.size() && table.gaps.size() < 24; ++col) {
            const auto box = column_bounds[col];
            if (box.empty() || !table.rows[row][col].empty()) continue;
            const int left = col && !column_bounds[col - 1].empty()
                ? std::max(box.left - padding, (column_bounds[col - 1].right + box.left) / 2) : box.left - padding;
            const int right = col + 1 < columns.size() && !column_bounds[col + 1].empty()
                ? (box.right + column_bounds[col + 1].left) / 2 : box.right + padding;
            const Rect search{left, top, right, bottom};
            if (search.empty() || std::ranges::any_of(band[row].cells, [&](const Cell& cell) {
                return !intersect(cell.bounds, search).empty();
            })) continue;
            table.gaps.push_back({row, col, search});
        }
    }
}

void inspect_band(std::span<const VisualRow> band, OcrTable& best, size_t& best_dense) {
    if (band.size() < 2 || band.size() < best_dense) return;
    std::vector<int> lefts, heights;
    for (const auto& row : band) for (const auto& cell : row.cells) {
        lefts.push_back(cell.bounds.left);
        heights.push_back(cell.bounds.height());
    }
    auto middle = heights.begin() + heights.size() / 2;
    std::nth_element(heights.begin(), middle, heights.end());
    const double tolerance = std::max(3.0, *middle * 0.85);
    std::ranges::sort(lefts);
    std::vector<Column> columns;
    for (const int x : lefts) {
        if (columns.empty() || x - columns.back().x > tolerance) columns.push_back({static_cast<double>(x)});
        else {
            auto& column = columns.back();
            column.x += (x - column.x) / ++column.observations;
        }
    }
    for (size_t index = 0; index < band.size(); ++index) for (const auto& cell : band[index].cells) {
        auto& column = columns[nearest_column(columns, cell.bounds.left)];
        if (column.last_row != index) {
            ++column.support;
            column.last_row = index;
        }
    }
    std::erase_if(columns, [](const auto& column) { return column.support < 2; });
    if (columns.size() < 2 || columns.size() > 12) return;

    OcrTable candidate;
    size_t dense = 0, last_dense = 0, first_row = 0;
    const auto finish = [&] {
        if (dense >= 2 && (dense > best_dense || (dense == best_dense && last_dense > best.rows.size()))) {
            candidate.rows.resize(last_dense);
            find_gaps(candidate, band.subspan(first_row, last_dense), columns, *middle);
            best = std::move(candidate);
            best_dense = dense;
        }
        candidate.rows.clear();
        candidate.gaps.clear();
        dense = last_dense = 0;
    };
    for (size_t index = 0; index < band.size(); ++index) {
        const auto& row = band[index];
        std::vector<std::wstring> cells(columns.size());
        bool fits = true;
        for (const auto& cell : row.cells) {
            const auto slot = nearest_column(columns, cell.bounds.left);
            if (std::abs(columns[slot].x - cell.bounds.left) > tolerance || !cells[slot].empty()) {
                fits = false;
                break;
            }
            cells[slot] = cell.text;
        }
        if (!fits) { finish(); continue; }
        const bool full_row = row.cells.size() >= 2;
        if (full_row || dense) {
            if (candidate.rows.empty()) first_row = index;
            candidate.rows.push_back(std::move(cells));
        }
        if (full_row) {
            ++dense;
            last_dense = candidate.rows.size();
        }
    }
    finish();
}

void write_cell(std::wstring& out, std::wstring_view text, bool markdown) {
    for (wchar_t ch : text) {
        if (markdown && (ch == L'|' || ch == L'\\')) out += L'\\';
        out += ch == L'\t' || ch == L'\r' || ch == L'\n' ? L' ' : ch;
    }
}
} // namespace

std::optional<OcrTable> extract_ocr_table(std::span<const OcrLine> lines) {
    const auto visual = visual_rows(lines);
    if (visual.size() < 2) return {};
    OcrTable best;
    size_t best_dense = 0, first = 0, last = 0, sparse = 0;
    const auto finish = [&] {
        if (first < last) inspect_band(std::span(visual).subspan(first, last - first), best, best_dense);
        first = last = sparse = 0;
    };
    for (size_t i = 0; i < visual.size(); ++i) {
        const auto& row = visual[i];
        if (i && row.bounds.top - visual[i - 1].bounds.bottom > 3 * std::max(row.bounds.height(), visual[i - 1].bounds.height()))
            finish();
        if (row.cells.size() >= 2) {
            if (!last) first = i;
            last = i + 1;
            sparse = 0;
        } else if (last && ++sparse > 1) finish();
    }
    finish();
    return best.rows.empty() ? std::optional<OcrTable>{} : std::optional<OcrTable>{std::move(best)};
}

std::wstring format_ocr_table(const OcrTable& table, OcrTableFormat format) {
    std::wstring output;
    const bool markdown = format == OcrTableFormat::Markdown;
    for (size_t row = 0; row < table.rows.size(); ++row) {
        if (row) output += L"\r\n";
        if (markdown) output += L"| ";
        const auto& cells = table.rows[row];
        for (size_t column = 0; column < cells.size(); ++column) {
            if (column) output += markdown ? L" | " : L"\t";
            write_cell(output, cells[column], markdown);
        }
        if (markdown) {
            output += L" |";
            if (row == 0) {
                output += L"\r\n|";
                for (size_t i = 0; i < cells.size(); ++i) output += L" --- |";
            }
        }
    }
    return output;
}

} // namespace wsnip
