#include "sidebar.hpp"
#include "note_style.hpp"
#include <QApplication>
#include <QStandardPaths>
#include <QDir>
#include <QCommandLineParser>
#include <QLockFile>
#include <QMessageBox>
#include <QStyleHints>
#include <cstdio>
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    app.setOrganizationName("VoiceReview");
    app.setApplicationName("VoiceReview");
    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addOption({"project", "Review data directory", "directory"});
    parser.addOption({"smoke", "Start a test window and close it automatically"});
    parser.addPositionalArgument("file", "Document to open", "[file]");
    parser.process(app);
    auto project = parser.value("project");
    if (project.isEmpty())
        project =
            QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/projects/default";
    if (!QDir().mkpath(project))
        return 2;
    QLockFile lock(project + "/writer.lock");
    if (!lock.tryLock(0)) {
        qint64 owner = 0;
        if (!parser.isSet("smoke") && parser.positionalArguments().isEmpty() &&
            lock.getLockInfo(&owner, nullptr, nullptr) && Sidebar::restoreInstance(owner))
            return 0;
        if (!parser.isSet("smoke"))
            QMessageBox::information(nullptr, "语音批注", "这个批注库已经打开。");
        return 3;
    }
    app.setWindowIcon(QIcon(reviewMark(32)));
    try {
        Sidebar win(project);
        win.show();
        if (!parser.positionalArguments().isEmpty())
            win.openFile(parser.positionalArguments().front(), parser.isSet("smoke"));
        if (parser.isSet("smoke"))
            QTimer::singleShot(600, &app, &QCoreApplication::quit);
        return app.exec();
    } catch (const std::exception& e) {
        if (parser.isSet("smoke"))
            fprintf(stderr, "%s\n", e.what());
        else
            QMessageBox::critical(nullptr, "语音批注", QString::fromUtf8(e.what()));
        return 1;
    }
}
