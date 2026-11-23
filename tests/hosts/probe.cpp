#include "../../src/host/hosts.hpp"
#include "../../src/host/highlights.hpp"
#include <iostream>
#include <string>
#include <windows.h>
#include <oleacc.h>
static std::string utf8(const std::wstring& value) {
    int n = WideCharToMultiByte(CP_UTF8, 0, value.data(), value.size(), nullptr, 0, nullptr, nullptr);
    std::string result(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, value.data(), value.size(), result.data(), n, nullptr, nullptr);
    return result;
}
int wmain(int argc, wchar_t** argv) {
    if (argc < 2)
        return 2;
    if (argc == 6 && std::wstring(argv[1]) == L"--locate-source") {
        voice::Selection note{argv[3], {}, {}, argv[5], argv[4]};
        auto w = reinterpret_cast<HWND>(std::stoull(argv[2]));
        std::cout << (voice::revealSource(w, note) ? "selected" : "unverified") << '\n';
        return 0;
    }
    if ((std::wstring(argv[1]) == L"--rects" || std::wstring(argv[1]) == L"--locate" ||
         std::wstring(argv[1]) == L"--paint") &&
        argc == 6) {
        auto window = reinterpret_cast<HWND>(std::stoull(argv[2]));
        voice::Selection note{argv[3], {}, argv[5], {}, argv[4]};
        if (std::wstring(argv[1]) == L"--paint") {
            SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            auto boxes = voice::officeHighlightRects(window, argv[3], {note});
            if (boxes.empty()) {
                std::cerr << "No Office geometry\n";
                return 1;
            }
            auto r = boxes.front();
            POINT center{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
            SetForegroundWindow(window);
            if (GetForegroundWindow() != window) {
                const bool wasPinned = GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST;
                constexpr UINT keepFrame = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE;
                SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, keepFrame);
                POINT before{};
                if (GetAncestor(WindowFromPoint(center), GA_ROOT) == window && GetCursorPos(&before)) {
                    SetCursorPos(center.x, center.y);
                    mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0);
                    mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);
                    for (int i = 0; i < 50 && GetForegroundWindow() != window; ++i)
                        Sleep(10);
                    SetCursorPos(before.x, before.y);
                }
                if (!wasPinned)
                    SetWindowPos(window, HWND_NOTOPMOST, 0, 0, 0, 0, keepFrame);
            }
            auto ownLayer = []() {
                HWND w{};
                while ((w = FindWindowExW(nullptr, w, L"VoiceReview.HostHighlight", nullptr))) {
                    DWORD pid{};
                    GetWindowThreadProcessId(w, &pid);
                    if (pid == GetCurrentProcessId() && IsWindowVisible(w))
                        return w;
                }
                return HWND{};
            };
            voice::HostHighlights highlights;
            highlights.set(window, argv[3], {note});
            HWND layer{};
            for (int i = 0; i < 100 && !(layer = ownLayer()); ++i)
                Sleep(50);
            RECT bounds{};
            if (!layer || !GetWindowRect(layer, &bounds)) {
                wchar_t activeClass[128]{}, targetClass[128]{};
                GetClassNameW(GetForegroundWindow(), activeClass, 128);
                GetClassNameW(window, targetClass, 128);
                std::wcerr << L"target class " << targetClass << L", foreground class " << activeClass
                           << L", point hit " << GetAncestor(WindowFromPoint(center), GA_ROOT) << L'\n';
                std::cerr << "No visible paint window; target=" << window
                          << ", foreground=" << GetForegroundWindow() << "\n";
                return 1;
            }
            if (!PtInRect(&bounds, center) || GetAncestor(WindowFromPoint(center), GA_ROOT) != window) {
                std::cerr << "Unexpected hit: bounds=" << bounds.left << "," << bounds.top
                          << " point=" << center.x << "," << center.y << " target=" << window
                          << " hit=" << GetAncestor(WindowFromPoint(center), GA_ROOT) << "\n";
                return 1;
            }
            highlights.set(window, argv[3], {});
            for (int i = 0; i < 100 && ownLayer(); ++i)
                Sleep(50);
            if (ownLayer()) {
                std::cerr << "Marker survived delete\n";
                return 1;
            }
            std::cout << "painted, click-through, cleared\n";
            return 0;
        }
        if (std::wstring(argv[1]) == L"--locate") {
            bool ok = note.token.starts_with(L"vsc.") ? voice::revealCandidate(window, note)
                                                      : voice::revealOffice(window, note);
            std::cout << (ok ? "selected" : "unverified") << '\n';
            return 0;
        }
        for (auto r : voice::officeHighlightRects(window, argv[3], {note}))
            std::cout << r.left << ' ' << r.top << ' ' << r.right << ' ' << r.bottom << '\n';
        return 0;
    }
    if (std::wstring(argv[1]) == L"--decorations" && argc >= 4) {
        auto window = reinterpret_cast<HWND>(std::stoull(argv[2]));
        std::vector<voice::Selection> notes;
        for (int i = 4; i < argc; ++i)
            notes.push_back({argv[3], {}, {}, {}, argv[i]});
        std::cout << voice::setCodeHighlights(window, argv[3], notes) << '\n';
        return 0;
    }
    if (std::wstring(argv[1]) == L"--office-native" && argc == 3) {
        CoInitialize(nullptr);
        auto top = reinterpret_cast<HWND>(std::stoull(argv[2]));
        EnumChildWindows(
            top,
            [](HWND h, LPARAM) -> BOOL {
                wchar_t className[256]{};
                GetClassNameW(h, className, 256);
                IDispatch* native = nullptr;
                auto hr = AccessibleObjectFromWindow(h, OBJID_NATIVEOM, IID_IDispatch,
                                                     reinterpret_cast<void**>(&native));
                if (native) {
                    ITypeInfo* ti = nullptr;
                    BSTR name = nullptr;
                    if (SUCCEEDED(native->GetTypeInfo(0, 0, &ti)) && ti) {
                        ti->GetDocumentation(MEMBERID_NIL, &name, nullptr, nullptr, nullptr);
                        ti->Release();
                    }
                    std::wcout << className << " " << (name ? name : L"?") << "\n";
                    SysFreeString(name);
                    native->Release();
                } else if (std::wstring(className).find(L"pane") != std::wstring::npos)
                    std::wcout << className << " HRESULT " << std::hex << hr << "\n";
                return TRUE;
            },
            0);
        CoUninitialize();
        return 0;
    }
    if (std::wstring(argv[1]) == L"--window" && argc == 3) {
        struct Search {
            std::wstring title;
            HWND result{};
        } find{argv[2]};
        EnumWindows(
            [](HWND h, LPARAM p) -> BOOL {
                auto& find = *reinterpret_cast<Search*>(p);
                wchar_t title[1024]{};
                GetWindowTextW(h, title, 1024);
                if (std::wstring(title).find(find.title) != std::wstring::npos) {
                    if (find.result) {
                        find.result = nullptr;
                        return FALSE;
                    }
                    find.result = h;
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&find));
        if (!find.result)
            return 3;
        std::cout << reinterpret_cast<ULONG_PTR>(find.result) << "\n";
        return 0;
    }
    auto window = reinterpret_cast<HWND>(std::stoull(argv[1]));
    try {
        if (argc == 3 && std::wstring(argv[2]) == L"document") {
            std::cout << utf8(voice::documentPath(window)) << '\n';
            return 0;
        }
        if (argc >= 3) {
            voice::Selection anchor;
            anchor.token = argv[2];
            if (argc == 4 && wcscmp(argv[3], L"state") == 0) {
                auto state = voice::anchorState(window, anchor);
                std::cout << (state == voice::AnchorState::Deleted    ? "deleted"
                              : state == voice::AnchorState::Verified ? "verified"
                                                                      : "unverified")
                          << "\n";
            } else if (argc == 4 && wcscmp(argv[3], L"candidate") == 0)
                std::cout << (voice::revealCandidate(window, anchor) ? "candidate" : "unverified")
                          << "\n";
            else
                std::cout << (voice::revealVerified(window, anchor) ? "verified" : "unverified") << "\n";
            return 0;
        }
        auto s = voice::captureSelection(window);
        std::cout << utf8(s.path) << "\n"
                  << utf8(s.host) << "\n"
                  << utf8(s.location) << "\n"
                  << utf8(s.token) << "\n"
                  << utf8(s.quote);
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
