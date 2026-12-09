#include "win/control_probe.hpp"
#include "win/screen.hpp"
#include "win/selection_view.hpp"

#include <atomic>
#include <chrono>
#include <stop_token>
#include <uiautomationclient.h>

namespace wsnip::win {
namespace {

constexpr GUID automation_class{0xe22ad333, 0xb25f, 0x460c, {0x83, 0xd0, 0x05, 0x81, 0x10, 0x73, 0x95, 0xc9}};
std::atomic_flag reading_controls;
std::atomic<WPARAM> next_serial{};

bool can_select(CONTROLTYPEID type) {
    switch (type) {
    case UIA_ButtonControlTypeId:
    case UIA_CheckBoxControlTypeId:
    case UIA_ComboBoxControlTypeId:
    case UIA_DataItemControlTypeId:
    case UIA_EditControlTypeId:
    case UIA_HyperlinkControlTypeId:
    case UIA_ImageControlTypeId:
    case UIA_ListItemControlTypeId:
    case UIA_MenuItemControlTypeId:
    case UIA_RadioButtonControlTypeId:
    case UIA_SliderControlTypeId:
    case UIA_SpinnerControlTypeId:
    case UIA_SplitButtonControlTypeId:
    case UIA_TabItemControlTypeId:
    case UIA_TreeItemControlTypeId: return true;
    default: return false;
    }
}

bool can_contain_controls(CONTROLTYPEID type) {
    switch (type) {
    case UIA_CustomControlTypeId:
    case UIA_DataGridControlTypeId:
    case UIA_DocumentControlTypeId:
    case UIA_GroupControlTypeId:
    case UIA_HeaderControlTypeId:
    case UIA_ListControlTypeId:
    case UIA_MenuBarControlTypeId:
    case UIA_MenuControlTypeId:
    case UIA_PaneControlTypeId:
    case UIA_TabControlTypeId:
    case UIA_TabItemControlTypeId:
    case UIA_TableControlTypeId:
    case UIA_ToolBarControlTypeId:
    case UIA_TreeControlTypeId:
    case UIA_TreeItemControlTypeId:
    case UIA_WindowControlTypeId: return true;
    default: return false;
    }
}

RECT raw_window_rect(HWND window) {
    RECT bounds{};
    GetWindowRect(window, &bounds);
    return bounds;
}

Rect semantic_control_at(const ControlProbeRequest& request, std::stop_token stop) {
    if (stop.stop_requested() || !request.scope.contains(request.point) || !IsWindowVisible(request.source) ||
        FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return {};
    struct Apartment { ~Apartment() { CoUninitialize(); } } apartment;
    struct DpiContext {
        DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        ~DpiContext() { if (previous) SetThreadDpiAwarenessContext(previous); }
    } dpi_context;
    const auto before = rect(raw_window_rect(request.source));
    if (intersect(before, request.scope) != request.scope) return {};

    ComPtr<IUIAutomation2> automation;
    if (FAILED(CoCreateInstance(automation_class, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&automation)))) return {};
    automation->put_ConnectionTimeout(160);
    automation->put_TransactionTimeout(210);
    ComPtr<IUIAutomationCacheRequest> cache;
    ComPtr<IUIAutomationCondition> controls;
    ComPtr<IUIAutomationElement> parent;
    if (FAILED(automation->CreateCacheRequest(&cache)) || FAILED(automation->get_ControlViewCondition(&controls)) ||
        FAILED(cache->put_TreeScope(TreeScope_Element)) ||
        FAILED(cache->AddProperty(UIA_BoundingRectanglePropertyId)) || FAILED(cache->AddProperty(UIA_IsOffscreenPropertyId)) ||
        FAILED(cache->AddProperty(UIA_ControlTypePropertyId)) ||
        FAILED(automation->ElementFromHandle(request.source, &parent)) || !parent) return {};

    Rect selected;
    Rect container = request.scope;
    const int dpi = monitor_dpi(request.point);
    // Startup and the first provider call can be slow in a cold session. Bound
    // further traversal without discarding the cached properties that arrived.
    using namespace std::chrono_literals;
    const auto deadline = std::chrono::steady_clock::now() + 160ms;
    const auto qualifies = [&](Rect bounds) {
        return bounds.width() >= dip(18, dpi) && bounds.height() >= dip(14, dpi) &&
               (request.scope.width() - bounds.width() >= dip(6, dpi) ||
                request.scope.height() - bounds.height() >= dip(6, dpi));
    };
    for (int level = 0; level < 9 && !stop.stop_requested(); ++level) {
        if (level && std::chrono::steady_clock::now() >= deadline) break;
        ComPtr<IUIAutomationElementArray> children;
        int count{};
        if (FAILED(parent->FindAllBuildCache(TreeScope_Children, controls.Get(), cache.Get(), &children)) || !children ||
            FAILED(children->get_Length(&count)) || count <= 0) break;

        ComPtr<IUIAutomationElement> next;
        Rect next_bounds;
        CONTROLTYPEID next_type{};
        int64_t smallest = INT64_MAX;
        for (int i = 0; i < std::min(count, 192) && !stop.stop_requested(); ++i) {
            ComPtr<IUIAutomationElement> child;
            BOOL offscreen = TRUE;
            CONTROLTYPEID type{};
            RECT raw{};
            if (FAILED(children->GetElement(i, &child)) || !child ||
                FAILED(child->get_CachedIsOffscreen(&offscreen)) || offscreen ||
                FAILED(child->get_CachedControlType(&type)) || (!can_select(type) && !can_contain_controls(type)) ||
                FAILED(child->get_CachedBoundingRectangle(&raw))) continue;
            const auto bounds = intersect(container, rect(raw));
            if (!bounds.contains(request.point)) continue;
            const int64_t area = static_cast<int64_t>(bounds.width()) * bounds.height();
            if (area > smallest || (area == smallest && (!can_select(type) || can_select(next_type)))) continue;
            smallest = area;
            next = std::move(child);
            next_bounds = bounds;
            next_type = type;
        }
        if (!next) break;
        if (can_select(next_type) && qualifies(next_bounds)) selected = next_bounds;
        if (!can_contain_controls(next_type)) break;
        parent = std::move(next);
        container = next_bounds;
    }
    if (stop.stop_requested() || rect(raw_window_rect(request.source)) != before) return {};
    return selected;
}

} // namespace

struct ControlProbe::Work {
    ControlProbeRequest request;
    HWND recipient{};
    UINT message{};
    WPARAM serial{};
    std::stop_source stop;
    std::atomic<bool> complete{};
    Rect bounds;

    static void CALLBACK read(PTP_CALLBACK_INSTANCE, void* context) noexcept {
        const std::unique_ptr<std::shared_ptr<Work>> owner(static_cast<std::shared_ptr<Work>*>(context));
        const auto& work = *owner;
        try { work->bounds = semantic_control_at(work->request, work->stop.get_token()); }
        catch (...) {}
        work->complete.store(true, std::memory_order_release);
        reading_controls.clear(std::memory_order_release);
        if (!work->stop.stop_requested()) PostMessageW(work->recipient, work->message, work->serial, 0);
    }
};

bool ControlProbe::start(ControlProbeRequest request, HWND recipient, UINT message) {
    if (busy() || reading_controls.test_and_set()) return false;
    try {
        work_ = std::make_shared<Work>();
        work_->request = request;
        work_->recipient = recipient;
        work_->message = message;
        work_->serial = ++next_serial;
        // The worker owns geometry only. Closing the overlay never joins a
        // thread blocked inside another application's accessibility provider.
        auto* context = new std::shared_ptr<Work>(work_);
        if (TrySubmitThreadpoolCallback(Work::read, context, nullptr)) return true;
        delete context;
    } catch (...) {}
    work_.reset();
    reading_controls.clear(std::memory_order_release);
    return false;
}

std::optional<ControlProbe::Reply> ControlProbe::take(WPARAM serial) {
    if (!work_ || work_->serial != serial || !work_->complete.load(std::memory_order_acquire)) return {};
    const Reply result{work_->request, work_->bounds};
    work_.reset();
    return result;
}

void ControlProbe::cancel() {
    if (!work_) return;
    work_->stop.request_stop();
    work_.reset();
}

} // namespace wsnip::win
