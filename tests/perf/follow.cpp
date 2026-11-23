#define NOMINMAX
#include <windows.h>
#include <dwmapi.h>
#include <dxgi1_2.h>
#include <d3d11.h>
#include "../../src/app/follower.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
constexpr UINT moveHost = WM_APP + 100, finish = WM_APP + 101, placeHost = WM_APP + 102;
constexpr COLORREF magenta = RGB(232, 32, 181), green = RGB(19, 225, 89), dark = RGB(29, 34, 42);
struct Frame {
    int sweep, index, direction, axis, host, panel;
    double ms;
    unsigned skipped;
};
struct Motion {
    int x, y;
    double sent, aligned;
};
std::vector<Frame> frames;
std::vector<Motion> requests;
CRITICAL_SECTION requestLock;
HWND panel, host;
HWND backdrop;
std::unique_ptr<Follower> follower;
RECT area{};
int hostW = 220, hostH = 180, baseX, baseY, gap, hz;
double ticksPerMs;
LARGE_INTEGER epoch;
double clockMs() {
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return (v.QuadPart - epoch.QuadPart) / ticksPerMs;
}
void checked(bool ok, const char* why) {
    if (!ok)
        throw std::runtime_error(why);
}

LRESULT CALLBACK wndProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == moveHost || msg == placeHost) {
        SetWindowPos(w, nullptr, static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp)),
                     msg == moveHost ? hostW : LOWORD(wp), msg == moveHost ? hostH : HIWORD(wp),
                     SWP_NOACTIVATE | SWP_NOZORDER);
        return 0;
    }
    if (msg == Follower::eventMessage && follower) {
        follower->dispatch(static_cast<UINT>(wp), reinterpret_cast<HWND>(lp));
        return 0;
    }
    if (msg == WM_WINDOWPOSCHANGED && w == panel) {
        RECT p{};
        GetWindowRect(w, &p);
        EnterCriticalSection(&requestLock);
        for (auto it = requests.rbegin(); it != requests.rend(); ++it) {
            if (it->x + hostW + gap == p.left && it->y == p.top) {
                if (it->aligned < 0)
                    it->aligned = clockMs();
                break;
            }
        }
        LeaveCriticalSection(&requestLock);
    }
    if (msg == WM_CLOSE) {
        DestroyWindow(w);
        return 0;
    }
    if (msg == finish || msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}
HWND window(const wchar_t* kind, const std::wstring& name, COLORREF color, int x, int y, int w, int h) {
    WNDCLASSW cls{};
    cls.lpfnWndProc = wndProc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.hbrBackground = CreateSolidBrush(color);
    cls.lpszClassName = kind;
    checked(RegisterClassW(&cls) != 0, "Register test window class");
    HWND result =
        CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, kind, name.c_str(),
                        WS_POPUP, x, y, w, h, nullptr, nullptr, cls.hInstance, nullptr);
    checked(result != nullptr, "Create test window");
    // Square edges allow the first solid pixel to identify the window boundary.
    DWORD neverRound = 1, noBorder = 0xfffffffe;
    DwmSetWindowAttribute(result, 33, &neverRound, sizeof(neverRound));
    DwmSetWindowAttribute(result, 34, &noBorder, sizeof(noBorder));
    ShowWindow(result, SW_SHOWNOACTIVATE);
    UpdateWindow(result);
    return result;
}
void pump() {
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

template <class T> struct Ref {
    T* value = nullptr;
    ~Ref() {
        if (value)
            value->Release();
    }
    T* operator->() {
        return value;
    }
    void** out() {
        return reinterpret_cast<void**>(&value);
    }
    Ref() = default;
    Ref(const Ref&) = delete;
    Ref& operator=(const Ref&) = delete;
};
void result(HRESULT hr, const char* op) {
    if (FAILED(hr))
        throw std::runtime_error(std::string(op) + " HRESULT " +
                                 std::to_string(static_cast<unsigned>(hr)));
}
struct EdgeSampler {
    int left, top, width, height;
    Ref<ID3D11Device> device;
    Ref<ID3D11DeviceContext> context;
    Ref<IDXGIOutputDuplication> desktop;
    Ref<ID3D11Texture2D> staging;
    RECT output{};
    double time = 0;
    unsigned skipped = 0;
    unsigned heartbeat = 0;
    EdgeSampler(int w, int h) : left(baseX - 8), top(baseY - 8), width(w), height(h) {
        Ref<IDXGIFactory1> factory;
        result(CreateDXGIFactory1(__uuidof(IDXGIFactory1), factory.out()), "DXGI factory");
        HMONITOR target = MonitorFromWindow(host, MONITOR_DEFAULTTONEAREST);
        for (UINT a = 0; !desktop.value; ++a) {
            Ref<IDXGIAdapter1> adapter;
            result(factory->EnumAdapters1(a, &adapter.value), "Find display adapter");
            for (UINT j = 0;; ++j) {
                Ref<IDXGIOutput> screen;
                HRESULT hr = adapter->EnumOutputs(j, &screen.value);
                if (hr == DXGI_ERROR_NOT_FOUND)
                    break;
                result(hr, "Find monitor");
                DXGI_OUTPUT_DESC info{};
                result(screen->GetDesc(&info), "Read display rectangle");
                if (info.Monitor != target)
                    continue;
                checked(info.Rotation == DXGI_MODE_ROTATION_IDENTITY,
                        "Rotation unsupported by edge fixture");
                output = info.DesktopCoordinates;
                result(D3D11CreateDevice(adapter.value, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                         D3D11_SDK_VERSION, &device.value, nullptr, &context.value),
                       "Open display GPU");
                Ref<IDXGIOutput1> duplication;
                result(screen->QueryInterface(__uuidof(IDXGIOutput1), duplication.out()),
                       "Open display duplication output");
                result(duplication->DuplicateOutput(device.value, &desktop.value),
                       "Duplicate composited surface");
                break;
            }
        }
        D3D11_TEXTURE2D_DESC data{};
        data.Width = width;
        data.Height = height;
        data.MipLevels = 1;
        data.ArraySize = 1;
        data.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        data.SampleDesc.Count = 1;
        data.Usage = D3D11_USAGE_STAGING;
        data.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        result(device->CreateTexture2D(&data, nullptr, &staging.value), "Create edge strips");
    }
    void pulse() {
        HDC dc = GetDC(backdrop);
        // Force an identifiable desktop present even after both test windows stop.
        RECT tile{0, 0, 6, 6};
        FillRect(dc, &tile,
                 static_cast<HBRUSH>(GetStockObject((++heartbeat & 1) ? WHITE_BRUSH : BLACK_BRUSH)));
        ReleaseDC(backdrop, dc);
        GdiFlush();
    }
    void copy(ID3D11Texture2D* frame, int x, int y, int w, int h, UINT dx) {
        D3D11_BOX source{UINT(x - output.left),     UINT(y - output.top),     0,
                         UINT(x - output.left + w), UINT(y - output.top + h), 1};
        context->CopySubresourceRegion(staging.value, 0, dx, 0, 0, frame, 0, &source);
    }
    std::pair<int, int> sample(int axis) {
        for (int attempt = 0; attempt < 10; ++attempt) {
            pulse();
            DXGI_OUTDUPL_FRAME_INFO info{};
            Ref<IDXGIResource> resource;
            HRESULT hr = desktop->AcquireNextFrame(250, &info, &resource.value);
            if (hr == DXGI_ERROR_WAIT_TIMEOUT)
                continue;
            result(hr, "Acquire desktop presentation");
            struct Release {
                IDXGIOutputDuplication* d;
                ~Release() {
                    d->ReleaseFrame();
                }
            } release{desktop.value};
            if (!info.LastPresentTime.QuadPart)
                continue;
            Ref<ID3D11Texture2D> frame;
            result(resource->QueryInterface(__uuidof(ID3D11Texture2D), frame.out()),
                   "Access frame texture");
            // Only controlled, one-pixel-wide strips are copied back from the GPU.
            if (axis == 0)
                copy(frame.value, left, baseY + 32, width, 1, 0);
            else {
                copy(frame.value, baseX + 30, top, 1, height, 0);
                copy(frame.value, baseX + hostW + gap + 30, top, 1, height, 1);
            }
            D3D11_MAPPED_SUBRESOURCE mapped{};
            result(context->Map(staging.value, 0, D3D11_MAP_READ, 0, &mapped), "Map narrow strips");
            auto* data = static_cast<uint32_t*>(mapped.pData);
            int h = -1, p = -1;
            for (int i = 0; i < (axis ? height : width); ++i) {
                size_t n = axis ? i * mapped.RowPitch / 4 : i;
                uint32_t hostPixel = data[n], panelPixel = data[n + (axis ? 1 : 0)];
                auto r = [](uint32_t x) { return (x >> 16) & 255; };
                auto g = [](uint32_t x) { return (x >> 8) & 255; };
                auto b = [](uint32_t x) { return x & 255; };
                if ((!axis || h < 0) && r(hostPixel) > 150 && g(hostPixel) < 85 && b(hostPixel) > 120)
                    h = i;
                if (p < 0 && g(panelPixel) > 140 && r(panelPixel) < 85 && b(panelPixel) < 150)
                    p = i;
            }
            context->Unmap(staging.value, 0);
            time = (info.LastPresentTime.QuadPart - epoch.QuadPart) / ticksPerMs;
            skipped = info.AccumulatedFrames > 1 ? info.AccumulatedFrames - 1 : 0;
            return {h < 0  ? -1
                    : axis ? top + h
                           : left + h + 1,
                    p < 0  ? -1
                    : axis ? top + p
                           : left + p - gap};
        }
        throw std::runtime_error("No desktop presentations arrived");
    }
};
void command(int x, int y, bool timed) {
    if (timed) {
        EnterCriticalSection(&requestLock);
        requests.push_back({x, y, clockMs(), -1});
        LeaveCriticalSection(&requestLock);
    }
    checked(PostMessageW(host, moveHost, 0, MAKELPARAM(x, y)) != 0, "Move only the synthetic host");
}
void frameBarrier() {
    checked(SUCCEEDED(DwmFlush()), "Synchronize to desktop compositor");
}
std::vector<COLORREF> stableRow(int x, int y, int width) {
    HDC screen = GetDC(nullptr), memory = CreateCompatibleDC(screen);
    HBITMAP image = CreateCompatibleBitmap(screen, width, 1);
    HGDIOBJ previous = SelectObject(memory, image);
    checked(BitBlt(memory, 0, 0, width, 1, screen, x, y, SRCCOPY | CAPTUREBLT) != 0,
            "Read stationary edge strip");
    std::vector<COLORREF> row;
    for (int i = 0; i < width; ++i)
        row.push_back(GetPixel(memory, i, 0));
    SelectObject(memory, previous);
    DeleteObject(image);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    return row;
}
int stableEdge(const std::vector<COLORREF>& row, int x, bool side, bool last) {
    int found = -1;
    for (size_t i = 0; i < row.size(); ++i) {
        auto v = row[i];
        bool match = side ? (GetGValue(v) > 140 && GetRValue(v) < 85 && GetBValue(v) < 150)
                          : (GetRValue(v) > 150 && GetGValue(v) < 85 && GetBValue(v) > 120);
        if (match) {
            found = x + static_cast<int>(i);
            if (!last)
                break;
        }
    }
    checked(found >= 0, "Missing stationary fixture edge");
    return found + (last ? 1 : 0);
}
void endpoints(const fs::path& out, int dpi) {
    std::ofstream rows(out / "endpoints.csv");
    rows << "layout,measured_px,expected_px,error_px\n";
    for (int mode = 0; mode < 3; ++mode) {
        int margin = std::min(100L, (area.right - area.left) / 8);
        int x = mode == 0 ? baseX : mode == 1 ? area.right - margin - hostW : area.left + margin;
        int w = mode == 2 ? int(area.right - area.left - 2 * margin) : hostW;
        int ref = mode == 1 ? x : x + w, left = ref - 95;
        // The narrow color strips stay inside an owned backdrop, including
        // the space between the two windows.
        SetWindowPos(backdrop, nullptr, left - 10, baseY - 8, 240, 260, SWP_NOACTIVATE | SWP_NOZORDER);
        PostMessageW(host, placeHost, MAKEWPARAM(w, hostH), MAKELPARAM(x, baseY));
        for (int i = 0; i < 15; ++i)
            frameBarrier();
        auto top = stableRow(left, baseY + 36, 190);
        int measured = 0, expected = 0;
        if (mode == 0) {
            measured = stableEdge(top, left, true, false) - stableEdge(top, left, false, true);
            expected = gap;
        } else if (mode == 1) {
            measured = stableEdge(top, left, false, false) - stableEdge(top, left, true, true);
            expected = gap;
        } else {
            auto below = stableRow(left, baseY + MulDiv(120, dpi, 96) + 10, 190);
            measured = stableEdge(top, left, true, true) - stableEdge(below, left, false, true);
              expected = -gap;
        }
        rows << (mode == 0   ? "right"
                 : mode == 1 ? "left"
                             : "compact")
             << ',' << measured << ',' << expected << ',' << std::abs(measured - expected) << '\n';
    }
}
void moveSweep(EdgeSampler& sampler, int sweep, int axis, int way, int step, int steps) {
    auto at = [&](int i) {
        int distance = (way > 0 ? i : steps - i) * step;
        return std::pair<int, int>{baseX + (axis ? 0 : distance), baseY + (axis ? distance : 0)};
    };
    auto [initialX, initialY] = at(0);
    command(initialX, initialY, false);
    for (int k = 0; k < 10; k++)
        frameBarrier();
    // Movement has an independent clock so requests cover different phases
    // of the monitor refresh, including right before a desktop present.
    std::atomic_bool done = false;
    std::exception_ptr driverError;
    std::jthread driver([&] {
        try {
            auto start = std::chrono::steady_clock::now() + std::chrono::milliseconds(18);
            for (int i = 1; i <= steps; ++i) {
                auto deadline = start + std::chrono::microseconds(i * (step == 2 ? 7730 : 7110));
                while (std::chrono::steady_clock::now() < deadline)
                    SwitchToThread();
                auto [x, y] = at(i);
                command(x, y, true);
            }
        } catch (...) {
            driverError = std::current_exception();
        }
        done = true;
    });
    for (int i = 0, steady = 0; steady < 12; ++i) {
        auto [h, p] = sampler.sample(axis);
        frames.push_back({sweep, i, way, axis, h, p, sampler.time, sampler.skipped});
        if (done.load())
            ++steady;
    }
    driver.join();
    if (driverError)
        std::rethrow_exception(driverError);
}
int mainProbe(const fs::path& out, const std::wstring& exe) {
    HMONITOR monitor = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mon{};
    mon.cbSize = sizeof(mon);
    GetMonitorInfoW(monitor, &mon);
    area = mon.rcWork;
    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    EnumDisplaySettingsW(mon.szDevice, ENUM_CURRENT_SETTINGS, &mode);
    hz = mode.dmDisplayFrequency;
    baseX = area.left + 40;
    baseY = area.top + 50;
    std::wstring name = L"VoiceFollowerPerf-" + std::to_wstring(GetCurrentProcessId());
    int coverWidth = std::min(1200L, area.right - baseX - 8),
        coverHeight = std::min(940L, area.bottom - baseY - 8);
    backdrop = window(L"VoicePerfBackdrop", L"Follower measurement background", dark, baseX - 8,
                      baseY - 8, coverWidth, coverHeight);
    std::wstring args = L"\"" + exe + L"\" --host " + name + L" " + std::to_wstring(baseX) + L" " +
                        std::to_wstring(baseY);
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    checked(
        CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi),
        "Start separate fixture host");
    struct Child {
        PROCESS_INFORMATION pi;
        ~Child() {
            if (host)
                PostMessageW(host, WM_CLOSE, 0, 0);
            if (WaitForSingleObject(pi.hProcess, 1500) == WAIT_TIMEOUT)
                TerminateProcess(pi.hProcess, 2);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    } child{pi};
    for (int n = 0; n < 100 && !host; ++n) {
        host = FindWindowW(L"VoicePerfHost", name.c_str());
        Sleep(10);
    }
    checked(host != nullptr, "Find owned fixture host");
    int dpi = GetDpiForWindow(host);
    gap = MulDiv(6, dpi, 96);
    panel = window(L"VoicePerfPanel", L"Follower measurement panel", green, baseX + hostW + gap, baseY,
                   336, 400);
    follower = std::make_unique<Follower>(panel, [](HWND) {}, [] {});
    follower->attach(host);
    int span = std::min({320, coverWidth - hostW - MulDiv(336, dpi, 96) - 20, coverHeight - 220});
    checked(span >= 80, "Screen has insufficient room for a right-side measurement");
    fs::create_directories(out);
    std::string error;
    std::thread sample([&] {
        try {
            EdgeSampler sampler(hostW + gap + span + 70, span + 150);
            int sweep = 0;
            for (int axis : {0, 1})
                for (int step : {2, 5})
                    for (int way : {1, -1})
                        moveSweep(sampler, sweep++, axis, way, step, span / step);
            endpoints(out, dpi);
        } catch (const std::exception& e) {
            error = e.what();
        }
        PostMessageW(panel, finish, 0, 0);
    });
    pump();
    sample.join();
    follower.reset();
    if (!error.empty())
        throw std::runtime_error(error);
    fs::create_directories(out);
    std::ofstream data(out / "frames.csv");
    data << "sweep,index,direction,axis,host,panel,sample_ms,accumulated_extra\n"
         << std::fixed << std::setprecision(3);
    for (auto& f : frames)
        data << f.sweep << ',' << f.index << ',' << f.direction << ',' << f.axis << ',' << f.host << ','
             << f.panel << ',' << f.ms << ',' << f.skipped << '\n';
    std::ofstream events(out / "events.csv");
    events << "requested_ms,aligned_ms\n" << std::fixed << std::setprecision(3);
    for (auto& r : requests)
        events << r.sent << ',' << r.aligned << '\n';
    std::ofstream config(out / "display.json");
    config << "{\"refresh_hz\":" << hz << ",\"dpi\":" << dpi << ",\"width\":" << mode.dmPelsWidth
           << ",\"height\":" << mode.dmPelsHeight
           << ",\"monitor_count\":" << GetSystemMetrics(SM_CMONITORS) << ",\"gap_px\":" << gap
           << ",\"span_px\":" << span << "}";
    DestroyWindow(panel);
    DestroyWindow(backdrop);
    return 0;
}
int wmain(int argc, wchar_t** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    ticksPerMs = frequency.QuadPart / 1000.0;
    QueryPerformanceCounter(&epoch);
    InitializeCriticalSection(&requestLock);
    try {
        if (argc == 5 && std::wstring(argv[1]) == L"--host") {
            window(L"VoicePerfHost", argv[2], magenta, std::stoi(argv[3]), std::stoi(argv[4]), hostW,
                   hostH);
            pump();
            return 0;
        }
        checked(argc == 2, "Pass the output directory");
        return mainProbe(argv[1], fs::absolute(argv[0]).wstring());
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
