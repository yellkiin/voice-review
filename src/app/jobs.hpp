#pragma once
#include <QString>
#include <QJsonObject>
#include <QList>
#include <functional>
#include <stop_token>
#include "export_audio.hpp"
class QWidget;
class ServiceJobs {
  public:
    using Done = std::function<void(bool, const QString&)>;
    explicit ServiceJobs(QWidget* owner, const QString& root) : owner_(owner), root_(root) {}
    void transcribe(Note note, QString provider, QString model, QStringList keywords, Done done);
    void exportNotes(QList<Note> notes, QString target, QString format, ReportAudio audio, Done done);
    void settings(QString action, QString model, Done done);
    void cancel() {
        cancel_.request_stop();
    }

  private:
    QWidget* owner_;
    QString root_;
    std::stop_source cancel_;
    void run(QString action, std::function<QJsonObject(const QString&, std::stop_token)> prepare,
             Done done);
};
