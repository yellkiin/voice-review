#include "app/settings.hpp"
#include "app/sidebar.hpp"
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QEvent>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QTabWidget>
#include <QTemporaryDir>
#include <cstdio>
#include <stdexcept>
#include <windows.h>

namespace {
void check(bool ok, const char* reason) {
    if (!ok)
        throw std::runtime_error(reason);
}
template <typename T> T* control(QWidget& parent, const char* name) {
    auto* widget = parent.findChild<T*>(name);
    check(widget, name);
    return widget;
}

class HiddenTestWindows final : public QObject {
    bool eventFilter(QObject* object, QEvent* event) override {
        if (event->type() == QEvent::Polish)
            if (auto* dialog = qobject_cast<QDialog*>(object))
                dialog->setAttribute(Qt::WA_DontShowOnScreen);
        return false;
    }
};

void nativeHotkey(QApplication& app, const QTemporaryDir& dir) {
    HiddenTestWindows hidden;
    app.installEventFilter(&hidden);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
    app.setOrganizationName("VoiceReviewFixture");
    app.setApplicationName("native-hotkey");
    constexpr unsigned mods = MOD_CONTROL | MOD_ALT | MOD_SHIFT;
    constexpr int probe = 230;
    // Reserve three currently free letter combinations. The process releases them on exit as well.
    QList<int> keys;
    for (int letter = 'Z'; letter >= 'A' && keys.size() < 3; --letter) {
        if (RegisterHotKey(nullptr, probe + int(keys.size()), mods, letter))
            keys.push_back(letter);
    }
    check(keys.size() == 3, "no free shortcut fixture combinations");
    const int original = keys[0], occupied = keys[1], replacement = keys[2];
    UnregisterHotKey(nullptr, probe);
    QSettings prefs;
    {
        Sidebar freshPanel(dir.filePath("first-project"));
        freshPanel.setAttribute(Qt::WA_DontShowOnScreen);
        control<QPushButton>(freshPanel, "openSettings")->click();
        auto* dialog = control<QDialog>(freshPanel, "settingsDialog");
        check(control<QKeySequenceEdit>(*dialog, "shortcut")->keySequence() ==
                  QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_J),
              "first window must show the default shortcut");
        control<QDialogButtonBox>(*dialog, "settingsButtons")->button(QDialogButtonBox::Save)->click();
        prefs.sync();
        check(prefs.value("hotKey").toUInt() == 'J', "first window could not save defaults");
    }
    prefs.setValue("hotMods", mods);
    prefs.setValue("hotKey", original);
    {
        Sidebar panel(dir.filePath("project"));
        panel.setAttribute(Qt::WA_DontShowOnScreen);
        check(!RegisterHotKey(nullptr, probe, mods, original), "sidebar did not claim stored shortcut");
        auto combination = [](int key) {
            return QKeySequence(QKeyCombination(
                Qt::AltModifier | Qt::ShiftModifier | Qt::ControlModifier, Qt::Key(key)));
        };
        // A different project has since saved a different default. This running window still owns
        // its original key, and an unrelated settings edit must preserve the other project's choice.
        prefs.setValue("hotKey", occupied);
        prefs.sync();
        control<QPushButton>(panel, "openSettings")->click();
        auto* before = control<QDialog>(panel, "settingsDialog");
        check(control<QKeySequenceEdit>(*before, "shortcut")->keySequence() == combination(original),
              "settings displayed a different project's shortcut instead of this window's actual key");
        prefs.setValue("model", "small");
        prefs.sync();
        control<QComboBox>(*before, "audioMode")->setCurrentIndex(1);
        control<QDialogButtonBox>(*before, "settingsButtons")->button(QDialogButtonBox::Save)->click();
        prefs.sync();
        check(prefs.value("hotKey").toUInt() == unsigned(occupied) &&
                  prefs.value("audioMode") == "wasapi" && prefs.value("model") == "small",
              "saving recording settings overwrote another project's defaults");
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        control<QPushButton>(panel, "openSettings")->click();
        auto* dialog = control<QDialog>(panel, "settingsDialog");
        auto* edit = control<QKeySequenceEdit>(*dialog, "shortcut");
        auto* save =
            control<QDialogButtonBox>(*dialog, "settingsButtons")->button(QDialogButtonBox::Save);
        edit->setKeySequence(combination(occupied));
        // RegisterHotKey forwards this chord to the sidebar instead of the focused Qt input.
        // Deliver that message directly so the user's foreground application receives no keys.
        // Qt-only activation keeps the real desktop foreground untouched during this hidden test.
        QT_WARNING_PUSH
        QT_WARNING_DISABLE_DEPRECATED
        QApplication::setActiveWindow(dialog);
        QT_WARNING_POP
        edit->setFocus();
        check(QApplication::focusWidget() == edit || edit->isAncestorOf(QApplication::focusWidget()),
              "fixture did not focus the shortcut input");
        SendMessageW(reinterpret_cast<HWND>(panel.winId()), WM_HOTKEY, 1, MAKELPARAM(mods, original));
        check(edit->keySequence() == combination(original),
              "registered shortcut was swallowed in its own editor");
        control<QComboBox>(*dialog, "audioMode")->setFocus();
        edit->setKeySequence(combination(occupied));
        SendMessageW(reinterpret_cast<HWND>(panel.winId()), WM_HOTKEY, 1, MAKELPARAM(mods, original));
        check(edit->keySequence() == combination(occupied), "unfocused shortcut draft was changed");
        save->click();
        check(dialog->isVisible() &&
                  control<QLabel>(*dialog, "settingsStatus")->text().contains("占用") &&
                  !RegisterHotKey(nullptr, probe, mods, original),
              "conflict released the active shortcut");
        UnregisterHotKey(nullptr, probe + 2);
        // Another review window can save new defaults while this one still owns its old binding.
        prefs.setValue("hotKey", replacement);
        prefs.sync();
        edit->setKeySequence(combination(replacement));
        save->click();
        prefs.sync();
        check(prefs.value("hotKey").toInt() == replacement &&
                  !RegisterHotKey(nullptr, probe + 2, mods, replacement),
              "new shortcut was not persisted and owned");
        check(RegisterHotKey(nullptr, probe, mods, original), "previous shortcut was not released");
    }
    check(RegisterHotKey(nullptr, probe + 2, mods, replacement),
          "window close retained the new shortcut");
    {
        Sidebar blockedPanel(dir.filePath("blocked-project"));
        blockedPanel.setAttribute(Qt::WA_DontShowOnScreen);
        UnregisterHotKey(nullptr, probe + 2);
        control<QPushButton>(blockedPanel, "openSettings")->click();
        check(!RegisterHotKey(nullptr, probe + 2, mods, replacement),
              "a previously blocked window did not reclaim its now-available hotkey");
    }
    for (int id = probe; id < probe + 3; ++id)
        UnregisterHotKey(nullptr, id);
    std::puts("PASS real sidebar: Win32 registration, collision preserves previous shortcut, "
              "reassignment, release on close");
}
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try {
        QTemporaryDir dir;
        if (app.arguments().contains("--native-hotkey")) {
            nativeHotkey(app, dir);
            return 0;
        }
        QSettings prefs(dir.filePath("settings.ini"), QSettings::IniFormat);
        prefs.setValue("provider", "deepseek");
        prefs.setValue("model", "small");
        prefs.setValue("hotKey", int('K'));
        prefs.setValue("hotMods", int(MOD_CONTROL | MOD_SHIFT));
        QString topic, installation;
        bool occupied = true;
        int cloud = 0, code = 0, registrations = 0;
        SettingsActions actions{[&](unsigned mods, unsigned key) {
                                    ++registrations;
                                    check(mods == MOD_ALT && key == 'U',
                                          "shortcut mapping differs from Windows");
                                    return occupied ? QStringLiteral("快捷键已被占用") : QString();
                                },
                                [&](const QString& model) { installation = model; },
                                [&](const QString& service) { cloud += service == "deepseek"; },
                                [&] { ++code; }, [&](const QString& page) { topic = page; }};
        QSettings clean(dir.filePath("fresh.ini"), QSettings::IniFormat);
        SettingsDialog fresh(clean, actions, MOD_CONTROL | MOD_ALT, 'J');
        check(control<QKeySequenceEdit>(fresh, "shortcut")->keySequence() ==
                  QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_J),
              "fresh startup shortcut must be Ctrl+Alt+J");
        control<QDialogButtonBox>(fresh, "settingsButtons")->button(QDialogButtonBox::Save)->click();
        check(fresh.result() == QDialog::Accepted && registrations == 0 &&
                  clean.value("hotKey").toUInt() == 'J' && clean.value("audioMode") == "compatible" &&
                  clean.value("provider") == "local" && clean.value("model") == "base",
              "first save should preserve working defaults without asking for a new shortcut");
        SettingsDialog window(prefs, actions, MOD_CONTROL | MOD_SHIFT, 'K');
        window.show();
        auto* tabs = control<QTabWidget>(window, "settingsTabs");
        auto* audio = control<QComboBox>(window, "audioMode");
        auto* shortcut = control<QKeySequenceEdit>(window, "shortcut");
        auto* provider = control<QComboBox>(window, "provider");
        auto* model = control<QComboBox>(window, "model");
        auto* buttons = control<QDialogButtonBox>(window, "settingsButtons");
        auto* help = control<QPushButton>(window, "settingsHelp");
        check(tabs->count() == 3 && audio->currentData() == "compatible" &&
                  provider->currentData() == "deepseek" && model->currentData() == "small" &&
                  shortcut->keySequence() == QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_K),
              "existing defaults were not restored");
        help->click();
        check(topic == "recording", "recording help");
        audio->setCurrentIndex(audio->findData("wasapi"));
        shortcut->setKeySequence(QKeySequence(Qt::ALT | Qt::Key_U));
        tabs->setCurrentIndex(1);
        help->click();
        check(topic == "transcription", "transcription help");
        window.resize(390, 300);
        QApplication::processEvents();
        check(window.width() == 390 && window.height() == 300, "small screen layout cannot shrink");
        auto* scroll = qobject_cast<QScrollArea*>(tabs->currentWidget());
        check(scroll && scroll->isVisible(), "tab content must be scrollable on short screens");
        auto* cloudKey = control<QPushButton>(window, "setDeepSeekKey");
        scroll->ensureWidgetVisible(cloudKey);
        check(!cloudKey->visibleRegion().isEmpty() && !buttons->visibleRegion().isEmpty(),
              "model credentials or save controls are clipped on a short screen");
        const auto turboIndex = model->findData("large-v3-turbo-q5_0");
        check(turboIndex >= 0, "missing high-accuracy local model");
        model->setCurrentIndex(turboIndex);
        provider->setCurrentIndex(provider->findData("local"));
        control<QPushButton>(window, "installModel")->click();
        check(installation == "large-v3-turbo-q5_0" && prefs.value("model") == "small",
              "install must use the current draft without committing defaults");
        control<QPushButton>(window, "setDeepSeekKey")->click();
        tabs->setCurrentIndex(2);
        control<QPushButton>(window, "installVSCode")->click();
        control<QPushButton>(window, "copyMatlab")->click();
        check(QApplication::clipboard()->text().contains("voice_review_bridge"), "MATLAB command");
        help->click();
        check(cloud == 1 && code == 1 && topic == "documents", "editor and credential actions");
        buttons->button(QDialogButtonBox::Save)->click();
        check(window.isVisible() && registrations == 1 && prefs.value("provider") == "deepseek" &&
                  prefs.value("model") == "small" &&
                  control<QLabel>(window, "settingsStatus")->text().contains("占用"),
              "a shortcut conflict must keep the draft available and preferences intact");
        occupied = false;
        buttons->button(QDialogButtonBox::Save)->click();
        QSettings persisted(prefs.fileName(), QSettings::IniFormat);
        check(window.result() == QDialog::Accepted && persisted.value("hotKey").toUInt() == 'U' &&
                  persisted.value("hotMods").toUInt() == MOD_ALT &&
                  persisted.value("model") == "large-v3-turbo-q5_0" &&
                  persisted.value("provider") == "local" && persisted.value("audioMode") == "wasapi",
              "saved settings mismatch");
        SettingsDialog cancel(prefs, actions, MOD_ALT, 'U');
        control<QComboBox>(cancel, "audioMode")->setCurrentIndex(0);
        control<QDialogButtonBox>(cancel, "settingsButtons")->button(QDialogButtonBox::Cancel)->click();
        check(registrations == 2 && prefs.value("audioMode") == "wasapi", "cancel changed settings");
        occupied = true;
        SettingsDialog other(prefs, actions, MOD_ALT, 'U');
        control<QComboBox>(other, "audioMode")->setCurrentIndex(0);
        control<QDialogButtonBox>(other, "settingsButtons")->button(QDialogButtonBox::Save)->click();
        check(other.result() == QDialog::Accepted && registrations == 2 &&
                  prefs.value("audioMode") == "compatible",
              "an unchanged shortcut must not block an unrelated preference change");
        std::puts("PASS existing preferences, staged save/cancel, conflict retry, model install, editor "
                  "actions and contextual help");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
