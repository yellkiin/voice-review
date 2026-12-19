#include "app/sidebar.hpp"
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QPlainTextEdit>
#include <QScreen>
#include <QContextMenuEvent>
#include <QFile>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QSignalSpy>
#include <QMouseEvent>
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
        if (app.arguments().contains("--revision")) {
            list->setCurrentRow(1);
            auto* raw = panel.findChild<QLabel*>("rawPreview");
            check(raw, "missing raw preview");
            auto open = [&](QWidget* target, const QString& expected) {
                QTest::mouseDClick(target, Qt::LeftButton);
                QApplication::processEvents();
                auto* d = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                check(d && d->objectName() == "revisionDialog" && d->width() > panel.width(),
                      "double click did not open the large editor");
                check((d->geometry().center() - panel.screen()->availableGeometry().center())
                              .manhattanLength() < 50,
                      "editor did not open in the center of the work area");
                auto* text = d->findChild<QPlainTextEdit*>("revisionDraft");
                check(text && text->toPlainText() == expected, "wrong draft in editor");
                return text;
            };
            auto* draft = open(raw, "MATLAB 验证");
            auto* compare = draft->window()->findChild<QPushButton*>("compareText");
            auto* reference = draft->window()->findChild<QPlainTextEdit*>("revisionReference");
            compare->click();
            check(reference->isReadOnly() && reference->isVisible() &&
                      reference->toPlainText() == "重写这个循环",
                  "current correction not available for comparison");
            const auto updated = QStringLiteral("这里需要修改。\n下一段带上下标 α₁。");
            draft->setPlainText(updated);
            check(db.items(file).at(1).correction == "重写这个循环", "draft saved before Ctrl+S");
            QTest::keyClick(draft, Qt::Key_S, Qt::ControlModifier);
            check(db.items(file).at(1).correction == updated && editor->toPlainText() == updated &&
                      db.items(file).at(1).raw == "MATLAB 验证" &&
                      db.transcriptHistory(first).size() == 1,
                  "Ctrl+S changed the transcript or did not save the revision");
            QTest::keyClick(draft, Qt::Key_Escape);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            draft = open(editor->viewport(), updated);
            draft->insertPlainText("再改：");
            draft->window()->findChild<QPushButton*>("saveRevision")->click();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            check(db.items(file).at(1).correction == "再改：" + updated &&
                      !QApplication::activeModalWidget(),
                  "revision button did not save and close");
            draft = open(raw, "MATLAB 验证");
            QTest::keyClick(draft, Qt::Key_Escape);
            check(db.items(file).at(1).correction == "再改：" + updated, "cancel overwrote revision");
            std::puts("PASS double-click raw and correction, Ctrl+S, continued edit, cancel, immutable "
                      "original");
            return 0;
        }
        if (app.arguments().contains("--note-actions")) {
            auto choose = [&](int row) {
                list->setCurrentRow(row, QItemSelectionModel::ClearAndSelect);
                list->setFocus();
            };
            auto rightClick = [&](int row) {
                list->scrollToItem(list->item(row));
                auto* view = list->viewport();
                auto pos = list->visualItemRect(list->item(row)).center();
                QTest::mouseClick(view, Qt::RightButton, Qt::NoModifier, pos);
                QContextMenuEvent event(QContextMenuEvent::Mouse, pos, view->mapToGlobal(pos));
                if (!QApplication::activePopupWidget())
                    QApplication::sendEvent(view, &event);
                QApplication::processEvents();
                auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                check(menu && menu->objectName() == "noteMenu", "missing right-click menu");
                return menu;
            };
            auto clickAction = [&](QMenu* menu, QAction* action) {
                const auto center = menu->actionGeometry(action).center();
                check(menu->actionAt(center) == action, "context action not hit-testable");
                QSignalSpy clicked(action, &QAction::triggered);
                // A real mouse travels away from the initial context click before pressing.
                for (int i = 0; i < 12; ++i) {
                    const QPoint p = center + QPoint(2 * (i - 11), 0);
                    QMouseEvent motion(QEvent::MouseMove, p, menu->mapToGlobal(p), Qt::NoButton,
                                       Qt::NoButton, Qt::NoModifier);
                    QApplication::sendEvent(menu, &motion);
                }
                QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier, center);
                QApplication::processEvents();
                check(!menu->isVisible(), "click did not dismiss note menu");
                check(clicked.count() == 1, "mouse click did not trigger the menu action");
            };
            choose(1);
            QTest::keyClick(list, Qt::Key_Backspace);
            check(list->count() == 3, "Backspace deleted a note");
            QTest::keyClick(list, Qt::Key_Delete);
            check(list->count() == 2 && db.items(file, true).value(0).id == first &&
                      list->currentItem()->data(Qt::UserRole) == next,
                  "Delete did not recycle the selected note and focus its neighbor");
            auto* bin = panel.findChild<QPushButton*>("trashToggle");
            check(bin && bin->isVisible(), "recycle bin missing from list header");
            bin->click();
            list->setFocus();
            QTest::keyClick(list, Qt::Key_Delete);
            check(list->count() == 1, "Delete removed an item from the recycle bin");
            auto* menu = rightClick(0);
            auto* restore = menu->findChild<QAction*>("restoreNotes");
            check(restore && restore->isVisible() && restore->isEnabled(), "restore unavailable");
            clickAction(menu, restore);
            check(db.items(file).at(1).correction == "重写这个循环" &&
                      db.items(file).at(1).raw == "MATLAB 验证",
                  "restore lost revision or transcript");
            if (list->count() == 0)
                bin->click();
            choose(0);
            menu = rightClick(1);
            auto* remove = menu->findChild<QAction*>("deleteNotes");
            check(remove && remove->isEnabled() && list->currentRow() == 1, "wrong right-click target");
            clickAction(menu, remove);
            check(db.items(file, true).value(0).id == first, "context menu recycled another row");
            choose(0);
            list->item(1)->setSelected(true);
            menu = rightClick(0);
            check(list->selectedItems().size() == 2, "right-click lost multi-selection");
            clickAction(menu, remove);
            check(db.items(file, true).size() == 3 && list->count() == 0, "multi-delete failed");
            bin->click();
            list->selectAll();
            auto* restoreSelected = panel.findChild<QPushButton*>("restoreSelected");
            check(restoreSelected && restoreSelected->isVisible(), "missing restore button");
            restoreSelected->click();
            check(db.items(file).size() == 3, "multi-restore failed");
            choose(1);
            editor->setFocus();
            editor->moveCursor(QTextCursor::Start);
            QTest::keyClick(editor, Qt::Key_Delete);
            check(editor->toPlainText() == "写这个循环" && list->count() == 3,
                  "Delete in the text editor recycled the comment");
            std::puts("PASS Delete, Backspace unchanged, context targets, recycle and multi-restore");
            return 0;
        }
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
