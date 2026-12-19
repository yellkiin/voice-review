#include "store.hpp"
#include <QDir>
#include <QSqlError>
#include <QRegularExpression>
#include <QUuid>
#include <QHash>
#include <QSet>
#include <windows.h>
#include <stdexcept>
namespace {
const auto noUserWork = QStringLiteral(
    " AND correction IS NULL AND NOT EXISTS(SELECT 1 FROM transcript t WHERE t.note=note.id)"
    " AND NOT EXISTS(SELECT 1 FROM binding_history b WHERE b.note=note.id)");
QString id() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}
void require(bool value, const QString& reason) {
    if (!value)
        throw std::runtime_error(reason.toStdString());
}
} // namespace
Store::Store(const QString& dir)
    : directory_(QDir(dir).absolutePath()), connection_(id()), epoch_(id()),
      db_(QSqlDatabase::addDatabase("QSQLITE", connection_)) {
    require(QDir().mkpath(directory_ + "/audio"), "无法创建批注项目目录");
    db_.setDatabaseName(directory_ + "/review.sqlite3");
    if (!db_.open())
        throw std::runtime_error(("无法打开批注库：" + db_.lastError().text()).toStdString());
    sql("PRAGMA foreign_keys=ON");
    sql("PRAGMA journal_mode=WAL");
    sql("CREATE TABLE IF NOT EXISTS recording(id TEXT PRIMARY KEY, document TEXT NOT NULL, global_mode "
        "INTEGER NOT NULL, closed INTEGER NOT NULL DEFAULT 0, samples INTEGER NOT NULL DEFAULT 0)");
    sql("CREATE TABLE IF NOT EXISTS note(id TEXT PRIMARY KEY, recording TEXT NOT NULL REFERENCES "
        "recording(id), kind TEXT NOT NULL, location TEXT, quote TEXT, token TEXT, epoch TEXT, first "
        "INTEGER NOT NULL, last INTEGER, requested_end INTEGER, correction TEXT, trashed INTEGER NOT "
        "NULL DEFAULT 0, interrupted INTEGER NOT NULL DEFAULT 0)");
    sql("CREATE TABLE IF NOT EXISTS transcript(id INTEGER PRIMARY KEY, note TEXT NOT NULL REFERENCES "
        "note(id), provider TEXT NOT NULL, raw TEXT NOT NULL, created TEXT DEFAULT CURRENT_TIMESTAMP)");
    sql("CREATE TABLE IF NOT EXISTS binding_history(id INTEGER PRIMARY KEY, note TEXT NOT NULL "
        "REFERENCES note(id), location TEXT, quote TEXT, token TEXT, epoch TEXT)");
    sql("CREATE INDEX IF NOT EXISTS note_recording ON note(recording)");
    sql("CREATE INDEX IF NOT EXISTS transcript_note ON transcript(note,id)");
    auto fields = sql("PRAGMA table_info(note)");
    QStringList names;
    while (fields.next())
        names << fields.value(1).toString();
    fields.finish();
    if (!names.contains("host"))
        sql("ALTER TABLE note ADD COLUMN host TEXT");
    if (!names.contains("source_deleted"))
        sql("ALTER TABLE note ADD COLUMN source_deleted INTEGER NOT NULL DEFAULT 0");
    auto columns = sql("PRAGMA table_info(recording)");
    bool hasFileId = false;
    while (columns.next())
        if (columns.value(1).toString() == "file_id")
            hasFileId = true;
    columns.finish();
    // Existing path-only recordings remain a distinct, readable history group.
    if (!hasFileId)
        sql("ALTER TABLE recording ADD COLUMN file_id TEXT NOT NULL DEFAULT ''");
    sql("CREATE INDEX IF NOT EXISTS recording_document_file ON recording(document,file_id)");
    sql("CREATE INDEX IF NOT EXISTS recording_file_id ON recording(file_id)");
}
Store::~Store() {
    db_.close();
    db_ = QSqlDatabase();
    QSqlDatabase::removeDatabase(connection_);
}
QSqlQuery Store::sql(const QString& statement, const QVariantList& params) const {
    QSqlQuery q(db_);
    if (!q.prepare(statement))
        throw std::runtime_error(("批注库查询失败：" + q.lastError().text()).toStdString());
    for (const auto& p : params)
        q.addBindValue(p);
    if (!q.exec())
        throw std::runtime_error(("批注库操作失败：" + q.lastError().text()).toStdString());
    return q;
}
QString Store::fileIdentity(const QString& path) {
    if (path.isEmpty())
        return {};
    const std::wstring native =
        QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()).toStdWString();
    HANDLE file = CreateFileW(native.c_str(), FILE_READ_ATTRIBUTES,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return {};
    FILE_ID_INFO identifier{};
    const bool ok = GetFileType(file) == FILE_TYPE_DISK &&
                    GetFileInformationByHandleEx(file, FileIdInfo, &identifier, sizeof(identifier));
    CloseHandle(file);
    if (!ok)
        return {};
    QByteArray bytes(reinterpret_cast<const char*>(identifier.FileId.Identifier),
                     sizeof(identifier.FileId.Identifier));
    if (bytes == QByteArray(bytes.size(), '\0'))
        return {};
    return QString::number(identifier.VolumeSerialNumber, 16) + '-' + QString::fromLatin1(bytes.toHex());
}
QString Store::begin(const QString& doc, bool global, const std::optional<QString>& expectedFileId) {
    auto identity = fileIdentity(doc);
    if (expectedFileId)
        require(!identity.isEmpty() && identity == *expectedFileId,
                "文件身份已改变或无法确认，请重新打开或绑定");
    auto r = id();
    sql("BEGIN IMMEDIATE");
    try {
        sql("INSERT INTO recording(id,document,global_mode,file_id) VALUES(?,?,?,?)",
            {r, doc, global, identity.isEmpty() ? QStringLiteral("") : identity});
        if (global)
            sql("INSERT INTO note(id,recording,kind,first) VALUES(?,?,'full',0)", {r, r});
        sql("COMMIT");
    } catch (...) {
        sql("ROLLBACK");
        throw;
    }
    return r;
}
QString Store::addClip(const QString& r, const QString& doc, const QString& loc, const QString& quote,
                       const QString& token, qint64 start, const QString& host) {
    auto n = id();
    const auto live = fileIdentity(doc);
    auto q = sql("INSERT INTO note(id,recording,kind,location,quote,token,epoch,first,host) SELECT "
                 "?,id,'clip',?,?,?,?,?,? FROM recording WHERE id=? AND document=? AND file_id=? AND "
                 "closed=0 AND ?>=0",
                 {n, loc, quote, token, epoch_, start, host, r, doc,
                  live.isEmpty() ? QStringLiteral("") : live, start});
    require(q.numRowsAffected() == 1, "录音和文档不匹配");
    return n;
}
QString Store::addGlobal(const QString& recording, qint64 start) {
    const auto n = id();
    auto q = sql("INSERT INTO note(id,recording,kind,first) SELECT ?,id,'full',? FROM recording "
                 "WHERE id=? AND closed=0 AND ?>=0 AND NOT EXISTS (SELECT 1 FROM note WHERE recording=? "
                 "AND kind='full' AND last IS NULL)",
                 {n, start, recording, start, recording});
    require(q.numRowsAffected() == 1, "无法在这条录音上开始全局批注");
    return n;
}
void Store::requestEnd(const QString& n, qint64 e) {
    sql("UPDATE note SET requested_end=COALESCE(requested_end,?) WHERE id=? AND last IS NULL", {e, n});
}
QString Store::saveUnlocatedClip(const QString& recording, qint64 start, qint64 end) {
    const auto n = id();
    auto q = sql("INSERT INTO note(id,recording,kind,location,first,last) "
                 "SELECT ?,id,'clip',?,?,? FROM recording WHERE id=? AND closed=0 AND file_id<>'' "
                 "AND ?>?",
                 {n, QStringLiteral("未取得原文位置"), start, end, recording, end, start});
    require(q.numRowsAffected() == 1, "无法保存这段录音");
    return n;
}
void Store::finish(const QString& n, qint64 e) {
    sql("DELETE FROM note WHERE id=? AND last IS NULL AND (first>=? OR requested_end<=first)" +
            noUserWork,
        {n, e});
    sql("UPDATE note SET last=MAX(first,MIN(COALESCE(requested_end,?),?)),"
        "interrupted=CASE WHEN first>=? OR requested_end<=first THEN 1 ELSE interrupted END "
        "WHERE id=? AND last IS NULL",
        {e, e, e, n});
}
void Store::closeRecording(const QString& r, qint64 e) {
    sql("BEGIN IMMEDIATE");
    try {
        finish(r, e);
        sql("UPDATE recording SET closed=1,samples=? WHERE id=?", {e, r});
        sql("COMMIT");
    } catch (...) {
        sql("ROLLBACK");
        throw;
    }
}
void Store::recover(const QString& r, qint64 e) {
    sql("BEGIN IMMEDIATE");
    try {
        const auto closed =
            sql("UPDATE recording SET closed=1,samples=? WHERE id=? AND closed=0", {e, r});
        if (closed.numRowsAffected() == 1) {
            // Capture may publish sound before the host finishes reading the selection.
            if (e > 0)
                sql("INSERT INTO note(id,recording,kind,location,first,last,interrupted) "
                    "SELECT ?,id,'clip',?,0,?,1 FROM recording WHERE id=? AND global_mode=0 AND "
                    "file_id<>'' AND NOT EXISTS(SELECT 1 FROM note WHERE recording=?)",
                    {id(), QStringLiteral("未取得原文位置"), e, r, r});
            // A missing tail can remove all audio of a completed note. Preserve its identity,
            // history and text, with an empty half-open range that cannot be played or transcribed.
            sql("DELETE FROM note WHERE recording=? AND last IS NULL AND "
                "(first>=? OR requested_end<=first)" +
                    noUserWork,
                {r, e});
            sql("UPDATE note SET interrupted=1,last=MAX(first,MIN(COALESCE(last,requested_end,?),?)) "
                "WHERE recording=? AND (last IS NULL OR last>?)",
                {e, e, r, e});
        }
        sql("COMMIT");
    } catch (...) {
        sql("ROLLBACK");
        throw;
    }
}
QStringList Store::interruptedRecordings() const {
    QStringList out;
    auto q = sql("SELECT id FROM recording WHERE closed=0");
    while (q.next())
        out << q.value(0).toString();
    return out;
}
QStringList Store::emptyRecordings() const {
    QStringList out;
    auto q = sql("SELECT id FROM recording WHERE closed=1 AND NOT EXISTS(SELECT 1 FROM note WHERE "
                 "recording=recording.id)");
    while (q.next())
        out << q.value(0).toString();
    return out;
}
void Store::discardEmptyRecording(const QString& r) {
    auto check =
        sql("SELECT 1 FROM recording WHERE id=? AND NOT EXISTS(SELECT 1 FROM note WHERE recording=?)",
            {r, r});
    if (!check.next())
        return;
    check.finish();
    require(QUuid::fromString(r).toString(QUuid::WithoutBraces) == r, "无效的录音标识");
    const QDir dir(audioDir(r));
    if (QFileInfo(dir.absolutePath()).isSymLink())
        return;
    static const QRegularExpression managed(
        "^(recording\\.id|[0-9a-f]{16}\\.flac|\\.[0-9a-f]{32}\\.part)$");
    for (const auto& file : dir.entryInfoList(QDir::Files | QDir::Hidden)) {
        if (managed.match(file.fileName()).hasMatch())
            require(QFile::remove(file.absoluteFilePath()), "临时声音文件正被占用");
    }
    if (dir.exists() && dir.isEmpty())
        QDir().rmdir(dir.absolutePath());
    sql("DELETE FROM recording WHERE id=? AND NOT EXISTS(SELECT 1 FROM note WHERE recording=?)", {r, r});
}
QStringList Store::documents() const {
    QStringList out;
    auto q = sql("SELECT document FROM recording WHERE EXISTS(SELECT 1 FROM note WHERE "
                 "recording=recording.id) GROUP BY document ORDER BY MAX(rowid) DESC");
    while (q.next())
        out << q.value(0).toString();
    return out;
}
QList<DocumentGroup> Store::documentGroups() const {
    QList<DocumentGroup> groups;
    QHash<QString, QString> live;
    QHash<QString, QSet<QString>> seen;
    auto q = sql("SELECT document,file_id,MIN(rowid) FROM recording WHERE EXISTS(SELECT 1 FROM note "
                 "WHERE recording=recording.id) GROUP BY document,file_id ORDER BY MAX(rowid) DESC");
    while (q.next()) {
        const auto path = q.value(0).toString(), saved = q.value(1).toString();
        if (!live.contains(path)) {
            auto identity = fileIdentity(path);
            live.insert(path, identity);
            if (!identity.isEmpty() && !seen[path.toCaseFolded()].contains(identity)) {
                groups.push_back({path, identity, 0, true});
                seen[path.toCaseFolded()].insert(identity);
            }
        }
        if (saved.isEmpty() ||
            (saved != live.value(path) && !seen[path.toCaseFolded()].contains(saved))) {
            groups.push_back({path, saved, q.value(2).toLongLong(), false});
            seen[path.toCaseFolded()].insert(saved);
        }
    }
    return groups;
}
QString Store::audioDir(const QString& r) const {
    return directory_ + "/audio/" + r;
}
QList<Note> Store::items(const QString& doc, bool trashed) const {
    return groupItems(doc, fileIdentity(doc), trashed);
}
QList<Note> Store::groupItems(const QString& doc, const QString& fileId, bool trashed) const {
    auto q = sql(
        "SELECT n.id,n.recording,r.document,n.kind,n.location,n.quote,CASE WHEN r.file_id<>'' AND "
        "(n.epoch=? OR (n.host='PDF' AND (n.token GLOB 'pdf1/*/*/*/*' OR n.token GLOB 'pdf1r/*/*/*')) "
        "OR (n.host='SumatraPDF' AND n.token GLOB 'sum1/*/*') "
        "OR "
        "(n.host IN ('Microsoft Word','Microsoft Excel','Microsoft PowerPoint') AND n.token GLOB "
        "'of2.*') OR "
        "(n.host='MATLAB' AND n.token GLOB 'src2.m.*') OR "
        "(n.host='Microsoft Visual Studio' AND n.token GLOB 'src2.v.*') OR "
        "(n.host='VS Code' AND n.token GLOB 'vsc.*:*')) THEN n.token END,"
        "(SELECT raw FROM transcript WHERE note=n.id ORDER BY id DESC "
        "LIMIT 1),n.correction,n.first,COALESCE(n.last,-1),n.interrupted,n.host,n.source_deleted FROM "
        "note n JOIN recording r ON r.id=n.recording WHERE r.file_id=? AND (r.file_id<>'' OR "
        "r.document=?) AND n.trashed=? "
        "ORDER BY r.rowid,n.rowid",
        {epoch_, fileId.isEmpty() ? QStringLiteral("") : fileId, doc, trashed});
    QList<Note> out;
    while (q.next()) {
        // The same Windows document can be reopened with different filename casing.
        if (QString::compare(q.value(2).toString(), doc, Qt::CaseInsensitive) != 0)
            continue;
        out.push_back(
            {q.value(0).toString(), q.value(1).toString(), q.value(2).toString(), q.value(3).toString(),
             q.value(4).toString(), q.value(5).toString(), q.value(6).toString(), q.value(7).toString(),
             q.value(8).isNull() ? QString() : q.value(8).toString(), q.value(9).toLongLong(),
             q.value(10).toLongLong(), q.value(11).toBool(), q.value(12).toString(),
             q.value(13).toBool() ? QStringLiteral("原文已删除") : QStringLiteral("创建时的位置")});
    }
    return out;
}
void Store::trash(const QStringList& ids, bool remove) {
    sql("BEGIN IMMEDIATE");
    try {
        for (const auto& id : ids) {
            auto result = sql("UPDATE note SET trashed=? WHERE id=? AND last IS NOT NULL AND trashed<>?",
                              {remove, id, remove});
            require(result.numRowsAffected() == 1, "批注状态已变化，请重新选择");
        }
        sql("COMMIT");
    } catch (...) {
        sql("ROLLBACK");
        throw;
    }
}
void Store::correct(const QString& n, const QString& value) {
    sql("UPDATE note SET correction=? WHERE id=?", {value.isNull() ? QStringLiteral("") : value, n});
}
std::optional<Note> Store::transcriptionTarget(const QString& id) const {
    auto q = sql("SELECT recording,kind,location,first,last FROM note "
                 "WHERE id=? AND trashed=0 AND last>first",
                 {id});
    if (!q.next())
        return {};
    Note note;
    note.id = id;
    note.recording = q.value(0).toString();
    note.kind = q.value(1).toString();
    note.location = q.value(2).toString();
    note.start = q.value(3).toLongLong();
    note.end = q.value(4).toLongLong();
    return note;
}
bool Store::addTranscript(const QString& n, const QString& value, const QString& provider) {
    auto q = sql("INSERT INTO transcript(note,provider,raw) SELECT id,?,? FROM note "
                 "WHERE id=? AND trashed=0 AND last>first",
                 {provider, value.isNull() ? QStringLiteral("") : value, n});
    return q.numRowsAffected() == 1;
}
void Store::rebind(const QString& n, const QString& loc, const QString& quote, const QString& token,
                   const QString& host) {
    sql("BEGIN IMMEDIATE");
    try {
        sql("INSERT INTO binding_history(note,location,quote,token,epoch) SELECT "
            "id,location,quote,token,epoch FROM note WHERE id=?",
            {n});
        sql("UPDATE note SET location=?,quote=?,token=?,host=?,epoch=?,source_deleted=0 WHERE id=?",
            {loc, quote, token, host, epoch_, n});
        sql("COMMIT");
    } catch (...) {
        sql("ROLLBACK");
        throw;
    }
}
void Store::markSourceDeleted(const QString& n) {
    sql("UPDATE note SET source_deleted=1 WHERE id=?", {n});
}
QStringList Store::transcriptHistory(const QString& n) const {
    QStringList out;
    auto q = sql("SELECT created,provider,raw FROM transcript WHERE note=? ORDER BY id DESC", {n});
    while (q.next())
        out << q.value(0).toString() + " UTC · " + q.value(1).toString() + "\n" + q.value(2).toString();
    return out;
}
