#include "pdf/reader.hpp"
#include "app/sidebar.hpp"
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QLabel>
#include <QComboBox>
#include <QTextEdit>
#include <QToolButton>
#include <QMenu>
#include <QListWidget>
#include <QMouseEvent>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QScreen>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTextDocumentFragment>
#include <QThread>
#include <QSemaphore>
#include <QThreadPool>
#include <QWheelEvent>
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace {
void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}
QByteArray makePdf(bool changed, bool large) {
    const QByteArray commands = large ? "BT /F1 18 Tf 300 820 Td (repeat) Tj 0 -60 Td (repeat) Tj ET"
                                      : "BT /F1 18 Tf 30 160 Td (repeat) Tj 0 -50 Td (repeat) Tj ET";
    const QByteArray scan("q 200 0 0 150 25 20 cm /Scan Do Q");
    QList<QByteArray> objects{
        "<< /Type /Catalog /Pages 2 0 R >>",
        "<< /Type /Pages /Kids [3 0 R 4 0 R 7 0 R] /Count 3 >>",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 250 200] /Resources << /Font << /F1 5 0 R >> >> "
        "/Contents 6 0 R >>",
        "<< /Type /Page /Parent 2 0 R /Rotate 90 /MediaBox [0 0 250 200] /Resources << /Font << /F1 5 0 "
        "R >> >> /Contents 6 0 R >>",
        "<< /Type /Font /Subtype /Type1 /BaseFont /Courier >>",
        "<< /Length " + QByteArray::number(commands.size()) + " >>\nstream\n" + commands + "\nendstream",
        "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 250 200] /Resources << /XObject << /Scan 9 0 R >> "
        ">> /Contents 8 0 R >>",
        "<< /Length " + QByteArray::number(scan.size()) + " >>\nstream\n" + scan + "\nendstream",
        "<< /Type /XObject /Subtype /Image /Width 2 /Height 2 /ColorSpace /DeviceGray /BitsPerComponent "
        "8 /Filter /ASCIIHexDecode /Length 9 >>\nstream\n80C0E0F0>\nendstream"};
    if (large)
        for (auto& object : objects)
            object.replace("/MediaBox [0 0 250 200]", "/MediaBox [0 0 640 1000]");
    QByteArray bytes = changed ? "%PDF-1.7\n% revised\n" : "%PDF-1.7\n";
    QList<int> offsets;
    for (int index = 0; index < objects.size(); ++index) {
        offsets.append(bytes.size());
        bytes += QByteArray::number(index + 1) + " 0 obj\n" + objects[index] + "\nendobj\n";
    }
    auto xref = bytes.size();
    auto entries = QByteArray::number(objects.size() + 1);
    bytes += "xref\n0 " + entries + "\n0000000000 65535 f \n";
    for (auto address : offsets)
        bytes += QByteArray::number(address).rightJustified(10, '0') + " 00000 n \n";
    return bytes + "trailer\n<< /Size " + entries + " /Root 1 0 R >>\nstartxref\n" +
           QByteArray::number(xref) + "\n%%EOF\n";
}
void writePdf(const QString& path, bool changed = false, bool large = false) {
    QFile file(path);
    auto bytes = makePdf(changed, large);
    require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(), "write fixture");
}
void drag(QWidget* page, QPointF a, QPointF b, Qt::KeyboardModifiers mods = {}) {
    auto send = [&](QEvent::Type type, QPointF pos, Qt::MouseButton button, Qt::MouseButtons buttons) {
        QMouseEvent event(type, pos, page->mapToGlobal(pos), button, buttons, mods);
        QApplication::sendEvent(page, &event);
    };
    send(QEvent::MouseButtonPress, a, Qt::LeftButton, Qt::LeftButton);
    send(QEvent::MouseMove, b, Qt::NoButton, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, b, Qt::LeftButton, Qt::NoButton);
}
int yellowPixels(QWidget* page, bool lower) {
    QImage image = page->grab().toImage();
    int count = 0;
    for (int y = 0; y < image.height(); ++y) {
        if ((y > image.height() * .30) != lower)
            continue;
        for (int x = 0; x < image.width(); ++x) {
            QColor px = image.pixelColor(x, y);
            if (px.red() > 150 && px.green() > 110 && px.blue() + 30 < px.green() &&
                px.red() > px.blue() + 60)
                ++count;
        }
    }
    return count;
}
void spin(int milliseconds) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < milliseconds) {
        QApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
}
PdfReader* activePdf(const QString& path) {
    for (auto* w : QApplication::topLevelWidgets()) {
        auto* reader = dynamic_cast<PdfReader*>(w);
        if (reader && reader->isVisible() &&
            reader->windowTitle().startsWith(QFileInfo(path).fileName()))
            return reader;
    }
    throw std::runtime_error("sidebar did not open fixture PDF");
}
void wheel(QScrollArea* scroll, QPoint pixels, QPoint angles,
           Qt::ScrollPhase phase = Qt::NoScrollPhase) {
    auto* viewport = scroll->viewport();
    const auto pos = viewport->rect().center();
    QWheelEvent event(pos, viewport->mapToGlobal(pos), pixels, angles, Qt::NoButton, Qt::NoModifier,
                      phase, false);
    QApplication::sendEvent(viewport, &event);
}
void wheelTurns(const QString& path) {
    PdfReader reader(path);
    reader.show();
    QApplication::processEvents();
    auto* scroll = reader.findChild<QScrollArea*>();
    auto* number = reader.findChild<QSpinBox*>("pdfPageNumber");
    wheel(scroll, {}, {0, -120});
    require(number->value() == 2, "one notch turns to next page");
    wheel(scroll, {}, {0, 120});
    require(number->value() == 1, "immediate reverse wheel returns to previous page");
    for (int i = 0; i < 3; ++i)
        wheel(scroll, {}, {0, -30});
    require(number->value() == 1, "partial wheel notches accumulate before crossing a page");
    wheel(scroll, {}, {0, -30});
    require(number->value() == 2, "four partial wheel notches advance exactly one page");
    wheel(scroll, {}, {0, -120});
    require(number->value() == 3, "two successive whole notches can turn two pages");
    wheel(scroll, {}, {0, 240});
    require(number->value() == 1, "two notches delivered together traverse two short pages");
    wheel(scroll, {}, {0, -30});
    number->setValue(3);
    number->setValue(1);
    wheel(scroll, {}, {0, -90});
    require(number->value() == 1,
            "manual page navigation discards partial notches from the previous page");
    number->setValue(3);
    wheel(scroll, {12, 1}, {0, 0}, Qt::ScrollUpdate);
    require(number->value() == 3, "horizontal touchpad scroll cannot turn a page");
}
QRect yellowBounds(QWidget* viewport) {
    const auto image = viewport->grab().toImage();
    QRect result;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x) {
            const auto color = image.pixelColor(x, y);
            if (color.red() > 150 && color.red() > color.blue() + 60 &&
                color.green() > color.blue() + 30)
                result |= QRect(x, y, 1, 1);
        }
    return result;
}
void longPage(const QString& path) {
    PdfReader reader(path);
    reader.resize(550, 340);
    reader.show();
    QApplication::processEvents();
    auto* page = reader.findChild<QWidget*>("pdfPageCanvas");
    auto* scroll = reader.findChild<QScrollArea*>();
    auto* viewport = scroll->viewport();
    auto* h = scroll->horizontalScrollBar();
    auto* v = scroll->verticalScrollBar();
    h->setValue(240);
    v->setValue(240);
    drag(page, {305 * 1.5, 235 * 1.5}, {359 * 1.5, 235 * 1.5});
    const auto target = reader.selection();
    require(target && target->quote == L"repeat", "long page selected exact duplicate");
    reader.setHighlights({*target});
    drag(page, {80, 80}, {80, 80});
    const auto initial = yellowBounds(viewport);
    require(!initial.isEmpty(), "second quote visible before scrolling");
    const auto dpr = viewport->devicePixelRatioF();
    for (const auto delta : {QPoint(-11, -17), QPoint(5, 9), QPoint(6, 8)}) {
        const auto before = yellowBounds(viewport);
        const auto start = QPoint(h->value(), v->value());
        wheel(scroll, delta, {}, Qt::ScrollUpdate);
        require(QPoint(h->value(), v->value()) == start - delta,
                "diagonal precision wheel pans both axes exactly");
        const auto measured = yellowBounds(viewport);
        const auto expected = before.translated(qRound(delta.x() * dpr), qRound(delta.y() * dpr));
        auto samePixel = [](QPoint a, QPoint b) {
            return std::abs(a.x() - b.x()) <= 1 && std::abs(a.y() - b.y()) <= 1;
        };
        require(!measured.isEmpty() && samePixel(measured.topLeft(), expected.topLeft()) &&
                    samePixel(measured.bottomRight(), expected.bottomRight()),
                "highlight follows both scroll axes in the same paint within device-pixel rounding");
    }
    auto normalizedCenter = [&] {
        const auto pos = page->mapFrom(viewport, viewport->rect().center());
        return QPointF(double(pos.x()) / page->width(), double(pos.y()) / page->height());
    };
    const auto center = normalizedCenter();
    for (auto* button : reader.findChildren<QPushButton*>())
        if (button->text() == QStringLiteral("放大"))
            button->click();
    const auto after = normalizedCenter() - center;
    require(std::abs(after.x()) * page->width() < 2 && std::abs(after.y()) * page->height() < 2,
            "zoom keeps reading location at center of viewport");
    auto* number = reader.findChild<QSpinBox*>("pdfPageNumber");
    v->setValue(v->maximum());
    const auto x = h->value();
    wheel(scroll, {}, {0, -120});
    require(number->value() == 2 && v->value() == 0 && h->value() == x,
            "forward page turn preserves horizontal reading position");
    wheel(scroll, {}, {0, 120});
    require(number->value() == 1 && v->value() == v->maximum() && h->value() == x,
            "reverse page turn lands at bottom and preserves horizontal position");
    require(reader.reveal(*target) && reader.selection()->token == target->token,
            "reveal after zoom and page turns restores the exact duplicate");
    require(
        viewport->rect().contains(page->mapTo(
            viewport, QPoint(qRound(330. * page->width() / 640), qRound(235. * page->height() / 1000)))),
        "revealed duplicate scrolled into view");
}
void nativeOpen(const QString& path, const QString& project) {
    QCoreApplication::setOrganizationName("VoiceReviewFixture");
    QCoreApplication::setApplicationName("SumatraOpen");
    {
        Store store(project);
        const auto recording = store.begin(path, false);
        auto quads = QByteArray("[[0,30,122,95,122,30,108,95,108]]")
                         .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
        auto digest = QString::fromStdWString(voice::fileContentDigest(path.toStdWString()));
        auto note = store.addClip(recording, path, "第 1 页", "repeat",
                                  "sum1/" + digest + "/" + QString::fromLatin1(quads), 0, "SumatraPDF");
        store.finish(note, 16);
        store.closeRecording(recording, 16);
    }
    Sidebar panel(project);
    panel.show();
    SumatraReview review(path, project);
    auto* docs = panel.findChild<QComboBox*>();
    auto* clip = panel.findChild<QPushButton*>("compactClip");
    require(!clip->isEnabled(), "history should not start recording until opened");
    struct Cleanup {
        SumatraReview& review;
        ~Cleanup() {
            if (const auto w = review.window()) {
                PostMessageW(w, WM_CLOSE, 0, 0);
                for (int i = 0; i < 80 && IsWindow(w); ++i)
                    QThread::msleep(25);
            }
        }
    } cleanup{review};
    panel.openFile(path);
    HWND reader = nullptr;
    for (int i = 0; i < 120 && !reader; ++i) {
        QThread::msleep(50);
        reader = review.window();
    }
    require(reader, "SumatraPDF window missing");
    ShowWindow(reader, SW_MINIMIZE);
    // Simulate the shell activating another window while the PDF is loading.
    SendMessageW(reinterpret_cast<HWND>(panel.winId()), Follower::eventMessage, EVENT_SYSTEM_FOREGROUND,
                 reinterpret_cast<LPARAM>(GetShellWindow()));
    require(clip->isEnabled(), "exact background reader missed because it lacked focus");
    panel.openFile(path);
    spin(300);
    require(IsZoomed(reader) && reader == review.window(), "opening did not maximize the same PDF");
    MONITORINFO display{sizeof(display)};
    GetMonitorInfoW(MonitorFromWindow(reader, MONITOR_DEFAULTTONEAREST), &display);
    auto work = display.rcWork;
    const auto stranded = [&] {
        ShowWindow(reader, SW_RESTORE);
        SetWindowPos(reader, nullptr, work.right - 9, work.top, 788, work.bottom - work.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        spin(100);
    };
    auto readable = [&] {
        RECT canvas{};
        auto child = FindWindowExW(reader, nullptr, L"SUMATRA_PDF_CANVAS", nullptr);
        return child && GetWindowRect(child, &canvas) && !IsIconic(reader) && IsWindowVisible(reader) &&
               canvas.left >= work.left && canvas.right <= work.right && canvas.top >= work.top &&
               canvas.bottom <= work.bottom && canvas.left < canvas.right && canvas.top < canvas.bottom;
    };
    stranded();
    panel.openFile(path);
    spin(150);
    require(review.window() == reader && readable(), "reopening an attached reader left it off-screen");
    stranded();
    panel.findChild<QPushButton*>("locateOriginal")->click();
    spin(150);
    require(review.window() == reader && readable(), "locating a note left the reader off-screen");
    auto* showReader = panel.findChild<QPushButton*>("resumeDocument");
    require(showReader && !showReader->isHidden(), "no way to bring the connected PDF to the front");
    ShowWindow(reader, SW_MINIMIZE);
    spin(100);
    showReader->click();
    spin(150);
    require(review.window() == reader && readable(), "show PDF did not restore the linked window");
    SetWindowPos(reader, nullptr, work.left + 42, work.top + 50, 562, 481,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    spin(100);
    RECT before{}, after{};
    GetWindowRect(reader, &before);
    showReader->click();
    spin(100);
    GetWindowRect(reader, &after);
    require(EqualRect(&before, &after), "Show PDF changed the user's resized window");
    auto closeReader = [&] {
        auto w = review.window();
        require(w, "native reader vanished before close");
        PostMessageW(w, WM_CLOSE, 0, 0);
        for (int i = 0; i < 80 && (IsWindow(w) || clip->isEnabled()); ++i)
            spin(50);
        if (IsWindow(w) || clip->isEnabled())
            std::fprintf(stderr, "after WM_CLOSE reader live=%d clip enabled=%d first=%d\n", IsWindow(w),
                         int(clip->isEnabled()), int(w == reader));
        require(!IsWindow(w) && !clip->isEnabled(), "closing Sumatra left a stale binding");
    };
    closeReader();
    docs->activated(docs->findData(path));
    for (int i = 0; i < 120 && !clip->isEnabled(); ++i)
        spin(50);
    require(review.window() && clip->isEnabled(), "choosing current PDF from history did not open it");
    closeReader();
    panel.findChild<QPushButton*>("locateOriginal")->click();
    for (int i = 0; i < 120 && !clip->isEnabled(); ++i)
        spin(50);
    require(review.window() && clip->isEnabled() &&
                panel.findChild<QLabel*>("status")->text().contains("已定位到 SumatraPDF"),
            "locating a saved PDF annotation requested manual rebinding");
}
void floatingSidebar(const QString& path, const QString& project) {
    QCoreApplication::setOrganizationName("VoiceReviewFixture");
    QCoreApplication::setApplicationName("FloatingSidebar");
    {
        Store store(project);
        auto rec = store.begin(path, true);
        store.closeRecording(rec, 16);
        store.correct(rec, "Select this correction");
    }
    Sidebar panel(project);
    panel.show();
    panel.openFile(path, true);
    auto* reader = activePdf(path);
    auto w = reinterpret_cast<HWND>(panel.winId());
    auto source = reinterpret_cast<HWND>(reader->winId());
    auto hostEvent = [&](UINT type, HWND target) {
        SendMessageW(w, Follower::eventMessage, type, reinterpret_cast<LPARAM>(target));
    };
    auto visible = [&] {
        return IsWindowVisible(w) && (GetWindowLongPtrW(w, GWL_EXSTYLE) & WS_EX_TOPMOST);
    };
    auto* expand = panel.findChild<QPushButton*>("expandToolbar");
    if (expand->isVisible())
        expand->click();
    spin(100);
    hostEvent(EVENT_SYSTEM_FOREGROUND, GetShellWindow());
    require(visible(), "a transient foreign foreground window hid the sidebar");
    hostEvent(EVENT_SYSTEM_MINIMIZESTART, source);
    require(visible(), "minimizing the document hid the sidebar");
    SetWindowPos(w, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    hostEvent(EVENT_SYSTEM_FOREGROUND, source);
    require(visible(), "returning to the reader did not restore topmost");

    auto movePanel = [&](QWidget* area, QPoint delta, Qt::KeyboardModifiers mods = {}) {
        const auto from = area->rect().center();
        const auto before = panel.pos();
        drag(area, from, from + delta, mods);
        const auto moved = panel.pos();
        if ((moved - before - delta).manhattanLength() > 2)
            std::fprintf(stderr,
                         "drag %s.%s (%d,%d) -> (%d,%d), size %dx%d expected %+d,%+d work %dx%d\n",
                         area->metaObject()->className(), qPrintable(area->objectName()), before.x(),
                         before.y(), moved.x(), moved.y(), panel.width(), panel.height(), delta.x(),
                         delta.y(), panel.screen()->availableGeometry().width(),
                         panel.screen()->availableGeometry().height());
        require((moved - before - delta).manhattanLength() <= 2, "dragging attached panel failed");
        hostEvent(EVENT_OBJECT_LOCATIONCHANGE, source);
        require((panel.pos() - moved).manhattanLength() <= 2, "drag snapped back to default position");
    };
    panel.move(panel.screen()->availableGeometry().topLeft() + QPoint(120, 0));
    movePanel(panel.findChild<QLabel*>("sectionTitle"), {25, 0});
    movePanel(panel.findChild<QListWidget*>()->viewport(), {25, 0});
    movePanel(panel.findChild<QComboBox*>(), {30, 0});
    auto* editor = panel.findChild<QTextEdit*>();
    auto* viewport = editor->viewport();
    auto before = panel.pos();
    drag(viewport, {5, 9}, {77, 9});
    require(editor->textCursor().hasSelection() && panel.pos() == before,
            "selecting a revision moved the sidebar");
    movePanel(viewport, {-25, 0}, Qt::AltModifier);
    QToolButton* more = nullptr;
    for (auto* b : panel.findChildren<QToolButton*>())
        if (b->menu() && b->isVisible())
            more = b;
    require(more, "More menu missing");
    movePanel(more, {-24, 0});
    bool menuOpened = false;
    QTimer::singleShot(60, more, [&] {
        menuOpened = more->menu()->isVisible();
        more->menu()->close();
    });
    drag(more, {4, 4}, {4, 4});
    spin(90);
    require(menuOpened, "clicking More after moving the sidebar did not open its menu");
    movePanel(panel.findChild<QPushButton*>("primary"), {25, 0});
    require(!panel.findChild<QPushButton*>("primary")->isDown(), "drag left recording button pressed");
    auto* fold = panel.findChild<QPushButton*>("foldToolbar");
    movePanel(fold, {-24, 0});
    require(fold->isVisible() && !fold->isDown(), "drag was treated as a button click");
    drag(fold, {6, 6}, {7, 6});
    spin(30);
    require(expand->isVisible(), "click after drag failed");
    movePanel(expand, {30, 0});
    movePanel(panel.findChild<QWidget*>("readingToolbar"), {30, 0});
    require(expand->isVisible() && !expand->isDown(), "drag expanded the toolbar");
    const auto pos = panel.pos();
    const auto was = reader->pos();
    reader->move(reader->pos() + QPoint(24, 0));
    spin(80);
    hostEvent(EVENT_OBJECT_LOCATIONCHANGE, source);
    if (qAbs(panel.x() - pos.x() - 24) > 2)
        std::fprintf(stderr, "source x %d -> %d, panel x %d -> %d\n", was.x(), reader->pos().x(),
                     pos.x(), panel.x());
    require(qAbs(panel.x() - pos.x() - 24) <= 2, "manual position stopped following the reader");
    panel.findChild<QPushButton*>("compactHideToTray")->click();
    hostEvent(EVENT_SYSTEM_FOREGROUND, source);
    require(!IsWindowVisible(w), "foreground event overrode explicit hide to tray");
}
void closeSource(const QString& path, const QString& project) {
    QCoreApplication::setOrganizationName("VoiceReviewFixture");
    QCoreApplication::setApplicationName("PDF close");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, project);
    {
        Store store(project);
        const auto rec = store.begin(path, true);
        store.closeRecording(rec, 16);
    }
    Sidebar sidebar(project);
    sidebar.openFile(path, true);
    auto* global = sidebar.findChild<QPushButton*>("compactGlobal");
    auto* clip = sidebar.findChild<QPushButton*>("compactClip");
    require(global->isEnabled() && clip->isEnabled(), "PDF opens with both recording actions available");
    activePdf(path)->close();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(!global->isEnabled() && !clip->isEnabled(), "closing PDF disables both recording actions");
    require(sidebar.findChild<QListWidget*>()->count() == 1,
            "saved notes stay accessible after closing PDF");
    // QApplication also closes open document windows during normal event-loop shutdown.
    QProcess process;
    process.start(QCoreApplication::applicationDirPath() + "/VoiceReview.exe",
                  {"--smoke", "--project", project + "-shutdown", path});
    require(process.waitForFinished(10000) && process.exitStatus() == QProcess::NormalExit &&
                process.exitCode() == 0,
            "closing a live PDF on application shutdown");
}
void pendingMicrophone(const QString& path, const QString& project) {
    // Keep real HWNDs for the sidebar, but leave the interactive desktop alone.
    class HiddenFixture final : public QObject {
        bool eventFilter(QObject* obj, QEvent* e) override {
            if (e->type() == QEvent::Polish)
                if (auto* w = qobject_cast<QWidget*>(obj); w && w->isWindow())
                    w->setAttribute(Qt::WA_DontShowOnScreen);
            return false;
        }
    } hidden;
    qApp->installEventFilter(&hidden);
    QCoreApplication::setOrganizationName("VoiceReviewFixture");
    QCoreApplication::setApplicationName("PendingStop");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, project);
    Store db(project);
    Sidebar panel(project);
    panel.show();
    panel.openFile(path, true);
    auto* reader = activePdf(path);
    auto* page = reader->findChild<QWidget*>("pdfPageCanvas");
    auto* clip = panel.findChild<QPushButton*>("compactClip");
    auto* hide = panel.findChild<QPushButton*>("hideToTray");
    auto* restore = panel.findChild<QAction*>("restoreSidebar");
    QAction* stop = nullptr;
    for (auto* action : panel.findChildren<QAction*>())
        if (action->text() == "结束录音")
            stop = action;
    require(page && clip && hide && stop && restore, "missing recording fixture controls");
    auto* pool = QThreadPool::globalInstance();
    pool->setMaxThreadCount(1);
    for (int pass = 0; pass < 2; ++pass) {
        const auto x = page->width() / 250., y = page->height() / 200.;
        if (pass == 0)
            drag(page, {35 * x, 85 * y}, {89 * x, 85 * y});
        else
            drag(page, {10 * x, 8 * y}, {10 * x, 8 * y});
        require(pass == 0 ? reader->selection().has_value() : !reader->selection(),
                "fixture PDF selection");
        const auto original = reader->selection();
        spin(250);
        QSemaphore gate;
        pool->start([&] { gate.acquire(); });
        clip->click();
        QThread::msleep(360);
        hide->click();
        bool deferredExit = true;
        if (pass == 0)
            stop->trigger();
        else
            deferredExit = !panel.close();
        const auto saved = db.items(path);
        const bool stored = saved.size() == pass + 1 && saved.back().end > saved.back().start &&
                            saved.back().location == "未取得原文位置";
        gate.release();
        pool->waitForDone();
        spin(250);
        require(deferredExit, "explicit exit did not wait for the pending anchor");
        require(stored, "explicit stop discarded a pending selected recording");
        const auto rows = db.items(path);
        require(rows.size() == saved.size() && rows.back().id == saved.back().id &&
                    rows.back().end == saved.back().end &&
                    voice::readableSamples(db.audioDir(rows.back().recording).toStdWString()) >=
                        rows.back().end,
                "pending audio changed length while waiting for the host");
        if (pass == 0) {
            require(rows.back().token.toStdWString() == original->token && rows.back().quote == "repeat",
                    "pending note did not attach to the exact selection");
            restore->trigger();
        } else
            require(rows.back().token.isEmpty() && rows.back().location == "未取得原文位置",
                    "missing selection acquired an unrelated anchor");
        std::printf("PASS pending %s -> %s: [%lld,%lld)\n", pass ? "exit" : "tray stop",
                    pass ? "unlocated" : "exact PDF range", rows.back().start, rows.back().end);
    }
}
void cancelledGlobal(const QString& doc, const QString& project) {
    // The caller owns an open editor window showing this disposable native document.
    Sidebar panel(project);
    panel.openFile(doc);
    auto* global = panel.findChild<QPushButton*>("compactGlobal");
    QElapsedTimer timer;
    timer.start();
    while (!global->isEnabled() && timer.elapsed() < 12000)
        spin(30);
    require(global->isEnabled(), "native editor fixture did not bind");
    spin(300);
    auto* pool = QThreadPool::globalInstance();
    pool->setMaxThreadCount(1);
    QSemaphore gate;
    pool->start([&] { gate.acquire(); });
    global->click();
    const bool pending = !global->isEnabled();
    panel.findChild<QPushButton*>("hideToTray")->click();
    for (auto* action : panel.findChildren<QAction*>())
        if (action->text() == "结束录音")
            action->trigger();
    const bool cancelled = global->isEnabled();
    gate.release();
    pool->waitForDone();
    spin(300);
    require(pending && cancelled && !global->property("recording").toBool() &&
                Store(project).items(doc).isEmpty(),
            "a cancelled document check started recording in the tray");
    std::puts("PASS tray stop invalidates a pending native global start");
}
void liveMicrophone(const QString& path, const QString& project, const QString& toolbarImage) {
    // Opt-in only. Both tracks use disposable files and the application's normal recording backend.
    QCoreApplication::setOrganizationName("VoiceReviewFixture");
    QCoreApplication::setApplicationName("PDF live");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, project);
    std::wstring second, figure;
    {
        Sidebar sidebar(project);
        sidebar.show();
        sidebar.openFile(path, true);
        auto* reader = activePdf(path);
        auto* page = reader->findChild<QWidget*>("pdfPageCanvas");
        auto* solo = sidebar.findChild<QPushButton*>("compactClip");
        auto* global = sidebar.findChild<QPushButton*>("compactGlobal");
        auto* fold = sidebar.findChild<QPushButton*>("foldToolbar");
        require(page && solo && global && fold, "PDF and compact toolbar controls");
        fold->click();
        spin(80);
        require(solo->isVisible() && global->isVisible() && solo->isEnabled(),
                "both floating buttons available");
        auto select = [&](int base) {
            const auto x = page->width() / 250.;
            const auto y = page->height() / 200.;
            drag(page, {35 * x, (200 - base - 5) * y}, {89 * x, (200 - base - 5) * y});
            require(reader->selection() && reader->selection()->quote == L"repeat",
                    "exact dragged PDF quote");
        };
        auto waitStarted = [&] {
            QElapsedTimer wait;
            wait.start();
            while (wait.elapsed() < 3500) {
                spin(20);
                for (auto* label : sidebar.findChildren<QLabel*>())
                    if (label->text() == QStringLiteral("正在录制这条批注"))
                        return;
            }
            QStringList labels;
            for (auto* label : sidebar.findChildren<QLabel*>())
                labels << label->text();
            throw std::runtime_error(
                ("selection microphone did not start: " + labels.join(" / ")).toStdString());
        };
        select(110);
        second = reader->selection()->token;
        solo->click();
        waitStarted();
        spin(450);
        solo->click();
        auto* number = reader->findChild<QSpinBox*>("pdfPageNumber");
        number->setValue(2);
        number->setValue(1);
        require(yellowPixels(page, true) > 30 && yellowPixels(page, false) == 0,
                "completed standalone note highlights exactly the second occurrence");
        global->click();
        spin(450);
        select(160);
        solo->click();
        waitStarted();
        spin(450);
        if (!toolbarImage.isEmpty()) {
            spin(650);
            require(sidebar.grab().save(toolbarImage), "save only the synthetic fixture toolbar");
        }
        solo->click();
        require(global->property("recording").toBool() && !solo->property("recording").toBool(),
                "finishing nested selection leaves global running");
        spin(450);
        global->click();
        spin(80);
        number->setValue(3);
        reader->findChild<QPushButton*>("pdfRegionMode")->click();
        drag(page, {.6 * page->width(), .7 * page->height()}, {.8 * page->width(), .8 * page->height()});
        require(reader->selection() && reader->selection()->token.starts_with(L"pdf1r/"),
                "scan rectangle");
        figure = reader->selection()->token;
        solo->click();
        waitStarted();
        spin(450);
        solo->click();
    }
    Store db(project);
    const auto notes = db.items(path);
    require(notes.size() == 4, "standalone, nested, global and scan-region PDF notes");
    const auto &solo = notes[0], &full = notes[1], &clip = notes[2], &scan = notes[3];
    require(solo.kind == "clip" && solo.token.toStdWString() == second && solo.end > 0 &&
                solo.start == 0,
            "verified standalone PDF note and recorded samples");
    require(full.kind == "full" && clip.kind == "clip" && full.recording == clip.recording &&
                solo.recording != full.recording && clip.start > full.start && clip.end > clip.start &&
                full.end > clip.end && clip.token != solo.token && clip.quote == solo.quote &&
                clip.host == "PDF",
            "nested PDF interval preserves both boundaries on shared timeline");
    require(voice::readableSamples(db.audioDir(full.recording).toStdWString()) >= full.end &&
                voice::readableSamples(db.audioDir(solo.recording).toStdWString()) >= solo.end,
            "decode sealed audio for both physical recordings");
    require(scan.kind == "clip" && scan.token.toStdWString() == figure && scan.end > 0 &&
                scan.location.contains("第 3 页"),
            "recording anchored to a physical scan page without OCR");
    {
        Sidebar reopened(project);
        reopened.openFile(path, true);
        auto* reader = activePdf(path);
        auto* page = reader->findChild<QWidget*>("pdfPageCanvas");
        require(yellowPixels(page, true) > 30 && yellowPixels(page, false) > 30,
                "reopen restores both marks");
        auto* list = reopened.findChild<QListWidget*>();
        require(list && list->count() == 4, "sidebar reloads four persisted notes");
        list->setCurrentRow(0);
        for (auto* b : reopened.findChildren<QPushButton*>())
            if (b->text() == QStringLiteral("定位原文"))
                b->click();
        require(reader->selection() && reader->selection()->token == second,
                "sidebar locate returns to second occurrence after reopening");
        list->setCurrentRow(3);
        for (auto* b : reopened.findChildren<QPushButton*>())
            if (b->text() == QStringLiteral("定位原文"))
                b->click();
        require(reader->selection() && reader->selection()->token == figure,
                "sidebar locates image area after reopening");
    }
    QWidget owner;
    ServiceJobs jobs(&owner, project);
    bool done = false, ok = false;
    QString error;
    const auto reports = project + "/reports";
    QEventLoop exportLoop;
    jobs.exportNotes(notes, reports, "both", false, [&](bool success, const QString& detail) {
        ok = success;
        error = detail;
        done = true;
        exportLoop.quit();
    });
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, &exportLoop, [&] { jobs.cancel(); });
    deadline.start(30000);
    if (!done)
        exportLoop.exec();
    if (!ok)
        throw std::runtime_error(("export PDF notes: " + error).toStdString());
    QFile markdown(reports + "/review.md");
    require(markdown.open(QIODevice::ReadOnly), "open exported PDF notes");
    auto md = QTextDocumentFragment::fromHtml(QString::fromUtf8(markdown.readAll()).remove('\\'))
                  .toPlainText();
    require(md.contains(scan.location) && md.contains(scan.quote),
            "Markdown exports scanned region and coordinates");
    QProcess extract;
    extract.start("tar.exe", {"-xOf", reports + "/review.docx", "word/document.xml"});
    require(extract.waitForFinished(10000) && extract.exitCode() == 0, "read exported Word report");
    const auto xml = QString::fromUtf8(extract.readAllStandardOutput());
    require(xml.contains(scan.location) && xml.contains(scan.quote),
            "Word exports scanned region and coordinates");
    std::printf("PDF microphone: solo [0,%lld), global [0,%lld), nested [%lld,%lld), scan [0,%lld); "
                "reopened exact "
                "anchor and highlights.\n",
                static_cast<long long>(solo.end), static_cast<long long>(full.end),
                static_cast<long long>(clip.start), static_cast<long long>(clip.end),
                static_cast<long long>(scan.end));
}
} // namespace
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try {
        QTemporaryDir dir;
        const QString path = dir.filePath("重复原句.pdf");
        writePdf(path);
        if (app.arguments().contains("--sumatra")) {
            nativeOpen(path, dir.filePath("native"));
            std::puts("PASS background PDF, restore, close, recent documents and locating a saved note");
            return 0;
        }
        if (app.arguments().contains("--floating")) {
            floatingSidebar(path, dir.filePath("panel"));
            std::puts("PASS floating sidebar, drag, toolbar, following and manual hide");
            return 0;
        }
        if (app.arguments().contains("--pending-microphone")) {
            pendingMicrophone(path, dir.filePath("pending"));
            return 0;
        }
        if (app.arguments().value(1) == "--pending-global" && app.arguments().size() == 3) {
            cancelledGlobal(app.arguments().at(2), dir.filePath("global"));
            return 0;
        }
        if (app.arguments().contains("--microphone")) {
            QString image;
            for (const QString& arg : app.arguments())
                if (arg.startsWith("--toolbar-image="))
                    image = arg.mid(16);
            liveMicrophone(path, dir.filePath("临时审阅"), image);
            return 0;
        }
        if (app.arguments().contains("--close")) {
            closeSource(path, dir.filePath("closed"));
            std::puts(
                "PDF: closing the source disables both recording actions and keeps existing notes.");
            return 0;
        }
        wheelTurns(path);
        const auto large = dir.filePath("long.pdf");
        writePdf(large, false, true);
        longPage(large);
        voice::Selection saved;
        voice::Selection area;
        {
            PdfReader reader(path);
            require(!reader.testAttribute(Qt::WA_QuitOnClose),
                    "closing a PDF leaves the recording sidebar running");
            reader.show();
            app.processEvents();
            auto* page = reader.findChild<QWidget*>("pdfPageCanvas");
            auto* number = reader.findChild<QSpinBox*>("pdfPageNumber");
            require(page && number && number->maximum() == 3, "reader exposes three pages");
            auto* viewport = reader.findChild<QScrollArea*>()->viewport();
            QWheelEvent scrollPage({20, 20}, viewport->mapToGlobal(QPoint(20, 20)), {}, {0, -120},
                                   Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
            QApplication::sendEvent(viewport, &scrollPage);
            require(number->value() == 2, "mouse wheel reads into the next page");
            number->setValue(1);
            auto line = [&](int base) {
                const auto x = page->width() / 250.;
                const auto y = page->height() / 200.;
                drag(page, {35 * x, (200 - base - 5) * y}, {89 * x, (200 - base - 5) * y});
                auto s = reader.selection();
                require(s && s->quote == L"repeat", "mouse-selected six actual PDF characters");
                return *s;
            };
            auto first = line(160);
            saved = line(110);
            require(first.token != saved.token, "duplicate quotes have distinct anchors");
            drag(page, {35 * page->width() / 250., 85 * page->height() / 200.},
                 {140 * page->width() / 250., 85 * page->height() / 200.});
            require(reader.selection() && reader.selection()->token == saved.token,
                    "releasing a drag beyond the last glyph selects to line end");
            drag(page, {35 * page->width() / 250., 85 * page->height() / 200.},
                 {double(page->width() + 8), 85 * page->height() / 200.});
            require(reader.selection() && reader.selection()->token == saved.token,
                    "releasing outside page edge keeps the whole selected line");
            number->setValue(3);
            require(!reader.selection(), "image-only page clears old text selection");
            const auto scan = page->grab().toImage();
            require(scan.pixelColor(scan.width() / 4, scan.height() / 3).red() < 190,
                    "scanned raster is visible");
            auto* areaMode = reader.findChild<QPushButton*>("pdfRegionMode");
            require(areaMode && areaMode->isCheckable(), "scan and figure region tool");
            areaMode->click();
            auto region = [&](qreal left, qreal top) {
                drag(page, {left * page->width(), top * page->height()},
                     {(left + .12) * page->width(), (top + .1) * page->height()});
                auto s = reader.selection();
                require(s && s->token.starts_with(L"pdf1r/") &&
                            s->location.find(L"区域") != std::wstring::npos,
                        "selected PDF image region has portable anchor and exportable location");
                return *s;
            };
            const auto upper = region(.12, .10);
            area = region(.60, .75);
            require(area.token != upper.token, "two rectangles on a scan have independent identities");
            reader.setHighlights({area});
            areaMode->click();
            require(!reader.selection() && yellowPixels(page, true) > 100 &&
                        yellowPixels(page, false) == 0,
                    "only the saved rectangle is highlighted on a textless page");
            number->setValue(1);
            reader.setHighlights({saved});
            require(yellowPixels(page, true) > 30 && yellowPixels(page, false) == 0,
                    "yellow highlight marks only the second occurrence");
            reader.setHighlights({});
            require(yellowPixels(page, true) == 0, "removing note removes persistent highlight");
            number->setValue(2);
            drag(page, {165 * page->width() / 200., 35 * page->height() / 250.},
                 {165 * page->width() / 200., 89 * page->height() / 250.});
            auto rotated = reader.selection();
            require(rotated && rotated->quote == L"repeat" && saved.token != rotated->token,
                    "rotated page hit-test maps to original text");
            areaMode->click();
            const auto rotatedArea = region(.68, .72);
            number->setValue(1);
            require(reader.reveal(rotatedArea) && number->value() == 2,
                    "region reveal restores rotated page");
            for (auto* button : reader.findChildren<QPushButton*>())
                if (button->text() == QStringLiteral("放大"))
                    button->click();
            require(reader.selection() && reader.selection()->token == rotatedArea.token,
                    "zoom preserves exact normalized region");
        }
        {
            PdfReader reader(path);
            require(reader.reveal(saved) && reader.selection()->token == saved.token,
                    "reopen and locate exact second occurrence");
            auto wrong = saved;
            wrong.quote = L"altered";
            require(!reader.reveal(wrong), "quote mismatch cannot select different text");
            require(reader.reveal(area) && reader.selection()->token == area.token,
                    "reopen an exact region on a scan");
            auto native = saved;
            const auto parts = QString::fromStdWString(saved.token).split('/');
            const auto quads =
                QByteArray("[[0,30,122,95,122,30,108,95,108]]")
                    .toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
            native.token = ("sum1/" + parts[1] + "/" + QString::fromLatin1(quads)).toStdWString();
            native.host = L"SumatraPDF";
            reader.setHighlights({native});
            require(reader.reveal(native) && reader.selection()->token == native.token,
                    "a stored native Sumatra mark works in the compatibility reader");
        }
        writePdf(path, true);
        PdfReader changed(path);
        require(!changed.reveal(saved), "changed bytes at same path reject historical anchor");
        require(!changed.reveal(area), "changed bytes reject historical figure region");
        std::puts("PDF: rendered pages, duplicate text, mixed viewport rotation, highlights, reopening "
                  "and revision identity passed.");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "PDF: %s\n", e.what());
        return 1;
    }
}
