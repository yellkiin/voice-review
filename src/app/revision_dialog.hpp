#pragma once
#include "store.hpp"
#include <QDialog>
#include <functional>

class QLabel;
class QPlainTextEdit;
class QPushButton;

class RevisionDialog final : public QDialog {
  public:
    using Save = std::function<void(const QString&)>;
    RevisionDialog(const Note& note, bool fromOriginal, bool readOnly, const QString& audioDirectory,
                   Save save, QWidget* parent);
    void reject() override;

  private:
    Save persist_;
    QPlainTextEdit* draft_;
    QLabel* status_;
    QPushButton* submit_;
    bool saveRevision();
};
