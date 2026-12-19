#pragma once
#include <QDialog>
#include <QKeySequence>
#include <QString>
#include <functional>

class QComboBox;
class QKeySequenceEdit;
class QLineEdit;
class QLabel;
class QSettings;
class QTabWidget;

struct SettingsActions {
    std::function<QString(unsigned, unsigned)> registerShortcut;
    std::function<void(const QString&)> installModel;
    std::function<void(const QString&)> setCloudKey;
    std::function<void()> installEditor;
    std::function<void(const QString&)> help;
};

class SettingsDialog final : public QDialog {
  public:
    static QComboBox* localModels(QSettings& preferences);
    SettingsDialog(QSettings& preferences, SettingsActions actions, unsigned shortcutMods,
                   unsigned shortcutKey, QWidget* parent = nullptr);
    void report(const QString& message);
    bool captureRegisteredShortcut(unsigned mods, unsigned key);

  private:
    QSettings& preferences_;
    SettingsActions actions_;
    QTabWidget* tabs_;
    QComboBox *audio_, *provider_, *model_;
    QKeySequenceEdit* shortcut_;
    QLineEdit* openaiKeywords_;
    QKeySequence originalShortcut_;
    QLabel* status_;
    void save();
    void showHelp();
};
