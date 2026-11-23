#pragma once
#include <QDialog>
#include <QList>

class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QTextBrowser;

class GuideDialog : public QDialog {
  public:
    explicit GuideDialog(QWidget* parent);
    void openTopic(const QString& key);

  private:
    struct Page {
        QString key, title, body;
    };
    QList<Page> pages_;
    QListWidget* topics_;
    QTextBrowser* text_;
    QLineEdit* search_;
    QLabel* progress_;
    QPushButton *back_, *next_;
    void filter(const QString&);
    void display();
};
