#include "follower.hpp"
#include <dwmapi.h>
#include <algorithm>
#include <atomic>
namespace {
HWND receiver = nullptr;
std::atomic<HWND> tracked{nullptr};
std::atomic_bool locationPending{false};
void CALLBACK onEvent(HWINEVENTHOOK, DWORD event, HWND w, LONG object, LONG child, DWORD, DWORD) {
    if (!w || !receiver)
        return;
    if (event == EVENT_OBJECT_LOCATIONCHANGE &&
        (object != OBJID_WINDOW || child != CHILDID_SELF || w != tracked.load()))
        return;
    if (event == EVENT_OBJECT_LOCATIONCHANGE && locationPending.exchange(true))
        return;
    PostMessageW(receiver, Follower::eventMessage, event, reinterpret_cast<LPARAM>(w));
}
} // namespace
Follower::Follower(HWND panel, std::function<void(HWND)> fg, std::function<void()> selection)
    : panel_(panel), foreground_(std::move(fg)), selection_(std::move(selection)) {
    receiver = panel;
    for (DWORD event : {DWORD(EVENT_SYSTEM_FOREGROUND), DWORD(EVENT_SYSTEM_MOVESIZEEND),
                        DWORD(EVENT_OBJECT_LOCATIONCHANGE), DWORD(EVENT_SYSTEM_MINIMIZESTART),
                        DWORD(EVENT_SYSTEM_MINIMIZEEND), DWORD(EVENT_OBJECT_TEXTSELECTIONCHANGED)}) {
        auto hook = SetWinEventHook(event, event, nullptr, onEvent, 0, 0,
                                    WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        if (hook)
            hooks_.push_back(hook);
    }
}
Follower::~Follower() {
    receiver = nullptr;
    for (auto h : hooks_)
        UnhookWinEvent(h);
}
void Follower::attach(HWND w) {
    tracked = w;
    target_ = w;
    align();
}
void Follower::fold() {
    layout_ = Layout::Toolbar;
    align();
}
void Follower::dispatch(UINT event, HWND w) {
    if (event == EVENT_OBJECT_LOCATIONCHANGE)
        locationPending = false;
    if (suspended_)
        return;
    if (event == EVENT_SYSTEM_FOREGROUND) {
        foreground_(w);
        return;
    }
    if (!target_)
        return;
    if (event == EVENT_OBJECT_TEXTSELECTIONCHANGED) {
        if (GetAncestor(w, GA_ROOT) == target_)
            selection_();
        return;
    }
    if (event == EVENT_SYSTEM_MINIMIZESTART && w == target_) {
        ShowWindow(panel_, SW_HIDE);
        return;
    }
    if (w == target_ || event == EVENT_OBJECT_LOCATIONCHANGE)
        align();
}
void Follower::align(bool expand) {
    if (target_ && (!IsWindow(target_) || IsIconic(target_)))
        return;
    if (expand)
        layout_ = Layout::Sidebar;
    RECT panel{};
    GetWindowRect(panel_, &panel);
    RECT host = panel;
    if (target_ &&
        FAILED(DwmGetWindowAttribute(target_, DWMWA_EXTENDED_FRAME_BOUNDS, &host, sizeof(host))))
        GetWindowRect(target_, &host);
    MONITORINFO screen{sizeof(screen)};
    auto anchor = target_ ? target_ : panel_;
    GetMonitorInfoW(MonitorFromWindow(anchor, MONITOR_DEFAULTTONEAREST), &screen);
    const auto dpi = GetDpiForWindow(anchor);
    auto scale = [dpi](int v) { return MulDiv(v, dpi ? dpi : 96, 96); };
    const int gap = scale(6), width = scale(336);
    const auto bounds = screen.rcWork;
    bool right = host.right + gap + width <= bounds.right, left = host.left - gap - width >= bounds.left;
    bool compact =
        layout_ == Layout::Toolbar || (layout_ == Layout::Automatic && target_ && !right && !left);
    int actualWidth = compact ? scale(274) : width;
    int x = !target_ ? panel.left
                     : (compact ? host.right - actualWidth - gap
                                : (right ? host.right + gap
                                         : (left ? host.left - gap - width : host.right - actualWidth)));
    x = std::clamp(x, int(bounds.left), std::max(int(bounds.left), int(bounds.right) - actualWidth));
    int y =
        std::clamp<int>(host.top, bounds.top, std::max<LONG>(bounds.top, bounds.bottom - scale(120)));
    if (compact && target_)
        y = std::min<int>(y + gap, bounds.bottom - scale(72));
    int height =
        compact
            ? scale(72)
            : std::min<int>({scale(680), int(bounds.bottom - y),
                             target_ ? std::max<int>(scale(380), host.bottom - host.top) : scale(640)});
    if (compact_)
        compact_(compact);
    if (panel.left != x || panel.top != y || panel.right - panel.left != actualWidth ||
        panel.bottom - panel.top != height)
        SetWindowPos(panel_, nullptr, x, y, actualWidth, height, SWP_NOACTIVATE | SWP_NOZORDER);
}
