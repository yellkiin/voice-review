#include "jobs.hpp"
#include "export_audio.hpp"
#include "local_links.hpp"
#include <windows.h>
#include "audio/audio.hpp"
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QPointer>
#include <QWidget>
#include <stdexcept>
namespace {
std::filesystem::path path(const QString& file) {
    return file.toStdWString();
}
QString script() {
    const auto p =
        QDir(QCoreApplication::applicationDirPath()).absoluteFilePath("scripts/review-tools.ps1");
    if (!QFileInfo(p).isFile())
        throw std::runtime_error("安装目录缺少转写与导出组件");
    return p;
}
QJsonArray makeVolumes(const Note& note, const QString& root, const QString& stage, qint64 limit,
                       std::stop_token cancel) {
    QJsonArray volumes;
    for (qint64 first = note.start; first < note.end;) {
        const auto end = qMin(note.end, first + limit);
        const auto file = stage + "/" + note.id + "-" + QString::number(volumes.size() + 1) + ".wav";
        voice::renderWave(path(root + "/audio/" + note.recording), first, end, path(file), cancel);
        volumes.append(QJsonObject{{"wave", file}, {"first_sample", first}, {"end_sample", end}});
        first = end;
    }
    return volumes;
}
} // namespace
void ServiceJobs::run(QString action,
                      std::function<QJsonObject(const QString&, std::stop_token)> prepare, Done done) {
    QPointer<QWidget> view = owner_;
    cancel_ = std::stop_source{};
    auto cancel = cancel_.get_token();
    QThreadPool::globalInstance()->start([action, prepare, done, view, cancel] {
        QString result;
        bool ok = false;
        try {
            QTemporaryDir temp;
            if (!temp.isValid())
                throw std::runtime_error("无法创建任务目录");
            auto data = prepare(temp.path(), cancel);
            if (cancel.stop_requested())
                throw std::runtime_error("任务已取消");
            std::unique_ptr<QTemporaryDir> exportStage;
            std::unique_ptr<QTemporaryDir> installStage;
            QString exportTarget;
            if (action == "Export") {
                exportTarget = data.value("directory").toString();
                const QFileInfo target(exportTarget);
                if (!target.isAbsolute() || target.exists())
                    throw std::runtime_error("请选择新的报告目录。");
                const auto parent = target.absoluteDir();
                if (!parent.mkpath("."))
                    throw std::runtime_error("无法创建报告目录。");
                // The child may be killed while writing. Keep its entire output in a directory
                // owned by this worker, on the same volume as the final report.
                exportStage = std::make_unique<QTemporaryDir>(parent.filePath(".voice-review-XXXXXX"));
                if (!exportStage->isValid())
                    throw std::runtime_error("无法创建临时报告目录。");
                data["directory"] = exportStage->filePath("report");
            } else if (action == "InstallLocal") {
                const QString localData = qEnvironmentVariable("LOCALAPPDATA");
                QDir cache(QDir(localData).filePath("VoiceReview/whisper"));
                if (localData.isEmpty() || !cache.mkpath("."))
                    throw std::runtime_error("无法创建本地模型目录。");
                // A cancelled PowerShell process cannot clean up its own partial download.
                installStage = std::make_unique<QTemporaryDir>(cache.filePath("install-XXXXXX"));
                if (!installStage->isValid())
                    throw std::runtime_error("无法创建模型下载目录。");
                data["installStage"] = QFileInfo(installStage->path()).fileName();
            }
            QFile in(temp.filePath("request.json"));
            if (!in.open(QIODevice::WriteOnly))
                throw std::runtime_error("写入任务失败");
            auto json = QJsonDocument(data).toJson(QJsonDocument::Compact);
            if (in.write(json) != json.size())
                throw std::runtime_error("写入任务失败");
            in.close();
            const QString resultPath = temp.filePath("result.json");
            QProcess proc;
            proc.setCreateProcessArgumentsModifier(
                [](QProcess::CreateProcessArguments* a) { a->flags |= CREATE_NO_WINDOW; });
            proc.start("powershell.exe",
                       {"-NoProfile", "-ExecutionPolicy", "Bypass", "-File", script(), "-Action", action,
                        "-Request", in.fileName(), "-Result", resultPath});
            if (!proc.waitForStarted())
                throw std::runtime_error("任务进程未启动");
            HANDLE job = CreateJobObjectW(nullptr, nullptr);
            if (job) {
                JOBOBJECT_EXTENDED_LIMIT_INFORMATION policy{};
                policy.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
                SetInformationJobObject(job, JobObjectExtendedLimitInformation, &policy, sizeof(policy));
                HANDLE child =
                    OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, DWORD(proc.processId()));
                if (child) {
                    AssignProcessToJobObject(job, child);
                    CloseHandle(child);
                }
            }
            while (proc.state() != QProcess::NotRunning && !proc.waitForFinished(150)) {
                if (cancel.stop_requested()) {
                    if (job)
                        TerminateJobObject(job, 1);
                    proc.kill();
                    proc.waitForFinished(5000);
                    break;
                }
            }
            if (job)
                CloseHandle(job);
            if (cancel.stop_requested())
                throw std::runtime_error("任务已取消");
            QFile out(resultPath);
            if (!out.open(QIODevice::ReadOnly))
                throw std::runtime_error("服务未写入结果");
            auto r = QJsonDocument::fromJson(out.readAll()).object();
            ok = r.value("ok").toBool();
            result = ok ? r.value("text").toString(r.value("directory").toString())
                        : r.value("error").toString();
            if (ok && exportStage) {
                ok = MoveFileExW(path(exportStage->filePath("report")).c_str(),
                                 path(exportTarget).c_str(), MOVEFILE_WRITE_THROUGH);
                result = ok ? exportTarget : QStringLiteral("无法保存报告，请检查目标目录。");
            }
        } catch (const std::exception& ex) {
            result = QString::fromUtf8(ex.what());
        }
        QMetaObject::invokeMethod(
            qApp,
            [view, ok, result, done] {
                if (view)
                    done(ok, result);
            },
            Qt::QueuedConnection);
    });
}
void ServiceJobs::transcribe(Note n, QString provider, QString model, QStringList keywords, Done done) {
    auto root = root_;
    QDir().mkpath(root + "/jobs");
    run(
        "Transcribe",
        [=](const QString& dir, std::stop_token cancel) {
            QJsonArray waves;
            for (const auto& volume : makeVolumes(n, root, dir, 16000LL * 60 * 30, cancel))
                waves.append(volume.toObject().value("wave"));
            QJsonObject request{{"provider", provider}, {"language", "auto"}, {"model", model}};
            if (provider == "openai" || provider == "deepseek")
                request["checkpoint"] = root + "/jobs/" + n.id + "-" + provider + ".json";
            if (provider == "openai" && !keywords.isEmpty())
                request["keywords"] = QJsonArray::fromStringList(keywords);
            if (waves.size() == 1)
                request["wave"] = waves[0];
            else
                request["waves"] = waves;
            return request;
        },
        done);
}
void ServiceJobs::exportNotes(QList<Note> notes, QString target, QString format, ReportAudio audio,
                              Done done) {
    auto root = root_;
    run(
        "Export",
        [=](const QString& dir, std::stop_token cancel) {
            QJsonArray items;
            LocalLinks links(root);
            const bool local = audio == ReportAudio::LocalLinks;
            const bool clipFiles = audio == ReportAudio::SeparateWav;
            const ExportAudio coverage(notes);
            for (const auto& n : notes) {
                if (cancel.stop_requested())
                    throw std::runtime_error("任务已取消");
                QJsonObject entry{{"id", n.id},
                                  {"recording_id", n.recording},
                                  {"keep_clip_file", clipFiles},
                                  {"kind", n.kind},
                                  {"document", QFileInfo(n.document).fileName()},
                                  {"host", n.host},
                                  {"location", n.location},
                                  {"quote", n.quote},
                                  {"start_sample", n.start},
                                  {"end_sample", n.end},
                                  {"raw", n.raw},
                                  {"correction", n.correction.isNull() ? QJsonValue(QJsonValue::Null)
                                                                       : QJsonValue(n.correction)},
                                  {"state", n.interrupted ? QStringLiteral("录音中断") : n.anchorState}};
                if (n.interrupted && n.end == n.start) {
                    entry["audio_unavailable"] = true;
                } else if (local) {
                    const auto link = links.player(n, cancel);
                    if (!link.isEmpty()) {
                        entry["local_link"] = link;
                        entry["audio_directory"] =
                            QDir::toNativeSeparators(root + "/audio/" + n.recording);
                    }
                } else if (clipFiles || !coverage.covered(n)) {
                    auto volumes = makeVolumes(n, root, dir, ExportAudio::volumeSamples, cancel);
                    if (volumes.size() == 1)
                        entry["wave"] = volumes[0].toObject().value("wave");
                    else
                        entry["volumes"] = volumes;
                }
                items.append(entry);
            }
            return QJsonObject{
                {"items", items}, {"directory", target}, {"format", format}, {"local_links", local}};
        },
        done);
}
void ServiceJobs::settings(QString action, QString option, Done done) {
    const QString field = action == "SetKey" ? "provider" : "model";
    run(
        action,
        [field, option](const QString&, std::stop_token) { return QJsonObject{{field, option}}; }, done);
}
