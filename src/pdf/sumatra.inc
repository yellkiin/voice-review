// The native reader owns rendering, scrolling and text selection. PDFium only exchanges
// annotation geometry with the project-owned review copy.
namespace {
std::mutex nativePdfEditLock;
struct AnnotCloser {
    void operator()(FPDF_ANNOTATION a) const {
        api().FPDFPage_CloseAnnot(a);
    }
};
struct PageCloser {
    void operator()(FPDF_PAGE p) const {
        api().FPDF_ClosePage(p);
    }
};
using Annot = std::unique_ptr<std::remove_pointer_t<FPDF_ANNOTATION>, AnnotCloser>;
using PageHandle = std::unique_ptr<std::remove_pointer_t<FPDF_PAGE>, PageCloser>;
Annot getAnnot(FPDF_PAGE page, int i) {
    return Annot(api().FPDFPage_GetAnnot(page, i));
}
QString annotString(FPDF_ANNOTATION a, const char* key) {
    auto count = api().FPDFAnnot_GetStringValue(a, key, nullptr, 0);
    if (count < 4)
        return {};
    QList<unsigned short> data(count / 2);
    api().FPDFAnnot_GetStringValue(a, key, data.data(), count);
    return QString::fromUtf16(reinterpret_cast<const char16_t*>(data.data()), data.size() - 1);
}
QString geometryKey(const Quads& marks) {
    QJsonArray rows;
    for (auto it = marks.cbegin(); it != marks.cend(); ++it)
        for (auto q : it.value())
            rows.append(QJsonArray{it.key(), q.x1, q.y1, q.x2, q.y2, q.x3, q.y3, q.x4, q.y4});
    return QString::fromLatin1(
        QJsonDocument(rows)
            .toJson(QJsonDocument::Compact)
            .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}
Quads annotationQuads(const voice::Selection& note, const QString& digest, FPDF_DOCUMENT doc) {
    auto parts = QString::fromStdWString(note.token).split('/');
    if (parts.size() < 3 || parts[1] != digest)
        return {};
    Quads out;
    const int pages = api().FPDF_GetPageCount(doc);
    if (parts[0] == "sum1" && parts.size() == 3) {
        auto rows = QJsonDocument::fromJson(
                        QByteArray::fromBase64(parts[2].toLatin1(), QByteArray::Base64UrlEncoding))
                        .array();
        for (const auto& value : rows) {
            const auto row = value.toArray();
            if (row.size() != 9 || row[0].toInt(-1) < 0 || row[0].toInt() >= pages)
                return {};
            for (const auto& coord : row)
                if (!coord.isDouble() || !std::isfinite(coord.toDouble()))
                    return {};
            auto f = [&](int n) { return float(row[n].toDouble()); };
            out[row[0].toInt()].append({f(1), f(2), f(3), f(4), f(5), f(6), f(7), f(8)});
        }
        return out;
    }
    bool ok;
    int n = parts[2].toInt(&ok);
    if (!ok || n < 0 || n >= pages)
        return {};
    Page page(doc, n);
    if (parts[0] == "pdf1" && parts.size() == 5) {
        Range r{n, parts[3].toInt(), parts[4].toInt()};
        if (!page.text || note.quote.empty() || page.quote(r).toStdWString() != note.quote)
            return {};
        const int count = api().FPDFText_CountRects(page.text, r.first, r.last - r.first);
        for (int i = 0; i < count; ++i) {
            double l, t, rr, b;
            if (api().FPDFText_GetRect(page.text, i, &l, &t, &rr, &b))
                out[n].append(
                    {float(l), float(t), float(rr), float(t), float(l), float(b), float(rr), float(b)});
        }
    } else if (parts[0] == "pdf1r" && parts.size() == 4) {
        auto v = parts[3].split(',');
        if (v.size() != 4)
            return {};
        double x1, y1, x2, y2, x3, y3, x4, y4;
        auto point = [&](int x, int y, double* xx, double* yy) {
            return api().FPDF_DeviceToPage(page.handle, 0, 0, Region::units, Region::units, 0,
                                           v[x].toInt(), v[y].toInt(), xx, yy);
        };
        if (point(0, 1, &x1, &y1) && point(2, 1, &x2, &y2) && point(0, 3, &x3, &y3) &&
            point(2, 3, &x4, &y4))
            out[n].append({float(x1), float(y1), float(x2), float(y2), float(x3), float(y3), float(x4),
                           float(y4)});
    }
    return out;
}
struct CaptureMark {
    int page, index;
    QList<FS_QUADPOINTSF> quads;
    QString text;
};
QList<CaptureMark> captureMarks(FPDF_DOCUMENT doc) {
    QList<CaptureMark> found;
    for (int n = 0; n < api().FPDF_GetPageCount(doc); ++n) {
        PageHandle pg(api().FPDF_LoadPage(doc, n));
        if (!pg)
            throw std::runtime_error("无法读取审阅副本的页面。");
        for (int i = 0; i < api().FPDFPage_GetAnnotCount(pg.get()); ++i) {
            auto a = getAnnot(pg.get(), i);
            if (!a || api().FPDFAnnot_GetSubtype(a.get()) != FPDF_ANNOT_UNDERLINE ||
                annotString(a.get(), "T") != "VoiceReview Capture")
                continue;
            CaptureMark mark{n, i, {}, annotString(a.get(), "Contents")};
            for (size_t j = 0; j < api().FPDFAnnot_CountAttachmentPoints(a.get()); ++j) {
                FS_QUADPOINTSF q{};
                if (!api().FPDFAnnot_GetAttachmentPoints(a.get(), j, &q))
                    throw std::runtime_error("无法读取 SumatraPDF 的选区坐标。");
                mark.quads.append(q);
            }
            if (!mark.quads.empty())
                found.append(mark);
        }
    }
    return found;
}
QString candidateKey(const CaptureMark& mark) {
    return geometryKey({{mark.page, mark.quads}}) + '|' + mark.text;
}
QString originalExcerpt(const QString& source, const QString& working, const Quads& quads,
                        const QString& selected) {
    Document original(source, false), mirror(working, false);
    const int count = api().FPDF_GetPageCount(original.pdf);
    if (count != api().FPDF_GetPageCount(mirror.pdf))
        throw std::runtime_error("审阅副本的页数已变化，请重新建立副本。");
    QStringList lines;
    for (auto it = quads.cbegin(); it != quads.cend(); ++it) {
        if (it.key() < 0 || it.key() >= count)
            throw std::runtime_error("原文中没有这张 PDF 页。");
        Page a(original.pdf, it.key()), b(mirror.pdf, it.key());
        const double w = api().FPDF_GetPageWidthF(a.handle), h = api().FPDF_GetPageHeightF(a.handle);
        if (w <= 0 || h <= 0 || w != api().FPDF_GetPageWidthF(b.handle) ||
            h != api().FPDF_GetPageHeightF(b.handle) || a.count != b.count)
            throw std::runtime_error("审阅页内容已变化，请重新建立 PDF 副本。");
        // Render the page content without annotations. This also checks image-only regions and rejects
        // a different background, a changed diagram, or a moved duplicate under identical text.
        const double scale = std::min(1.5, 1200. / std::max(w, h));
        const QSize size(std::max(1, qRound(w * scale)), std::max(1, qRound(h * scale)));
        auto bitmap = [&](FPDF_PAGE p) {
            QImage image(size, QImage::Format_RGB32);
            if (image.isNull())
                throw std::runtime_error("内存不足，无法核对选区。");
            image.fill(Qt::white);
            auto bits = api().FPDFBitmap_CreateEx(size.width(), size.height(), FPDFBitmap_BGRx,
                                                  image.bits(), image.bytesPerLine());
            if (!bits)
                throw std::runtime_error("无法核对 PDF 页面。");
            api().FPDF_RenderPageBitmap(bits, p, 0, 0, size.width(), size.height(), 0, 0);
            api().FPDFBitmap_Destroy(bits);
            return image;
        };
        if (bitmap(a.handle) != bitmap(b.handle))
            throw std::runtime_error("所选页与原 PDF 的内容不同，请重新建立副本。");
        for (const auto& q : it.value()) {
            double l = std::min({q.x1, q.x2, q.x3, q.x4}), r = std::max({q.x1, q.x2, q.x3, q.x4});
            double t = std::max({q.y1, q.y2, q.y3, q.y4}), bottom = std::min({q.y1, q.y2, q.y3, q.y4});
            auto bounded = [&](const Page& pg) {
                if (!pg.text)
                    return QString();
                int len = api().FPDFText_GetBoundedText(pg.text, l, t, r, bottom, nullptr, 0);
                if (len <= 0)
                    return QString();
                QList<unsigned short> value(len + 1, 0);
                api().FPDFText_GetBoundedText(pg.text, l, t, r, bottom, value.data(), value.size());
                return QString::fromUtf16(reinterpret_cast<const char16_t*>(value.constData()))
                    .trimmed();
            };
            const auto text = bounded(a);
            if (text != bounded(b))
                throw std::runtime_error("所选文字与原 PDF 不符。");
            lines.append(text);
        }
    }
    // Source and mirror were checked at the same quads with the same engine above.
    // Sumatra reads a selection in glyph order. PDFium's bounding boxes can instead
    // duplicate or reorder superscripts and subscripts covered by adjacent quads.
    auto text = selected.trimmed();
    if (text.isEmpty())
        text = lines.join('\n').trimmed();
    return text.isEmpty() ? QStringLiteral("框选区域") : text;
}
struct PdfWriter : FPDF_FILEWRITE {
    QSaveFile file;
    explicit PdfWriter(const QString& path) : file(path) {
        version = 1;
        WriteBlock = [](FPDF_FILEWRITE* self, const void* buffer, unsigned long size) {
            return int(static_cast<PdfWriter*>(self)->file.write(static_cast<const char*>(buffer),
                                                                 size) == size);
        };
        if (!file.open(QIODevice::WriteOnly))
            throw std::runtime_error("无法创建 PDF 审阅副本。");
    }
};
void addMark(FPDF_PAGE pg, const QList<FS_QUADPOINTSF>& quads, const QString& owner) {
    Annot a(api().FPDFPage_CreateAnnot(pg, FPDF_ANNOT_HIGHLIGHT));
    if (!a || quads.isEmpty())
        throw std::runtime_error("无法写入 PDF 高亮。");
    QRectF rect;
    for (const auto& q : quads) {
        const auto left = std::min({q.x1, q.x2, q.x3, q.x4}), right = std::max({q.x1, q.x2, q.x3, q.x4});
        const auto low = std::min({q.y1, q.y2, q.y3, q.y4}), high = std::max({q.y1, q.y2, q.y3, q.y4});
        rect = rect.united(QRectF(left, low, right - left, high - low));
        if (!api().FPDFAnnot_AppendAttachmentPoints(a.get(), &q))
            throw std::runtime_error("无法写入 PDF 选区。");
    }
    FS_RECTF box{float(rect.left()), float(rect.bottom()), float(rect.right()), float(rect.top())};
    if (!api().FPDFAnnot_SetRect(a.get(), &box) ||
        !api().FPDFAnnot_SetStringValue(a.get(), "VoiceReviewMark", owner.utf16()) ||
        !api().FPDFAnnot_SetColor(a.get(), FPDFANNOT_COLORTYPE_Color, 255, 216, 48, 128))
        throw std::runtime_error("无法保存 PDF 高亮属性。");
}
bool nativeCommand(HWND w, const QString& cmd) {
    const auto payload = cmd.toStdWString();
    COPYDATASTRUCT copy{0x44646557, static_cast<DWORD>((payload.size() + 1) * sizeof(wchar_t)),
                        const_cast<wchar_t*>(payload.c_str())};
    DWORD_PTR receipt{};
    return SendMessageTimeoutW(w, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&copy),
                               SMTO_ABORTIFHUNG | SMTO_BLOCK, 6000, &receipt) &&
           receipt;
}
enum class EditState { Clean, Dirty, Unknown };
EditState nativeEdits(HWND w) {
    // F23 identifies our Save Annotations action regardless of reader language or version's numeric ids.
    HMENU menu = GetSubMenu(GetMenu(w), 0);
    DWORD_PTR result{};
    if (!menu || !SendMessageTimeoutW(w, WM_INITMENUPOPUP, reinterpret_cast<WPARAM>(menu), 0,
                                      SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, &result))
        return EditState::Unknown;
    const int items = GetMenuItemCount(menu);
    for (int i = 0; i < items; ++i) {
        wchar_t title[256]{};
        if (GetMenuStringW(menu, i, title, 256, MF_BYPOSITION) &&
            QString::fromWCharArray(title).endsWith("\tF23")) {
            const auto state = GetMenuState(menu, i, MF_BYPOSITION);
            if (state != UINT(-1))
                return state & (MF_DISABLED | MF_GRAYED) ? EditState::Clean : EditState::Dirty;
        }
    }
    return EditState::Unknown;
}
void saveManualEdits(HWND w) {
    const auto state = nativeEdits(w);
    if (state == EditState::Clean)
        return;
    if (state == EditState::Dirty && nativeCommand(w, "[CmdSaveAnnotations]") &&
        nativeEdits(w) == EditState::Clean)
        return;
    throw std::runtime_error("请在 SumatraPDF 显示菜单栏并保存手工标注，再同步语音高亮。");
}
} // namespace
struct SumatraReview::Data {
    QString source, digest, mirror, profile;
    QStringList managed;
    bool fresh = false;
    bool current() const {
        return QString::fromStdWString(voice::fileContentDigest(source.toStdWString())) == digest;
    }
    bool owns(HWND w) const {
        wchar_t cls[64]{};
        if (!w || !GetClassNameW(w, cls, 64) || wcscmp(cls, L"SUMATRA_PDF_FRAME"))
            return false;
        QString title(GetWindowTextLengthW(w) + 1, Qt::Uninitialized);
        const auto len = GetWindowTextW(w, reinterpret_cast<wchar_t*>(title.data()), title.size());
        title.truncate(len);
        const QString prefix = QDir::toNativeSeparators(mirror);
        if (title.compare(prefix + " - SumatraPDF", Qt::CaseInsensitive) &&
            !(title.startsWith(prefix + " - [", Qt::CaseInsensitive) &&
              title.endsWith("] - SumatraPDF", Qt::CaseInsensitive)))
            return false;
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!process)
            return false;
        wchar_t exe[32768];
        DWORD size = std::size(exe);
        const auto found = QueryFullProcessImageNameW(process, 0, exe, &size);
        CloseHandle(process);
        return found && QFileInfo(QString::fromWCharArray(exe, size))
                                .fileName()
                                .compare("SumatraPDF.exe", Qt::CaseInsensitive) == 0;
    }
    QStringList keys(const QList<voice::Selection>& notes) const {
        QStringList result;
        for (const auto& n : notes)
            result.append(QString::fromStdWString(n.token));
        result.removeDuplicates();
        result.sort();
        return result;
    }
    void render(const QList<voice::Selection>& notes, const QList<CaptureMark>& remove = {},
                bool initial = false) {
        const auto desired = keys(notes);
        if (!initial && remove.isEmpty() && desired == managed)
            return;
        if (Store::fileIdentity(mirror) == Store::fileIdentity(source) || !current())
            throw std::runtime_error("原 PDF 版本已变化，请重新打开。");
        PdfWriter writer(mirror);
        {
            Document doc(mirror, false);
            QMap<int, QList<QList<FS_QUADPOINTSF>>> byPage;
            QSet<QString> seen;
            for (const auto& n : notes) {
                const auto k = QString::fromStdWString(n.token);
                if (seen.contains(k))
                    continue;
                seen.insert(k);
                const auto quads = annotationQuads(n, digest, doc.pdf);
                for (auto it = quads.cbegin(); it != quads.cend(); ++it)
                    byPage[it.key()].append(it.value());
            }
            bool changed = false;
            for (int n = 0; n < api().FPDF_GetPageCount(doc.pdf); ++n) {
                PageHandle pg(api().FPDF_LoadPage(doc.pdf, n));
                if (!pg)
                    throw std::runtime_error("无法读取 PDF 页。");
                for (int i = api().FPDFPage_GetAnnotCount(pg.get()) - 1; i >= 0; --i) {
                    auto a = getAnnot(pg.get(), i);
                    const bool temporary =
                        std::any_of(remove.cbegin(), remove.cend(),
                                    [=](const auto& m) { return m.page == n && m.index == i; });
                    if (!a || (!temporary && annotString(a.get(), "VoiceReviewMark") != digest))
                        continue;
                    a.reset();
                    if (!api().FPDFPage_RemoveAnnot(pg.get(), i))
                        throw std::runtime_error("无法更新 PDF 高亮。");
                    changed = true;
                }
                for (const auto& quads : byPage.value(n)) {
                    addMark(pg.get(), quads, digest);
                    changed = true;
                }
            }
            if (!changed) {
                managed = desired;
                return;
            }
            if (!api().FPDF_SaveAsCopy(doc.pdf, &writer, FPDF_NO_INCREMENTAL))
                throw std::runtime_error("无法保存审阅副本。");
        }
        if (!writer.file.commit())
            throw std::runtime_error("审阅副本正在使用，无法保存高亮。");
        managed = desired;
    }
    QList<voice::Selection> notes;
};
QString SumatraReview::executable() {
    QStringList candidates{QSettings().value("sumatraExecutable").toString()};
    for (auto key :
         {"HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\App Paths\\SumatraPDF.exe",
          "HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\SumatraPDF.exe",
          "HKEY_CLASSES_ROOT\\SumatraPDF.PDF\\shell\\open\\command",
          "HKEY_CLASSES_ROOT\\Applications\\SumatraPDF.exe\\shell\\open\\command"}) {
        auto value =
            QSettings(QString::fromLatin1(key), QSettings::NativeFormat).value("Default").toString();
        if (value.startsWith('"'))
            value = value.section('"', 1, 1);
        else if (auto end = value.indexOf(".exe", 0, Qt::CaseInsensitive); end >= 0)
            value.truncate(end + 4);
        candidates << value;
    }
    for (const auto& env : {"LOCALAPPDATA", "ProgramFiles", "ProgramFiles(x86)"})
        candidates << qEnvironmentVariable(env) + "/SumatraPDF/SumatraPDF.exe";
    candidates << QStandardPaths::findExecutable("SumatraPDF.exe");
    for (const auto& path : candidates)
        if (QFileInfo(path).isFile() &&
            QFileInfo(path).fileName().compare("SumatraPDF.exe", Qt::CaseInsensitive) == 0)
            return path;
    return {};
}
SumatraReview::SumatraReview(QString source, const QString& library) : data_(std::make_unique<Data>()) {
    auto& d = *data_;
    d.source = QFileInfo(source).absoluteFilePath();
    d.digest = QString::fromStdWString(voice::fileContentDigest(d.source.toStdWString()));
    if (d.digest.isEmpty())
        throw std::runtime_error("无法读取原 PDF 文件。");
    const auto docKey =
        QCryptographicHash::hash(
            (d.source.toCaseFolded() + Store::fileIdentity(d.source) + d.digest).toUtf8(),
            QCryptographicHash::Sha256)
            .toHex();
    const auto base = QDir(library).absoluteFilePath("pdf-review");
    d.profile = base + "/sumatra-profile-v1";
    auto folder = base + "/" + QString::fromLatin1(docKey);
    if (!QDir().mkpath(folder) || !QDir().mkpath(d.profile))
        throw std::runtime_error("无法创建 PDF 审阅目录。");
    d.mirror = QDir(folder).filePath(QFileInfo(source).fileName());
    if (!QFileInfo::exists(d.mirror)) {
        QFile input(d.source);
        QSaveFile out(d.mirror);
        if (!input.open(QIODevice::ReadOnly) || !out.open(QIODevice::WriteOnly))
            throw std::runtime_error("无法建立 PDF 审阅副本。");
        QByteArray buffer(1024 * 1024, Qt::Uninitialized);
        qint64 size = 0;
        while ((size = input.read(buffer.data(), buffer.size())) > 0)
            if (out.write(buffer.constData(), size) != size)
                throw std::runtime_error("无法复制 PDF。");
        if (size < 0 || !d.current() || !out.commit())
            throw std::runtime_error("复制 PDF 时文件已变化或空间不足。");
        d.fresh = true;
    }
    const auto prefs = d.profile + "/SumatraPDF-settings.txt";
    if (!QFileInfo::exists(prefs)) {
        QSaveFile f(prefs);
        const QByteArray config =
            "FullPathInTitle = true\r\nUseTabs = false\r\nReuseInstance = false\r\nRestoreSession = "
            "false\r\nDefaultDisplayMode = continuous\r\nAnnotations [\r\n DefaultAuthor = VoiceReview "
            "Capture\r\n]\r\nShortcuts [\r\n [\r\n Cmd = CmdCreateAnnotUnderline setcontent\r\n Key = "
            "F24\r\n ]\r\n [\r\n Cmd = CmdSaveAnnotations\r\n Key = F23\r\n ]\r\n]\r\n";
        if (!f.open(QIODevice::WriteOnly) || f.write(config) != config.size() || !f.commit())
            throw std::runtime_error("无法创建 SumatraPDF 审阅配置。");
    }
}
SumatraReview::~SumatraReview() = default;
bool SumatraReview::isSource(const QString& file) const {
    return QFileInfo(file).absoluteFilePath().compare(data_->source, Qt::CaseInsensitive) == 0 &&
           data_->current();
}
bool SumatraReview::owns(HWND w) const {
    return data_->owns(w);
}
HWND SumatraReview::window() const {
    std::pair<const SumatraReview*, HWND> found{this, nullptr};
    EnumWindows(
        [](HWND w, LPARAM ctx) -> BOOL {
            auto& f = *reinterpret_cast<std::pair<const SumatraReview*, HWND>*>(ctx);
            if (f.first->owns(w)) {
                f.second = w;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&found));
    return found.second;
}
bool SumatraReview::present(HWND frame, HWND sidebar, bool maximize) const {
    if (!owns(frame))
        return false;
    if (IsIconic(frame))
        ShowWindow(frame, SW_RESTORE);
    else if (!IsWindowVisible(frame))
        ShowWindow(frame, SW_SHOWNOACTIVATE);

    // Sumatra remembers a separate placement for each PDF. Even a few pixels of
    // invisible resize border can make an old placement intersect a live monitor.
    MONITORINFO monitor{sizeof(monitor)};
    RECT rect{};
    if (!GetWindowRect(frame, &rect) ||
        !GetMonitorInfoW(MonitorFromWindow(frame, MONITOR_DEFAULTTONEAREST), &monitor))
        return false;
    const int border = GetSystemMetricsForDpi(SM_CXSIZEFRAME, GetDpiForWindow(frame)) +
                       GetSystemMetricsForDpi(SM_CXPADDEDBORDER, GetDpiForWindow(frame));
    auto bounds = monitor.rcWork;
    InflateRect(&bounds, border, border);
    const bool fits = rect.left >= bounds.left && rect.right <= bounds.right && rect.top >= bounds.top &&
                      rect.bottom <= bounds.bottom;
    if (!fits) {
        if (!GetMonitorInfoW(MonitorFromWindow(sidebar, MONITOR_DEFAULTTONEAREST), &monitor))
            return false;
        const auto work = monitor.rcWork;
        const auto availableWidth = work.right - work.left, availableHeight = work.bottom - work.top;
        const auto width = std::min(rect.right - rect.left, availableWidth);
        const auto height = std::min(rect.bottom - rect.top, availableHeight);
        const auto x = work.left + (availableWidth - width) / 2;
        const auto y = work.top + (availableHeight - height) / 2;
        if (!SetWindowPos(frame, HWND_TOP, x, y, width, height, SWP_NOACTIVATE | SWP_NOOWNERZORDER))
            return false;
    }
    if (maximize && !IsZoomed(frame))
        ShowWindow(frame, SW_MAXIMIZE);
    if (GetForegroundWindow() != frame)
        SetForegroundWindow(frame);
    return IsWindowVisible(frame) && !IsIconic(frame);
}
QString SumatraReview::workingFile() const {
    return data_->mirror;
}
void SumatraReview::open(const QList<voice::Selection>& notes) {
    std::unique_lock lock(nativePdfEditLock, std::try_to_lock);
    if (!lock)
        throw std::runtime_error("正在确认 PDF 选区，请稍后打开文件。");
    auto& d = *data_;
    const auto existing = window();
    if (existing)
        saveManualEdits(existing);
    if (!d.fresh || !notes.isEmpty())
        d.render(notes, {}, true);
    d.fresh = false;
    d.notes = notes;
    if (existing) {
        nativeCommand(existing, "[CmdReloadDocument]");
        return;
    }
    QProcess launch;
    launch.setProgram(executable());
    launch.setArguments({"-appdata", QDir::toNativeSeparators(d.profile), "-new-window", "-view",
                         "continuous", "-zoom", "fit width", QDir::toNativeSeparators(d.mirror)});
    launch.setStandardOutputFile(QProcess::nullDevice());
    launch.setStandardErrorFile(QProcess::nullDevice());
    if (!launch.startDetached())
        throw std::runtime_error("无法启动 SumatraPDF。");
}
bool SumatraReview::setHighlights(HWND w, const QList<voice::Selection>& notes) {
    auto& d = *data_;
    std::unique_lock lock(nativePdfEditLock, std::try_to_lock);
    if (!lock)
        return false;
    if (!d.owns(w))
        return true;
    d.notes = notes;
    if (d.keys(notes) == d.managed)
        return true;
    saveManualEdits(w);
    d.render(notes);
    nativeCommand(w, "[CmdReloadDocument]");
    return true;
}
std::optional<voice::Selection> SumatraReview::capture(HWND w) {
    auto& d = *data_;
    std::lock_guard lock(nativePdfEditLock);
    if (!d.owns(w) || !d.current() || Store::fileIdentity(d.mirror) == Store::fileIdentity(d.source))
        throw std::runtime_error("请从侧栏重新打开这份 PDF。");
    if (nativeEdits(w) != EditState::Clean)
        throw std::runtime_error("请先在 SumatraPDF 保存手工标注，再选中文字录制。");
    QMap<QString, int> existing;
    {
        Document before(d.mirror, false);
        for (const auto& m : captureMarks(before.pdf))
            ++existing[candidateKey(m)];
    }
    const auto stamp = voice::fileContentDigest(d.mirror.toStdWString());
    if (!d.owns(w))
        return {};
    // Reader-specific shortcuts are posted in order to this review frame, never to the desktop.
    for (auto key : {VK_F24, VK_F23}) {
        PostMessageW(w, WM_KEYDOWN, key, 1);
        PostMessageW(w, WM_KEYUP, key, 1L << 30);
    }
    QElapsedTimer wait;
    wait.start();
    while (wait.elapsed() < 3500 && d.owns(w)) {
        QThread::msleep(45);
        auto now = voice::fileContentDigest(d.mirror.toStdWString());
        if (!now.empty() && now != stamp)
            break;
    }
    if (!d.owns(w) || !d.current())
        return {};
    QList<CaptureMark> added;
    {
        Document after(d.mirror, false);
        for (const auto& m : captureMarks(after.pdf)) {
            if (existing[candidateKey(m)]-- <= 0)
                added.append(m);
        }
    }
    if (added.isEmpty())
        throw std::runtime_error("请先在 SumatraPDF 中拖选文字，再开始选区批注。");
    Quads quads;
    QString quote;
    int prev = -1;
    for (const auto& m : added) {
        if ((prev >= 0 && m.page != prev + 1) || (!quote.isEmpty() && quote != m.text)) {
            throw std::runtime_error("检测到多处独立选区。请先保存副本中的手工标记，再重新选取。");
        }
        quads[m.page] = m.quads;
        quote = m.text;
        prev = m.page;
    }
    auto where = quads.firstKey() == quads.lastKey()
                     ? QString("第 %1 页").arg(quads.firstKey() + 1)
                     : QString("第 %1–%2 页").arg(quads.firstKey() + 1).arg(quads.lastKey() + 1);
    QString excerpt;
    try {
        excerpt = originalExcerpt(d.source, d.mirror, quads, quote);
    } catch (...) {
        if (d.owns(w) && nativeEdits(w) == EditState::Clean) {
            d.render(d.notes, added);
            nativeCommand(w, "[CmdReloadDocument]");
        }
        throw;
    }
    voice::Selection result{d.source.toStdWString(), L"SumatraPDF", where.toStdWString(),
                            excerpt.left(8192).toStdWString(),
                            ("sum1/" + d.digest + "/" + geometryKey(quads)).toStdWString()};
    if (!d.owns(w) || nativeEdits(w) != EditState::Clean)
        throw std::runtime_error("审阅副本又有改动，请先保存手工标注再录制。");
    auto visible = d.notes;
    visible.append(result);
    d.render(visible, added);
    nativeCommand(w, "[CmdReloadDocument]");
    return result;
}
bool SumatraReview::reveal(HWND w, const voice::Selection& note) {
    auto& d = *data_;
    std::unique_lock lock(nativePdfEditLock, std::try_to_lock);
    if (!lock)
        throw std::runtime_error("正在读取本次 PDF 选区，请稍后定位。");
    if (!d.owns(w) || !d.current() || !isSource(QString::fromStdWString(note.path)))
        return false;
    Document doc(d.source, false);
    const auto quads = annotationQuads(note, d.digest, doc.pdf);
    if (quads.empty())
        return false;
    const int n = quads.firstKey();
    Page pg(doc.pdf, n);
    auto q = quads.first().first();
    int x{}, y{};
    const int width = qRound(api().FPDF_GetPageWidthF(pg.handle)),
              height = qRound(api().FPDF_GetPageHeightF(pg.handle));
    if (!api().FPDF_PageToDevice(pg.handle, 0, 0, width, height, 0, q.x1, q.y1, &x, &y))
        return false;
    const auto path = QDir::toNativeSeparators(d.mirror);
    const auto command = QString("[GotoPage(\"%1\",%2)][SetView(\"%1\",\"continuous\",-99,%3,%4)]")
                             .arg(path)
                             .arg(n + 1)
                             .arg(std::max(0, x))
                             .arg(std::max(0, y));
    return nativeCommand(w, command);
}
