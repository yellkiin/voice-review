#include "../../src/host/hosts.hpp"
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
