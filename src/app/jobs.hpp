#pragma once
#include <QString>
#include <QJsonObject>
#include <QList>
#include <functional>
#include <atomic>
#include <memory>
#include "store.hpp"
class QWidget;
class ServiceJobs {
  public:
    using Done = std::function<void(bool, const QString&)>;
    explicit ServiceJobs(QWidget* owner, const QString& root) : owner_(owner), root_(root) {}
    void transcribe(Note note, QString provider, QString model, Done done);
    void exportNotes(QList<Note> notes, QString target, QString format, bool clipFiles, Done done);
    void settings(QString action, QString model, Done done);
    void cancel() {
        if (cancel_)
            cancel_->store(true);
    }

  private:
    QWidget* owner_;
    QString root_;
    std::shared_ptr<std::atomic_bool> cancel_;
    void run(QString action, std::function<QJsonObject(const QString&)> prepare, Done done);
};
