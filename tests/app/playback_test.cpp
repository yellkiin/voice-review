#include "app/sidebar.hpp"
#include "audio/stream.hpp"
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QListWidget>
#include <QPushButton>
#include <QSlider>
#include <QTemporaryDir>
#include <QTest>
#include <QThreadPool>
#include <algorithm>
#include <array>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace {
void check(bool pass, const char* reason) {
    if (!pass)
        throw std::runtime_error(reason);
}
template <class Test> void waitUntil(Test pass, const char* reason) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (!pass() && elapsed.elapsed() < 5000)
        QTest::qWait(15);
    check(pass(), reason);
}
void readFrames(const QString& path) {
    voice::ChunkWriter audio(path.toStdWString());
    std::vector<int16_t> pcm(16000 * 18);
    for (size_t i = 0; i < pcm.size(); ++i)
        pcm[i] = static_cast<int16_t>(i % 30000);
    audio.append(std::span(pcm).first(103));
    audio.seal();
    audio.append(std::span(pcm).subspan(103));
    audio.seal();
    voice::ClipReader stream(path.toStdWString(), 101, 256133);
    std::array<int16_t, 4093> out;
    size_t position = 101;
    while (const auto count = stream.read(out)) {
        check(position + count <= 256133, "playback exceeded clip end");
        check(std::equal(out.begin(), out.begin() + count, pcm.begin() + position),
              "incorrect PCM after crossing a clip or FLAC boundary");
        position += count;
    }
    check(position == 256133, "playback lost samples");
    voice::ClipReader late(path.toStdWString(), 256500, 256503);
    check(late.read(out) == 3 && out[0] == pcm[256500] && out[2] == pcm[256502],
          "seek started at a different sample");
    voice::ClipReader longNote(path.toStdWString(), 0, 16000LL * 60 * 60 * 48);
    check(longNote.read(out) == out.size(), "first read must not materialize a long recording");
}
void controls(const QString& dir, bool device) {
    Store db(dir);
    const QString path = dir + "/test.md";
    QFile file(path);
    check(file.open(QIODevice::WriteOnly), "write source");
    file.close();
    auto id = db.begin(path, true);
    voice::ChunkWriter writer(db.audioDir(id).toStdWString());
    writer.append(std::vector<int16_t>(16000 * 12));
    auto clip = db.addClip(id, path, "second", "same", {}, 16000);
    db.finish(clip, 16000 * 9);
    db.closeRecording(id, writer.seal());
    Sidebar panel(dir);
    panel.setAttribute(Qt::WA_DontShowOnScreen);
    panel.show();
    QPushButton* play = nullptr;
    for (auto* b : panel.findChildren<QPushButton*>())
        if (b->text() == "回听")
            play = b;
    auto pause = panel.findChild<QPushButton*>("playbackPause");
    auto seek = panel.findChild<QSlider*>("playbackProgress");
    auto list = panel.findChild<QListWidget*>();
    check(play && pause && seek && list && !pause->isVisible(),
          "missing or distracting transport controls");
    list->setCurrentRow(1);
    play->click();
    check(play->text() == "取消回听", "preparation must be cancellable");
    if (!device) {
        list->setCurrentRow(0);
        QThreadPool::globalInstance()->waitForDone();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::MetaCall);
        check(play->text() == "回听" && !pause->isVisible(), "stale transfer resumed on another note");
        return;
    }
    waitUntil([&] { return pause->isVisible() && seek->value() > 0; }, "wave output did not start");
    check(seek->maximum() == 8000, "clip length must exclude its global prefix and suffix");
    pause->click();
    check(pause->text() == "继续", "pause control");
    const int held = seek->value();
    QTest::qWait(260);
    check(seek->value() == held, "time advanced while paused");
    QTest::mouseClick(seek, Qt::LeftButton, Qt::NoModifier, seek->rect().center());
    check(std::abs(seek->value() - 4000) < 150,
          "clicking the timeline must seek to the clicked position");
    seek->setSliderDown(true);
    seek->setSliderPosition(3650);
    seek->setSliderDown(false);
    QTest::qWait(320);
    check(seek->value() == 3650 && pause->text() == "继续", "seeking while paused resumed playback");
    QTest::keyClick(seek, Qt::Key_Left);
    check(seek->value() == 2650, "left arrow must move back one second");
    QTest::keyClick(seek, Qt::Key_Right);
    check(seek->value() == 3650, "right arrow must move forward one second");
    pause->click();
    waitUntil([&] { return seek->value() > 3750; }, "resume did not continue at the requested time");
    seek->setValue(6000);
    seek->setValue(1000);
    waitUntil([&] { return seek->value() > 1100 && seek->value() < 2900; }, "latest seek must win");
    list->setCurrentRow(0);
    check(!pause->isVisible() && play->text() == "回听", "selection change did not release output");
    play->click();
    waitUntil([&] { return pause->isVisible(); }, "global replay did not start");
    check(seek->maximum() == 12000, "global replay length");
    seek->setValue(11800);
    waitUntil([&] { return !pause->isVisible() && play->text() == "回听"; },
              "end did not release output");
    check(!QFile::exists(dir + "/tmp/playback.wav"), "replay wrote a complete temporary WAV file");
}
} // namespace
int main(int argc, char** argv) {
    QApplication app(argc, argv);
    app.setOrganizationName("VoiceReviewFixture");
    app.setApplicationName("Playback");
    QTemporaryDir dir;
    try {
        readFrames(dir.filePath("chunks"));
        controls(dir.filePath("project"), app.arguments().contains("--device"));
        std::puts("PASS streamed clip decode, accurate boundaries and transport state");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL %s\n", error.what());
        return 1;
    }
}
