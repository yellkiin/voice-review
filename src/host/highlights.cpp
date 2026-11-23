#include "highlights.hpp"
#include <objbase.h>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>

namespace voice {
namespace {
class PaintLayer {
    HWND window_{};
    std::vector<RECT> shown_;
    static LRESULT CALLBACK procedure(HWND window, UINT msg, WPARAM w, LPARAM l) {
        if (msg == WM_ERASEBKGND) {
            auto dc = reinterpret_cast<HDC>(w);
            RECT client{};
            GetClientRect(window, &client);
            SetDCBrushColor(dc, RGB(255, 185, 38));
            FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            return 1;
        }
        if (msg == WM_NCHITTEST)
            return HTTRANSPARENT;
        if (msg == WM_MOUSEACTIVATE)
            return MA_NOACTIVATE;
        return DefWindowProcW(window, msg, w, l);
    }

  public:
    ~PaintLayer() {
        if (window_)
            DestroyWindow(window_);
    }
    void draw(HWND host, const std::vector<RECT>& rects) {
        if (rects.empty() || !IsWindowVisible(host) || IsIconic(host)) {
            if (window_ && !shown_.empty())
                ShowWindow(window_, SW_HIDE);
            shown_.clear();
            return;
        }
        if (!window_) {
            WNDCLASSW cls{};
            cls.lpszClassName = L"VoiceReview.HostHighlight";
            cls.hInstance = GetModuleHandleW(nullptr);
            cls.lpfnWndProc = procedure;
            RegisterClassW(&cls);
            window_ = CreateWindowExW(
                WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                cls.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, cls.hInstance, nullptr);
            if (!window_)
                return;
            SetLayeredWindowAttributes(window_, 0, 72, LWA_ALPHA);
        }
        RECT hostBox{};
        GetWindowRect(host, &hostBox);
        std::vector<RECT> clipped;
        for (const auto& source : rects) {
            RECT clip{};
            if (IntersectRect(&clip, &source, &hostBox))
                clipped.push_back(clip);
        }
        if (clipped.empty()) {
            draw(nullptr, {});
            return;
        }
        if (shown_.size() == clipped.size() &&
            std::equal(shown_.begin(), shown_.end(), clipped.begin(),
                       [](const RECT& a, const RECT& b) { return EqualRect(&a, &b); }) &&
            GetWindow(window_, GW_HWNDNEXT) == host)
            return;
        RECT bounds = clipped.front();
        for (auto& r : clipped)
            UnionRect(&bounds, &bounds, &r);
        HRGN all = CreateRectRgn(0, 0, 0, 0);
        for (auto r : clipped) {
            OffsetRect(&r, -bounds.left, -bounds.top);
            HRGN part = CreateRectRgnIndirect(&r);
            CombineRgn(all, all, part, RGN_OR);
            DeleteObject(part);
        }
        if (!SetWindowRgn(window_, all, TRUE))
            DeleteObject(all);
        HWND before = GetWindow(host, GW_HWNDPREV);
        SetWindowPos(window_, before == window_ ? nullptr : before, bounds.left, bounds.top,
                     bounds.right - bounds.left, bounds.bottom - bounds.top,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW | (before == window_ ? SWP_NOZORDER : 0));
        InvalidateRect(window_, nullptr, TRUE);
        shown_ = std::move(clipped);
    }
};
class ViewEvents {
    static inline thread_local ViewEvents* active_{};
    PaintLayer& layer_;
    HWND host_{};
    std::vector<HWINEVENTHOOK> hooks_;
    static void CALLBACK notify(HWINEVENTHOOK, DWORD event, HWND w, LONG object, LONG, DWORD, DWORD) {
        auto* self = active_;
        if (!self || !w || GetAncestor(w, GA_ROOT) != self->host_)
            return;
        if (event == EVENT_OBJECT_LOCATIONCHANGE && w != self->host_ && object != OBJID_VSCROLL &&
            object != OBJID_HSCROLL)
            return;
        if (event == EVENT_OBJECT_VALUECHANGE && object != OBJID_VSCROLL && object != OBJID_HSCROLL)
            return;
        self->layer_.draw(nullptr, {});
        ++self->serial;
        self->settling = true;
    }

  public:
    unsigned serial{};
    bool settling{};
    explicit ViewEvents(PaintLayer& layer) : layer_(layer) {
        active_ = this;
    }
    ~ViewEvents() {
        attach(nullptr);
        active_ = nullptr;
    }
    void attach(HWND target) {
        if (target == host_)
            return;
        for (auto hook : hooks_)
            UnhookWinEvent(hook);
        hooks_.clear();
        host_ = target;
        if (!target)
            return;
        DWORD pid{};
        GetWindowThreadProcessId(target, &pid);
        constexpr DWORD contentScrolled = 0x8015;
        for (DWORD event :
             {DWORD(EVENT_SYSTEM_MOVESIZESTART), DWORD(EVENT_SYSTEM_MOVESIZEEND),
              DWORD(EVENT_SYSTEM_SCROLLINGSTART), DWORD(EVENT_SYSTEM_SCROLLINGEND),
              DWORD(EVENT_OBJECT_LOCATIONCHANGE), DWORD(EVENT_OBJECT_VALUECHANGE), contentScrolled}) {
            auto hook = SetWinEventHook(event, event, nullptr, notify, pid, 0,
                                        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
            if (hook)
                hooks_.push_back(hook);
        }
    }
};
struct Request {
    HWND target{};
    std::wstring path;
    std::vector<Selection> notes;
};
} // namespace
struct HostHighlights::Worker {
    std::mutex lock;
    Request latest;
    std::stop_source revision;
    bool stopping = false, changed = false;
    HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    std::atomic<DWORD> threadId{};
    std::thread thread;

    void run() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        CoEnableCallCancellation(nullptr);
        struct Cleanup {
            ~Cleanup() {
                CoDisableCallCancellation(nullptr);
                CoUninitialize();
            }
        } cleanup;
        threadId = GetCurrentThreadId();
        PaintLayer layer;
        ViewEvents viewEvents(layer);
        Request current;
        std::stop_token cancel;
        HWND codeWindow{};
        bool office = false, syncCode = false;
        DWORD delay = INFINITE;
        for (;;) {
            auto event = MsgWaitForMultipleObjects(1, &wake, FALSE, delay, QS_ALLINPUT);
            if (event == WAIT_OBJECT_0 + 1) {
                MSG msg;
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                if (viewEvents.settling) {
                    delay = 65;
                    viewEvents.settling = false;
                }
                continue;
            }
            bool update = false, stop = false;
            {
                std::lock_guard guard(lock);
                stop = stopping;
                if (changed) {
                    current = std::move(latest);
                    cancel = revision.get_token();
                    changed = false;
                    update = true;
                }
            }
            if (codeWindow && (stop || (update && codeWindow != current.target))) {
                try {
                    setCodeHighlights(codeWindow, {}, {});
                } catch (const std::exception&) {
                }
                codeWindow = nullptr;
            }
            if (stop)
                return;
            if (update) {
                office = std::any_of(current.notes.begin(), current.notes.end(),
                                     [](const Selection& n) { return n.token.starts_with(L"of2."); });
                syncCode = codeWindow ||
                           std::any_of(current.notes.begin(), current.notes.end(),
                                       [](const Selection& n) { return n.token.starts_with(L"vsc."); });
                viewEvents.attach(office ? current.target : nullptr);
            }
            delay = INFINITE;
            if (syncCode && IsWindow(current.target)) {
                try {
                    setCodeHighlights(current.target, current.path, current.notes);
                    codeWindow = current.notes.empty() ? nullptr : current.target;
                    syncCode = false;
                } catch (const std::exception&) {
                    delay = 3000;
                }
            }
            std::vector<RECT> boxes;
            if (office && IsWindow(current.target)) {
                delay = 350;
                auto active = GetForegroundWindow();
                DWORD activeProcess = 0;
                GetWindowThreadProcessId(active, &activeProcess);
                auto generation = viewEvents.serial;
                if ((active == current.target || GetAncestor(active, GA_ROOTOWNER) == current.target ||
                     activeProcess == GetCurrentProcessId()) &&
                    !IsHungAppWindow(current.target)) {
                    try {
                        boxes =
                            officeHighlightRects(current.target, current.path, current.notes, cancel);
                    } catch (const std::exception&) {
                    }
                }
                if (generation != viewEvents.serial) {
                    boxes.clear();
                    delay = 65;
                }
            }
            {
                std::lock_guard guard(lock);
                if (changed || stopping)
                    continue;
            }
            layer.draw(current.target, boxes);
        }
    }
    Worker() : thread([this] { run(); }) {}
    ~Worker() {
        {
            std::lock_guard guard(lock);
            stopping = true;
            revision.request_stop();
        }
        SetEvent(wake);
        if (threadId.load())
            CoCancelCall(threadId.load(), 0);
        thread.join();
        CloseHandle(wake);
    }
};
HostHighlights::HostHighlights() = default;
HostHighlights::~HostHighlights() = default;
void HostHighlights::set(HWND target, std::wstring path, std::vector<Selection> notes) {
    std::erase_if(notes, [](const Selection& n) {
        return !n.token.starts_with(L"vsc.") && !n.token.starts_with(L"of2.");
    });
    if (!worker_) {
        if (notes.empty())
            return;
        worker_ = std::make_unique<Worker>();
    }
    {
        std::lock_guard guard(worker_->lock);
        worker_->revision.request_stop();
        worker_->revision = std::stop_source{};
        worker_->latest = {target, std::move(path), std::move(notes)};
        worker_->changed = true;
    }
    SetEvent(worker_->wake);
}
} // namespace voice
