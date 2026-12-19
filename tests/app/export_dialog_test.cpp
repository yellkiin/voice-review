#include "app/sidebar.hpp"
#include "audio/stream.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QProcess>
#include <QPushButton>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QXmlStreamReader>
#include <cstdio>
#include <stdexcept>

namespace {
void check(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}
QByteArray contents(const QString& path) {
    QFile file(path);
    check(file.open(QIODevice::ReadOnly), "missing export output");
    return file.readAll();
}
QString wordText(const QString& report) {
    QProcess tar;
    tar.start("tar.exe", {"-xOf", report, "word/document.xml"});
    check(tar.waitForFinished(10000) && tar.exitCode() == 0, "missing DOCX main part");
    QXmlStreamReader xml(tar.readAllStandardOutput());
    QString text;
    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.isStartElement() && xml.name() == u"t")
            text += xml.readElementText();
    }
    check(!xml.hasError(), "invalid Word XML");
    return text;
}
void run() {
    QTemporaryDir project;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, project.path());
    const auto library = project.filePath("library");
    Store store(library);
    const auto first = project.filePath("论文初稿.md");
    const auto other = project.filePath("other.md");
    for (auto doc : {other, first}) {
        QFile file(doc);
        check(file.open(QIODevice::WriteOnly), "could not create fixture");
    }
    const auto secondDoc = store.begin(other, true);
    store.correct(secondDoc, "另一份文档");
    store.finish(secondDoc, 16000);
    store.addTranscript(secondDoc, "中断前的原稿", "local");
    store.recover(secondDoc, 0);
    auto full = store.begin(first, true);
    voice::ChunkWriter writer(store.audioDir(full).toStdWString());
    writer.append(std::vector<qint16>(160000, 1031));
    for (int i = 1; i <= 3; ++i) {
        auto id = store.addClip(full, first, QString("L%1").arg(i), QString("摘录%1").arg(i), {},
                                i * 16000, "VS Code");
        store.finish(id, (i + 1) * 16000);
        store.addTranscript(id, QString("原稿%1").arg(i), "local");
        store.correct(id, QString("修订%1").arg(i) + (i == 2 ? "" : " 需改"));
    }
    store.closeRecording(full, writer.seal());
    Sidebar panel(library);
    panel.show();
    auto* list = panel.findChild<QListWidget*>();
    auto* docs = panel.findChild<QComboBox*>();
    check(list && docs && list->count() == 4, "wrong initial document");
    auto* launch = panel.findChild<QPushButton*>("exportNotes");
    check(launch && launch->isEnabled(), "export button missing");
    list->setCurrentRow(1);
    list->item(3)->setSelected(true);
    list->item(2)->setSelected(true);
    auto* search = panel.findChild<QLineEdit*>("noteSearch");
    check(search, "missing note search");
    search->setText("需改");
    check(list->item(2)->isHidden() && list->selectedItems().size() == 2,
          "search should leave two selected notes");
    const auto parent = project.filePath("报告 [2]");
    check(QDir().mkpath(parent), "create output parent");
    QString problem;
    auto inspect = [&](bool submit) {
        QTimer::singleShot(0, [&problem, parent, submit] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            try {
                check(dialog, "export dialog missing");
                auto* scope = dialog->findChild<QComboBox*>("exportScope");
                auto* format = dialog->findChild<QComboBox*>("exportFormat");
                auto* summary = dialog->findChild<QLabel*>("exportSummary");
                auto* clips = dialog->findChild<QCheckBox*>("exportClips");
                auto* directory = dialog->findChild<QLineEdit*>("exportDirectory");
                auto* open = dialog->findChild<QCheckBox*>("openAfterExport");
                auto* accept = dialog->findChild<QPushButton*>("exportSubmit");
                check(scope && format && summary && clips && directory && open && accept,
                      "export options are not all available in one dialog");
                check(scope->currentData() == "selected" && summary->text().contains("2 条") &&
                          summary->text().contains("00:02") && !clips->isEnabled(),
                      "hidden selections or unselected full recording affected the preview");
                scope->setCurrentIndex(scope->findData("visible"));
                check(scope->currentData() == "visible" && summary->text().contains("2 条"),
                      "filtered report did not use actual matches");
                scope->setCurrentIndex(scope->findData("all"));
                clips->setChecked(false);
                check(clips->isEnabled() && summary->text().contains("4 条") &&
                          summary->text().contains("00:10"),
                      "shared recording counted more than once");
                clips->setChecked(true);
                check(summary->text().contains("00:13"), "missing extra clip file duration");
                scope->setCurrentIndex(scope->findData("selected"));
                directory->setText("missing");
                accept->click();
                check(dialog->isVisible(), "relative output path dismissed the dialog");
                directory->setText(parent);
                open->setChecked(false);
                if (submit)
                    accept->click();
                else
                    dialog->reject();
            } catch (const std::exception& e) {
                problem = QString::fromUtf8(e.what());
                if (dialog)
                    dialog->reject();
            }
        });
        launch->click();
        if (!problem.isEmpty())
            throw std::runtime_error(problem.toStdString());
    };
    inspect(false);
    check(QDir(parent).isEmpty(), "cancelling created output");
    inspect(true);
    const auto index = docs->findData(other);
    docs->setCurrentIndex(index);
    docs->activated(index);
    QElapsedTimer timer;
    timer.start();
    while (!launch->isEnabled() && timer.elapsed() < 30000) {
        QApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(10);
    }
    QDir reports(parent);
    const auto dirs = reports.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    check(dirs.size() == 1, "expected a single dedicated result folder");
    QDir result(reports.filePath(dirs.front()));
    for (const auto& text : {QString::fromUtf8(contents(result.filePath("review.md"))),
                             wordText(result.filePath("review.docx"))}) {
        for (auto s : {"摘录1", "原稿1", "修订1", "摘录3", "原稿3", "修订3"})
            check(text.contains(s), "export lost selected text, raw transcript or correction");
        for (auto s : {"摘录2", "原稿2", "修订2", "全局意见", "另一份文档"})
            check(!text.contains(s), "export scope changed after switching document");
    }
    QDir audio(result.filePath("audio"));
    auto waves = audio.entryList({"*.wav"}, QDir::Files);
    check(waves.size() == 2, "expected exactly two standalone clip files");
    for (const auto& wave : waves)
        check(contents(audio.filePath(wave)).size() == 32044, "audio includes unselected samples");
    check(launch->isEnabled(), "text-only recovery cannot be exported");
    QTimer::singleShot(0, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        auto* summary = dialog->findChild<QLabel*>("exportSummary");
        if (!summary->text().contains("音频不可用") ||
            QDir::fromNativeSeparators(dialog->findChild<QLineEdit*>("exportDirectory")->text()) !=
                parent) {
            problem = "missing recovery notice or last successful export folder";
            dialog->reject();
            return;
        }
        dialog->findChild<QCheckBox*>("openAfterExport")->setChecked(false);
        dialog->findChild<QPushButton*>("exportSubmit")->click();
    });
    launch->click();
    if (!problem.isEmpty())
        throw std::runtime_error(problem.toStdString());
    timer.restart();
    while (!launch->isEnabled() && timer.elapsed() < 30000) {
        QApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(10);
    }
    auto second = reports.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    second.removeAll(dirs.front());
    check(second.size() == 1, "missing recovered report");
    QDir recovered(reports.filePath(second.front()));
    for (const auto& text : {QString::fromUtf8(contents(recovered.filePath("review.md"))),
                             wordText(recovered.filePath("review.docx"))})
        check(text.contains("中断前的原稿") && text.contains("另一份文档") &&
                  text.contains("音频不可用") && !text.contains(".wav") && !text.contains("修订1"),
              "missing recovered text or false audio link");
    check(QDir(recovered.filePath("audio")).entryList(QDir::Files).isEmpty(),
          "text-only recovery produced a fake WAV");
}
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setOrganizationName("VoiceReviewFixture");
    app.setApplicationName("ExportDialog");
    try {
        run();
        std::puts(
            "PASS unified export, filtered multi-select, WAV duration, revision and document switch");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL %s\n", e.what());
        return 1;
    }
}
