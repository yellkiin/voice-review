#include "follower.hpp"
#include <dwmapi.h>
#include <algorithm>
#include <atomic>
namespace {
HWND receiver = nullptr;
std::atomic<HWND> tracked{nullptr};
std::atomic_bool locationPending{false};
RECT frameOf(HWND window) {
    RECT frame{};
    if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))))
        GetWindowRect(window, &frame);
    return frame;
}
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
                        DWORD(EVENT_OBJECT_LOCATIONCHANGE), DWORD(EVENT_SYSTEM_MINIMIZEEND),
                        DWORD(EVENT_OBJECT_TEXTSELECTIONCHANGED)}) {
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
    if (target_ != w)
        offset_.reset();
    tracked = w;
    target_ = w;
    align();
}
void Follower::keepAbove() {
    if (!suspended_ && IsWindowVisible(panel_))
        SetWindowPos(panel_, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER);
}
void Follower::rememberPosition() {
    if (!target_ || !IsWindow(target_) || IsIconic(target_))
        return;
    RECT panel{};
    GetWindowRect(panel_, &panel);
    const auto host = frameOf(target_);
    offset_ = QPoint(panel.left - host.left, panel.top - host.top);
}
void Follower::resetPosition() {
    offset_.reset();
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
    if (w == target_ && !IsIconic(target_))
        align();
}
void Follower::align(bool expand) {
    if (expand)
        layout_ = Layout::Sidebar;
    RECT panel{};
    GetWindowRect(panel_, &panel);
    const bool attached = target_ && IsWindow(target_) && !IsIconic(target_);
    const auto host = attached ? frameOf(target_) : panel;
    MONITORINFO screen{sizeof(screen)};
    auto anchor = attached ? target_ : panel_;
    GetMonitorInfoW(MonitorFromWindow(anchor, MONITOR_DEFAULTTONEAREST), &screen);
    const auto dpi = GetDpiForWindow(anchor);
    auto scale = [dpi](int v) { return MulDiv(v, dpi ? dpi : 96, 96); };
    const int gap = scale(6), width = scale(366);
    auto bounds = screen.rcWork;
    bool right = host.right + gap + width <= bounds.right, left = host.left - gap - width >= bounds.left;
    bool compact =
        layout_ == Layout::Toolbar || (layout_ == Layout::Automatic && attached && !right && !left);
    int actualWidth = compact ? scale(286) : width;
    int x = !attached
                ? panel.left
                : (compact ? host.right - actualWidth - gap
                           : (right ? host.right + gap
                                    : (left ? host.left - gap - width : host.right - actualWidth)));
    int y = host.top + (compact && attached ? gap : 0);
    if (offset_ && attached) {
        x = host.left + offset_->x();
        y = host.top + offset_->y();
        POINT point{x + actualWidth / 2, y + scale(32)};
        GetMonitorInfoW(MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST), &screen);
        bounds = screen.rcWork;
    }
    int height = compact ? scale(72)
                         : (attached ? std::clamp<int>(host.bottom - host.top, scale(380), scale(760))
                                     : scale(688));
    height = std::min<int>(height, bounds.bottom - bounds.top);
    x = std::clamp(x, int(bounds.left), std::max(int(bounds.left), int(bounds.right) - actualWidth));
    y = std::clamp(y, int(bounds.top), int(bounds.bottom) - height);
    if (compact_)
        compact_(compact);
    if (panel.left != x || panel.top != y || panel.right - panel.left != actualWidth ||
        panel.bottom - panel.top != height)
        SetWindowPos(panel_, nullptr, x, y, actualWidth, height, SWP_NOACTIVATE | SWP_NOZORDER);
}
