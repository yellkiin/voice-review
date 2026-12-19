#pragma once
#include "export_audio.hpp"
#include <QDialog>
#include <QSet>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QSettings;

struct ExportPreferences {
    QString directory, format;
    bool withAudio, separateClips, openFolder;
    void save(QSettings& settings) const;
    ReportAudio audioMode() const;
};

class ExportDialog final : public QDialog {
  public:
    ExportDialog(const QList<Note>& notes, const QSet<QString>& selected,
                 const std::optional<QSet<QString>>& visible, const QString& directory, QWidget* parent);
    const QList<Note>& notes() const;
    ExportPreferences preferences() const;
    QString directory() const;

  private:
    QList<QList<Note>> scopes_;
    QComboBox *scope_, *format_;
    QLineEdit* directory_;
    QCheckBox *withAudio_, *clips_, *open_;
    QLabel *summary_, *error_, *audioHint_;
    void updateSummary();
    void accept() override;
};
