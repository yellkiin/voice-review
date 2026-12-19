#include "app/sidebar.hpp"
#include <QApplication>
#include <QComboBox>
#include <QFile>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTextEdit>
#include <cstdio>
#include <stdexcept>

static void check(bool ok, const char* msg) {
    if (!ok)
        throw std::runtime_error(msg);
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setOrganizationName("VoiceReviewFixture");
    app.setApplicationName("navigation");
    try {
        QTemporaryDir project;
        Store db(project.path());
        auto file = project.filePath("sample.cpp");
        QFile source(file);
        check(source.open(QIODevice::WriteOnly), "create sample");
        source.close();
        const auto recording = db.begin(file, true);
        const auto first =
            db.addClip(recording, file, "第 3 行", "长句" + QString(300, 'x') + "矩阵", {}, 1500);
        const auto next = db.addClip(recording, file, "第 9 行", "另一个例子", {}, 2400);
        db.finish(first, 2200);
        db.finish(next, 4800);
        db.closeRecording(recording, 5000);
        db.correct(first, "重写这个循环");
        db.addTranscript(first, "MATLAB 验证", "local");
        db.addTranscript(recording, "", "local");
        Sidebar panel(project.path());
        panel.show();
        panel.activateWindow();
        QApplication::processEvents();
        auto* list = panel.findChild<QListWidget*>();
        auto* search = panel.findChild<QLineEdit*>("noteSearch");
        auto* missing = panel.findChild<QPushButton*>("missingOnly");
        auto* editor = panel.findChild<QTextEdit*>();
        check(list && search && missing && editor, "missing search / filter controls");
        list->setFocus();
        QTest::keyClick(list, Qt::Key_F, Qt::ControlModifier);
        check(search->hasFocus(), "Ctrl+F must focus the matching document search");
        auto match = [&](const QString& value, int row) {
            search->setText(value);
            QApplication::processEvents();
            if (list->currentRow() != row || list->selectedItems().size() != 1 ||
                !list->item(row)->isSelected() || list->item(row)->isHidden())
                throw std::runtime_error(QString("search %1 expected row %2, got row %3 (%4 selected)")
                                             .arg(value)
                                             .arg(row)
                                             .arg(list->currentRow())
                                             .arg(list->selectedItems().size())
                                             .toStdString());
        };
        list->selectAll();
        match("矩阵", 1);
        match("matlab", 1);
        match("重写", 1);
        match("第 9 行", 2);
        search->setText("未命中任何条目");
        check(list->selectedItems().isEmpty() && !editor->isEnabled(), "hidden notes stayed editable");
        QTest::keyClick(search, Qt::Key_Escape);
        check(search->text().isEmpty() && !list->item(0)->isHidden(), "Escape did not clear search");
        missing->click();
        check(list->item(0)->isHidden() && list->item(1)->isHidden() && !list->item(2)->isHidden() &&
                  list->item(2)->isSelected(),
              "pending-only filter must respect even an empty saved transcript");
        missing->click();
        list->setFocus();
        QTest::keyClick(list, Qt::Key_F2);
        check(editor->hasFocus(), "F2 did not focus the active correction");
        QTest::keyClicks(editor, "a b");
        check(editor->toPlainText() == "a b", "typing in a revision triggered a playback shortcut");
        QTest::keyClick(editor, Qt::Key_Escape);
        check(list->hasFocus(), "Escape must return from editing to the list");
        match("a b", 2);
        check(db.items(file).at(2).correction == "a b", "search lost current draft");
        search->clear();
        auto fault = QSqlDatabase::addDatabase("QSQLITE", "simulated-write-failure");
        fault.setDatabaseName(project.filePath("review.sqlite3"));
        check(fault.open(), "open fault injector");
        QSqlQuery q(fault);
        check(q.exec("CREATE TRIGGER reject_edit BEFORE UPDATE OF correction ON note "
                     "BEGIN SELECT RAISE(ABORT, 'simulated write failure'); END"),
              "arm write failure");
        editor->setPlainText("写入失败的修订");
        list->setCurrentRow(1);
        list->setCurrentRow(2);
        check(editor->toPlainText() == "写入失败的修订", "draft discarded after a failed write");
        auto* retry = panel.findChild<QPushButton*>("retryDrafts");
        check(retry && retry->isVisible(), "no visible retry after failed save");
        check(q.exec("DROP TRIGGER reject_edit"), "release simulated error");
        retry->click();
        check(db.items(file).at(2).correction == "写入失败的修订" && !retry->isVisible(),
              "failed draft did not reach disk after retry");
        std::puts("PASS shortcuts, filters, full quotes, drafts and hidden selections");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAIL %s\n", e.what());
        return 1;
    }
}
