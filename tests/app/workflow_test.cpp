#include "app/jobs.hpp"
#include "audio/stream.hpp"
#include "store.hpp"
#include <QApplication>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>
#include <QWidget>
#include <QXmlStreamReader>
#include <QtEndian>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace {
void check(bool ok, const QString& reason) {
    if (!ok)
        throw std::runtime_error(reason.toStdString());
}
QByteArray contents(const QString& path) {
    QFile file(path);
    check(file.open(QIODevice::ReadOnly), file.errorString());
    return file.readAll();
}
QByteArray docxPart(const QString& document, const QString& member) {
    QProcess tar;
    tar.start("tar.exe", {"-xOf", document, member});
    check(tar.waitForFinished(15000) && tar.exitStatus() == QProcess::NormalExit && tar.exitCode() == 0,
          QString("Cannot read %1 from DOCX: %2")
              .arg(member, QString::fromLocal8Bit(tar.readAllStandardError())));
    return tar.readAllStandardOutput();
}
qint16 sample(int index, int seed) {
    return static_cast<qint16>((index * 31 + seed) % 16001 - 8000);
}
void makeAudio(const Store& db, const QString& recording, int count, int seed) {
    std::vector<qint16> pcm(count);
    for (int i = 0; i < count; ++i)
        pcm[i] = sample(i, seed);
    voice::ChunkWriter writer(db.audioDir(recording).toStdWString());
    writer.append(pcm);
    check(writer.seal() == count, "Unexpected synthetic audio size");
}
void checkWave(const QString& path, int first, int end, int seed) {
    const QByteArray wav = contents(path);
    check(wav.size() == 44 + 2 * (end - first) && wav.startsWith("RIFF") && wav.mid(8, 4) == "WAVE" &&
              qFromLittleEndian<quint16>(wav.constData() + 22) == 1 &&
              qFromLittleEndian<quint32>(wav.constData() + 24) == 16000 &&
              qFromLittleEndian<quint16>(wav.constData() + 34) == 16 && wav.mid(36, 4) == "data" &&
              qFromLittleEndian<quint32>(wav.constData() + 40) == quint32(2 * (end - first)),
          "Incorrect exported WAV header or length");
    for (int i = first; i < end; ++i)
        check(qFromLittleEndian<qint16>(wav.constData() + 44 + 2 * (i - first)) == sample(i, seed),
              "Changed exported PCM");
}
void cancelDuringExport(ServiceJobs& jobs, const QString& directory, Note clip) {
    QDir parent(directory);
    check(parent.mkpath(".review.partial-other"), "Cannot create another export fixture");
    const auto keep = parent.filePath(".review.partial-other/keep.txt");
    QFile other(keep);
    check(other.open(QIODevice::WriteOnly) && other.write("keep") == 4, "Cannot create sibling marker");
    other.close();
    // Long enough to interrupt the real report writer after at least one WAV is already present.
    QList<Note> notes;
    clip.end = clip.start + 16;
    for (int i = 0; i < 320; ++i) {
        clip.id = QString::number(i);
        notes.append(clip);
    }
    bool copied = false, success = true;
    QString result;
    QEventLoop loop;
    QTimer poll, timeout;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &loop, [&] { jobs.cancel(); });
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
        QDirIterator audio(directory, {"*.wav"}, QDir::Files | QDir::Hidden,
                           QDirIterator::Subdirectories);
        if (audio.hasNext()) {
            copied = true;
            poll.stop();
            jobs.cancel();
        }
    });
    jobs.exportNotes(notes, parent.filePath("cancelled"), "both", ReportAudio::SeparateWav,
                     [&](bool ok, const QString& msg) {
                         success = ok;
                         result = msg;
                         loop.quit();
                     });
    poll.start(10);
    timeout.start(60000);
    loop.exec();
    check(copied && !success && result.contains("取消"),
          "Did not interrupt a real in-progress audio export: " + result);
    check(contents(keep) == "keep" &&
              parent.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden) ==
                  QStringList{".review.partial-other"},
          "Cancelled export left a partial report or altered another export");
}
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    try {
        QTemporaryDir project;
        check(project.isValid(), project.errorString());
        if (app.arguments().contains("--cancel-model")) {
            // Opt-in real download. Point the child service at an isolated Windows model cache.
            qputenv("LOCALAPPDATA", QFile::encodeName(project.path()));
            const QDir cache(project.filePath("VoiceReview/whisper"));
            check(cache.mkpath("install-other"), "Cannot seed unrelated install directory");
            QWidget owner;
            ServiceJobs jobs(&owner, project.path());
            QEventLoop loop;
            QTimer poll, timeout;
            timeout.setSingleShot(true);
            bool downloading = false, ok = true;
            QString result;
            QObject::connect(&poll, &QTimer::timeout, [&] {
                QDirIterator files(cache.path(), {"model.bin"}, QDir::Files,
                                   QDirIterator::Subdirectories);
                if (files.hasNext()) {
                    downloading = true;
                    poll.stop();
                    jobs.cancel();
                }
            });
            QObject::connect(&timeout, &QTimer::timeout, [&] { jobs.cancel(); });
            jobs.settings("InstallLocal", "large-v3-turbo-q5_0",
                          [&](bool success, const QString& message) {
                              ok = success;
                              result = message;
                              loop.quit();
                          });
            poll.start(10);
            timeout.start(240000);
            loop.exec();
            check(downloading && !ok && result.contains("取消"),
                  "Did not cancel a real model download: " + result);
            check(cache.entryList({"install-*"}, QDir::Dirs | QDir::Hidden) ==
                          QStringList{"install-other"} &&
                      !cache.exists("ggml-large-v3-turbo-q5_0.bin"),
                  "Partial weights survived cancellation");
            std::puts(
                "PASS model download in progress cancelled, unrelated staging directory preserved");
            return 0;
        }
        Store db(project.path());
        const QString sourceDirectory = project.filePath("synthetic-private-folder");
        check(QDir().mkpath(sourceDirectory), "Cannot create source fixture directory");
        const QString doc = QDir(sourceDirectory).filePath("审阅样例.md");
        QFile source(doc);
        const QByteArray draft = QStringLiteral("图例需要注明单位\n检查附录\n").toUtf8();
        check(source.open(QIODevice::WriteOnly) && source.write(draft) == draft.size(),
              source.errorString());
        source.close();
        const QString quote = "图例需要注明单位";
        const QString raw = "这里要补单位";
        const QString revision = "请在纵轴标明时间单位";
        const QString full = db.begin(doc, true);
        makeAudio(db, full, 16000, 11);
        const QString nested = db.addClip(full, doc, "1,1 – 1,9", quote, {}, 4000, "VS Code");
        db.finish(nested, 9000);
        db.addTranscript(nested, raw, "local");
        db.correct(nested, revision);
        db.markSourceDeleted(nested);
        db.closeRecording(full, 16000);
        const QString solo = db.begin(doc, false);
        makeAudio(db, solo, 6800, 73);
        const QString soloId = db.addClip(solo, doc, "2,1 – 2,5", "检查附录", {}, 800, "VS Code");
        db.finish(soloId, 6400);
        db.closeRecording(solo, 6800);

        QWidget owner;
        ServiceJobs jobs(&owner, project.path());
        const QString target = project.filePath("report");
        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        QObject::connect(&timeout, &QTimer::timeout, &loop, [&] { jobs.cancel(); });
        bool ok = false;
        QString message;
        jobs.exportNotes(db.items(doc), target, "both", ReportAudio::SharedWav,
                         [&](bool success, const QString& result) {
                             ok = success;
                             message = result;
                             loop.quit();
                         });
        timeout.start(60000);
        loop.exec();
        check(ok, "Export failed: " + message);
        const QString md = QString::fromUtf8(contents(target + "/review.md"));
        const auto docx = target + "/review.docx";
        QXmlStreamReader xml(docxPart(docx, "word/document.xml"));
        QString word;
        while (!xml.atEnd()) {
            xml.readNext();
            if (xml.isStartElement() && xml.name() == u"t")
                word += xml.readElementText() + '\n';
        }
        check(!xml.hasError(), xml.errorString());
        const auto normalizedMd = QString(md).remove('\\');
        for (const QString& value :
             QStringList{quote, raw, revision, "审阅样例", "VS Code", "原文已删除", "检查附录",
                         "[4000, 9000)", "[800, 6400)", "[0, 16000)"})
            check(normalizedMd.contains(value) && word.contains(value),
                  "Text missing from Markdown or DOCX: " + value);
        check(!md.contains("synthetic-private-folder") && !word.contains("synthetic-private-folder"),
              "Reports contain the source document's private directory");
        const QString fullLink = "audio/full-0001.wav", soloLink = "audio/clip-0003.wav";
        check(md.count("](" + fullLink + ")") == 2 && md.count("](" + soloLink + ")") == 1,
              "Markdown has missing or extra audio links");
        QXmlStreamReader rels(docxPart(docx, "word/_rels/document.xml.rels"));
        QStringList external;
        while (!rels.atEnd()) {
            rels.readNext();
            if (rels.isStartElement() && rels.attributes().value("TargetMode") == u"External")
                external.append(rels.attributes().value("Target").toString());
        }
        check(!rels.hasError() && external.count(fullLink) == 2 && external.count(soloLink) == 1 &&
                  external.size() == 3,
              "DOCX has missing or extra external audio links");
        check(QDir(target + "/audio").entryList(QDir::Files).size() == 2,
              "Local clip was duplicated or standalone audio is missing");
        checkWave(target + "/" + fullLink, 0, 16000, 11);
        checkWave(target + "/" + soloLink, 800, 6400, 73);
        std::puts("PASS Store -> ServiceJobs -> Markdown + DOCX: 3 notes, 2 WAV files, 21600 PCM "
                  "samples verified");
        const QString overlap = db.begin(doc, false);
        makeAudio(db, overlap, 7200, 81);
        const QString outer = db.addClip(overlap, doc, "1,1 – 1,3", "先开始的选区", {}, 0, "VS Code");
        const QString middle = db.addGlobal(overlap, 2100);
        db.finish(middle, 5400);
        db.finish(outer, 6800);
        db.closeRecording(overlap, 7200);
        QList<Note> overlapping;
        for (const auto& n : db.items(doc))
            if (n.recording == overlap)
                overlapping.append(n);
        check(overlapping.size() == 2, "Independent ranges did not survive on the same recording");
        const auto crossingTarget = project.filePath("overlap");
        ok = false;
        jobs.exportNotes(overlapping, crossingTarget, "both", ReportAudio::SharedWav,
                         [&](bool success, const QString& result) {
                             ok = success;
                             message = result;
                             loop.quit();
                         });
        timeout.start(60000);
        loop.exec();
        check(ok, "Overlapping export failed: " + message);
        checkWave(crossingTarget + "/audio/full-0001.wav", 2100, 5400, 81);
        checkWave(crossingTarget + "/audio/clip-0002.wav", 0, 6800, 81);
        std::puts(
            "PASS overlapping global and clip ranges: both complete WAV files match source samples");
        cancelDuringExport(jobs, project.filePath("cancel"), db.items(doc).back());
        std::puts("PASS cancelling an in-progress report removes only the current export");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL %s\n", error.what());
        return 1;
    }
}
