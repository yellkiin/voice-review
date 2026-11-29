#include "app/sidebar.hpp"
#include <QApplication>
#include <QDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTabWidget>
#include <stdexcept>
#include <cstdio>

static void check(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setOrganizationName("VoiceReviewFixture");
    app.setApplicationName("guide");
    try {
        QTemporaryDir project;
        Sidebar panel(project.path());
        panel.show();
        auto* open = panel.findChild<QPushButton*>("openGuide");
        check(open && open->isVisible(), "No visible Help entry on the sidebar");
        open->click();
        auto* guide = panel.findChild<QDialog*>("usageGuide");
        check(guide && guide->isVisible() && !guide->isModal(), "Guide must open alongside the source");
        auto* topics = guide->findChild<QListWidget*>("guideTopics");
        auto* text = guide->findChild<QTextBrowser*>("guideText");
        auto* search = guide->findChild<QLineEdit*>("guideSearch");
        auto* next = guide->findChild<QPushButton*>("guideNext");
        auto* back = guide->findChild<QPushButton*>("guideBack");
        check(topics && text && search && next && back && topics->count() >= 5,
              "Missing tutorial or navigation");
        check(text->toPlainText().contains("开始选区批注") && !back->isEnabled(),
              "Missing first note walkthrough");
        next->click();
        check(topics->currentRow() == 1 && back->isEnabled(), "Next step");
        back->click();
        check(topics->currentRow() == 0, "Previous step");
        QString all;
        for (int i = 0; i < topics->count(); ++i) {
            topics->setCurrentRow(i);
            all += text->toPlainText() + "\n";
        }
        for (const auto* option : {"麦克风输入", "选区批注快捷键", "默认识别引擎", "离线模型",
                                   "安装所选模型", "设置 API Key", "安装 VS Code 适配", "复制连接命令",
                                   "WASAPI", "Whisper", "框选区域", "重新绑定当前选区", "回收站",
                                   "音频", "查看历次转写", "系统托盘", "全部转写", "SumatraPDF", "Turbo",
                                   "打开批注库文件夹"})
            check(all.contains(option), option);
        search->setText("WASAPI");
        check(text->textCursor().selectedText() == "WASAPI", "Search must reveal the matching option");
        search->setText("xyz-absent");
        check(!back->isEnabled() && !next->isEnabled() && text->toPlainText().contains("没有找到"),
              "Empty results");
        search->clear();
        check(topics->currentRow() >= 0, "Reset search");
        open->click();
        check(panel.findChildren<QDialog*>("usageGuide").size() == 1,
              "Opening Help twice duplicates the window");
        guide->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        open->click();
        check(panel.findChild<QDialog*>("usageGuide")->isVisible(), "Reopen");
        panel.findChild<QPushButton*>("openSettings")->click();
        QApplication::processEvents();
        auto* settings = panel.findChild<QDialog*>("settingsDialog");
        check(settings && settings->isVisible(), "Top-level Settings entry");
        auto* tabs = settings->findChild<QTabWidget*>("settingsTabs");
        auto* contextual = settings->findChild<QPushButton*>("settingsHelp");
        check(tabs && contextual, "Settings help entry");
        const QStringList titles = {"连续录音与快捷键", "转写和人工修订", "打开文档和连接编辑器"};
        for (int i = 0; i < titles.size(); ++i) {
            tabs->setCurrentIndex(i);
            contextual->click();
            auto* child = settings->findChild<QDialog*>("usageGuide");
            check(child && child->isVisible(), "Help must be usable with Settings open");
            check(child->findChild<QListWidget*>("guideTopics")->currentItem()->text() == titles[i],
                  "Settings help should open its own chapter");
            child->close();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
        settings->reject();
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
