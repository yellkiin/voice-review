struct Handle {
    HANDLE value{};
    ~Handle() {
        if (value && value != INVALID_HANDLE_VALUE)
            CloseHandle(value);
    }
    Handle(const Handle&) = delete;
    explicit Handle(HANDLE v) : value(v) {}
};
wstring uniqueId() {
    GUID g{};
    if (FAILED(CoCreateGuid(&g)))
        fail("Cannot create host request");
    wchar_t buff[40]{};
    StringFromGUID2(g, buff, 40);
    wstring id;
    for (wchar_t c : buff)
        if (iswxdigit(c))
            id += towlower(c);
    return id;
}
std::string narrowAscii(const wstring& value) {
    std::string result;
    for (wchar_t c : value) {
        if (c > 127)
            fail("Invalid bridge identifier");
        result += static_cast<char>(c);
    }
    return result;
}
wstring decodeHex(const std::string& value) {
    if (value.size() % 2)
        fail("Invalid bridge reply");
    std::string bytes;
    for (size_t i = 0; i < value.size(); i += 2) {
        auto digit = [](char c) -> int {
            if (c >= '0' && c <= '9')
                return c - '0';
            if (c >= 'a' && c <= 'f')
                return c - 'a' + 10;
            if (c >= 'A' && c <= 'F')
                return c - 'A' + 10;
            fail("Invalid bridge encoding");
        };
        bytes += static_cast<char>((digit(value[i]) << 4) | digit(value[i + 1]));
    }
    if (bytes.empty())
        return {};
    int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), bytes.size(), nullptr, 0);
    if (len <= 0)
        fail("Invalid bridge encoding");
    wstring out(len, 0);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), bytes.size(), out.data(), len);
    return out;
}
std::vector<DWORD> lineage(DWORD process) {
    Handle snap(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    std::vector<PROCESSENTRY32W> entries;
    PROCESSENTRY32W e{};
    e.dwSize = sizeof(e);
    if (Process32FirstW(snap.value, &e))
        do {
            entries.push_back(e);
        } while (Process32NextW(snap.value, &e));
    std::vector<DWORD> ancestors;
    while (process && ancestors.size() < 32 &&
           std::find(ancestors.begin(), ancestors.end(), process) == ancestors.end()) {
        ancestors.push_back(process);
        auto found = std::find_if(entries.begin(), entries.end(),
                                  [&](auto& row) { return row.th32ProcessID == process; });
        if (found == entries.end())
            break;
        process = found->th32ParentProcessID;
    }
    return ancestors;
}
DWORD transfer(HANDLE h, bool reading, char* data, DWORD length, ULONGLONG deadline) {
    Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    OVERLAPPED operation{};
    operation.hEvent = event.value;
    DWORD done = 0;
    BOOL ok = reading ? ReadFile(h, data, length, &done, &operation)
                      : WriteFile(h, data, length, &done, &operation);
    if (ok)
        return done;
    if (GetLastError() != ERROR_IO_PENDING)
        fail("Host bridge disconnected");
    auto now = GetTickCount64();
    if (now >= deadline ||
        WaitForSingleObject(event.value, static_cast<DWORD>(deadline - now)) != WAIT_OBJECT_0) {
        CancelIoEx(h, &operation);
        GetOverlappedResult(h, &operation, &done, TRUE);
        fail("Host bridge timed out");
    }
    if (!GetOverlappedResult(h, &operation, &done, FALSE))
        fail("Host bridge busy");
    return done;
}
Selection exchange(const wstring& name, DWORD process, bool direct, const wstring& epoch,
                   const wstring& command, const wstring& token, const wstring& secret = {}) {
    auto id = uniqueId();
    const wstring path = L"\\\\.\\pipe\\" + name;
    Handle pipe(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                            FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                            nullptr));
    if (pipe.value == INVALID_HANDLE_VALUE)
        throw std::runtime_error("Host bridge unavailable (Win32 " + std::to_string(GetLastError()) +
                                 ")");
    ULONG server = 0;
    if (!GetNamedPipeServerProcessId(pipe.value, &server))
        fail("Unknown host bridge owner");
    if (direct && server != process)
        fail("Wrong MATLAB pipe owner");
    if (!direct) {
        auto ancestors = lineage(server);
        if (std::find(ancestors.begin(), ancestors.end(), process) == ancestors.end() ||
            lower(fs::path(imagePath(server)).filename().wstring()) != L"code.exe")
            fail("Wrong VS Code pipe owner");
    }
    auto request =
        narrowAscii(L"1|" + command + L"|" + epoch + L"|" + id + L"|" + token + L"|" + secret + L"\n");
    auto deadline = GetTickCount64() + 2500;
    if (transfer(pipe.value, false, request.data(), request.size(), deadline) != request.size())
        fail("Host bridge write failed");
    std::string reply;
    std::array<char, 4096> block{};
    while (reply.size() < 160000 && reply.find('\n') == std::string::npos) {
        auto n = transfer(pipe.value, true, block.data(), block.size(), deadline);
        if (n == 0)
            fail("Empty host response");
        reply.append(block.data(), n);
    }
    auto nl = reply.find('\n');
    if (nl == std::string::npos)
        fail("Incomplete bridge response");
    reply.resize(nl);
    if (!reply.empty() && reply.back() == '\r')
        reply.pop_back();
    if (reply == "error" && command == L"capture" && !direct)
        fail("请在 VS Code 编辑区中选中一段本地文件文字");
    if (reply == "error" && command == L"document")
        fail("请在编辑器中打开已保存的本地文件");
    std::vector<std::string> fields;
    size_t offset = 0;
    for (;;) {
        auto sep = reply.find('|', offset);
        fields.push_back(reply.substr(offset, sep == std::string::npos ? sep : sep - offset));
        if (sep == std::string::npos)
            break;
        offset = sep + 1;
    }
    if (fields.size() != 7 || fields[0] != "1" || fields[1] != narrowAscii(id))
        fail("No valid selection or bridge receipt");
    return {decodeHex(fields[2]), decodeHex(fields[3]), decodeHex(fields[4]), decodeHex(fields[5]),
            decodeHex(fields[6])};
}
Com<IUIAutomationElement> automationRoot(HWND h, Com<IUIAutomation>& api) {
    IUIAutomation* raw = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                                __uuidof(IUIAutomation), reinterpret_cast<void**>(&raw))))
        fail("Windows UI Automation unavailable");
    api.reset(raw);
    IUIAutomationElement* root = nullptr;
    if (FAILED(api->ElementFromHandle(h, &root)) || !root)
        fail("Host accessibility tree unavailable");
    return Com<IUIAutomationElement>(root);
}
bool hasMarker(IUIAutomation* api, IUIAutomationElement* root, const wstring& label) {
    Value name;
    name.vt = VT_BSTR;
    name.bstrVal = SysAllocString(label.c_str());
    IUIAutomationCondition* cond = nullptr;
    if (FAILED(api->CreatePropertyCondition(UIA_NamePropertyId, name, &cond)))
        return false;
    Com<IUIAutomationCondition> condition(cond);
    IUIAutomationElement* found = nullptr;
    HRESULT hr = root->FindFirst(TreeScope_Descendants, cond, &found);
    Com<IUIAutomationElement> element(found);
    return SUCCEEDED(hr) && found;
}
Selection codeRequest(HWND h, const wstring& command, const wstring& token) {
    wchar_t local[32768]{};
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", local, std::size(local)))
        fail("Local profile unavailable");
    fs::path dir = fs::path(local) / L"VoiceReview" / L"CodeBridge";
    if (!fs::exists(dir))
        fail("VS Code bridge unavailable");
    Com<IUIAutomation> api;
    auto root = automationRoot(h, api);
    for (const auto& file : fs::directory_iterator(dir)) {
        auto epoch = file.path().filename().wstring();
        if (epoch.size() != 32 ||
            !std::all_of(epoch.begin(), epoch.end(), [](wchar_t c) { return iswxdigit(c) != 0; }))
            continue;
        if (command != L"capture" && command != L"document" && command != L"highlights" && command != L"locate" &&
            !token.starts_with(L"vsc." + epoch + L"."))
            continue;
        wstring pipeName = L"\\\\.\\pipe\\VoiceReviewCode-" + epoch;
        if (!WaitNamedPipeW(pipeName.c_str(), 1))
            continue;
        if (!hasMarker(api.get(), root.get(), L"VoiceReview 1.1 " + epoch))
            continue;
        std::ifstream stream(file.path(), std::ios::binary);
        std::array<char, 64> code{};
        if (!stream.read(code.data(), code.size()) || stream.get() != '\n' || stream.get() != '2')
            continue;
        wstring secret(code.begin(), code.end());
        return exchange(L"VoiceReviewCode-" + epoch, pid(h), false, epoch, command, token, secret);
    }
    fail("VS Code bridge unavailable");
}
Selection matlab(HWND h, const wchar_t* command = L"capture", const wstring& argument = {}) {
    wchar_t title[1024]{};
    GetWindowTextW(h, title, 1024);
    if (!lower(title).starts_with(L"matlab r"))
        fail("Select text in the docked MATLAB desktop editor");
    const DWORD desktop = pid(h);
    struct View {
        HWND bound;
        DWORD process;
        bool extra{};
    } view{h, desktop, false};
    EnumWindows(
        [](HWND w, LPARAM raw) -> BOOL {
            auto& v = *reinterpret_cast<View*>(raw);
            if (w == v.bound || !IsWindowVisible(w) || pid(w) != v.process || !GetWindowTextLengthW(w))
                return TRUE;
            if (cls(w) == cls(v.bound)) {
                v.extra = true;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&view));
    if (view.extra)
        fail("More than one MATLAB desktop view is visible; dock the editor");
    const auto desktopAncestors = lineage(desktop);
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW(L"\\\\.\\pipe\\VoiceReviewMatlab-*", &data);
    if (find == INVALID_HANDLE_VALUE)
        fail("Enable voice_review_bridge in this MATLAB desktop");
    DWORD owner = 0;
    do {
        wstring id = data.cFileName;
        constexpr wchar_t prefix[] = L"VoiceReviewMatlab-";
        if (!id.starts_with(prefix))
            continue;
        id.erase(0, std::size(prefix) - 1);
        if (id.empty() || id.size() > 10 || !std::all_of(id.begin(), id.end(), iswdigit))
            continue;
        DWORD engine = static_cast<DWORD>(std::stoull(id));
        if (lower(fs::path(imagePath(engine)).filename().wstring()) != L"matlab.exe")
            continue;
        const auto engineAncestors = lineage(engine);
        if (std::find(desktopAncestors.begin(), desktopAncestors.end(), engine) ==
                desktopAncestors.end() &&
            std::find(engineAncestors.begin(), engineAncestors.end(), desktop) == engineAncestors.end())
            continue;
        if (owner && owner != engine) {
            FindClose(find);
            fail("Multiple MATLAB bridges match the desktop");
        }
        owner = engine;
    } while (FindNextFileW(find, &data));
    FindClose(find);
    if (!owner)
        fail("No named bridge belongs to this MATLAB desktop");
    auto key = std::to_wstring(owner);
    auto result = exchange(L"VoiceReviewMatlab-" + key, owner, true, key, command, argument);
    if (!result.token.empty()) {
        auto stamp = savedFileStamp(result.path);
        result.token = stamp.empty() ? wstring() : L"src2.m." + stamp + L"." + result.token;
    }
    return result;
}
