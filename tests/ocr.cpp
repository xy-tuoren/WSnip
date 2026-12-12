#include "core/formula.hpp"
#include "win/annotation_view.hpp"
#include "win/ocr_engine.hpp"
#include "win/ocr_worker.hpp"
#include "win/ocr_worker_detail.hpp"
#include "win/worker_process.hpp"

#include <array>
#include <cstring>
#include <future>
#include <iostream>
#include <memory>
#include <tlhelp32.h>

using namespace wsnip;
using namespace wsnip::win;

namespace {
using namespace ocr_worker_detail;
using OwnedHandle = std::unique_ptr<void, decltype([](HANDLE handle) { CloseHandle(handle); })>;
constexpr auto hold_worker = L"WSNIP_TEST_HOLD_OCR_WORKER";

bool response_round_trip() {
    Response source{{OcrStatus::Complete}, {}};
    source.text.lines = {{{2, 4, 36, 21}, L"截图 \U0001f4f7", {{{3, 5, 20, 19}, L"截图"}, {{21, 5, 35, 19}, L"\U0001f4f7"}}}};
    source.text.table.emplace().rows = {{L"中文", L"English"}, {L"···", L""}};
    std::array<std::byte, 512> data{};
    const auto bytes = write_response(data, Operation::Text, source);
    if (!bytes) return false;
    const auto output = std::span<const std::byte>(data).first(*bytes);
    constexpr Rect image{0, 0, 64, 40};
    const auto decoded = read_response(output, Operation::Text, OcrStatus::Complete, image);
    if (!decoded || decoded->text.lines.size() != 1 || !decoded->text.table || decoded->text.table->rows != source.text.table->rows)
        return false;
    const auto& line = decoded->text.lines.front();
    if (line.bounds != source.text.lines.front().bounds || line.text != source.text.lines.front().text || line.words.size() != 2 ||
        line.words[1].text != source.text.lines.front().words[1].text || line.words[1].bounds != source.text.lines.front().words[1].bounds)
        return false;
    for (size_t size = 0; size < output.size(); ++size)
        if (read_response(output.first(size), Operation::Text, OcrStatus::Complete, image)) return false;
    if (read_response(output, Operation::Words, OcrStatus::Complete, image) ||
        read_response(output, Operation::Text, OcrStatus::Failed, image) ||
        read_response(output, Operation::Text, OcrStatus::Complete, {0, 0, 12, 12})) return false;
    data[0] = std::byte{0xff};
    if (read_response(output, Operation::Text, OcrStatus::Complete, image) || write_response(std::span(data).first(10), Operation::Text, source))
        return false;
    source.masks = {{5, 9, 30, 16}, {32, 9, 52, 16}};
    const auto mask_bytes = write_response(data, Operation::Sensitive, source);
    if (!mask_bytes || *mask_bytes != sizeof(uint32_t) + source.masks.size() * sizeof(Rect)) return false;
    const auto masks = read_response(std::span(data).first(*mask_bytes), Operation::Sensitive, OcrStatus::Complete, image);
    return masks && masks->masks == source.masks && masks->text.lines.empty();
}

// In an isolated desktop the console host can also be a direct child.
// The OCR worker always starts a second copy of this executable.
bool find_worker(OwnedHandle& child) {
    const auto executable = current_executable();
    const auto separator = executable.find_last_of(L"\\/");
    if (separator == executable.npos) return false;
    const auto name = executable.c_str() + separator + 1;
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return false;
    const OwnedHandle snapshot_owner(snapshot);
    PROCESSENTRY32W process{};
    process.dwSize = sizeof(process);
    if (!Process32FirstW(snapshot, &process)) return false;
    do {
        if (process.th32ParentProcessID != GetCurrentProcessId() ||
            CompareStringOrdinal(process.szExeFile, -1, name, -1, TRUE) != CSTR_EQUAL) continue;
        child.reset(OpenProcess(SYNCHRONIZE, FALSE, process.th32ProcessID));
        return child != nullptr;
    } while (Process32NextW(snapshot, &process));
    return GetLastError() == ERROR_NO_MORE_FILES;
}

bool cancel_active_worker() {
    const auto name = L"Local\\WSnip-OcrTest-" + std::to_wstring(GetCurrentProcessId());
    const OwnedHandle ready(CreateEventW(nullptr, TRUE, FALSE, name.c_str()));
    if (!ready || !SetEnvironmentVariableW(hold_worker, name.c_str())) return false;
    std::stop_source canceled;
    const Image image(160, 96, 0xffffffffu);
    auto pending = std::async(std::launch::async, [&] {
        return recognize_isolated(image, image.bounds(), Operation::Text, {}, canceled.get_token());
    });
    const bool started = WaitForSingleObject(ready.get(), 5000) == WAIT_OBJECT_0;
    OwnedHandle child;
    const bool found = started && find_worker(child) && child && WaitForSingleObject(child.get(), 0) == WAIT_TIMEOUT;
    const auto start = GetTickCount64();
    canceled.request_stop();
    const auto result = pending.get();
    SetEnvironmentVariableW(hold_worker, nullptr);
    if (!found) std::cerr << "Could not identify the active OCR worker before cancellation\n";
    return found && WaitForSingleObject(child.get(), 1000) == WAIT_OBJECT_0 && GetTickCount64() - start < 3000 &&
        result && result->text.status == OcrStatus::Canceled;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 3) {
        wchar_t name[96]{};
        const auto length = GetEnvironmentVariableW(hold_worker, name, static_cast<DWORD>(std::size(name)));
        if (length && length < std::size(name)) {
            const OwnedHandle ready(OpenEventW(EVENT_MODIFY_STATE, FALSE, name));
            if (ready) SetEvent(ready.get());
            Sleep(7000);
            return 1;
        }
        return run_ocr_worker(std::wstring(argv[1]) + L" " + argv[2]).value_or(2);
    }
    if (argc != 1 || !response_round_trip()) {
        std::cerr << "OCR worker response encoding and bounds checks failed\n";
        return 10;
    }
    enable_ocr_worker();
    if (!cancel_active_worker()) {
        std::cerr << "Canceling the OCR request did not release its running process\n";
        return 11;
    }
    std::cout << "OCR worker preserved its bounded payload and terminated on cancel\n";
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
    const auto missing_language = recognize_isolated(image, image.bounds(), Operation::Text, L"zxx", {});
    if (!missing_language || missing_language->text.status != OcrStatus::Unavailable) {
        std::cerr << "The OCR worker must report Unavailable for an absent explicit language\n";
        return 3;
    }
    const auto recognize_with_worker = [](const Image& input, Rect area, Operation operation) {
        auto output = recognize_isolated(input, area, operation, L"en-US", {});
        if (output && output->text.status == OcrStatus::Unavailable)
            return recognize_isolated(input, area, operation, {}, {});
        return output;
    };
    const auto long_result = recognize_with_worker(image, image.bounds(), Operation::Text);
    if (!long_result) {
        std::cerr << "The OCR worker did not return the long image result\n";
        return 12;
    }
    const auto& result = long_result->text;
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
    const auto table_result = recognize_with_worker(sheet, sheet.bounds(), Operation::Text);
    if (!table_result) {
        std::cerr << "The OCR worker did not return the table result\n";
        return 7;
    }
    const auto& table = table_result->text;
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
    const auto filtered = recognize_with_worker(screenshot, selected, Operation::Sensitive);
    const auto expected_mask = [](Rect box) { return box.left >= 116 && box.left <= 130 && box.right >= 376; };
    if (!filtered || filtered->text.status != OcrStatus::Complete || !filtered->text.lines.empty() ||
        filtered->masks.size() != 1 || intersect(filtered->masks.front(), selected) != filtered->masks.front() ||
        !expected_mask(filtered->masks.front())) {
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
    const auto formula_result = recognize_with_worker(formula_image, formula_image.bounds(), Operation::Words);
    if (!formula_result) {
        std::cerr << "The OCR worker did not return the formula result\n";
        return 9;
    }
    const auto& formula = formula_result->text;
    const auto latex = formula_latex(join_ocr_lines(formula.lines));
    if (formula.status != OcrStatus::Complete || formula.table || latex != L"12 + 34 = 46") {
        std::wcerr << L"Expected a local formula with no table pass, got '" << latex << L"'\n";
        return 9;
    }
    std::cout << "Offline formula OCR returned LaTeX source without table recovery\n";
    OwnedHandle remaining;
    if (!find_worker(remaining)) {
        std::cerr << "Could not inspect the OCR worker after recognition\n";
        return 13;
    }
    if (remaining) {
        std::cerr << "An OCR worker remained alive after the recognition request finished\n";
        return 13;
    }
}
