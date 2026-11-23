#include "app/sidebar.hpp"
#include <QApplication>
#include <QPushButton>
#include <QTemporaryDir>
#include <cstdio>

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setOrganizationName("VoiceReviewFixture");
    app.setApplicationName("toolbar");
    QTemporaryDir project;
    Sidebar panel(project.path());
    panel.show();
    auto* fold = panel.findChild<QPushButton*>("foldToolbar");
    if (!fold) {
        std::fprintf(stderr, "Missing visible collapse control\n");
        return 1;
    }
    fold->click();
    QApplication::processEvents();
    auto* local = panel.findChild<QPushButton*>("compactClip");
    auto* global = panel.findChild<QPushButton*>("compactGlobal");
    auto* expand = panel.findChild<QPushButton*>("expandToolbar");
    if (!local || !local->isVisible() || !global || !global->isVisible() || !expand ||
        !expand->isVisible() || panel.height() > 110 || fold->isVisible()) {
        std::fprintf(stderr, "Reading toolbar must show two independent controls and fit in 110 DIP\n");
        return 1;
    }
    auto window = reinterpret_cast<HWND>(panel.winId());
    if (!(GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST)) {
        std::fprintf(stderr, "Reading controls must stay above the source window\n");
        return 1;
    }
    LRESULT activation = SendMessageW(window, WM_MOUSEACTIVATE, 0, MAKELPARAM(HTCLIENT, WM_LBUTTONDOWN));
    if (activation != MA_NOACTIVATE) {
        std::fprintf(stderr, "Clicking the reading toolbar would focus it\n");
        return 1;
    }
    expand->click();
    QApplication::processEvents();
    if (local->isVisible() || !fold->isVisible() || panel.height() < 260)
        return 1;
    QWidget host;
    host.setGeometry(60, 70, 340, 400);
    host.show();
    Follower follower(reinterpret_cast<HWND>(panel.winId()), [](HWND) {}, [] {});
    bool compact = false;
    follower.setCompactCallback([&](bool state) { compact = state; });
    follower.attach(reinterpret_cast<HWND>(host.winId()));
    follower.fold();
    if (!compact)
        return 1;
    host.move(80, 90);
    follower.align();
    if (!compact)
        return 1;
    follower.align(true);
    return compact ? 1 : 0;
}
