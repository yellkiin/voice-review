#include "app/sidebar.hpp"
#include "audio/stream.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QDialogButtonBox>
#include <QTabWidget>
#include <QListWidget>
#include <QTest>
#include <QProcess>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QThread>
#include <QtEndian>
#include <cstdio>
#include <stdexcept>

namespace {
void check(bool pass, const char* reason) {
    if (!pass)
        throw std::runtime_error(reason);
}
void write(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    check(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(), "write fixture");
}
void waitUntil(const std::function<bool()>& done) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (!done() && elapsed.elapsed() < 30000) {
        QApplication::processEvents(QEventLoop::AllEvents, 40);
        QThread::msleep(10);
    }
    check(done(), "timed out waiting for batch state");
}
void clickRow(QListWidget* list, int row, Qt::KeyboardModifiers mods = {}) {
    auto* viewport = list->viewport();
    list->scrollToItem(list->item(row));
    const QPoint at = viewport->mapTo(list->window(), list->visualItemRect(list->item(row)).center());
    QTest::mouseClick(list->window()->windowHandle(), Qt::LeftButton, mods, at);
}
QString add(Store& db, const QString& file, int sample, bool full = true) {
    const auto recording = db.begin(file, full);
    voice::ChunkWriter writer(db.audioDir(recording).toStdWString());
    writer.append(std::vector<qint16>(160, qint16(sample)));
    auto id = recording;
    const auto end = writer.seal();
    if (!full) {
        id = db.addClip(recording, file, QString("L%1").arg(sample), "重复原文", {}, 0);
        db.finish(id, end);
    }
    db.closeRecording(recording, end);
    return id;
}
void openai(const QString& root) {
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, root);
    Store db(root + "/library");
    auto doc = root + "/原文.md";
    write(doc, "sample");
    const auto first = add(db, doc, 41);
    const auto second = add(db, doc, 42, false);
    db.correct(first, "保留修订");
    Sidebar panel(db.root());
    panel.show();
    panel.findChild<QPushButton*>("openSettings")->click();
    auto* settings = panel.findChild<QDialog*>("settingsDialog");
    settings->findChild<QTabWidget*>("settingsTabs")->setCurrentIndex(1);
    auto* provider = settings->findChild<QComboBox*>("provider");
    auto* terms = settings->findChild<QLineEdit*>("openaiKeywords");
    auto* setKey = settings->findChild<QPushButton*>("setOpenAIKey");
    check(setKey && terms && provider->findData("openai") >= 0, "OpenAI settings missing");
    provider->setCurrentIndex(provider->findData("openai"));
    terms->setText("MATLAB，Python, MATLAB");
    terms->setModified(true);
    setKey->click();
    waitUntil([&] { return QFile::exists(root + "/openai-key-request"); });
    waitUntil([&] { return panel.findChild<QPushButton*>("transcribeAll")->isEnabled(); });
    settings->findChild<QDialogButtonBox*>("settingsButtons")->button(QDialogButtonBox::Save)->click();
    check(QSettings().value("provider") == "openai", "OpenAI default not saved");
    auto* all = panel.findChild<QPushButton*>("transcribeAll");
    auto confirm = [&](bool accept, bool whole) {
        bool informed = false;
        QTimer::singleShot(0, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            for (auto* label : dialog->findChildren<QLabel*>())
                if (label->isVisible() && label->text().contains("OpenAI") &&
                    label->text().contains("MATLAB"))
                    informed = true;
            if (accept)
                dialog->accept();
            else
                dialog->reject();
        });
        (whole ? all : panel.findChild<QPushButton*>("transcribeSelected"))->click();
        check(informed, "missing OpenAI upload scope or keyword disclosure");
    };
    confirm(false, true);
    check(db.transcriptHistory(first).isEmpty() && db.transcriptHistory(second).isEmpty(),
          "cancelled cloud task was sent");
    confirm(true, false);
    waitUntil([&] { return all->text() == "全部转写"; });
    check(db.items(doc).last().raw == "openai 42" && db.transcriptHistory(first).isEmpty(),
          "wrong single recording");
    confirm(true, true);
    waitUntil([&] { return all->text() == "全部转写"; });
    check(db.items(doc).first().raw == "openai 41" && db.items(doc).first().correction == "保留修订" &&
              db.transcriptHistory(second).size() == 2 &&
              db.transcriptHistory(second).front().contains("openai"),
          "OpenAI results or human revision misplaced");
    auto choose = [&](const QString& previous, const QString& engine, bool accept) {
        bool matched = false;
        QTimer::singleShot(0, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            auto* provider = dialog->findChild<QComboBox*>("transcriptionProvider");
            auto* model = dialog->findChild<QComboBox*>("transcriptionModel");
            matched = provider && model && provider->currentData() == previous &&
                      (previous != "local" || model->currentData() == "small");
            if (!matched) {
                dialog->reject();
                return;
            }
            provider->setCurrentIndex(provider->findData(engine));
            model->setCurrentIndex(model->findData(engine == "local" ? "small" : "base"));
            if (accept)
                dialog->accept();
            else
                dialog->reject();
        });
        panel.findChild<QPushButton*>("transcribeSelected")->click();
        check(matched, "transcription did not remember the last confirmed engine and local model");
        waitUntil([&] { return all->text() == "全部转写"; });
    };
    choose("openai", "local", true);
    choose("local", "deepseek", false);
    check(QSettings().value("provider") == "local" && QSettings().value("model") == "small",
          "cancelling an engine change replaced a saved preference");
    choose("local", "openai", true);
    check(QSettings().value("provider") == "openai" && QSettings().value("model") == "small",
          "changing cloud provider lost the remembered local model");
}
void run(const QString& root) {
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, root);
    const auto library = root + "/library";
    Store db(library);
    auto a = root + "/研究.md", b = root + "/other.md";
    write(a, "a");
    write(b, "b");
    const auto other = add(db, b, 99);
    QStringList ids;
    for (int sample : {11, 22, 33, 44})
        ids << add(db, a, sample, sample != 33 && sample != 44);
    db.correct(ids[0], "人工意见");
    db.addTranscript(ids[1], "", "local");
    Sidebar panel(library);
    panel.show();
    QApplication::processEvents();
    auto* list = panel.findChild<QListWidget*>();
    auto* selected = panel.findChild<QPushButton*>("transcribeSelected");
    auto* all = panel.findChild<QPushButton*>("transcribeAll");
    check(list && selected && all, "missing batch controls");
    auto* docs = panel.findChild<QComboBox*>();
    auto* edit = panel.findChild<QTextEdit*>();
    auto choose = [&](bool missing = false) {
        bool accepted = false;
        QTimer::singleShot(0, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            auto* filter = dialog->findChild<QCheckBox*>("onlyUntranscribed");
            if (missing && !filter) {
                dialog->reject();
                return;
            }
            if (missing)
                filter->setChecked(true);
            dialog->accept();
            accepted = true;
        });
        if (missing) {
            const auto actions = panel.findChildren<QAction*>();
            const auto option = std::find_if(actions.cbegin(), actions.cend(),
                                             [](auto* a) { return a->text() == "全文档转写选项…"; });
            check(option != actions.cend(), "missing document transcription options");
            (*option)->trigger();
        } else {
            selected->click();
        }
        check(accepted, "engine dialog missing");
    };
    auto changeDoc = [&](const QString& path) {
        const auto index = docs->findData(path);
        check(index >= 0, "missing document group");
        docs->setCurrentIndex(index);
        QMetaObject::invokeMethod(docs, "activated", Qt::DirectConnection, Q_ARG(int, index));
    };
    const auto unfinished = db.begin(a, true);
    changeDoc(a);
    check(list->count() == 5, "expected four ready recordings and one still recording");
    auto done = [&] { return all->text() == "全部转写"; };
    auto history = [&](int i) { return int(db.transcriptHistory(ids[i]).size()); };
    clickRow(list, 0);
    clickRow(list, 2, Qt::ControlModifier);
    check(list->selectedItems().size() == 2, "Ctrl selection");
    choose();
    changeDoc(b);
    edit->setPlainText("另一份文档");
    panel.findChild<QPushButton*>("hideToTray")->click();
    waitUntil(done);
    check(!panel.isVisible(), "background transcription reopened the hidden sidebar");
    panel.findChild<QAction*>("restoreSidebar")->trigger();
    check(history(0) == 1 && history(1) == 1 && history(2) == 1 && history(3) == 0,
          "Ctrl scope changed");
    check(db.transcriptHistory(other).isEmpty() && edit->toPlainText() == "另一份文档" &&
              db.items(a).first().correction == "人工意见",
          "document switch retargeted queue or draft");
    changeDoc(a);
    // One saved transcript legitimately contains zero words. The missing-only pass must skip it.
    choose(true);
    waitUntil(done);
    check(history(0) == 1 && history(1) == 1 && history(2) == 1 && history(3) == 1,
          "missing-only history");
    clickRow(list, 0);
    clickRow(list, 2, Qt::ShiftModifier);
    check(list->selectedItems().size() == 3, "Shift selection");
    choose();
    waitUntil(done);
    check(history(0) == 2 && history(1) == 1 && history(2) == 2 && history(3) == 1,
          "single failure stopped later notes or overwrote a draft");
    check(list->selectedItems().size() == 3, "batch cleared selected rows");
    // Hold the service once the WAV is open so deletion and cancellation have deterministic timing.
    write(root + "/hold", "");
    QFile::remove(root + "/entered");
    all->click();
    waitUntil([&] { return QFile::exists(root + "/entered"); });
    db.trash(ids[0], true);
    db.trash(ids[2], true);
    QFile::remove(root + "/hold");
    waitUntil(done);
    check(history(0) == 2 && history(2) == 2 && history(3) == 2,
          "deleted items acquired new transcripts");
    changeDoc(b);
    changeDoc(a);
    write(root + "/hold", "");
    QFile::remove(root + "/entered");
    all->click();
    waitUntil([&] { return QFile::exists(root + "/entered"); });
    all->click();
    waitUntil(done);
    QFile::remove(root + "/hold");
    check(history(1) == 1 && history(3) == 2, "cancel started the next item");
    const auto remaining = db.items(a);
    check(std::any_of(remaining.cbegin(), remaining.cend(),
                      [&](const Note& n) { return n.id == ids[3] && n.raw == "sample 44"; }) &&
              db.transcriptHistory(unfinished).isEmpty(),
          "wrong or unfinished audio was transcribed");
    QSettings().setValue("provider", "deepseek");
    bool confirmedCloud = false;
    QTimer::singleShot(0, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        for (auto* label : dialog->findChildren<QLabel*>())
            if (label->isVisible() && label->text().contains("上传到 DeepSeek"))
                confirmedCloud = true;
        dialog->reject();
    });
    all->click();
    check(confirmedCloud && done() && history(3) == 2, "cloud bulk submission was not confirmed");
    QSettings().setValue("provider", "local");
    const auto draft = add(db, b, 51);
    const auto neighbor = add(db, b, 52);
    changeDoc(b);
    auto* pendingFilter = panel.findChild<QPushButton*>("missingOnly");
    pendingFilter->click();
    check(pendingFilter->isChecked() && list->property("filtered").toBool(), "expected pending filter");
    list->setCurrentRow(1);
    write(root + "/hold", "");
    QFile::remove(root + "/entered");
    choose();
    waitUntil([&] { return QFile::exists(root + "/entered"); });
    panel.activateWindow();
    edit->setFocus();
    QApplication::processEvents();
    check(edit->hasFocus(), "expected to continue editing during transcription");
    edit->insertPlainText("第一句");
    QFile::remove(root + "/hold");
    waitUntil([&] { return !db.transcriptHistory(draft).isEmpty() && !all->text().contains("取消"); });
    check(!pendingFilter->isChecked() && edit->hasFocus(),
          "refinement should continue in the active draft after transcription");
    edit->insertPlainText("第二句");
    check(list->currentItem()->data(Qt::UserRole).toString() == draft &&
              edit->toPlainText() == "第一句第二句" && db.items(b).last().id == neighbor &&
              db.items(b).last().correction.isEmpty(),
          "a completed pending-only result redirected typing into its neighbor");
}

std::vector<qint16> samplesFromWave(const QString& path) {
    QFile f(path);
    check(f.open(QIODevice::ReadOnly), "open WAV sample");
    const auto bytes = f.readAll();
    check(bytes.startsWith("RIFF") && bytes.mid(8, 4) == "WAVE", "sample must be WAV");
    bool mono16k = false;
    for (qsizetype off = 12; off + 8 <= bytes.size();) {
        const auto name = bytes.mid(off, 4);
        const auto size = qFromLittleEndian<quint32>(bytes.constData() + off + 4);
        off += 8;
        check(size <= bytes.size() - off, "truncated WAV");
        const auto* p = bytes.constData() + off;
        if (name == "fmt " && size >= 16)
            mono16k = qFromLittleEndian<quint16>(p) == 1 && qFromLittleEndian<quint16>(p + 2) == 1 &&
                      qFromLittleEndian<quint32>(p + 4) == 16000 &&
                      qFromLittleEndian<quint16>(p + 14) == 16;
        if (name == "data") {
            check(mono16k && size > 0 && size % 2 == 0, "requires 16 kHz mono 16-bit PCM");
            std::vector<qint16> out(size / 2);
            qFromLittleEndian<qint16>(p, out.size(), out.data());
            return out;
        }
        off += size + (size % 2);
    }
    throw std::runtime_error("no WAV data");
}
void live(QStringList files) {
    QTemporaryDir tmp;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, tmp.path());
    QSettings().setValue("model", "base");
    QSettings().setValue("provider", "local");
    Store store(tmp.path());
    auto doc = tmp.filePath("office-review.md");
    write(doc, "review");
    for (int i = 0; i < files.size(); ++i) {
        auto recording = store.begin(doc, i == 0);
        voice::ChunkWriter writer(store.audioDir(recording).toStdWString());
        writer.append(samplesFromWave(files[i]));
        const auto end = writer.seal();
        if (i)
            store.finish(store.addClip(recording, doc, "L2", "单位", {}, 0), end);
        store.closeRecording(recording, end);
    }
    Sidebar panel(tmp.path());
    auto* all = panel.findChild<QPushButton*>("transcribeAll");
    check(all && all->isEnabled(), "live one-click button unavailable");
    all->click();
    waitUntil([&] { return all->text() == "全部转写"; });
    const auto notes = store.items(doc);
    check(notes.size() == 2 && !notes[0].raw.isEmpty() && !notes[1].raw.isEmpty() &&
              notes[0].raw != notes[1].raw,
          "both samples must have their own nonempty transcript");
    for (const auto& note : notes)
        std::printf("PASS actual local %s [%lld,%lld): %s\n", qPrintable(note.kind), note.start,
                    note.end, note.raw.toUtf8().constData());
}
} // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setOrganizationName("VoiceReviewFixture");
    app.setApplicationName("BatchTranscription");
    try {
        if (app.arguments().size() == 4 && app.arguments().at(1) == "--local-wav") {
            live(app.arguments().mid(2));
            return 0;
        }
        if (app.arguments().size() == 3 && app.arguments().at(1) == "--openai-client") {
            openai(app.arguments().at(2));
            return 0;
        }
        if (app.arguments().size() == 2 && app.arguments().at(1) != "--openai") {
            run(app.arguments().at(1));
            return 0;
        }
        // An isolated portable layout exercises ServiceJobs, WAV preparation, the service subprocess,
        // and the real GUI completion callback. The test service emits deterministic transcript text.
        QTemporaryDir fixture;
        check(fixture.isValid(), "temporary project");
        const auto runner = fixture.filePath("batch_test.exe");
        check(QFile::copy(app.applicationFilePath(), runner) &&
                  QDir().mkpath(fixture.filePath("scripts")),
              "isolated runtime");
        write(fixture.filePath("scripts/review-tools.ps1"), R"PS(
param($Action,$Request,$Result)
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot
$data=Get-Content -Raw -Encoding UTF8 -LiteralPath $Request | ConvertFrom-Json
if ($Action -eq 'SetKey' -and $data.provider -eq 'openai') {
    [IO.File]::WriteAllText((Join-Path $root 'openai-key-request'),'ok')
    [IO.File]::WriteAllText($Result,'{"ok":true}')
    exit 0
}
$audio=[IO.File]::ReadAllBytes($data.wave)
$sample=[BitConverter]::ToInt16($audio,44)
if ($data.provider -eq 'openai') {
    if ($data.model -ne 'gpt-transcribe' -or ($data.keywords -join '|') -ne 'MATLAB|Python' -or
        !$data.checkpoint.EndsWith('-openai.json')) { throw 'OpenAI request mismatch' }
    [IO.File]::WriteAllText($Result,(@{ok=$true;text="openai $sample"}|ConvertTo-Json -Compress))
    exit 0
}
if (Test-Path -LiteralPath (Join-Path $root 'hold')) {
    [IO.File]::WriteAllText((Join-Path $root 'entered'),'ok')
    while (Test-Path -LiteralPath (Join-Path $root 'hold')) { Start-Sleep -Milliseconds 20 }
}
$r=if ($sample -eq 22) { @{ok=$false;error='fixture audio failure'} }
   else { @{ok=$true;text="sample $sample"} }
[IO.File]::WriteAllText($Result,($r | ConvertTo-Json))
)PS");
        const bool checkingOpenAI = app.arguments().contains("--openai");
        const auto result =
            QProcess::execute(runner, checkingOpenAI ? QStringList{"--openai-client", fixture.path()}
                                                     : QStringList{fixture.path()});
        check(result == 0, "batch client failed");
        if (checkingOpenAI) {
            std::puts("PASS OpenAI settings, keywords, single and batch routing, cancellation, history "
                      "and revision");
            return 0;
        }
        std::puts("PASS batch Ctrl/Shift, document scope, repeat and empty history, cancellation and "
                  "deletion");
        return 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "FAIL %s\n", ex.what());
        return 1;
    }
}
