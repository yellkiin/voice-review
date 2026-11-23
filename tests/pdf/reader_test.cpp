#include "pdf/reader.hpp"
#include "app/sidebar.hpp"
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QLabel>
#include <QListWidget>
#include <QMouseEvent>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTextDocumentFragment>
#include <QThread>
#include <cstdio>
#include <stdexcept>

namespace {
void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}
QByteArray makePdf(bool changed = false) {
    const QByteArray commands("BT /F1 18 Tf 30 160 Td (repeat) Tj 0 -50 Td (repeat) Tj ET");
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
void writePdf(const QString& path, bool changed = false) {
    QFile file(path);
    auto bytes = makePdf(changed);
    require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(), "write fixture");
}
void drag(QWidget* page, QPointF a, QPointF b) {
    auto send = [&](QEvent::Type type, QPointF pos, Qt::MouseButton button, Qt::MouseButtons buttons) {
        QMouseEvent event(type, pos, page->mapToGlobal(pos), button, buttons, Qt::NoModifier);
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
        sidebar.openFile(path);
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
        reopened.openFile(path);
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
        if (app.arguments().contains("--microphone")) {
            QString image;
            for (const QString& arg : app.arguments())
                if (arg.startsWith("--toolbar-image="))
                    image = arg.mid(16);
            liveMicrophone(path, dir.filePath("临时审阅"), image);
            return 0;
        }
        voice::Selection saved;
        voice::Selection area;
        {
            PdfReader reader(path);
            require(!reader.testAttribute(Qt::WA_QuitOnClose), "closing a PDF leaves the recording sidebar running");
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
