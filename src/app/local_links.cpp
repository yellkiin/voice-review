#include "local_links.hpp"
#include "audio/flac.hpp"
#include "playback.hpp"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
#include <windows.h>
#include <shlobj.h>
#include <limits>
#include <stdexcept>

namespace {
QString libraryId(const QString& path) {
    const auto name = QDir(path).absolutePath().toCaseFolded().toUtf8();
    return QString::fromLatin1(
        QCryptographicHash::hash(name, QCryptographicHash::Sha256).toHex().left(32));
}
bool uuid(const QString& id) {
    return QUuid::fromString(id).toString(QUuid::WithoutBraces) == id;
}
QMap<qint64, qint64> indexAudio(const QDir& dir, std::stop_token cancel) {
    voice::flac::Id id;
    QFile identity(dir.filePath("recording.id"));
    if (!identity.open(QIODevice::ReadOnly) ||
        identity.read(reinterpret_cast<char*>(id.data()), id.size()) != qint64(id.size()))
        return {};
    QMap<qint64, qint64> chunks;
    for (const auto& name : dir.entryList({"*.flac"}, QDir::Files, QDir::NoSort)) {
        if (cancel.stop_requested())
            throw std::runtime_error("任务已取消");
        bool ok;
        const auto first = name.left(16).toLongLong(&ok, 16);
        if (!ok || first < 0 || name.size() != 21 ||
            first > std::numeric_limits<qint64>::max() - voice::flac::chunkSamples)
            continue;
        QFile file(dir.filePath(name));
        std::array<uint8_t, 76> header;
        if (!file.open(QIODevice::ReadOnly) || file.size() <= qint64(header.size()) ||
            file.read(reinterpret_cast<char*>(header.data()), header.size()) != qint64(header.size()))
            continue;
        try {
            chunks.insert(first, first + qint64(voice::flac::headerSamples(header, id, first)));
        } catch (const voice::flac::InvalidData&) {
            // Other clips from the same recording may still have complete coverage.
        }
    }
    return chunks;
}
} // namespace

QString LocalLinks::player(const Note& note, std::stop_token cancel) {
    if (!uuid(note.recording) || !uuid(note.id) || note.start < 0 || note.end <= note.start)
        return {};
    if (!recordings_.contains(note.recording))
        recordings_.insert(note.recording, indexAudio(QDir(root_ + "/audio/" + note.recording), cancel));
    const auto& chunks = recordings_[note.recording];
    auto it = chunks.upperBound(note.start);
    if (it == chunks.cbegin())
        return {};
    --it;
    qint64 next = it.key();
    while (next < note.end) {
        if (it == chunks.cend() || it.key() != next || it.value() <= next)
            return {};
        next = it.value();
        ++it;
    }
    return "voicereview://play/" + libraryId(root_) + "/" + note.id;
}

void LocalLinks::registerPlayer(bool existingOnly) {
    // QSettings maps this per-user key to HKCU\Software\Classes\voicereview on Windows.
    QSettings reg(QSettings::defaultFormat(), QSettings::UserScope, "Classes", "voicereview");
    reg.setFallbacksEnabled(false);
    const auto owner = reg.value("VoiceReviewOwner").toString();
    if (owner != "VoiceReview") {
        if (existingOnly)
            return;
        if (!reg.allKeys().isEmpty())
            throw std::runtime_error("本机回听链接已由其他应用使用，请改为同时导出音频。");
    }
    const auto exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
    const auto command = QStringLiteral("\"") + exe + QStringLiteral("\" --play-link \"%1\"");
    if (reg.value("shell/open/command/Default") == command && reg.contains("URL Protocol"))
        return;
    reg.setValue("VoiceReviewOwner", "VoiceReview");
    reg.setValue("Default", "URL:VoiceReview");
    reg.setValue("URL Protocol", QStringLiteral(""));
    reg.setValue("shell/open/command/Default", command);
    reg.sync();
    if (reg.status() != QSettings::NoError)
        throw std::runtime_error("无法注册本机回听链接，请改为同时导出音频。");
    if (reg.format() == QSettings::NativeFormat)
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

void LocalLinks::rememberLibrary(const QString& directory) {
    QSettings settings;
    settings.setValue("reportLibraries/" + libraryId(directory), QDir(directory).absolutePath());
    settings.setValue("reportPlayer", true);
    settings.sync();
    if (settings.status() != QSettings::NoError)
        throw std::runtime_error("无法记录批注库的位置，请改为同时导出音频。");
}

LinkedClip LocalLinks::resolve(const QString& url) {
    // A link never supplies a filesystem path, executable, or playback range.
    static const QRegularExpression pattern(R"(^voicereview://play/([0-9a-f]{32})/([0-9a-f-]{36})\z)");
    auto match = pattern.match(url);
    if (!match.hasMatch() || !uuid(match.captured(2)))
        throw std::runtime_error("无效的语音批注回听链接。");
    const auto root = QSettings().value("reportLibraries/" + match.captured(1)).toString();
    if (!QDir::isAbsolutePath(root) || libraryId(root) != match.captured(1))
        throw std::runtime_error("本机没有这份报告对应的批注库。请在导出报告的电脑上回听。");
    // Read just this row without acquiring the editor's writer lock or running migrations.
    const auto connection = QUuid::createUuid().toString();
    struct Cleanup {
        QString name;
        ~Cleanup() {
            QSqlDatabase::removeDatabase(name);
        }
    } cleanup{connection};
    auto db = QSqlDatabase::addDatabase("QSQLITE", connection);
    db.setDatabaseName(QDir(root).filePath("review.sqlite3"));
    db.setConnectOptions("QSQLITE_OPEN_READONLY");
    if (!db.open())
        throw std::runtime_error("无法打开原批注库，请检查录音存放位置。");
    QSqlQuery query(db);
    query.prepare("SELECT n.recording,r.document,n.location,n.first,n.last FROM note n "
                  "JOIN recording r ON n.recording=r.id WHERE n.id=? AND n.trashed=0 "
                  "AND n.first>=0 AND n.last>n.first");
    query.addBindValue(match.captured(2));
    if (!query.exec() || !query.next() || !uuid(query.value(0).toString()))
        throw std::runtime_error("没有找到可回听的批注。若已删除，请先从回收站还原。");
    return {QDir(root).filePath("audio/" + query.value(0).toString()),
            QFileInfo(query.value(1).toString()).fileName(), query.value(2).toString(),
            query.value(3).toLongLong(), query.value(4).toLongLong()};
}

int LocalLinks::play(const QString& url) {
    const auto clip = resolve(url);
    QDialog dialog;
    dialog.setWindowTitle("本机回听 · 语音批注");
    dialog.setMinimumWidth(460);
    dialog.setStyleSheet(
        "QDialog{background:#f3f6f7} QLabel{color:#172e36;font:14px 'Microsoft YaHei UI'}"
        "QPushButton{font:14px 'Microsoft YaHei UI';color:white;background:#126c5f;"
        "border:0;border-radius:6px;padding:7px 14px}");
    auto* layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(22, 20, 22, 20);
    layout->setSpacing(14);
    auto* name = new QLabel;
    name->setTextFormat(Qt::PlainText);
    name->setWordWrap(true);
    name->setText(clip.document + "   /   " + (clip.location.isEmpty() ? "全局录音" : clip.location));
    layout->addWidget(name);
    auto* playback = new Playback;
    layout->addWidget(playback);
    auto* status = new QLabel;
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    layout->addWidget(status);
    auto* replay = new QPushButton("重新播放");
    layout->addWidget(replay);
    auto start = [=] {
        status->setText("正在读取本机录音…");
        status->show();
        replay->hide();
        playback->start(clip.directory, clip.first, clip.last);
    };
    playback->onStarted = [=] { status->hide(); };
    playback->onFinished = [=](const QString& error) {
        status->setText(error.isEmpty() ? "回听结束" : error);
        status->show();
        replay->show();
    };
    QObject::connect(replay, &QPushButton::clicked, &dialog, start);
    QTimer::singleShot(0, &dialog, start);
    dialog.exec();
    return 0;
}
