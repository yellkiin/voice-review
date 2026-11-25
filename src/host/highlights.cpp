#include "highlights.hpp"
#include "word_scroll.hpp"
#include <objbase.h>
#include <algorithm>
#include <atomic>
#include <chrono>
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
    HWND window() const {
        return window_;
    }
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
        // Scrolling usually translates the entire clipped region. Windows can move the
        // existing layered surface without rebuilding its region or repainting its pixels.
        bool sameShape = shown_.size() == clipped.size();
        if (sameShape) {
            const auto dx = clipped.front().left - shown_.front().left;
            const auto dy = clipped.front().top - shown_.front().top;
            sameShape =
                std::equal(shown_.begin(), shown_.end(), clipped.begin(), [&](RECT old, const RECT& r) {
                    OffsetRect(&old, dx, dy);
                    return EqualRect(&old, &r);
                });
        }
        if (!sameShape) {
            HRGN all = CreateRectRgn(0, 0, 0, 0);
            for (auto r : clipped) {
                OffsetRect(&r, -bounds.left, -bounds.top);
                HRGN part = CreateRectRgnIndirect(&r);
                CombineRgn(all, all, part, RGN_OR);
                DeleteObject(part);
            }
            if (!SetWindowRgn(window_, all, FALSE))
                DeleteObject(all);
        }
        HWND before = GetWindow(host, GW_HWNDPREV);
        SetWindowPos(window_, before == window_ ? nullptr : before, bounds.left, bounds.top,
                     bounds.right - bounds.left, bounds.bottom - bounds.top,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW | (before == window_ ? SWP_NOZORDER : 0));
        if (!sameShape)
            RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
        shown_ = std::move(clipped);
    }
};
// Word reports the target a wheel scroll will reach before its own compositor
// finishes animating the text. For this short interval, measure the translation
// of the visible document pane between the old and new verified native rectangles.
class WordMotion {
    using Row = word_scroll::Row;
    static constexpr int width = 96, referenceRows = 64, maxTravel = 320;
    HWND pane_{};
    RECT sample_{};
    std::vector<WordLine> resting_;
    word_scroll::RestingLines previous_;
    bool tracking_{};
    std::vector<Row> reference_;
    std::array<std::array<unsigned char, 4>, referenceRows> basis_{};
    bool calibrated_{}, tried_{}, blank_{};
    HDC memory_{};
    HBITMAP dib_{};
    HGDIOBJ old_{};
    DWORD* pixels_{};
    int lastShift_{};
    std::chrono::steady_clock::time_point alignedSince_{};

    static HWND paneAt(HWND host, POINT point) {
        if (GetForegroundWindow() != host)
            return nullptr;
        HWND w = WindowFromPoint(point);
        if (GetAncestor(w, GA_ROOT) != host)
            return nullptr;
        wchar_t name[32]{};
        for (; w && w != host; w = GetParent(w)) {
            GetClassNameW(w, name, 32);
            if (wcscmp(name, L"_WwG") == 0)
                return w;
        }
        return nullptr;
    }
    bool exposed(HWND host, HWND overlay, const RECT& box) const {
        if (!pane_ || !IsWindow(pane_) || GetForegroundWindow() != host)
            return false;
        RECT view{}, intersection{};
        GetClientRect(pane_, &view);
        MapWindowPoints(pane_, nullptr, reinterpret_cast<POINT*>(&view), 2);
        if (!IntersectRect(&intersection, &box, &view) || !EqualRect(&intersection, &box))
            return false;
        for (POINT p : {POINT{box.left, box.top}, POINT{box.right - 1, box.top},
                        POINT{box.left, box.bottom - 1}, POINT{box.right - 1, box.bottom - 1}})
            if (paneAt(host, p) != pane_)
                return false;
        for (HWND w = GetWindow(host, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) {
            if (w == overlay || !IsWindowVisible(w) || IsIconic(w))
                continue;
            RECT other{};
            if (GetWindowRect(w, &other) && IntersectRect(&intersection, &box, &other))
                return false;
        }
        return true;
    }
    bool sample(HWND host, HWND overlay, int low, int high, std::vector<Row>& rows) {
        RECT box{sample_.left, sample_.top + low, sample_.right, sample_.bottom + high};
        if (!exposed(host, overlay, box))
            return false;
        // A GPU-composited Word view has no meaningful GDI backing pixels in
        // its client DC. Read only the checked, unobscured visible pane strip.
        HDC dc = GetDC(nullptr);
        if (!dc)
            return false;
        if (!memory_) {
            memory_ = CreateCompatibleDC(dc);
            BITMAPINFO info{};
            info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            info.bmiHeader.biWidth = width;
            info.bmiHeader.biHeight = -(referenceRows + maxTravel + 16);
            info.bmiHeader.biPlanes = 1;
            info.bmiHeader.biBitCount = 32;
            info.bmiHeader.biCompression = BI_RGB;
            dib_ = CreateDIBSection(dc, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels_),
                                    nullptr, 0);
            if (memory_ && dib_)
                old_ = SelectObject(memory_, dib_);
        }
        const int height = box.bottom - box.top;
        bool copied = memory_ && dib_ && height <= referenceRows + maxTravel + 16 &&
                      BitBlt(memory_, 0, 0, width, height, dc, box.left, box.top, SRCCOPY);
        ReleaseDC(nullptr, dc);
        if (!copied)
            return false;
        GdiFlush();
        if (!exposed(host, overlay, box)) {
            std::fill_n(pixels_, size_t(width) * height, 0);
            return false;
        }
        rows.assign(height, Row{});
        for (int y = 0; y < height; ++y) {
            int previous = 0;
            for (int x = 0; x < width; ++x) {
                auto colour = pixels_[y * width + x];
                int luminance =
                    int(((colour >> 16) & 255) * 3 + ((colour >> 8) & 255) * 6 + (colour & 255)) / 10;
                if (x)
                    rows[y][4 * x / width] += float(std::abs(luminance - previous));
                previous = luminance;
            }
        }
        std::fill_n(pixels_, size_t(width) * height, 0);
        return true;
    }

    void releaseRaster() {
        if (old_)
            SelectObject(memory_, old_);
        if (dib_)
            DeleteObject(dib_);
        if (memory_)
            DeleteDC(memory_);
        old_ = nullptr;
        dib_ = nullptr;
        memory_ = nullptr;
        pixels_ = nullptr;
    }
    void stopMotion() {
        reference_.clear();
        previous_.clear();
        lastShift_ = 0;
        alignedSince_ = {};
        tracking_ = false;
        releaseRaster();
    }

  public:
    ~WordMotion() {
        clear();
    }
    bool scrolling() const {
        return tracking_;
    }
    void clear() {
        stopMotion();
        resting_.clear();
        pane_ = nullptr;
        basis_ = {};
        calibrated_ = false;
        tried_ = false;
        blank_ = false;
    }
    void rest(HWND host, HWND overlay, const std::vector<WordLine>& lines) {
        if (tracking_)
            stopMotion();
        if (lines.empty() || GetForegroundWindow() != host) {
            if (tried_)
                clear();
            return;
        }
        bool same =
            tried_ && resting_.size() == lines.size() &&
            std::equal(lines.begin(), lines.end(), resting_.begin(),
                       [](const WordLine& a, const WordLine& b) {
                           return a.first == b.first && a.last == b.last && EqualRect(&a.box, &b.box);
                       });
        if (same && calibrated_ && exposed(host, overlay, sample_))
            return;
        if (same && blank_ && pane_ && exposed(host, overlay, sample_))
            return;
        clear();
        tried_ = true;
        resting_ = lines;
        std::vector<const WordLine*> candidates;
        for (const auto& line : resting_)
            candidates.push_back(&line);
        RECT bounds{};
        GetWindowRect(host, &bounds);
        const int middle = (bounds.top + bounds.bottom) / 2;
        std::stable_sort(candidates.begin(), candidates.end(), [middle](const auto* a, const auto* b) {
            return std::abs(a->box.top + a->box.bottom - 2 * middle) <
                   std::abs(b->box.top + b->box.bottom - 2 * middle);
        });
        // Acquire a compact pre-scroll fingerprint once at a verified resting
        // position; scroll notifications can arrive after the first visible frame.
        for (size_t i = 0; i < std::min<size_t>(candidates.size(), 4); ++i) {
            auto r = candidates[i]->box;
            POINT centre{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
            pane_ = paneAt(host, centre);
            if (!pane_)
                continue;
            sample_ = {centre.x - width / 2, centre.y - referenceRows / 2, centre.x + width / 2,
                       centre.y + referenceRows / 2};
            std::vector<Row> rows;
            if (!sample(host, overlay, 0, 0, rows))
                continue;
            if (!word_scroll::matchRows(rows, rows)) {
                blank_ = true;
                continue;
            }
            float peak = 1;
            for (const auto& row : rows)
                for (float v : row)
                    peak = std::max(v, peak);
            for (size_t y = 0; y < rows.size(); ++y)
                for (size_t x = 0; x < 4; ++x)
                    basis_[y][x] = static_cast<unsigned char>(std::lround(rows[y][x] * 255.f / peak));
            calibrated_ = true;
            break;
        }
        releaseRaster();
    }
    void begin(HWND host, HWND overlay) {
        if (tracking_)
            return;
        tracking_ = true;
        if (!calibrated_ || !exposed(host, overlay, sample_))
            return;
        for (const auto& line : resting_)
            previous_[{line.first, line.last}] = line.box;
        reference_.resize(referenceRows);
        for (size_t y = 0; y < referenceRows; ++y)
            for (size_t x = 0; x < 4; ++x)
                reference_[y][x] = basis_[y][x];
    }
    void align(HWND host, HWND overlay, const std::vector<WordLine>& lines, std::vector<RECT>& boxes) {
        if (!tracking_) {
            rest(host, overlay, lines);
            return;
        }
        if (boxes.empty())
            return;
        auto translation = word_scroll::verticalTranslation(previous_, lines, maxTravel, lastShift_);
        if (!pane_ || reference_.empty() || !translation) {
            boxes.clear();
            return;
        }
        int native = *translation;
        // Consecutive wheel ticks can carry a marker beyond another identical line.
        // Search only the remaining path from its last verified visible position to
        // Word's current destination, including a small rasterisation margin.
        const int low = std::min(native, lastShift_) - 3;
        const int high = std::max(native, lastShift_) + 3;
        std::vector<Row> rows;
        if (!sample(host, overlay, low, high, rows)) {
            boxes.clear();
            return;
        }
        auto shift = word_scroll::matchRows(reference_, rows);
        if (!shift) {
            alignedSince_ = {};
            boxes.clear();
            return;
        }
        lastShift_ = *shift + low;
        const auto now = std::chrono::steady_clock::now();
        if (native != 0 && std::abs(lastShift_ - native) <= 1) {
            if (alignedSince_ == std::chrono::steady_clock::time_point{})
                alignedSince_ = now;
            if (now - alignedSince_ >= std::chrono::milliseconds(20)) {
                // Once the compositor and Word agree, expose newly arrived native
                // ranges too and retire the animation samples.
                rest(host, overlay, lines);
                return;
            }
        } else
            alignedSince_ = {};
        word_scroll::projectCommon(previous_, lines, lastShift_, boxes);
    }
};
class ViewEvents {
    static inline thread_local ViewEvents* active_{};
    PaintLayer& layer_;
    WordMotion& motion_;
    HWND host_{};
    HWND wheelWindow_{};
    bool word_{};
    bool listening_{}, dragging_{};
    std::vector<HWINEVENTHOOK> hooks_;
    // PowerPoint can pan its canvas without publishing a scrollbar WinEvent. Raw
    // mouse input gives this worker a wakeup without changing the host's input.
    // Register only for the foreground Excel/PPT window with saved annotations.
    static LRESULT CALLBACK wheelMessage(HWND window, UINT message, WPARAM w, LPARAM l) {
        auto* self = active_;
        if (message == WM_INPUT && self && self->host_ == GetForegroundWindow()) {
            RAWINPUT input{};
            UINT size = sizeof(input);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(l), RID_INPUT, &input, &size,
                                sizeof(RAWINPUTHEADER)) == sizeof(input) &&
                input.header.dwType == RIM_TYPEMOUSE) {
                const auto buttons = input.data.mouse.usButtonFlags;
                if (buttons & RI_MOUSE_LEFT_BUTTON_DOWN)
                    self->dragging_ = true;
                if (buttons & RI_MOUSE_LEFT_BUTTON_UP)
                    self->dragging_ = false;
                if ((buttons & (RI_MOUSE_WHEEL | RI_MOUSE_HWHEEL | RI_MOUSE_LEFT_BUTTON_DOWN |
                                RI_MOUSE_LEFT_BUTTON_UP)) ||
                    (self->dragging_ && (input.data.mouse.lLastX || input.data.mouse.lLastY))) {
                    POINT point{};
                    if (GetCursorPos(&point) &&
                        GetAncestor(WindowFromPoint(point), GA_ROOT) == self->host_)
                        ++self->serial;
                }
            }
        }
        return DefWindowProcW(window, message, w, l);
    }
    void listen(bool enabled) {
        if (!enabled)
            dragging_ = false;
        if (enabled == listening_)
            return;
        // Raw input has one registration per usage per process. Keep an existing
        // registration owned by another window (for example a native Qt control).
        UINT count = 0;
        if (GetRegisteredRawInputDevices(nullptr, &count, sizeof(RAWINPUTDEVICE)) == UINT(-1))
            return;
        std::vector<RAWINPUTDEVICE> devices(count);
        if (count &&
            GetRegisteredRawInputDevices(devices.data(), &count, sizeof(RAWINPUTDEVICE)) == UINT(-1))
            return;
        for (const auto& d : devices) {
            if (d.usUsagePage == 1 && d.usUsage == 2 &&
                (!wheelWindow_ || d.hwndTarget != wheelWindow_)) {
                listening_ = false;
                return;
            }
        }
        if (enabled && !wheelWindow_) {
            WNDCLASSW cls{};
            cls.lpszClassName = L"VoiceReview.OfficeWheel";
            cls.hInstance = GetModuleHandleW(nullptr);
            cls.lpfnWndProc = wheelMessage;
            RegisterClassW(&cls);
            wheelWindow_ = CreateWindowExW(0, cls.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                                           nullptr, cls.hInstance, nullptr);
            if (!wheelWindow_)
                return;
        }
        RAWINPUTDEVICE mouse{1, 2, enabled ? DWORD(RIDEV_INPUTSINK) : DWORD(RIDEV_REMOVE),
                             enabled ? wheelWindow_ : nullptr};
        if (RegisterRawInputDevices(&mouse, 1, sizeof(mouse)))
            listening_ = enabled;
    }
    static void CALLBACK notify(HWINEVENTHOOK, DWORD event, HWND w, LONG object, LONG, DWORD, DWORD) {
        auto* self = active_;
        if (!self || !w)
            return;
        if (event == EVENT_SYSTEM_FOREGROUND) {
            self->listen(!self->word_ && w == self->host_);
            if (w != self->host_) {
                self->motion_.clear();
                self->layer_.draw(nullptr, {});
            }
            ++self->serial;
            return;
        }
        if (GetAncestor(w, GA_ROOT) != self->host_)
            return;
        const bool scroll = object == OBJID_VSCROLL || object == OBJID_HSCROLL;
        const bool content = object == OBJID_CLIENT || object == OBJID_CARET || object == OBJID_WINDOW;
        if (event == EVENT_OBJECT_LOCATIONCHANGE && w != self->host_ && !scroll && !content)
            return;
        if (event == EVENT_OBJECT_VALUECHANGE && !scroll && !content && self->word_)
            return;
        if (self->word_ && event == EVENT_SYSTEM_SCROLLINGSTART) {
            ++self->scrolls;
            self->motion_.begin(self->host_, self->layer_.window());
        }
        ++self->serial;
    }

  public:
    unsigned serial{}, scrolls{};
    ViewEvents(PaintLayer& layer, WordMotion& motion) : layer_(layer), motion_(motion) {
        active_ = this;
    }
    ~ViewEvents() {
        attach(nullptr);
        if (wheelWindow_)
            DestroyWindow(wheelWindow_);
        active_ = nullptr;
    }
    void attach(HWND target, bool word = false) {
        if (target == host_ && word == word_)
            return;
        for (auto hook : hooks_)
            UnhookWinEvent(hook);
        hooks_.clear();
        listen(false);
        host_ = target;
        word_ = word;
        if (!target)
            return;
        DWORD pid{};
        GetWindowThreadProcessId(target, &pid);
        auto focus = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, notify,
                                     0, 0, WINEVENT_OUTOFCONTEXT);
        if (focus)
            hooks_.push_back(focus);
        listen(!word && target == GetForegroundWindow());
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
    HANDLE frameTimer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                               TIMER_MODIFY_STATE | SYNCHRONIZE);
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
        WordMotion motion;
        ViewEvents viewEvents(layer, motion);
        Request current;
        std::stop_token cancel;
        HWND codeWindow{};
        bool office = false, word = false, syncCode = false;
        using Clock = std::chrono::steady_clock;
        using namespace std::chrono_literals;
        const auto never = Clock::time_point::max();
        auto next = never;
        Clock::time_point lastProbe{}, activeUntil{};
        unsigned seenEvents = 0, probedScroll = 0;
        std::vector<RECT> nativeBoxes;
        std::vector<WordLine> nativeLines;
        Clock::time_point nextNative{};
        for (;;) {
            const auto now = Clock::now();
            DWORD delay = next == never ? INFINITE
                          : next <= now
                              ? 0
                              : static_cast<DWORD>(
                                    std::chrono::ceil<std::chrono::milliseconds>(next - now).count());
            HANDLE handles[]{wake, frameTimer};
            DWORD count = 1;
            if (frameTimer && motion.scrolling() && now < activeUntil && next > now && next != never) {
                LARGE_INTEGER due{};
                due.QuadPart = -std::max<long long>(
                    1, std::chrono::duration_cast<std::chrono::nanoseconds>(next - now).count() / 100);
                if (SetWaitableTimer(frameTimer, &due, 0, nullptr, nullptr, FALSE)) {
                    count = 2;
                    delay = INFINITE;
                }
            }
            auto event =
                MsgWaitForMultipleObjectsEx(count, handles, delay, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (event == WAIT_OBJECT_0 + count) {
                MSG msg;
                for (unsigned n = 0; n < 64 && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE); ++n) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
            if (seenEvents != viewEvents.serial) {
                seenEvents = viewEvents.serial;
                const auto activity = Clock::now();
                if (word) {
                    // Coalesce to a frame, without postponing a due read as more wheel
                    // events arrive. Continue sampling through Word's smooth scroll.
                    activeUntil = activity + 380ms;
                    next = std::min(next, std::max(activity, lastProbe + 8ms));
                } else {
                    activeUntil = activity + 180ms;
                    next = std::min(next, std::max(activity, lastProbe + 12ms));
                }
            }
            if (event != WAIT_OBJECT_0 && Clock::now() < next)
                continue;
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
                word = std::any_of(current.notes.begin(), current.notes.end(),
                                   [](const Selection& n) { return n.token.starts_with(L"of2.w."); });
                activeUntil = {};
                motion.clear();
                nativeLines.clear();
                nativeBoxes.clear();
                nextNative = {};
                viewEvents.attach(office ? current.target : nullptr, word);
            }
            next = never;
            if (syncCode && IsWindow(current.target)) {
                try {
                    setCodeHighlights(current.target, current.path, current.notes);
                    codeWindow = current.notes.empty() ? nullptr : current.target;
                    syncCode = false;
                } catch (const std::exception&) {
                    next = Clock::now() + 3000ms;
                }
            }
            std::vector<RECT> boxes;
            std::vector<WordLine> lines;
            if (office && IsWindow(current.target)) {
                lastProbe = Clock::now();
                next = lastProbe + 350ms;
                auto active = GetForegroundWindow();
                DWORD activeProcess = 0;
                GetWindowThreadProcessId(active, &activeProcess);
                auto generation = viewEvents.serial;
                if ((active == current.target || GetAncestor(active, GA_ROOTOWNER) == current.target ||
                     activeProcess == GetCurrentProcessId()) &&
                    !IsHungAppWindow(current.target)) {
                    const bool reuse = word && motion.scrolling() && lastProbe < activeUntil &&
                                       probedScroll == viewEvents.scrolls && lastProbe < nextNative;
                    if (reuse) {
                        boxes = nativeBoxes;
                        lines = nativeLines;
                    } else {
                        probedScroll = viewEvents.scrolls;
                        try {
                            boxes = officeHighlightRects(current.target, current.path, current.notes,
                                                         cancel, word ? &lines : nullptr);
                        } catch (const std::exception&) {
                        }
                        if (word) {
                            if (boxes.empty())
                                lines.clear();
                            nativeBoxes = boxes;
                            nativeLines = lines;
                            nextNative = lastProbe + 48ms;
                        }
                    }
                } else if (word) {
                    motion.clear();
                    nativeBoxes.clear();
                    nativeLines.clear();
                    nextNative = {};
                }
                if (word) {
                    if (generation != viewEvents.serial)
                        activeUntil = Clock::now() + 380ms;
                    if (motion.scrolling() && Clock::now() < activeUntil)
                        next = lastProbe + 6ms;
                } else {
                    if (generation != viewEvents.serial)
                        activeUntil = Clock::now() + 180ms;
                    // Office can pump foreground changes inside a COM call. Discard
                    // the old view's result if the user switched windows meanwhile.
                    if (active != GetForegroundWindow())
                        boxes.clear();
                    if (Clock::now() < activeUntil)
                        next = lastProbe + 16ms;
                }
            }
            {
                std::lock_guard guard(lock);
                if (changed || stopping)
                    continue;
            }
            if (word) {
                if (boxes.empty())
                    lines.clear();
                if (Clock::now() < activeUntil)
                    motion.align(current.target, layer.window(), lines, boxes);
                else
                    motion.rest(current.target, layer.window(), lines);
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
        if (frameTimer)
            CloseHandle(frameTimer);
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
