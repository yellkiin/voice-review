#include "store.hpp"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <iostream>
#include <stdexcept>

static void check(bool value, const char* reason) {
    if (!value)
        throw std::runtime_error(reason);
}
static void interruptedRecordingTests(const QString& source) {
    QTemporaryDir library;
    QString pending, empty, cancelled, active, clip, rebound, revised;
    {
        Store db(library.path());
        pending = db.begin(source, false);
        empty = db.begin(source, false);
        cancelled = db.begin(source, false);
        db.closeRecording(cancelled, 80);
        active = db.begin(source, true);
        clip = db.addClip(active, source, "L2", "选区", {}, 50);
        db.finish(clip, 80);
        db.addTranscript(clip, "已转写", "local");
        db.correct(clip, "已校对");
        rebound = db.addClip(active, source, "L3", "首处", {}, 90);
        db.rebind(rebound, "L4", "重绑位置", {}, "PDF");
        revised = db.begin(source, true);
        db.correct(revised, "还没有发布音频块时写下的意见");
    }
    {
        Store db(library.path());
        check(!db.emptyRecordings().contains(pending),
              "cleanup selected an unfinished recording before recovery could read its audio");
        db.recover(pending, 256);
        db.recover(empty, 0);
        db.recover(cancelled, 80);
        check(!db.emptyRecordings().contains(pending), "orphan recovery discarded committed samples");
        check(db.emptyRecordings().contains(empty) && db.emptyRecordings().contains(cancelled),
              "empty or explicitly abandoned recording came back");
        db.recover(revised, 0);
        check(!db.emptyRecordings().contains(revised), "crash erased the current revision");
        db.recover(active, 40);
        check(db.interruptedRecordings().isEmpty(), "truncated note blocked recording recovery");
        db.recover(active, 0);
        db.recover(pending, 0);
    }
    Store db(library.path());
    const auto rows = db.items(source);
    check(rows.size() == 5, "crash recovery lost or duplicated records after reopening");
    check(rows[0].recording == pending && rows[0].kind == "clip" && rows[0].start == 0 &&
              rows[0].end == 256 && rows[0].interrupted && rows[0].token.isEmpty() &&
              rows[0].location == "未取得原文位置",
          "published unlocated clip lost its interval, status or source");
    check(rows[1].id == active && rows[1].end == 40 && rows[1].interrupted,
          "repeated recovery shortened the valid prefix");
    check(rows[2].id == clip && rows[2].raw == "已转写" && rows[2].correction == "已校对" &&
              rows[2].start == 50 && rows[2].end == 50 && rows[2].interrupted &&
              !db.transcriptionTarget(clip),
          "unplayable clip lost its transcript or was queued for recognition");
    check(rows[3].id == rebound && rows[3].quote == "重绑位置" && rows[3].end == rows[3].start &&
              rows[3].interrupted,
          "unplayable clip lost its rebound source");
    check(rows[4].id == revised && rows[4].correction == "还没有发布音频块时写下的意见" &&
              rows[4].start == rows[4].end && rows[4].interrupted,
          "revision created before the first audio chunk did not survive a restart");
    const auto stopped = db.begin(source, true);
    db.correct(stopped, "抢先写入的校对");
    db.requestEnd(stopped, 0);
    db.closeRecording(stopped, 16);
    const auto saved = db.items(source).back();
    check(saved.id == stopped && saved.correction == "抢先写入的校对" && saved.interrupted &&
              saved.start == saved.end,
          "quick stop erased the manual draft");
    const auto accidental = db.begin(source, true);
    db.closeRecording(accidental, 0);
    check(db.emptyRecordings().contains(accidental), "empty quick stop created a phantom note");
    std::cout << "store: recover pending audio, protect revisions and rebound or transcribed clips, "
                 "idempotent retry OK\n";
}
int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (app.arguments().size() == 3 && app.arguments().at(1) == "--seed-replacement-ui") {
        const QDir project(app.arguments().at(2));
        check((!project.exists() || project.isEmpty()) && QDir().mkpath(project.path()),
              "UI fixture requires an empty project");
        const auto path = project.filePath("replacement-fixture.txt");
        QFile source(path);
        check(source.open(QIODevice::WriteOnly | QIODevice::NewOnly), "create UI fixture");
        source.write("repeat alpha repeat beta");
        source.close();
        Store db(project.path());
        const auto rec = db.begin(path, true);
        auto clip = db.addClip(rec, path, "[13,19)", "repeat", {}, 8, "synthetic");
        db.correct(clip, "fixture-revision-v1");
        db.finish(clip, 30);
        db.closeRecording(rec, 40);
        check(QFile::rename(path, path + ".original") && QFile::copy(path + ".original", path),
              "replace UI fixture");
        return 0;
    }
    QTemporaryDir dir;
    const auto pdfPath = dir.filePath("duplicate.pdf");
    QFile pdf(pdfPath);
    check(pdf.open(QIODevice::WriteOnly), "create PDF identity fixture");
    pdf.write("fixture");
    pdf.close();
    try {
        interruptedRecordingTests(pdfPath);
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << "\n";
        return 1;
    }
    const auto pdfToken = "pdf1/" + QString(64, 'a') + "/1/14/20";
    {
        Store library(dir.path());
        auto rec = library.begin(pdfPath, false);
        auto note = library.addClip(rec, pdfPath, "page 2", "repeat", pdfToken, 0, "PDF");
        library.finish(note, 16);
        library.closeRecording(rec, 16);
    }
    {
        Store library(dir.path());
        check(library.items(pdfPath).value(0).token == pdfToken, "PDF fingerprint lost on restart");
    }
    QString clipId;
    {
        Store db(dir.path());
        const auto r = db.begin("review.docx", true);
        clipId = db.addClip(r, "review.docx", "正文第二处", "相同原文", "token-A", 12);
        db.requestEnd(clipId, 30);
        db.finish(clipId, 30);
        db.finish(r, 45);
        db.addTranscript(clipId, "第一稿", "local");
        db.correct(clipId, "人工校正");
        db.addTranscript(clipId, "第二稿", "deepseek");
        auto rows = db.items("review.docx");
        check(rows.size() == 2 && rows.back().raw == "第二稿" && rows.back().correction == "人工校正",
              "revision");
        db.trash(clipId, true);
        check(db.items("review.docx").size() == 1 && db.items("review.docx", true).size() == 1,
              "recycle");
        db.trash(clipId, false);
    }
    Store reopened(dir.path());
    auto restored = reopened.items("review.docx");
    check(restored.size() == 2 && restored.back().start == 12 && restored.back().end == 30,
          "persistent range");
    check(restored.back().token.isEmpty(), "expired identity");
    check(reopened.transcriptHistory(clipId).size() == 2, "lost original transcript");
    reopened.markSourceDeleted(clipId);
    check(reopened.items("review.docx").back().anchorState == "原文已删除",
          "deleted source hidden or unmarked");
    auto abandoned = reopened.begin("orphan.md", false);
    check(!reopened.documents().contains("orphan.md"), "unconfirmed capture leaked into history");
    QDir().mkpath(reopened.audioDir(abandoned));
    QFile sample(reopened.audioDir(abandoned) + "/0000000000000000.flac");
    sample.open(QIODevice::WriteOnly);
    sample.write("unused");
    sample.close();
    reopened.discardEmptyRecording(abandoned);
    check(!QFileInfo::exists(sample.fileName()) && !reopened.emptyRecordings().contains(abandoned),
          "abandoned audio retained");
    auto r = reopened.begin("code.cpp", false);
    auto id = reopened.addClip(r, "code.cpp", "L2", "foo()", "v1", 0);
    reopened.requestEnd(id, 500);
    reopened.recover(r, 600);
    check(reopened.items("code.cpp").back().end == 500, "recovery lengthened requested interval");
    const QString physical = dir.filePath("same-name.docx");
    auto createFile = [](const QString& path) {
        QFile file(path);
        check(file.open(QIODevice::WriteOnly | QIODevice::NewOnly), "create synthetic document");
        file.write("same bytes");
    };
    createFile(physical);
    auto prior = reopened.begin(physical, true);
    const auto priorFileId = Store::fileIdentity(physical);
    check(!priorFileId.isEmpty(), "stable native identity unavailable");
    reopened.finish(prior, 25);
    check(QFile::rename(physical, physical + ".old"), "move original away");
    createFile(physical);
    check(reopened.items(physical).isEmpty(), "replacement inherited original file's notes");
    const auto today = Store::fileIdentity(physical);
    check(!today.isEmpty() && today != priorFileId, "replacement did not have a distinct file ID");
    auto created = reopened.begin(physical, true, today);
    reopened.closeRecording(created, 28);
    check(reopened.items(physical).size() == 1 && reopened.items(physical).front().id == created,
          "current group mixed with history");
    check(reopened.groupItems(physical, priorFileId).size() == 1 &&
              reopened.groupItems(physical, priorFileId).front().id == prior,
          "lost historical recording");
    bool denied = false;
    try {
        reopened.begin(physical, true, priorFileId);
    } catch (const std::exception&) {
        denied = true;
    }
    check(denied, "historical file identity opened recording for replacement");
    denied = false;
    try {
        reopened.addClip(prior, physical, "L2", "replaced", {}, 0);
    } catch (const std::exception&) {
        denied = true;
    }
    check(denied, "original recording accepted a clip from replacement");
    int currentGroups = 0, historyGroups = 0;
    for (const auto& group : reopened.documentGroups())
        if (group.path == physical) {
            if (group.current) {
                check(group.fileId == today, "wrong current selection");
                ++currentGroups;
            } else {
                check(group.fileId == priorFileId, "wrong history selection");
                ++historyGroups;
            }
        }
    check(currentGroups == 1 && historyGroups == 1,
          "document chooser did not separate current and history");
    QFile unchanged(physical);
    check(unchanged.open(QIODevice::Append), "open stable file");
    unchanged.write(" edit");
    unchanged.close();
    check(reopened.items(physical).front().id == created, "editing file contents changed identity");
    QTemporaryDir legacy;
    QString legacyId;
    {
        Store seed(legacy.path());
        legacyId = seed.begin(physical, true);
        seed.correct(legacyId, "修改前的意见");
        seed.closeRecording(legacyId, 31);
    }
    {
        auto old = QSqlDatabase::addDatabase("QSQLITE", "fixture-older-version");
        old.setDatabaseName(legacy.filePath("review.sqlite3"));
        check(old.open(), "legacy fixture open");
        QSqlQuery q(old);
        check(q.exec("DROP INDEX recording_document_file"), "legacy fixture index");
        check(q.exec("DROP INDEX recording_file_id"), "legacy file ID index");
        check(q.exec("ALTER TABLE recording DROP COLUMN file_id"), "legacy fixture schema");
        check(q.exec("CREATE TRIGGER block_edit BEFORE UPDATE OF correction ON note "
                     "BEGIN SELECT RAISE(ABORT,'fixture-write-failure'); END"),
              "install rejected-write fixture");
        old.close();
    }
    QSqlDatabase::removeDatabase("fixture-older-version");
    Store migrated(legacy.path());
    check(migrated.items(physical).isEmpty() && migrated.groupItems(physical, {}).front().id == legacyId,
          "legacy history assigned to a current file");
    auto legacyGroups = migrated.documentGroups();
    check(legacyGroups.size() == 2 && legacyGroups.front().current && !legacyGroups.back().current &&
              legacyGroups.back().fileId.isEmpty(),
          "unverified history missing from chooser");
    denied = false;
    try {
        migrated.begin(physical, true, QString());
    } catch (const std::exception&) {
        denied = true;
    }
    check(denied, "legacy group treated as a confirmed source");
    bool reported = false;
    try {
        migrated.correct(legacyId, "不应写入的内容");
    } catch (const std::exception& e) {
        reported = QString::fromUtf8(e.what()).contains("fixture-write-failure");
    }
    if (!reported || migrated.groupItems(physical, {}).front().correction != "修改前的意见") {
        std::cerr << "FAIL rejected correction lost its error or previous saved value\n";
        return 1;
    }
    std::cout << "store: same-path replacement, unchanged physical identity and path-only database "
                 "migration OK\n";
    std::cout << "store: persistence, transcription history, correction, recovery, trash, expired "
                 "session OK\n";
}
