#include "app/sidebar.hpp"
#include "audio/stream.hpp"
#include <QApplication>
#include <QComboBox>
#include <QFile>
#include <QElapsedTimer>
#include <QProcess>
#include <QThread>
#include <QListWidget>
#include <QMenu>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <cstdio>
#include <stdexcept>

static void check(bool ok, const char* reason) {
    if (!ok)
        throw std::runtime_error(reason);
}
static void relaunchHidden(const QString& project) {
    QProcess primary;
    const auto program = QCoreApplication::applicationDirPath() + "/VoiceReview.exe";
    const QStringList args{"--project", project};
    primary.start(program, args);
    check(primary.waitForStarted(), "start packaged entry point");
    struct Search {
        DWORD pid;
        HWND window;
    } search{DWORD(primary.processId()), nullptr};
    QElapsedTimer elapsed;
    elapsed.start();
    while (!search.window && elapsed.elapsed() < 8000) {
        EnumWindows(
            [](HWND w, LPARAM arg) -> BOOL {
                DWORD pid;
                GetWindowThreadProcessId(w, &pid);
                auto& target = *reinterpret_cast<Search*>(arg);
                if (pid == target.pid && IsWindowVisible(w) &&
                    GetPropW(w, L"VoiceReview.Sidebar.Window")) {
                    target.window = w;
                    return FALSE;
                }
                return TRUE;
            },
            reinterpret_cast<LPARAM>(&search));
        if (!search.window)
            QThread::msleep(25);
    }
    check(search.window, "find visible primary window");
    DWORD_PTR reply;
    check(
        SendMessageTimeoutW(search.window, WM_SYSCOMMAND, SC_CLOSE, 0, SMTO_ABORTIFHUNG, 2000, &reply) &&
            !IsWindowVisible(search.window),
        "native close failed to hide the sidebar");
    QProcess second;
    second.start(program, args);
    check(second.waitForFinished(5000) && second.exitCode() == 0,
          "relaunch did not restore the existing instance");
    elapsed.restart();
    while (!IsWindowVisible(search.window) && elapsed.elapsed() < 3000)
        QThread::msleep(25);
    check(IsWindowVisible(search.window), "restored process did not show its original window");
    PostMessageW(search.window, WM_CLOSE, 0, 0);
    check(primary.waitForFinished(5000) && primary.exitCode() == 0, "quit the original writer");
}
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setOrganizationName("VoiceReviewFixture");
    app.setApplicationName("library-tray");
    try {
        QTemporaryDir project;
        const QString first = project.filePath("A/review.md"), other = project.filePath("B/review.md");
        QString firstId;
        {
            Store store(project.path());
            for (const auto& path : {first, other}) {
                QFile file(path);
                check(QDir().mkpath(QFileInfo(file).absolutePath()) && file.open(QIODevice::WriteOnly),
                      "create source");
                file.close();
                auto id = store.begin(path, true);
                voice::ChunkWriter audio(store.audioDir(id).toStdWString());
                audio.append(std::vector<qint16>(1600, 11));
                store.closeRecording(id, audio.seal());
                store.addTranscript(id, path == first ? "机器原稿 A" : "机器原稿 B", "local");
                if (path == first)
                    firstId = id;
            }
        }
        const QString manual = "保留 α、下标和换行。\n第二段手动校对。";
        for (int opening = 0; opening < 2; ++opening) {
            Sidebar panel(project.path());
            panel.show();
            auto* docs = panel.findChild<QComboBox*>();
            auto* editor = panel.findChild<QTextEdit*>();
            auto select = [&](const QString& path) {
                int index = docs->findData(path);
                check(index >= 0, "source missing from history");
                docs->setCurrentIndex(index);
                docs->activated(index);
            };
            check(docs->count() == 2 && docs->itemText(0) != docs->itemText(1),
                  "same filenames from different folders look identical in history");
            select(first);
            if (opening == 0)
                editor->setPlainText(manual);
            check(editor->toPlainText() == manual, "manual revision not restored");
            select(other);
            check(editor->toPlainText().isEmpty(), "revision leaked into another document");
            select(first);
            check(editor->toPlainText() == manual, "switching documents discarded a revision");
            auto* hide = panel.findChild<QPushButton*>("hideToTray");
            auto* compactHide = panel.findChild<QPushButton*>("compactHideToTray");
            auto* restore = panel.findChild<QAction*>("restoreSidebar");
            check(hide && compactHide && restore, "close and restore controls missing");
            auto* page = panel.findChild<QScrollArea*>("sidebarScroll");
            QApplication::processEvents();
            check(page && !page->verticalScrollBar()->maximum(),
                  "normal-height sidebar hides its editor");
            panel.resize(336, 365);
            QApplication::processEvents();
            check(page->verticalScrollBar()->maximum() > 0 && hide->isVisibleTo(&panel),
                  "short sidebar should scroll its content and keep the close control");
            hide->click();
            panel.show();
            check(!panel.isVisible(), "host activity reopened a manually hidden sidebar");
            restore->trigger();
            check(panel.isVisible(), "tray failed to restore sidebar");
            panel.findChild<QPushButton*>("foldToolbar")->click();
            check(compactHide->isVisible(), "compact toolbar has no close control");
            compactHide->click();
            check(!panel.isVisible(), "compact toolbar stayed visible");
            restore->trigger();
        }
        Store db(project.path());
        auto note = db.items(first).value(0);
        check(note.id == firstId && note.correction == manual && note.raw == "机器原稿 A" &&
                  voice::readableSamples(db.audioDir(firstId).toStdWString()) == 1600,
              "source identity, transcription, revision or audio lost on restart");
        check(db.items(first.toUpper()).value(0).correction == manual,
              "changing Windows path casing hid the saved notes");
        relaunchHidden(project.filePath("relaunch"));
        std::puts("PASS two same-named documents, revisions, audio, restart, close to tray and restore");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
