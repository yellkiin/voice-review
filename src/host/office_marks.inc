// Office supplies screen geometry for the displayed native view. The saved file generation and
// coordinates identify the original occurrence even when several excerpts are identical.
std::vector<long> coordinates(const wstring& token, const wstring& prefix, size_t count) {
    if (!token.starts_with(prefix))
        return {};
    std::vector<long> values;
    std::wistringstream stream(token.substr(prefix.size()));
    long n;
    while (stream >> n && n >= 0) {
        values.push_back(n);
        if (stream.eof())
            break;
        if (stream.get() != L'.')
            return {};
    }
    return values.size() == count && stream.eof() ? values : std::vector<long>{};
}
Value officeView(HWND target, wchar_t kind) {
    if (kind == L'w')
        return officeWindow(target, L"_WwG", L"Word.Application");
    if (kind == L'x')
        return officeWindow(target, L"EXCEL7", L"Excel.Application");
    return officeWindow(target, L"paneClassDC", L"PowerPoint.Application");
}
bool sheetMatches(const Value& sheet, const wstring& location) {
    auto cut = location.rfind(L'!');
    return cut != wstring::npos && location.substr(0, cut) == str(sheet, L"Name");
}

Value wordRange(const Value& doc, long a, long b) {
    auto range = prop(doc, L"Content");
    method(range, L"SetRange", {a, b});
    return range;
}
// Word's GetPoint measures a document Range without selecting it. All rectangles in a
// frame share one scratch Range; SetRange sets absolute offsets before each measurement.
class WordLineGeometry {
    const Value& window_;
    Value range_;
    DISPID setRange_, getPoint_, visible_;
    long firstStart_{}, firstEnd_{};
    std::vector<WordLine>* lines_;

    static DISPID member(const Value& object, const wchar_t* name) {
        auto key = const_cast<wchar_t*>(name);
        DISPID id = DISPID_UNKNOWN;
        object.object()->GetIDsOfNames(IID_NULL, &key, 1, LOCALE_USER_DEFAULT, &id);
        return id;
    }
    static bool invoke(const Value& object, DISPID id, WORD flags, DISPPARAMS& args,
                       Value* out = nullptr) {
        EXCEPINFO error{};
        auto hr = object.object()->Invoke(id, IID_NULL, LOCALE_USER_DEFAULT, flags, &args, out, &error,
                                          nullptr);
        SysFreeString(error.bstrSource);
        SysFreeString(error.bstrDescription);
        SysFreeString(error.bstrHelpFile);
        return SUCCEEDED(hr);
    }
    bool position(long a, long b) {
        Value ends[]{Value(b), Value(a)};
        DISPPARAMS args{ends, nullptr, 2, 0};
        return invoke(range_, setRange_, DISPATCH_METHOD, args);
    }
    bool box(RECT& rect) {
        long x{}, y{}, width{}, height{};
        VARIANTARG args[5]{};
        // Borrow the Range dispatch for the synchronous Invoke.
        args[0].vt = VT_DISPATCH;
        args[0].pdispVal = range_.object();
        long* outputs[] = {&height, &width, &y, &x};
        for (int i = 0; i < 4; ++i) {
            args[i + 1].vt = VT_BYREF | VT_I4;
            args[i + 1].plVal = outputs[i];
        }
        DISPPARAMS parameters{args, nullptr, 5, 0};
        if (!invoke(window_, getPoint_, DISPATCH_METHOD, parameters) || width <= 0 || height <= 0)
            return false;
        rect = {x, y, x + width, y + height};
        return true;
    }
    bool offscreen() {
        DISPPARAMS empty{};
        Value visible;
        return visible_ != DISPID_UNKNOWN &&
               invoke(range_, visible_, DISPATCH_PROPERTYGET, empty, &visible) && visible.number() == 0;
    }

  public:
    WordLineGeometry(const Value& window, const Value& document, std::vector<WordLine>* lines)
        : window_(window), range_(prop(document, L"Content")), setRange_(member(range_, L"SetRange")),
          getPoint_(member(window, L"GetPoint")), visible_(member(range_, L"TextVisibleOnScreen")),
          lines_(lines) {}
    void append(long a, long b, std::vector<RECT>& boxes, int& budget, const std::stop_token& cancel) {
        if (a >= b || budget-- <= 0 || cancel.stop_requested() || !position(a, b))
            return;
        RECT whole{}, first{};
        if (box(whole)) {
            if (b - a == 1 || (position(a, a + 1) && box(first) && whole.top == first.top &&
                               whole.bottom == first.bottom)) {
                if (boxes.empty()) {
                    firstStart_ = a;
                    firstEnd_ = b;
                }
                boxes.push_back(whole);
                if (lines_)
                    lines_->push_back({a, b, whole});
                return;
            }
        } else if (b - a == 1 || offscreen()) {
            return;
        }
        long middle = a + (b - a) / 2;
        append(a, middle, boxes, budget, cancel);
        append(middle, b, boxes, budget, cancel);
    }
    bool consistent(const std::vector<RECT>& boxes) {
        if (boxes.size() < 2)
            return true;
        RECT current{};
        // A wheel tick can land between native calls. Publish one viewport's
        // rectangles together, including when Word wraps a note over several lines.
        return position(firstStart_, firstEnd_) && box(current) && EqualRect(&boxes.front(), &current);
    }
};
RECT screenBox(const Value& window, long x, long y, long width, long height) {
    auto px = [&](long v) { return prop(window, L"PointsToScreenPixelsX", {v}).number(); };
    auto py = [&](long v) { return prop(window, L"PointsToScreenPixelsY", {v}).number(); };
    return {px(x), py(y), px(x + width), py(y + height)};
}
void excelBoxes(const Value& win, const Value& sheet, const std::vector<long>& pos,
                std::vector<RECT>& out) {
    auto panes = prop(win, L"Panes");
    int count = num(panes, L"Count");
    for (int i = 1; i <= count; ++i) {
        auto pane = prop(panes, L"Item", {i});
        auto visible = prop(pane, L"VisibleRange");
        long row = num(visible, L"Row"), col = num(visible, L"Column");
        long top = std::max(row, pos[0]), left = std::max(col, pos[1]);
        long bottom = std::min(row + num(prop(visible, L"Rows"), L"Count"), pos[0] + pos[2]);
        long right = std::min(col + num(prop(visible, L"Columns"), L"Count"), pos[1] + pos[3]);
        if (top >= bottom || left >= right)
            continue;
        auto cell = prop(prop(sheet, L"Cells"), L"Item", {top, left});
        auto range = prop(cell, L"Resize", {bottom - top, right - left});
        auto box = screenBox(pane, num(range, L"Left"), num(range, L"Top"), num(range, L"Width"),
                             num(range, L"Height"));
        // VBA's RangeFromPoint maps an actual screen pixel back to the active worksheet.
        // Skip covered cells and panes where the workbook uses a different coordinate origin.
        auto hit = prop(win, L"RangeFromPoint", {box.left + 1, box.top + 1});
        if (num(hit, L"Row") == top && num(hit, L"Column") == left)
            out.push_back(box);
    }
}
void slideBoxes(const Value& win, const Value& slide, const std::vector<long>& pos,
                std::vector<RECT>& out) {
    const auto viewType = num(win, L"ViewType");
    if ((viewType != 1 && viewType != 9) || num(slide, L"SlideID") != pos[0])
        return;
    if (!pos[1]) {
        auto setup = prop(prop(win, L"Presentation"), L"PageSetup");
        out.push_back(screenBox(win, 0, 0, num(setup, L"SlideWidth"), 3));
        return;
    }
    auto shapes = prop(slide, L"Shapes");
    const long count = num(shapes, L"Count");
    for (long i = 1; i <= count; ++i) {
        auto shape = prop(shapes, L"Item", {i});
        if (num(shape, L"Id") != pos[1])
            continue;
        if (num(shape, L"Rotation") != 0)
            return;
        if (!pos[2]) {
            out.push_back(screenBox(win, num(shape, L"Left"), num(shape, L"Top"), num(shape, L"Width"),
                                    num(shape, L"Height")));
        } else {
            auto text = prop(prop(shape, L"TextFrame"), L"TextRange");
            auto selected = prop(text, L"Characters", {pos[2], pos[3]});
            auto lines = prop(selected, L"Lines");
            const auto countLines = num(lines, L"Count");
            for (long k = 1; k <= countLines; ++k) {
                auto line = prop(selected, L"Lines", {k, 1});
                out.push_back(screenBox(win, num(line, L"BoundLeft"), num(line, L"BoundTop"),
                                        num(line, L"BoundWidth"), num(line, L"BoundHeight")));
            }
        }
        break;
    }
}
std::vector<RECT> savedOfficeRects(HWND target, const wstring& path, const std::vector<Selection>& notes,
                                   const std::stop_token& cancel, std::vector<WordLine>* lines) {
    std::vector<RECT> result;
    if (lines)
        lines->clear();
    if (!target || !IsWindow(target) || !IsWindowVisible(target) || IsIconic(target) || notes.empty())
        return result;
    auto exe = lower(fs::path(imagePath(pid(target))).filename().wstring());
    wchar_t kind = exe == L"winword.exe"    ? L'w'
                   : exe == L"excel.exe"    ? L'x'
                   : exe == L"powerpnt.exe" ? L'p'
                                            : 0;
    if (!kind)
        return result;
    auto stamp = savedFileStamp(path, cancel);
    if (stamp.empty())
        return result;
    wstring prefix = wstring(L"of2.") + kind + L"." + stamp + L".";
    if (std::none_of(notes.begin(), notes.end(),
                     [&](const Selection& note) { return note.token.starts_with(prefix); }))
        return result;
    auto win = officeView(target, kind);
    auto view = kind == L'w'   ? prop(win, L"Document")
                : kind == L'x' ? prop(win, L"ActiveSheet")
                               : prop(prop(win, L"View"), L"Slide");
    auto doc = kind == L'w' ? view : kind == L'x' ? prop(view, L"Parent") : prop(win, L"Presentation");
    if (lower(docPath(doc)) != lower(fs::path(path).make_preferred().wstring()) || !num(doc, L"Saved"))
        return result;
    std::optional<WordLineGeometry> word;
    if (kind == L'w')
        word.emplace(win, doc, lines);
    for (const auto& n : notes) {
        if (cancel.stop_requested())
            return {};
        auto pos = coordinates(n.token, prefix, kind == L'w' ? 2 : 4);
        if (pos.empty())
            continue;
        try {
            if (kind == L'w') {
                int budget = 128;
                word->append(pos[0], pos[1], result, budget, cancel);
            } else if (kind == L'x') {
                if (sheetMatches(view, n.location))
                    excelBoxes(win, view, pos, result);
            } else
                slideBoxes(win, view, pos, result);
        } catch (const std::runtime_error&) { /* An offscreen range has no screen geometry. */
        }
    }
    if ((word && !word->consistent(result)) || !num(doc, L"Saved") ||
        savedFileStamp(path, cancel) != stamp)
        result.clear();
    return result;
}
bool selectSavedOffice(HWND target, const Selection& original) {
    const auto exe = lower(fs::path(imagePath(pid(target))).filename().wstring());
    wchar_t kind = exe == L"winword.exe"    ? L'w'
                   : exe == L"excel.exe"    ? L'x'
                   : exe == L"powerpnt.exe" ? L'p'
                                            : 0;
    if (!kind)
        return false;
    auto stamp = savedFileStamp(original.path);
    if (stamp.empty())
        return false;
    auto pos =
        coordinates(original.token, wstring(L"of2.") + kind + L"." + stamp + L".", kind == L'w' ? 2 : 4);
    if (pos.empty())
        return false;
    auto win = officeView(target, kind);
    auto doc = kind == L'w'   ? prop(win, L"Document")
               : kind == L'x' ? prop(prop(win, L"ActiveSheet"), L"Parent")
                              : prop(win, L"Presentation");
    if (lower(docPath(doc)) != lower(fs::path(original.path).make_preferred().wstring()) ||
        !num(doc, L"Saved"))
        return false;
    method(win, L"Activate");
    if (kind == L'w')
        method(wordRange(doc, pos[0], pos[1]), L"Select");
    else if (kind == L'x') {
        auto sheets = prop(doc, L"Worksheets");
        for (long i = 1, count = num(sheets, L"Count"); i <= count; ++i) {
            auto sheet = prop(sheets, L"Item", {i});
            if (!sheetMatches(sheet, original.location))
                continue;
            auto cell = prop(prop(sheet, L"Cells"), L"Item", {pos[0], pos[1]});
            auto range = prop(cell, L"Resize", {pos[2], pos[3]});
            method(sheet, L"Activate");
            method(range, L"Select");
            break;
        }
    } else {
        auto slide = method(prop(doc, L"Slides"), L"FindBySlideID", {pos[0]});
        method(prop(win, L"View"), L"GotoSlide", {num(slide, L"SlideIndex")});
        if (!pos[1])
            method(slide, L"Select");
        else {
            auto shapes = prop(slide, L"Shapes");
            for (long i = 1, count = num(shapes, L"Count"); i <= count; ++i) {
                auto shape = prop(shapes, L"Item", {i});
                if (num(shape, L"Id") != pos[1])
                    continue;
                if (!pos[2])
                    method(shape, L"Select");
                else
                    method(prop(prop(prop(shape, L"TextFrame"), L"TextRange"), L"Characters",
                                {pos[2], pos[3]}),
                           L"Select");
                break;
            }
        }
    }
    auto read = captureSelection(target);
    return read.token == original.token && read.location == original.location;
}
