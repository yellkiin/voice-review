#pragma once
#include <QList>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QStringList>
#include <QVariant>
#include <optional>

struct DocumentGroup {
    QString path, fileId;
    qint64 firstRecording = 0;
    bool current = false;
};

struct Note {
    QString id, recording, document, kind, location, quote, token, raw, correction;
    qint64 start = 0, end = -1;
    bool interrupted = false;
    QString host, anchorState;
};
class Store {
  public:
    explicit Store(const QString& directory);
    ~Store();
    Store(const Store&) = delete;
    QString begin(const QString& document, bool global,
                  const std::optional<QString>& expectedFileId = std::nullopt);
    QString addClip(const QString& recording, const QString& document, const QString& location,
                    const QString& quote, const QString& token, qint64 start, const QString& host = {});
    QString addGlobal(const QString& recording, qint64 start);
    QString saveUnlocatedClip(const QString& recording, qint64 start, qint64 end);
    void requestEnd(const QString& note, qint64 end);
    void finish(const QString& note, qint64 end);
    void closeRecording(const QString& recording, qint64 end);
    void recover(const QString& recording, qint64 readable);
    QStringList interruptedRecordings() const;
    QStringList emptyRecordings() const;
    void discardEmptyRecording(const QString& recording);
    QList<Note> items(const QString& document, bool trash = false) const;
    QList<Note> groupItems(const QString& document, const QString& fileId, bool trash = false) const;
    QList<DocumentGroup> documentGroups() const;
    static QString fileIdentity(const QString& path);
    QStringList documents() const;
    void correct(const QString& id, const QString& value);
    std::optional<Note> transcriptionTarget(const QString& id) const;
    bool addTranscript(const QString& id, const QString& value, const QString& provider);
    void trash(const QStringList& ids, bool remove);
    void trash(const QString& id, bool remove) {
        trash(QStringList{id}, remove);
    }
    void rebind(const QString& id, const QString& location, const QString& quote, const QString& token,
                const QString& host);
    void markSourceDeleted(const QString& id);
    QStringList transcriptHistory(const QString& id) const;
    QString root() const {
        return directory_;
    }
    QString audioDir(const QString& id) const;

  private:
    QString directory_, connection_, epoch_;
    QSqlDatabase db_;
    QSqlQuery sql(const QString& query, const QVariantList& params = {}) const;
};
