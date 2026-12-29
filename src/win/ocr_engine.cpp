#include "win/ocr_engine.hpp"
#include "core/sensitive_text.hpp"
#include "win/graphics.hpp"
#include "win/ocr_abi.hpp"
#include "win/ocr_worker_detail.hpp"

#include <atomic>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <windows.globalization.h>

namespace wsnip::win {
namespace {
using namespace ocr_abi;
using namespace ocr_worker_detail;

template<class T, size_t N>
bool activation(const wchar_t (&name)[N], REFIID iid, ComPtr<T>& result) {
    HSTRING_HEADER header{};
    HSTRING string{};
    return SUCCEEDED(WindowsCreateStringReference(name, static_cast<UINT32>(N - 1), &header, &string)) &&
           SUCCEEDED(RoGetActivationFactory(string, iid, reinterpret_cast<void**>(result.GetAddressOf())));
}

class CompletionEvent final : public Completion {
public:
    CompletionEvent() : event_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** object) override {
        if (!object) return E_POINTER;
        *object = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IAgileObject) && iid != completion_iid) return E_NOINTERFACE;
        *object = static_cast<Completion*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto count = --references_;
        if (count == 0) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE Invoke(AsyncResult*, AsyncStatus) override {
        SetEvent(event_);
        return S_OK;
    }
    HANDLE event() const { return event_; }

private:
    ~CompletionEvent() { if (event_) CloseHandle(event_); }
    std::atomic<ULONG> references_{1};
    HANDLE event_;
};

ComPtr<Result> read_result(Engine& engine, imaging::ISoftwareBitmap& bitmap, std::stop_token stop, DWORD timeout = 30000) {
    ComPtr<AsyncResult> async;
    ComPtr<IAsyncInfo> info;
    if (FAILED(engine.RecognizeAsync(&bitmap, &async)) || !async || FAILED(async.As(&info))) return {};
    ComPtr<Completion> handler;
    auto* completed = new CompletionEvent();
    handler.Attach(completed);
    const auto event = completed->event();
    if (!event || FAILED(async->put_Completed(handler.Get()))) {
        info->Cancel();
        return {};
    }
    const std::stop_callback stop_wait(stop, [event] { SetEvent(event); });
    if (WaitForSingleObject(event, timeout) != WAIT_OBJECT_0 || stop.stop_requested()) {
        info->Cancel();
        return {};
    }
    ComPtr<Result> result;
    if (FAILED(async->GetResults(&result))) return {};
    info->Close();
    return result;
}

enum class Filter { Original, Sharpen, Enlarge };

struct SamplePair {
    int first, second;
    double fraction;
};

SamplePair sample_pair(int i, int border, int origin, int size, int scaled) {
    const auto position = (std::clamp(i - border, 0, scaled - 1) + 0.5) * size / scaled - 0.5;
    const auto left = static_cast<int>(std::floor(position));
    return {origin + std::max(0, left), origin + std::min(size - 1, left + 1), position - left};
}

bool fill_bitmap(imaging::ISoftwareBitmap& bitmap, Pixels input, const OcrTile& tile, std::stop_token stop,
                 Filter filter) {
    constexpr auto gray = Pixels::gray;
    ComPtr<imaging::IBitmapBuffer> buffer;
    ComPtr<foundation::IMemoryBuffer> memory;
    ComPtr<foundation::IMemoryBufferReference> reference;
    ComPtr<MemoryAccess> bytes;
    imaging::BitmapPlaneDescription plane{};
    BYTE* base{};
    UINT32 capacity{};
    if (FAILED(bitmap.LockBuffer(imaging::BitmapBufferAccessMode_Write, &buffer)) ||
        FAILED(buffer->GetPlaneDescription(0, &plane)) || FAILED(buffer.As(&memory)) ||
        FAILED(memory->CreateReference(&reference)) || FAILED(reference->QueryInterface(memory_access_iid,
            reinterpret_cast<void**>(bytes.GetAddressOf()))) || FAILED(bytes->GetBuffer(&base, &capacity))) return false;
    const int width = tile.raster.x + 2 * tile.border;
    const int height = tile.raster.y + 2 * tile.border;
    const auto end = static_cast<int64_t>(plane.StartIndex) + static_cast<int64_t>(plane.Stride) * (height - 1) + width;
    if (!base || plane.StartIndex < 0 || plane.Stride < width || end > capacity) return false;
    // Use the same pixel centers for scaling and mapping the word boxes
    // back. Nearest-neighbor steps can turn a tiny period into a comma.
    if (filter == Filter::Enlarge) {
        std::vector<SamplePair> samples(width);
        for (int x = 0; x < width; ++x)
            samples[x] = sample_pair(x, tile.border, tile.sample.left, tile.sample.width(), tile.raster.x);
        for (int y = 0; y < height; ++y) {
            if (stop.stop_requested()) return false;
            const auto v = sample_pair(y, tile.border, tile.sample.top, tile.sample.height(), tile.raster.y);
            const auto* a = input.row(v.first);
            const auto* b = input.row(v.second);
            auto* row = base + static_cast<size_t>(plane.StartIndex) + static_cast<size_t>(plane.Stride) * y;
            for (int x = 0; x < width; ++x) {
                const auto u = samples[x];
                const auto top = std::lerp(double(gray(a[u.first])), double(gray(a[u.second])), u.fraction);
                const auto bottom = std::lerp(double(gray(b[u.first])), double(gray(b[u.second])), u.fraction);
                row[x] = static_cast<BYTE>(std::lerp(top, bottom, v.fraction));
            }
        }
        return true;
    }
    std::vector<int> columns(width);
    for (int x = 0; x < width; ++x) {
        columns[x] = tile.sample.left + static_cast<int>(std::clamp(x - tile.border, 0, tile.raster.x - 1) *
            static_cast<int64_t>(tile.sample.width()) / tile.raster.x);
    }
    for (int y = 0; y < height; ++y) {
        if (stop.stop_requested()) return false;
        const auto sy = tile.sample.top + std::clamp(y - tile.border, 0, tile.raster.y - 1) * static_cast<int64_t>(tile.sample.height()) / tile.raster.y;
        const auto* source = input.row(static_cast<int>(sy));
        auto* row = base + static_cast<size_t>(plane.StartIndex) + static_cast<size_t>(plane.Stride) * y;
        if (filter == Filter::Original) {
            for (int x = 0; x < width; ++x) row[x] = static_cast<BYTE>(gray(source[columns[x]]));
            continue;
        }
        const auto* above = input.row(static_cast<int>(std::max<int64_t>(tile.sample.top, sy - 1)));
        const auto* below = input.row(static_cast<int>(std::min<int64_t>(tile.sample.bottom - 1, sy + 1)));
        for (int i = 0; i < width; ++i) {
            const int x = columns[i], center = gray(source[x]);
            const int neighbors = gray(above[x]) + gray(below[x]) + gray(source[std::max(tile.sample.left, x - 1)]) +
                                  gray(source[std::min(tile.sample.right - 1, x + 1)]);
            row[i] = static_cast<BYTE>(std::clamp(center + (4 * center - neighbors) / 8, 0, 255));
        }
    }
    return true;
}

struct RuntimeString {
    HSTRING value{};
    ~RuntimeString() { WindowsDeleteString(value); }
    std::wstring text() const {
        UINT32 length{};
        const auto* data = WindowsGetStringRawBuffer(value, &length);
        return {data, length};
    }
};

ComPtr<Engine> create_engine(EngineStatics& statics, std::wstring_view language_tag) {
    ComPtr<Engine> engine;
    if (!language_tag.empty()) {
        using namespace ABI::Windows::Globalization;
        ComPtr<ILanguageFactory> factory;
        ComPtr<ILanguage> language;
        RuntimeString tag;
        if (!activation(L"Windows.Globalization.Language", __uuidof(ILanguageFactory), factory) ||
            FAILED(WindowsCreateString(language_tag.data(), static_cast<UINT32>(language_tag.size()), &tag.value)) ||
            FAILED(factory->CreateLanguage(tag.value, &language)) || !language ||
            FAILED(statics.TryCreateFromLanguage(language.Get(), &engine))) return {};
        return engine;
    }
    if (SUCCEEDED(statics.TryCreateFromUserProfileLanguages(&engine)) && engine) return engine;
    ComPtr<VectorView<IInspectable>> languages;
    ComPtr<IInspectable> language;
    if (FAILED(statics.get_AvailableRecognizerLanguages(&languages)) || !languages ||
        FAILED(languages->GetAt(0, &language)) || !language ||
        FAILED(statics.TryCreateFromLanguage(language.Get(), engine.ReleaseAndGetAddressOf()))) return {};
    return engine;
}

bool append_lines(Result& result, const OcrTile& tile, std::vector<OcrLine>& output, std::stop_token stop) {
    ComPtr<VectorView<Line>> lines;
    UINT32 count{};
    if (FAILED(result.get_Lines(&lines)) || !lines || FAILED(lines->get_Size(&count))) return false;
    for (UINT32 index = 0; index < count; ++index) {
        if (stop.stop_requested()) return false;
        ComPtr<Line> line;
        ComPtr<VectorView<Word>> words;
        UINT32 count_words{};
        if (FAILED(lines->GetAt(index, &line)) || !line || FAILED(line->get_Words(&words)) ||
            !words || FAILED(words->get_Size(&count_words))) return false;
        OcrLine observation;
        observation.words.reserve(count_words);
        for (UINT32 word_index = 0; word_index < count_words; ++word_index) {
            ComPtr<Word> word;
            foundation::Rect box{};
            if (FAILED(words->GetAt(word_index, &word)) || !word || FAILED(word->get_BoundingRect(&box))) return false;
            const auto bounds = ocr_word_bounds(tile, box.X, box.Y, box.Width, box.Height);
            if (bounds.empty()) continue;
            RuntimeString word_text;
            if (FAILED(word->get_Text(&word_text.value))) return false;
            observation.bounds = unite(observation.bounds, bounds);
            auto content = word_text.text();
            if (!content.empty()) observation.words.push_back({bounds, std::move(content)});
        }
        if (observation.bounds.empty() || !tile.owned.contains(handle_point(observation.bounds, Handle::None))) continue;
        RuntimeString text;
        if (FAILED(line->get_Text(&text.value))) return false;
        observation.text = normalize_ocr_line_text(text.text());
        if (!observation.text.empty()) output.push_back(std::move(observation));
    }
    return true;
}

ComPtr<imaging::ISoftwareBitmap> tile_bitmap(imaging::ISoftwareBitmapFactory& factory, Pixels image,
                                            const OcrTile& tile, std::stop_token stop, Filter filter = Filter::Original) {
    ComPtr<imaging::ISoftwareBitmap> bitmap;
    if (FAILED(factory.Create(imaging::BitmapPixelFormat_Gray8, tile.raster.x + 2 * tile.border,
                             tile.raster.y + 2 * tile.border, &bitmap)) ||
        !bitmap || !fill_bitmap(*bitmap.Get(), image, tile, stop, filter)) return {};
    return bitmap;
}

void recover_fields(std::vector<OcrLine>& lines, Engine& engine, imaging::ISoftwareBitmapFactory& factory,
                     Pixels image, Rect region, int limit, std::stop_token stop) {
    const auto deadline = GetTickCount64() + 1200;
    int remaining = 4 * 1024 * 1024;
    for (auto crop : redaction_field_tiles(lines, region, limit)) {
        if (stop.stop_requested() || GetTickCount64() >= deadline) break;
        // Keep the retry bounded even for densely packed tables.
        const auto ink = ocr_ink_bounds(image, crop.sample);
        if (!ink.empty()) {
            const auto scale = std::clamp(144 / ink.height(), 2, 6);
            const Point size{ink.width() * scale, ink.height() * scale};
            if (std::max(size.x, size.y) + 2 * crop.border <= std::min(4096, limit) &&
                size.x * size.y <= 512 * 1024) {
                crop.sample = crop.owned = ink;
                crop.raster = size;
            }
        }
        if (crop.raster.x * crop.raster.y > remaining) continue;
        remaining -= crop.raster.x * crop.raster.y;
        const auto bitmap = tile_bitmap(factory, image, crop, stop, Filter::Enlarge);
        const auto now = GetTickCount64();
        if (now >= deadline) break;
        if (!bitmap) continue;
        const auto result = read_result(engine, *bitmap.Get(), stop, static_cast<DWORD>(deadline - now));
        const auto previous = lines.size();
        if (!result || !append_lines(*result.Get(), crop, lines, stop) || lines.size() > 4096)
            lines.resize(previous);
    }
}

void recover_table_cells(OcrTable& table, Engine& engine, imaging::ISoftwareBitmapFactory& factory,
                         Pixels image, int engine_limit, std::stop_token stop) {
    const auto deadline = GetTickCount64() + 2000;
    for (const auto& gap : table.gaps) {
        const auto now = GetTickCount64();
        if (stop.stop_requested() || now >= deadline) break;
        const auto search = intersect(gap.search_bounds, image.bounds());
        if (search.empty()) continue;
        const auto crop = ocr_ink_bounds(image, search);
        if (crop.empty()) continue;
        const auto tiles = plan_ocr_tiles({crop.width(), crop.height()}, engine_limit);
        if (tiles.size() != 1) continue;
        auto tile = tiles.front();
        tile.sample = tile.sample.offset(crop.left, crop.top);
        tile.owned = tile.owned.offset(crop.left, crop.top);
        auto bitmap = tile_bitmap(factory, image, tile, stop);
        if (!bitmap) continue;
        const auto after_sampling = GetTickCount64();
        if (after_sampling >= deadline) break;
        const auto result = read_result(engine, *bitmap.Get(), stop, static_cast<DWORD>(deadline - after_sampling));
        std::vector<OcrLine> lines;
        if (!result || !append_lines(*result.Get(), tile, lines, stop) || lines.empty()) continue;
        auto& cell = table.rows[gap.row][gap.column];
        for (const auto& line : lines) {
            if (!cell.empty()) cell += L' ';
            cell += line.text;
        }
    }
    table.gaps.clear();
}
OcrResult recognize_region(Pixels image, Rect region, std::stop_token stop, std::wstring_view language_tag,
                           bool sensitive, bool table = true) {
    if (stop.stop_requested()) return {OcrStatus::Canceled};
    region = intersect(region, image.bounds());
    if (!image.data || region.empty()) return {OcrStatus::Complete};
    if (FAILED(RoInitialize(RO_INIT_MULTITHREADED))) return {OcrStatus::Failed};
    struct Apartment { ~Apartment() { RoUninitialize(); } } apartment;
    ComPtr<EngineStatics> statics;
    UINT32 engine_limit{};
    if (!activation(L"Windows.Media.Ocr.OcrEngine", engine_statics_iid, statics) ||
        FAILED(statics->get_MaxImageDimension(&engine_limit))) return {OcrStatus::Unavailable};
    auto engine = create_engine(*statics.Get(), language_tag);
    if (!engine) return {OcrStatus::Unavailable};
    const auto limit = static_cast<int>(std::min<UINT32>(engine_limit, INT_MAX));
    auto tiles = plan_ocr_tiles({region.width(), region.height()}, limit);
    if (tiles.empty()) return {OcrStatus::InputTooLarge};
    for (auto& tile : tiles) {
        tile.sample = tile.sample.offset(region.left, region.top);
        tile.owned = tile.owned.offset(region.left, region.top);
    }
    ComPtr<imaging::ISoftwareBitmapFactory> factory;
    if (!activation(L"Windows.Graphics.Imaging.SoftwareBitmap", __uuidof(imaging::ISoftwareBitmapFactory), factory))
        return {OcrStatus::Failed};
    OcrResult output{OcrStatus::Complete};
    for (const auto& tile : tiles) {
        bool found = false;
        for (int pass = 0; pass < (sensitive ? 2 : 1); ++pass) {
            if (stop.stop_requested()) return {OcrStatus::Canceled};
            const auto checkpoint = output.lines.size();
            const auto sample = pass == 1 ? redaction_detail_tile(tile, limit) : tile;
            const auto filter = !pass ? Filter::Original :
                (sample.raster.x > sample.sample.width() ? Filter::Enlarge : Filter::Sharpen);
            const auto bitmap = tile_bitmap(*factory.Get(), image, sample, stop, filter);
            const auto result = bitmap ? read_result(*engine.Get(), *bitmap.Get(), stop) : ComPtr<Result>{};
            if (result && append_lines(*result.Get(), sample, output.lines, stop)) found = true;
            else output.lines.resize(checkpoint);
        }
        if (!found) return {stop.stop_requested() ? OcrStatus::Canceled : OcrStatus::Failed};
        if (sensitive && output.lines.size() > 4096) return {OcrStatus::InputTooLarge};
    }
    if (sensitive) {
        recover_fields(output.lines, *engine.Get(), *factory.Get(), image, region, limit, stop);
    } else if (table) {
        output.table = extract_ocr_table(output.lines);
        if (output.table && !output.table->gaps.empty())
            recover_table_cells(*output.table, *engine.Get(), *factory.Get(), image, limit, stop);
    }
    if (stop.stop_requested()) return {OcrStatus::Canceled};
    return output;
}
} // namespace

Response ocr_worker_detail::recognize_in_process(Pixels image, Rect area, Operation operation, std::wstring_view language,
                                                  std::stop_token stop) {
    const bool sensitive = operation == Operation::Sensitive;
    auto result = recognize_region(image, area, stop, language, sensitive, operation == Operation::Text);
    if (!sensitive) return {std::move(result), {}};
    if (result.status != OcrStatus::Complete) return {{result.status}, {}};
    const auto selection = intersect(area, image.bounds());
    auto boxes = sensitive_text_boxes(result.lines, selection, stop, image);
    if (stop.stop_requested()) return {{OcrStatus::Canceled}, {}};
    return {{OcrStatus::Complete}, std::move(boxes)};
}

namespace {
Response recognize_offline(const Image& image, Rect area, Operation operation, std::stop_token stop,
                           std::wstring_view language) {
    if (auto result = recognize_isolated(image, area, operation, language, stop)) return std::move(*result);
    const Pixels pixels{image.width(), image.height(), image.empty() ? nullptr : image.pixels().data()};
    return recognize_in_process(pixels, area, operation, language, stop);
}
} // namespace

OcrResult recognize_text(const Image& image, std::stop_token stop, std::wstring_view language_tag) {
    return recognize_offline(image, image.bounds(), Operation::Text, stop, language_tag).text;
}

OcrResult recognize_image_words(const Image& image, std::stop_token stop, std::wstring_view language_tag) {
    return recognize_offline(image, image.bounds(), Operation::Words, stop, language_tag).text;
}

OcrResult recognize_formula(const Image& image, std::stop_token stop, std::wstring_view language_tag) {
    return recognize_image_words(image, stop, language_tag);
}

SensitiveScanResult scan_sensitive_text(const Image& image, Rect selection, std::stop_token stop,
                                        std::wstring_view language_tag) {
    auto result = recognize_offline(image, selection, Operation::Sensitive, stop, language_tag);
    return {result.text.status, std::move(result.masks)};
}

} // namespace wsnip::win
