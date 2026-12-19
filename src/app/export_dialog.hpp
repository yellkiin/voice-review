#pragma once
#include "store.hpp"
#include <QDialog>
#include <QSet>

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;

class ExportDialog final : public QDialog {
  public:
    ExportDialog(const QList<Note>& notes, const QSet<QString>& selected,
                 const std::optional<QSet<QString>>& visible, const QString& directory, QWidget* parent);
    const QList<Note>& notes() const;
    QString format() const;
    bool separateClips() const;
    bool openFolder() const;
    QString directory() const;

  private:
    QList<QList<Note>> scopes_;
    QComboBox *scope_, *format_;
    QLineEdit* directory_;
    QCheckBox *clips_, *open_;
    QLabel *summary_, *error_;
    void updateSummary();
    void accept() override;
};
