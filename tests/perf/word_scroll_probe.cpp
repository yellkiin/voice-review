// Link the same harness against two product revisions to measure their real paint layers.
#include "highlights.hpp"
#include <windows.h>
#include <iostream>
#include <map>
#include <thread>
#include <tuple>

namespace {
HWND target{};
std::map<std::tuple<DWORD, std::wstring, LONG, bool, bool>, unsigned> counts;
void CALLBACK observe(HWINEVENTHOOK, DWORD event, HWND window, LONG object, LONG, DWORD, DWORD) {
    wchar_t name[80]{};
    if (window && GetClassNameW(window, name, 80))
        ++counts[{event, name, object, GetAncestor(window, GA_ROOT) == target,
                  GetAncestor(window, GA_ROOTOWNER) == target}];
}
} // namespace
int wmain(int argc, wchar_t** argv) {
    if (argc != 2)
        return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    auto host = reinterpret_cast<HWND>(std::stoull(argv[1]));
    target = host;
    DWORD pid{};
    GetWindowThreadProcessId(host, &pid);
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!done)
        return 2;
    std::thread observer([&] {
        const auto movement = SetWinEventHook(EVENT_SYSTEM_SCROLLINGSTART, EVENT_SYSTEM_SCROLLINGEND,
                                              nullptr, observe, pid, 0, WINEVENT_OUTOFCONTEXT);
        const auto objects = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_CONTENTSCROLLED,
                                             nullptr, observe, pid, 0, WINEVENT_OUTOFCONTEXT);
        while (MsgWaitForMultipleObjects(1, &done, FALSE, INFINITE, QS_ALLINPUT) == WAIT_OBJECT_0 + 1) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
                DispatchMessageW(&msg);
        }
        UnhookWinEvent(movement);
        UnhookWinEvent(objects);
    });
    int exitCode = 0;
    try {
        std::vector<voice::Selection> notes;
        voice::HostHighlights marks;
        std::string command;
        while (std::getline(std::cin, command)) {
            if (command == "ADD" || command == "BOX") {
                auto note = voice::captureSelection(host);
                auto rows = voice::officeHighlightRects(host, note.path, {note});
                if (rows.empty())
                    throw std::runtime_error("Missing initial Word range coordinates");
                if (command == "ADD")
                    notes.push_back(note);
                auto r = rows.front();
                std::cout << r.left << " " << r.top << " " << r.right << " " << r.bottom << std::endl;
            } else if (command == "RUN" && !notes.empty()) {
                marks.set(host, notes.front().path, notes);
                std::cout << "READY" << std::endl;
            } else if (command == "STOP") {
                marks.set(host, {}, {});
                std::cout << "STOPPED" << std::endl;
            } else if (command == "QUIT")
                break;
            else
                throw std::runtime_error("Unknown benchmark command");
        }
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << std::endl;
        exitCode = 1;
    }
    SetEvent(done);
    observer.join();
    CloseHandle(done);
    for (const auto& [name, count] : counts) {
        const auto& [event, cls, object, root, owner] = name;
        std::wcerr << L"event " << event << L" " << cls << L" " << object << L" root=" << root
                   << L" owner=" << owner << L" count=" << count << L"\n";
    }
    return exitCode;
}
