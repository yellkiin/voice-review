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
    overlayExpanded_ = false;
    align();
}
void Follower::fold() {
    overlayExpanded_ = false;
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
    if (!target_ || !IsWindow(target_) || IsIconic(target_))
        return;
    RECT host{}, panel{};
    if (FAILED(DwmGetWindowAttribute(target_, DWMWA_EXTENDED_FRAME_BOUNDS, &host, sizeof(host))))
        GetWindowRect(target_, &host);
    MONITORINFO screen{sizeof(screen)};
    GetMonitorInfoW(MonitorFromWindow(target_, MONITOR_DEFAULTTONEAREST), &screen);
    GetWindowRect(panel_, &panel);
    const auto dpi = GetDpiForWindow(target_);
    auto scale = [dpi](int v) { return MulDiv(v, dpi ? dpi : 96, 96); };
    const int gap = scale(6), width = scale(336);
    const auto bounds = screen.rcWork;
    bool right = host.right + gap + width <= bounds.right, left = host.left - gap - width >= bounds.left;
    if (expand)
        overlayExpanded_ = true;
    if (right || left)
        overlayExpanded_ = false;
    bool compact = !right && !left && !overlayExpanded_;
    int actualWidth = compact ? scale(40) : width;
    int x = right ? host.right + gap
                  : (left ? host.left - gap - width : std::min(host.right, bounds.right) - actualWidth);
    int y =
        std::clamp<int>(host.top, bounds.top, std::max<LONG>(bounds.top, bounds.bottom - scale(120)));
    int height = compact ? scale(120)
                         : std::min<int>({scale(680), int(bounds.bottom - y),
                                          std::max<int>(scale(380), host.bottom - host.top)});
    if (compact_)
        compact_(compact);
    if (panel.left != x || panel.top != y || panel.right - panel.left != actualWidth ||
        panel.bottom - panel.top != height)
        SetWindowPos(panel_, nullptr, x, y, actualWidth, height, SWP_NOACTIVATE | SWP_NOZORDER);
}
