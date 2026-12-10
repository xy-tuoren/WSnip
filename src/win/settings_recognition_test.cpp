#include "win/settings.hpp"
#include "win/annotation_view.hpp"
#include "win/ocr_engine_options.hpp"
#include "win/settings_control_ids.hpp"
#include "win/settings_tools.hpp"

#include <chrono>
#include <utility>

namespace wsnip::win {
namespace {
const wchar_t* sample_note(const Preferences& prefs) {
    return prefs.label(L"识别测试使用内置样图。", L"Recognition tests use a built-in image.");
}

std::wstring describe_test(bool chinese, OcrMode mode, std::wstring_view message) {
    const auto prefix = mode == OcrMode::Formula ? (chinese ? L"公式测试 · " : L"Formula test · ")
                                                : (chinese ? L"识字测试 · " : L"OCR test · ");
    return std::wstring(prefix).append(message);
}

Image draw_test_sample(const Graphics& graphics, OcrMode mode, bool offline) {
    Mark text;
    text.tool = Tool::Text;
    text.color = 0xff171b24u;
    Point canvas_size{320, 88};
    text.text = L"WSnip OCR 123";
    text.from = text.to = {24, 18};
    text.size = 34;
    if (mode == OcrMode::Formula) {
        if (offline) {
            // Windows OCR can skip variable names and carets. Use the same basic equation as its core regression.
            canvas_size = {450, 115};
            text.text = L"12 + 34 = 46";
            text.from = text.to = {24, 24};
            text.size = 48;
            text.color = 0xff141414u;
        } else text.text = L"x^2 + y^2 = 1";
    }
    const Image paper(canvas_size.x, canvas_size.y, 0xffffffffu);
    Document document;
    document.push(std::move(text));
    return render_export(graphics, paper, paper.bounds(), document);
}

std::wstring test_recognition(const Image& sample, OcrMode mode, OcrLanguage language, bool chinese,
                              const std::optional<RemoteOcrEngine>& remote, std::stop_token stop) {
    const auto label = [chinese](const wchar_t* zh, const wchar_t* en) { return chinese ? zh : en; };
    const auto started = std::chrono::steady_clock::now();
    std::wstring recognized;
    if (remote) {
        auto result = recognize_with_remote_engine(*remote, sample, mode, stop);
        switch (result.request.status) {
        case ServiceStatus::Complete: recognized = std::move(result.text); break;
        case ServiceStatus::HttpError:
            return label(L"请求失败（HTTP ", L"Request failed (HTTP ") + std::to_wstring(result.request.http_status) +
                   label(L"）。", L").");
        case ServiceStatus::InvalidProfile: case ServiceStatus::Disabled:
            return label(L"请核对引擎设置和凭据。", L"Check the engine settings and credentials.");
        case ServiceStatus::InvalidResponse:
            return label(L"服务未返回有效的识别结果。", L"The service returned no valid recognition result.");
        case ServiceStatus::Canceled: return {};
        default: return label(L"识别请求失败，可重试。", L"Recognition request failed. Try again.");
        }
    } else {
        const auto tag = language == OcrLanguage::Chinese ? L"zh-Hans" : language == OcrLanguage::English ? L"en-US" : L"";
        const auto result = mode == OcrMode::Formula ? recognize_formula(sample, stop, tag) : recognize_text(sample, stop, tag);
        switch (result.status) {
        case OcrStatus::Complete:
            recognized = join_ocr_lines(result.lines);
            if (mode == OcrMode::Formula) recognized = formula_latex(recognized);
            break;
        case OcrStatus::Unavailable:
            return label(L"请在 Windows 安装所选语言的 OCR 语言包。", L"Install the selected Windows OCR language pack.");
        case OcrStatus::Canceled: return {};
        default: return label(L"离线识别失败，可重试。", L"Offline recognition failed. Try again.");
        }
    }
    const auto excerpt = service_test_excerpt(std::move(recognized), 28);
    if (excerpt.empty()) return label(L"未识别到样图内容。", L"No text was recognized in the sample.");
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    const auto success = remote ? label(L"连通正常", L"Connected") : label(L"离线就绪", L"Offline ready");
    return std::wstring(success) + L" (" + std::to_wstring(elapsed) + L" ms) · " + excerpt;
}
} // namespace

void Settings::build_recognition_test_status() {
    const auto text = recognition_test_status_.empty() ? sample_note(prefs_) : recognition_test_status_.c_str();
    child(L"STATIC", text, {22, 497, 630, 526}, SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS, RecognitionTestStatus);
    refresh_recognition_test_controls();
}

void Settings::refresh_recognition_test_controls() {
    for (const auto id : {TestOcr, TestFormula}) {
        const auto control = GetDlgItem(hwnd_, id);
        if (!control) continue;
        const auto mode = id == TestFormula ? OcrMode::Formula : OcrMode::Text;
        const bool running = pending_recognition_test_ && pending_recognition_test_->mode == mode;
        const auto title = running ? prefs_.label(L"取消测试", L"Cancel test") :
            mode == OcrMode::Formula ? prefs_.label(L"测试公式", L"Test formula") : prefs_.label(L"测试识字", L"Test OCR");
        SetWindowTextW(control, title);
        EnableWindow(control, running || !pending_recognition_test_);
    }
}

void Settings::set_recognition_test_status(std::wstring message) {
    recognition_test_status_ = std::move(message);
    if (const auto control = GetDlgItem(hwnd_, RecognitionTestStatus)) {
        SetWindowTextW(control, recognition_test_status_.empty() ? sample_note(prefs_) : recognition_test_status_.c_str());
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, control, OBJID_CLIENT, CHILDID_SELF);
    }
}

void Settings::start_recognition_test(OcrMode mode) {
    if (closing_ || selected_tab_ != 2) return;
    if (pending_recognition_test_) {
        if (pending_recognition_test_->mode == mode) cancel_recognition_test(true);
        return;
    }
    const auto chinese = prefs_.chinese();
    try {
        std::optional<RemoteOcrEngine> remote;
        const auto& preferred = mode == OcrMode::Formula ? prefs_.default_formula_engine : prefs_.default_ocr_engine;
        if (!preferred.empty()) {
            auto options = ocr_engine_options(prefs_, mode);
            const auto selected = std::ranges::find(options, preferred, &OcrEngineOption::key);
            if (selected == options.end()) {
                set_recognition_test_status(describe_test(chinese, mode,
                    prefs_.label(L"引擎不可用，请核对设置。", L"Engine unavailable. Check its settings.")));
                return;
            }
            remote = std::move(selected->engine);
        }
        auto sample = draw_test_sample(graphics_, mode, !remote);
        if (sample.empty()) {
            set_recognition_test_status(describe_test(chinese, mode,
                prefs_.label(L"无法生成样图。", L"Couldn't render the sample image.")));
            return;
        }
        auto job = std::make_unique<PendingRecognitionTest>();
        job->mode = mode;
        const auto generation = ++recognition_test_generation_;
        job->worker = std::jthread([window = hwnd_, state = job.get(), generation, mode, language = prefs_.ocr_language,
                                   chinese, sample = std::move(sample), remote = std::move(remote)](std::stop_token stop) {
            try { state->outcome = test_recognition(sample, mode, language, chinese, remote, stop); }
            catch (...) {}
            if (!stop.stop_requested()) PostMessageW(window, recognition_test_finished, generation, 0);
        });
        pending_recognition_test_ = std::move(job);
        refresh_recognition_test_controls();
        set_recognition_test_status(describe_test(chinese, mode, prefs_.label(L"正在识别样图…", L"Recognizing the sample…")));
    } catch (...) {
        cancel_recognition_test();
        set_recognition_test_status(describe_test(chinese, mode, prefs_.label(L"无法开始测试。", L"Couldn't start the test.")));
    }
}

void Settings::finish_recognition_test(WPARAM generation) {
    if (!pending_recognition_test_ || generation != recognition_test_generation_ || closing_ || selected_tab_ != 2) return;
    auto job = std::move(pending_recognition_test_);
    job->worker.join();
    refresh_recognition_test_controls();
    const std::wstring_view outcome = job->outcome.empty() ? prefs_.label(L"测试失败，可重试。", L"Test failed. Try again.")
                                                           : std::wstring_view(job->outcome);
    set_recognition_test_status(describe_test(prefs_.chinese(), job->mode, outcome));
}

void Settings::cancel_recognition_test(bool announce) {
    if (!pending_recognition_test_ && recognition_test_status_.empty()) return;
    const auto mode = pending_recognition_test_ ? pending_recognition_test_->mode : OcrMode::Text;
    pending_recognition_test_.reset();
    refresh_recognition_test_controls();
    set_recognition_test_status(announce ? describe_test(prefs_.chinese(), mode, prefs_.label(L"已取消。", L"Canceled."))
                                         : std::wstring{});
}

} // namespace wsnip::win
