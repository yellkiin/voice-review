#include "hosts.hpp"
#include <oleacc.h>
#include <oleauto.h>
#include <uiautomation.h>
#include <tlhelp32.h>
#include <wincrypt.h>
#include <algorithm>
#include <array>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace voice {
namespace {
using std::wstring;
namespace fs = std::filesystem;
[[noreturn]] void fail(const char* message) {
    throw std::runtime_error(message);
}
template <class T> struct Release {
    void operator()(T* p) const {
        if (p)
            p->Release();
    }
};
template <class T> using Com = std::unique_ptr<T, Release<T>>;
struct Apartment {
    HRESULT status = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    Apartment() {
        if (FAILED(status) && status != RPC_E_CHANGED_MODE)
            fail("COM initialization failed");
    }
    ~Apartment() {
        if (SUCCEEDED(status))
            CoUninitialize();
    }
};
struct Value : VARIANT {
    Value() {
        VariantInit(this);
    }
    explicit Value(long v) : Value() {
        vt = VT_I4;
        lVal = v;
    }
    Value(const Value& other) : Value() {
        if (FAILED(VariantCopy(this, const_cast<Value*>(&other))))
            fail("Office value unavailable");
    }
    Value(Value&& other) noexcept : VARIANT(other) {
        VariantInit(&other);
    }
    ~Value() {
        VariantClear(this);
    }
    IDispatch* object() const {
        if (vt != VT_DISPATCH || !pdispVal)
            fail("Unsupported host selection");
        return pdispVal;
    }
    wstring string() const {
        return vt == VT_BSTR && bstrVal ? wstring(bstrVal, SysStringLen(bstrVal)) : wstring();
    }
    long number() const {
        Value out;
        if (FAILED(VariantChangeType(&out, const_cast<Value*>(this), 0, VT_I4)))
            fail("Native host coordinate unavailable");
        return out.lVal;
    }
};
Value prop(IDispatch* object, const wchar_t* name, std::initializer_list<long> indices = {},
           WORD flags = DISPATCH_PROPERTYGET) {
    DISPID id;
    auto key = const_cast<wchar_t*>(name);
    const std::string label(name, name + wcslen(name));
    if (!object || FAILED(object->GetIDsOfNames(IID_NULL, &key, 1, LOCALE_USER_DEFAULT, &id)))
        throw std::runtime_error("Host property unavailable: " + label);
    std::vector<Value> args;
    for (auto it = indices.end(); it != indices.begin();)
        args.emplace_back(*--it);
    DISPPARAMS parameters{args.data(), nullptr, static_cast<UINT>(args.size()), 0};
    Value result;
    EXCEPINFO error{};
    HRESULT status =
        object->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, flags, &parameters, &result, &error, nullptr);
    if (status == DISP_E_MEMBERNOTFOUND)
        status = object->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &parameters, &result,
                                &error, nullptr);
    SysFreeString(error.bstrSource);
    SysFreeString(error.bstrDescription);
    SysFreeString(error.bstrHelpFile);
    if (FAILED(status))
        throw std::runtime_error("Host could not read " + label + " (" +
                                 std::to_string(static_cast<unsigned long>(status)) + ")");
    return result;
}
Value method(const Value& obj, const wchar_t* name, std::initializer_list<long> args = {}) {
    return prop(obj.object(), name, args, DISPATCH_METHOD);
}
Value prop(const Value& obj, const wchar_t* name, std::initializer_list<long> args = {}) {
    return prop(obj.object(), name, args);
}
wstring handleStamp(HANDLE file) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file, &info))
        return {};
    std::wostringstream out;
    out << std::hex << info.dwVolumeSerialNumber << '-' << info.nFileIndexHigh << '-'
        << info.nFileIndexLow << '-' << info.ftLastWriteTime.dwHighDateTime << '-'
        << info.ftLastWriteTime.dwLowDateTime << '-' << info.nFileSizeHigh << '-' << info.nFileSizeLow;
    return out.str();
}
wstring savedFileStamp(const wstring& path, std::stop_token cancel = {}) {
    struct Reader {
        HANDLE file;
        HCRYPTPROV provider{};
        HCRYPTHASH hash{};
        ~Reader() {
            if (hash)
                CryptDestroyHash(hash);
            if (provider)
                CryptReleaseContext(provider, 0);
            if (file != INVALID_HANDLE_VALUE)
                CloseHandle(file);
        }
    } reader{CreateFileW(path.c_str(), GENERIC_READ,
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_FLAG_SEQUENTIAL_SCAN, nullptr)};
    if (reader.file == INVALID_HANDLE_VALUE)
        return {};
    auto stamp = handleStamp(reader.file);
    if (stamp.empty())
        return {};
    FILE_BASIC_INFO basic{};
    bool cacheable = GetFileInformationByHandleEx(reader.file, FileBasicInfo, &basic, sizeof(basic)) &&
                     basic.ChangeTime.QuadPart != 0;
    struct Entry {
        wstring generation, signature;
    };
    static std::mutex mutex;
    static std::vector<Entry> cache;
    auto generation = stamp + L":" + std::to_wstring(basic.ChangeTime.QuadPart);
    if (cacheable) {
        std::lock_guard guard(mutex);
        for (const auto& e : cache)
            if (e.generation == generation)
                return e.signature;
    }
    if (!CryptAcquireContextW(&reader.provider, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) ||
        !CryptCreateHash(reader.provider, CALG_SHA_256, 0, 0, &reader.hash))
        return {};
    std::array<BYTE, 65536> buffer;
    DWORD read{};
    for (;;) {
        if (cancel.stop_requested() ||
            !ReadFile(reader.file, buffer.data(), buffer.size(), &read, nullptr))
            return {};
        if (!read)
            break;
        if (!CryptHashData(reader.hash, buffer.data(), read, 0))
            return {};
    }
    FILE_BASIC_INFO end{};
    if (handleStamp(reader.file) != stamp ||
        (cacheable && (!GetFileInformationByHandleEx(reader.file, FileBasicInfo, &end, sizeof(end)) ||
                       end.ChangeTime.QuadPart != basic.ChangeTime.QuadPart)))
        return {};
    std::array<BYTE, 32> digest{};
    DWORD size = digest.size();
    if (!CryptGetHashParam(reader.hash, HP_HASHVAL, digest.data(), &size, 0) || size != digest.size())
        return {};
    constexpr wchar_t hex[] = L"0123456789abcdef";
    wstring signature = stamp + L"-";
    for (auto b : digest) {
        signature += hex[b >> 4];
        signature += hex[b & 15];
    }
    if (cacheable) {
        std::lock_guard guard(mutex);
        if (cache.size() == 32)
            cache.erase(cache.begin());
        cache.push_back({generation, signature});
    }
    return signature;
}
wstring str(const Value& obj, const wchar_t* name) {
    return prop(obj, name).string();
}
long num(const Value& obj, const wchar_t* name) {
    return prop(obj, name).number();
}
wstring cls(HWND h) {
    wchar_t buf[256]{};
    GetClassNameW(h, buf, 256);
    return buf;
}
wstring lower(wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), towlower);
    return s;
}
DWORD pid(HWND h) {
    DWORD result = 0;
    GetWindowThreadProcessId(h, &result);
    return result;
}
wstring imagePath(DWORD id) {
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, id);
    wchar_t path[32768]{};
    DWORD length = std::size(path);
    bool ok = proc && QueryFullProcessImageNameW(proc, 0, path, &length);
    if (proc)
        CloseHandle(proc);
    return ok ? wstring(path, length) : wstring();
}
bool matches(const Value& win, HWND h) {
    try {
        auto raw = static_cast<ULONG>(num(win, L"HWND"));
        if (raw != 0 && GetAncestor(reinterpret_cast<HWND>(static_cast<ULONG_PTR>(raw)), GA_ROOT) == h)
            return true;
    } catch (const std::runtime_error&) {
    }
    IOleWindow* raw = nullptr;
    if (FAILED(win.object()->QueryInterface(IID_IOleWindow, reinterpret_cast<void**>(&raw))))
        return false;
    Com<IOleWindow> native(raw);
    HWND handle = nullptr;
    return SUCCEEDED(native->GetWindow(&handle)) && handle && GetAncestor(handle, GA_ROOT) == h;
}
bool documentWindow(const Value& value) {
    ITypeInfo* ti = nullptr;
    if (FAILED(value.object()->GetTypeInfo(0, LOCALE_USER_DEFAULT, &ti)))
        return false;
    Com<ITypeInfo> info(ti);
    BSTR name = nullptr;
    if (FAILED(info->GetDocumentation(MEMBERID_NIL, &name, nullptr, nullptr, nullptr)))
        return false;
    auto type = lower(wstring(name, SysStringLen(name)));
    SysFreeString(name);
    return type == L"documentwindow" || type == L"_documentwindow";
}
wstring docPath(const Value& doc) {
    if (str(doc, L"Path").empty())
        fail("Save the document to a local file first");
    auto path = str(doc, L"FullName");
    if (!fs::path(path).is_absolute())
        fail("Local file identity unavailable");
    return path;
}
wstring cut(wstring text) {
    if (text.size() > 8192) {
        size_t n = 8192;
        if (text[n - 1] >= 0xD800 && text[n - 1] <= 0xDBFF)
            --n;
        text.resize(n);
        text += L"…";
    }
    return text;
}
typedef std::vector<HWND> Windows;
BOOL CALLBACK addChild(HWND h, LPARAM data) {
    reinterpret_cast<Windows*>(data)->push_back(h);
    return TRUE;
}
Value running(const wchar_t* progid) {
    CLSID id;
    IUnknown* raw = nullptr;
    if (FAILED(CLSIDFromProgID(progid, &id)) || FAILED(GetActiveObject(id, nullptr, &raw)))
        fail("No matching running Office window");
    Com<IUnknown> unk(raw);
    Value out;
    if (FAILED(unk->QueryInterface(IID_IDispatch, reinterpret_cast<void**>(&out.pdispVal))))
        fail("Host automation unavailable");
    out.vt = VT_DISPATCH;
    return out;
}
Value officeWindow(HWND target, const wchar_t* childClass, const wchar_t* progid) {
    Windows windows;
    EnumChildWindows(target, addChild, reinterpret_cast<LPARAM>(&windows));
    for (HWND child : windows) {
        const auto kind = cls(child);
        if (kind != childClass && !(wstring(progid) == L"PowerPoint.Application" && kind == L"mdiClass"))
            continue;
        Value native;
        if (FAILED(AccessibleObjectFromWindow(child, OBJID_NATIVEOM, IID_IDispatch,
                                              reinterpret_cast<void**>(&native.pdispVal))))
            continue;
        native.vt = VT_DISPATCH;
        if (wstring(progid) == L"PowerPoint.Application" && documentWindow(native))
            return native;
        try {
            if (matches(native, target))
                return native;
        } catch (const std::runtime_error&) {
        }
        try {
            auto win = prop(prop(native, L"Application"), L"ActiveWindow");
            if (matches(win, target))
                return win;
        } catch (const std::runtime_error&) {
        }
    }
    auto app = running(progid);
    if (wstring(progid) == L"PowerPoint.Application" && matches(app, target))
        return prop(app, L"ActiveWindow");
    auto wins = prop(app, L"Windows");
    for (long i = 1, count = num(wins, L"Count"); i <= count; ++i) {
        auto win = prop(wins, L"Item", {i});
        if (matches(win, target))
            return win;
    }
    fail("The supplied HWND does not own the selected Office document");
}
wstring officeToken(wchar_t kind, const Value& doc, const wstring& path,
                    std::initializer_list<long> coordinates) {
    if (!num(doc, L"Saved"))
        return {};
    auto stamp = savedFileStamp(path);
    if (stamp.empty())
        return {};
    wstring result = wstring(L"of2.") + kind + L"." + stamp;
    for (auto n : coordinates)
        result += L"." + std::to_wstring(n);
    return result;
}
Selection word(HWND h) {
    auto win = officeWindow(h, L"_WwG", L"Word.Application");
    auto sel = prop(win, L"Selection");
    auto range = prop(sel, L"Range");
    long a = num(range, L"Start"), b = num(range, L"End"), story = num(range, L"StoryType");
    if (story != 1 || a >= b || num(sel, L"Type") != 2)
        fail("Select ordinary Word body text");
    auto doc = prop(range, L"Document");
    auto path = docPath(doc);
    return {path, L"Microsoft Word", L"正文 [" + std::to_wstring(a) + L", " + std::to_wstring(b) + L")",
            cut(str(range, L"Text")), officeToken(L'w', doc, path, {a, b})};
}
Selection excel(HWND h) {
    auto win = officeWindow(h, L"EXCEL7", L"Excel.Application");
    auto range = prop(win, L"Selection");
    if (num(prop(range, L"Areas"), L"Count") != 1)
        fail("Select one continuous Excel range");
    auto sheet = prop(range, L"Worksheet");
    auto cells = prop(range, L"Cells");
    long rows = num(prop(range, L"Rows"), L"Count"), cols = num(prop(range, L"Columns"), L"Count");
    wstring quote;
    long shown = 0;
    for (long r = 1; r <= rows && shown < 16; ++r) {
        if (r > 1)
            quote += L"\n";
        for (long c = 1; c <= cols && shown < 16; ++c, ++shown) {
            if (c > 1)
                quote += L"\t";
            quote += cut(str(prop(cells, L"Item", {r, c}), L"Text"));
        }
    }
    if (static_cast<long long>(rows) * cols > shown)
        quote += L" …";
    if (quote.empty())
        quote = L"（空白单元格）";
    auto doc = prop(sheet, L"Parent");
    auto path = docPath(doc);
    return {path, L"Microsoft Excel", str(sheet, L"Name") + L"!" + str(range, L"Address"), cut(quote),
            officeToken(L'x', doc, path, {num(range, L"Row"), num(range, L"Column"), rows, cols})};
}
Selection powerpoint(HWND h) {
    auto win = officeWindow(h, L"paneClassDC", L"PowerPoint.Application");
    auto sel = prop(win, L"Selection");
    const auto type = num(sel, L"Type");
    wstring where, quote;
    long slideId = 0, shapeId = 0, start = 0, length = 0;
    if (type == 1) {
        auto slides = prop(sel, L"SlideRange");
        if (num(slides, L"Count") != 1)
            fail("Select one PowerPoint slide");
        slideId = num(slides, L"SlideID");
        where = L"幻灯片 ID " + std::to_wstring(slideId);
        quote = where;
    } else if (type == 2 || type == 3) {
        auto shapes = prop(sel, L"ShapeRange");
        if (num(shapes, L"Count") != 1)
            fail("Select one shape or a text range");
        auto shape = prop(shapes, L"Item", {1});
        auto slide = prop(shape, L"Parent");
        slideId = num(slide, L"SlideID");
        shapeId = num(shape, L"Id");
        where = L"幻灯片 ID " + std::to_wstring(slideId) + L" · 形状 ID " + std::to_wstring(shapeId);
        if (type == 3) {
            auto text = prop(sel, L"TextRange");
            auto a = num(text, L"Start"), n = num(text, L"Length");
            start = a;
            length = n;
            if (n <= 0)
                fail("Select PowerPoint text");
            where += L" · [" + std::to_wstring(a) + L", " + std::to_wstring(a + n) + L")";
            quote = str(text, L"Text");
        } else {
            quote = str(shape, L"Name");
            if (num(shape, L"HasTextFrame"))
                quote += L" " + str(prop(prop(shape, L"TextFrame"), L"TextRange"), L"Text");
        }
    } else
        fail("Select a PowerPoint slide, shape, or text");
    auto doc = prop(win, L"Presentation");
    auto path = docPath(doc);
    return {path, L"Microsoft PowerPoint", where, cut(quote),
            officeToken(L'p', doc, path, {slideId, shapeId, start, length})};
}
Value visualStudioDocument(HWND h) {
    IRunningObjectTable* raw = nullptr;
    if (FAILED(GetRunningObjectTable(0, &raw)))
        fail("Visual Studio unavailable");
    Com<IRunningObjectTable> rot(raw);
    IEnumMoniker* iter = nullptr;
    if (FAILED(rot->EnumRunning(&iter)))
        fail("Visual Studio unavailable");
    Com<IEnumMoniker> entries(iter);
    IBindCtx* ctx = nullptr;
    if (FAILED(CreateBindCtx(0, &ctx)))
        fail("Visual Studio unavailable");
    Com<IBindCtx> context(ctx);
    const auto suffix = L":" + std::to_wstring(pid(h));
    IMoniker* m = nullptr;
    while (entries->Next(1, &m, nullptr) == S_OK) {
        Com<IMoniker> moniker(m);
        LPOLESTR label = nullptr;
        if (FAILED(moniker->GetDisplayName(context.get(), nullptr, &label)))
            continue;
        wstring name(label);
        CoTaskMemFree(label);
        if (name.find(L"VisualStudio.DTE.") == wstring::npos || !name.ends_with(suffix))
            continue;
        IUnknown* u = nullptr;
        if (FAILED(rot->GetObject(m, &u)))
            continue;
        Com<IUnknown> unk(u);
        Value app;
        if (FAILED(unk->QueryInterface(IID_IDispatch, reinterpret_cast<void**>(&app.pdispVal))))
            continue;
        app.vt = VT_DISPATCH;
        if (!matches(prop(app, L"MainWindow"), h))
            continue;
        return prop(app, L"ActiveDocument");
    }
    fail("No DTE session for this Visual Studio HWND");
}
wstring sourceFile(const Value& document) {
    auto path = str(document, L"FullName");
    if (!fs::path(path).is_absolute())
        fail("Save the source file first");
    return path;
}
Selection visualStudio(HWND h) {
    auto document = visualStudioDocument(h);
    auto sel = prop(document, L"Selection");
    if (num(sel, L"Mode") != 0)
        fail("请在 Visual Studio 中选择一段连续的文字");
    auto quote = str(sel, L"Text");
    if (quote.empty())
        fail("Select source text in Visual Studio");
    auto from = prop(sel, L"TopPoint"), to = prop(sel, L"BottomPoint");
    auto first = std::to_wstring(num(from, L"Line")), a = std::to_wstring(num(from, L"LineCharOffset"));
    auto last = std::to_wstring(num(to, L"Line")), b = std::to_wstring(num(to, L"LineCharOffset"));
    auto path = sourceFile(document);
    auto stamp = num(document, L"Saved") ? savedFileStamp(path) : wstring();
    auto token = stamp.empty() ? wstring()
                               : L"src2.v." + stamp + L"." + first + L"." + a + L"." + last + L"." + b;
    return {path, L"Microsoft Visual Studio", first + L"," + a + L" – " + last + L"," + b, cut(quote),
            token};
}
#include "bridged.inc"
#include "office_marks.inc"
} // namespace
std::wstring fileContentDigest(const std::wstring& path) {
    const auto stamp = savedFileStamp(path);
    return stamp.size() >= 64 ? stamp.substr(stamp.size() - 64) : std::wstring();
}
wstring documentPath(HWND target) {
    if (!target || !IsWindow(target) || GetAncestor(target, GA_ROOT) != target ||
        !IsWindowEnabled(target))
        fail("文档窗口已关闭或暂不可用");
    Apartment apartment;
    const auto process = pid(target);
    const auto exe = lower(fs::path(imagePath(process)).filename().wstring());
    wstring path;
    if (exe == L"winword.exe")
        path = docPath(prop(officeView(target, L'w'), L"Document"));
    else if (exe == L"excel.exe")
        path = docPath(prop(prop(officeView(target, L'x'), L"ActiveSheet"), L"Parent"));
    else if (exe == L"powerpnt.exe")
        path = docPath(prop(officeView(target, L'p'), L"Presentation"));
    else if (exe == L"devenv.exe")
        path = sourceFile(visualStudioDocument(target));
    else if (exe == L"code.exe")
        path = codeRequest(target, L"document", L"").path;
    else if (exe == L"matlab.exe" || exe == L"matlabwindow.exe")
        path = matlab(target, L"document").path;
    else
        return {};
    if (!fs::path(path).is_absolute() || !IsWindow(target) || pid(target) != process)
        fail("当前窗口没有可识别的本地文档");
    return path;
}
Selection captureSelection(HWND target) {
    if (!target || !IsWindow(target) || GetAncestor(target, GA_ROOT) != target ||
        !IsWindowEnabled(target))
        fail("Invalid, blocked or expired host window");
    Apartment apartment;
    const auto process = pid(target);
    const auto exe = lower(fs::path(imagePath(process)).filename().wstring());
    Selection result;
    Selection (*automation)(HWND) = nullptr;
    if (exe == L"winword.exe")
        automation = word;
    else if (exe == L"excel.exe")
        automation = excel;
    else if (exe == L"powerpnt.exe")
        automation = powerpoint;
    else if (exe == L"devenv.exe")
        automation = visualStudio;
    if (automation) {
        result = automation(target);
        auto confirmation = automation(target);
        if (result.path != confirmation.path || result.location != confirmation.location ||
            result.quote != confirmation.quote || result.token != confirmation.token)
            fail("Host selection changed during capture");
    } else if (exe == L"code.exe")
        result = codeRequest(target, L"capture", L"");
    else if (exe == L"matlab.exe" || exe == L"matlabwindow.exe")
        result = matlab(target);
    else
        fail("This editor does not provide an identified selection bridge");
    if (!IsWindow(target) || pid(target) != process || !IsWindowEnabled(target))
        fail("The capture window changed");
    return result;
}
static wstring hexPath(const wstring& path) {
    int size = WideCharToMultiByte(CP_UTF8, 0, path.data(), path.size(), nullptr, 0, nullptr, nullptr);
    std::string bytes(size, 0);
    if (size)
        WideCharToMultiByte(CP_UTF8, 0, path.data(), path.size(), bytes.data(), size, nullptr, nullptr);
    wstring result;
    const wchar_t hex[] = L"0123456789abcdef";
    for (unsigned char b : bytes) {
        result += hex[b >> 4];
        result += hex[b & 15];
    }
    return result;
}
static wstring actOnAnchor(HWND target, const Selection& original, const wchar_t* command) noexcept {
    try {
        if (!target || !IsWindow(target) || !IsWindowEnabled(target) ||
            !original.token.starts_with(L"vsc."))
            return {};
        Apartment apartment;
        if (lower(fs::path(imagePath(pid(target))).filename().wstring()) != L"code.exe")
            return {};
        if (!wcscmp(command, L"candidate") && !original.path.empty())
            return codeRequest(target, L"locate", hexPath(original.path) + L"~" + original.token)
                .location;
        return codeRequest(target, command, original.token).location;
    } catch (...) {
        return {};
    }
}
bool revealVerified(HWND target, const Selection& original) noexcept {
    return actOnAnchor(target, original, L"verify") == L"verified";
}
bool revealCandidate(HWND target, const Selection& original) noexcept {
    return actOnAnchor(target, original, L"candidate") == L"candidate";
}
AnchorState anchorState(HWND target, const Selection& original) noexcept {
    auto receipt = actOnAnchor(target, original, L"state");
    if (receipt == L"verified")
        return AnchorState::Verified;
    if (receipt == L"deleted")
        return AnchorState::Deleted;
    return AnchorState::Unverified;
}
std::vector<RECT> officeHighlightRects(HWND target, const wstring& path,
                                       const std::vector<Selection>& notes, std::stop_token cancel,
                                       std::vector<WordLine>* lines) {
    Apartment apartment;
    return savedOfficeRects(target, path, notes, cancel, lines);
}
bool revealOffice(HWND target, const Selection& original) noexcept {
    try {
        Apartment apartment;
        return target && IsWindowEnabled(target) && selectSavedOffice(target, original);
    } catch (const std::exception&) {
        return false;
    }
}
bool revealSource(HWND target, const Selection& original) noexcept {
    try {
        if (!target || !IsWindowEnabled(target) || original.quote.empty())
            return false;
        Apartment apartment;
        const auto exe = lower(fs::path(imagePath(pid(target))).filename().wstring());
        const bool isMatlab = exe == L"matlab.exe" || exe == L"matlabwindow.exe";
        if (!isMatlab && exe != L"devenv.exe")
            return false;
        auto path = fs::path(original.path).make_preferred().wstring();
        auto stamp = savedFileStamp(path);
        const wstring prefix = (isMatlab ? L"src2.m." : L"src2.v.") + stamp + L".";
        if (stamp.empty() || !original.token.starts_with(prefix))
            return false;
        if (isMatlab) {
            const auto payload = hexPath(path) + L"~" + original.token.substr(prefix.size());
            const auto result = matlab(target, L"locate", payload);
            return lower(result.path) == lower(path) && result.token == original.token &&
                   result.quote == original.quote;
        }
        auto doc = visualStudioDocument(target);
        if (lower(sourceFile(doc)) != lower(path) || !num(doc, L"Saved"))
            return false;
        auto coords = coordinates(original.token, prefix, 4);
        if (coords.size() != 4 ||
            std::any_of(coords.begin(), coords.end(), [](long i) { return i < 1; }))
            return false;
        auto sel = prop(doc, L"Selection");
        auto start = prop(prop(sel, L"TopPoint"), L"CreateEditPoint");
        auto end = prop(prop(sel, L"BottomPoint"), L"CreateEditPoint");
        method(start, L"MoveToLineAndOffset", {coords[0], coords[1]});
        method(end, L"MoveToLineAndOffset", {coords[2], coords[3]});
        const auto count = num(end, L"AbsoluteCharOffset") - num(start, L"AbsoluteCharOffset");
        if (count <= 0 || cut(method(start, L"GetText", {count}).string()) != original.quote ||
            !num(doc, L"Saved") || savedFileStamp(path) != stamp)
            return false;
        method(doc, L"Activate");
        method(sel, L"MoveToLineAndOffset", {coords[0], coords[1], 0});
        method(sel, L"MoveToLineAndOffset", {coords[2], coords[3], -1});
        const auto result = visualStudio(target);
        return result.token == original.token && result.quote == original.quote;
    } catch (const std::exception&) {
        return false;
    }
}
int setCodeHighlights(HWND target, const wstring& path, const std::vector<Selection>& notes) {
    Apartment apartment;
    if (!target || lower(fs::path(imagePath(pid(target))).filename().wstring()) != L"code.exe")
        return 0;
    wstring request = hexPath(path);
    for (auto& n : notes)
        if (n.token.starts_with(L"vsc."))
            request += L"~" + n.token;
    return std::stoi(codeRequest(target, L"highlights", request).location);
}
} // namespace voice
