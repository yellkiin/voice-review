#include "app/sidebar.hpp"
#include "app/window_document.hpp"
#include "audio/stream.hpp"
#include <QApplication>
#include <QFile>
#include <QDialog>
#include <QListWidget>
#include <QPushButton>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QThreadPool>
#include <cstdio>

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setOrganizationName("VoiceReviewFixture");
    app.setApplicationName("ReviewState");
    QTemporaryDir project;
    Store store(project.path());
    const auto path = project.filePath("notes.md");
    QFile doc(path);
    if (!doc.open(QIODevice::WriteOnly))
        return 1;
    doc.close();
    auto first = store.begin(path, true);
    auto second = store.addClip(first, path, "L2", "重复", {}, 1);
    store.finish(second, 15);
    store.closeRecording(first, 20);
    store.addTranscript(first, "原稿", "local");
    store.correct(first, "第一条");
    store.correct(second, "第二条");
    Sidebar panel(project.path());
    auto* list = panel.findChild<QListWidget*>();
    auto* edit = panel.findChild<QTextEdit*>();
    auto action = [&](const QString& title) {
        for (auto* a : panel.findChildren<QAction*>())
            if (a->text() == title)
                return a;
        return static_cast<QAction*>(nullptr);
    };
    bool passed = true;
    auto check = [&](bool ok, const char* reason) {
        if (!ok)
            std::fprintf(stderr, "FAIL %s\n", reason);
        passed &= ok;
    };
    const auto wanted = QStringLiteral("C:/A/report.md");
    check(!matchesDocumentWindow(wanted, "report.md - editor", "C:/B/report.md"),
          "a same-name document in another folder matched the launch request");
    check(!matchesDocumentWindow(wanted, "old-report.md - editor", {}),
          "part of a title matched an unrelated document");
    check(matchesDocumentWindow("C:/A/审查 - 二稿.txt", "审查 - 二稿.txt - 记事本", {}) &&
              !matchesDocumentWindow(wanted, "report.md - backup.md - editor", {}),
          "separators inside a document name changed its identity");
    check(matchesDocumentWindow(wanted, "report - Word", "C:/A/report.md") &&
              matchesDocumentWindow(wanted, "report.md - Notepad", {}),
          "native path or global-only title failed to identify the requested file");
    if (!edit || !list || list->count() != 2) {
        std::fprintf(stderr, "FAIL failed to load both fixture notes (count %d)\n",
                     list ? list->count() : -1);
        return 1;
    }
    auto* copy = action("原稿复制到修订稿");
    if (!copy) {
        std::fprintf(stderr, "FAIL missing transcript copy action\n");
        return 1;
    }
    list->setCurrentRow(1);
    copy->trigger();
    check(edit->toPlainText() == "第二条", "copying a missing transcript erased the revision");
    list->setCurrentRow(0);
    copy->trigger();
    check(edit->toPlainText() == "原稿", "copy did not use the raw transcript");
    edit->undo();
    check(edit->toPlainText() == "第一条", "cannot undo replacement of a manual revision");

    // The source has no audio fixture. The queued transcription fails during local preparation,
    // after the user has selected and started editing a different note.
    for (auto* b : panel.findChildren<QPushButton*>()) {
        if (b->text() != "转文字")
            continue;
        QTimer::singleShot(0, [] {
            if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget()))
                dialog->accept();
        });
        b->click();
        break;
    }
    list->setCurrentRow(1);
    edit->moveCursor(QTextCursor::End);
    edit->insertPlainText("继续写");
    QThreadPool::globalInstance()->waitForDone();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    check(list->currentItem()->data(Qt::UserRole).toString() == second,
          "a completed background task selected its original note");
    check(edit->document()->isUndoAvailable(), "background completion cleared editing history");
    edit->undo();
    check(edit->toPlainText() == "第二条", "background completion disrupted the active draft");
    list->setCurrentRow(0);
    panel.findChild<QAction*>("deleteNotes")->trigger();
    panel.findChild<QPushButton*>("trashToggle")->click();
    copy->trigger();
    check(!edit->isEnabled() && store.items(path, true).front().correction == "第一条",
          "recycled note changed through the copy menu");
    QPushButton* playback = nullptr;
    for (auto* b : panel.findChildren<QPushButton*>())
        if (b->text() == "回听")
            playback = b;
    if (!playback) {
        std::fprintf(stderr, "FAIL missing playback action\n");
        return 1;
    }
    voice::ChunkWriter writer(store.audioDir(first).toStdWString());
    writer.append(std::vector<qint16>(20, 0));
    writer.seal();
    auto* pool = QThreadPool::globalInstance();
    pool->setMaxThreadCount(1);
    QSemaphore release;
    pool->start([&] { release.acquire(); });
    playback->click();
    check(playback->text() == "取消回听", "a long playback preparation has no stop control");
    action("取消后台任务")->trigger();
    release.release();
    pool->waitForDone();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    check(playback->text() == "回听", "cancelled playback did not release its button");
    check(!QFile::exists(project.filePath("tmp/playback.wav")),
          "cancelled playback still published audio");
    panel.show();
    pool->start([&] { release.acquire(); });
    playback->click();
    panel.close();
    release.release();
    pool->waitForDone();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
    check(!panel.isVisible(), "exit while preparing playback left the sidebar open");
    return passed ? 0 : 1;
}
