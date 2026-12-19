#include "playback.hpp"
#include "audio/audio.hpp"
#include <QApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyleOptionSlider>
#include <QThreadPool>
#include <windows.h>
#include <mmsystem.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <stdexcept>
#include <vector>

namespace {
constexpr int samplesPerMs = voice::sampleRate / 1000;
using Pcm = std::vector<int16_t>;

class Timeline final : public QSlider {
  public:
    Timeline() : QSlider(Qt::Horizontal) {}

  protected:
    void mousePressEvent(QMouseEvent* event) override {
        if (event->buttons() == Qt::LeftButton) {
            QStyleOptionSlider option;
            initStyleOption(&option);
            const auto handle =
                style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
            const auto point = event->position().toPoint();
            if (!handle.contains(point)) {
                const auto groove =
                    style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderGroove, this);
                setSliderPosition(QStyle::sliderValueFromPosition(
                    minimum(), maximum(), point.x() - groove.left() - handle.width() / 2,
                    groove.width() - handle.width(), option.upsideDown));
            }
        }
        QSlider::mousePressEvent(event);
    }
};

void requireOutput(MMRESULT result) {
    if (result != MMSYSERR_NOERROR)
        throw std::runtime_error("播放设备不可用，请检查 Windows 声音输出");
}
QString stamp(int ms) {
    const int seconds = ms / 1000;
    return QString("%1:%2").arg(seconds / 60, 2, 10, QChar('0')).arg(seconds % 60, 2, 10, QChar('0'));
}
} // namespace

// One background read per source at a time. Seeking replaces the source, so a
// delayed read can never enqueue samples at a new playhead or on a new note.
struct Playback::Source {
    std::unique_ptr<voice::ClipReader> reader;
    std::atomic_bool cancelled = false;
    bool pending = false;
};

struct Playback::Output {
    struct Slot {
        WAVEHDR header{};
        Pcm pcm;
    };
    HWAVEOUT handle{};
    std::array<Slot, 3> buffers;
    size_t next = 0;
    qint64 submitted = 0;

    Output() {
        WAVEFORMATEX format{WAVE_FORMAT_PCM, 1, 16000, 32000, 2, 16, 0};
        requireOutput(waveOutOpen(&handle, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL));
    }
    ~Output() {
        waveOutReset(handle);
        for (auto& slot : buffers)
            if (slot.header.dwFlags & WHDR_PREPARED)
                waveOutUnprepareHeader(handle, &slot.header, sizeof(WAVEHDR));
        waveOutClose(handle);
    }
    bool canWrite() const {
        return !(buffers[next].header.dwFlags & WHDR_INQUEUE);
    }
    bool drained() const {
        return std::none_of(buffers.begin(), buffers.end(),
                            [](const Slot& slot) { return slot.header.dwFlags & WHDR_INQUEUE; });
    }
    void write(Pcm samples) {
        auto& slot = buffers[next];
        auto& header = slot.header;
        if (header.dwFlags & WHDR_PREPARED)
            requireOutput(waveOutUnprepareHeader(handle, &header, sizeof(header)));
        slot.pcm = std::move(samples);
        header = {};
        header.lpData = reinterpret_cast<char*>(slot.pcm.data());
        header.dwBufferLength = DWORD(slot.pcm.size() * sizeof(int16_t));
        requireOutput(waveOutPrepareHeader(handle, &header, sizeof(header)));
        requireOutput(waveOutWrite(handle, &header, sizeof(header)));
        submitted += qint64(slot.pcm.size());
        next = (next + 1) % buffers.size();
    }
    qint64 position() const {
        MMTIME value{};
        value.wType = TIME_SAMPLES;
        requireOutput(waveOutGetPosition(handle, &value, sizeof(value)));
        if (value.wType == TIME_MS)
            return qint64(value.u.ms) * samplesPerMs;
        const bool bytes = value.wType == TIME_BYTES;
        if (!bytes && value.wType != TIME_SAMPLES)
            throw std::runtime_error("播放设备无法报告进度");
        // WinMM's positions wrap at 32 bits. At most three seconds can be queued.
        const auto position = bytes ? value.u.cb / sizeof(int16_t) : value.u.sample;
        const auto wrap = qint64(1) << (bytes ? 31 : 32);
        return position + (submitted - qint64(position)) / wrap * wrap;
    }
    void pause(bool hold) {
        requireOutput(hold ? waveOutPause(handle) : waveOutRestart(handle));
    }
};

Playback::Playback(QWidget* parent) : QWidget(parent) {
    setObjectName("playbackControls");
    auto* layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    pause_ = new QPushButton("暂停");
    pause_->setObjectName("playbackPause");
    layout->addWidget(pause_);
    progress_ = new Timeline;
    progress_->setObjectName("playbackProgress");
    progress_->setAccessibleName("回听进度");
    progress_->setToolTip("单击或拖动定位，左右键跳转 1 秒");
    progress_->setTracking(false);
    progress_->setSingleStep(1000);
    progress_->setPageStep(5000);
    layout->addWidget(progress_, 1);
    time_ = new QLabel;
    time_->setObjectName("playbackTime");
    layout->addWidget(time_);
    connect(pause_, &QPushButton::clicked, this, &Playback::togglePause);
    connect(progress_, &QSlider::sliderMoved, this, &Playback::setTime);
    connect(progress_, &QSlider::valueChanged, this, [this](int ms) {
        if (!active())
            return;
        setTime(ms);
        seekTo(qint64(ms) * samplesPerMs);
    });
    poll_.setInterval(80);
    connect(&poll_, &QTimer::timeout, this, &Playback::updatePosition);
    hide();
}
Playback::~Playback() {
    stop();
}
void Playback::start(const QString& directory, qint64 first, qint64 last) {
    stop();
    directory_ = directory;
    first_ = first;
    length_ = last - first;
    paused_ = false;
    pause_->setText("暂停");
    const QSignalBlocker block(progress_);
    progress_->setRange(0, int((length_ + samplesPerMs - 1) / samplesPerMs));
    progress_->setValue(0);
    setTime(0);
    seekTo(0);
}
void Playback::seekTo(qint64 offset) {
    if (offset >= length_) {
        finish();
        return;
    }
    if (source_)
        source_->cancelled = true;
    output_.reset();
    offset_ = offset;
    source_ = std::make_shared<Source>();
    refill();
}
void Playback::refill() {
    if (source_->pending ||
        (output_ && (!output_->canWrite() || output_->submitted + offset_ >= length_)))
        return;
    source_->pending = true;
    QPointer<Playback> view(this);
    QThreadPool::globalInstance()->start([view, source = source_, directory = directory_,
                                          first = first_ + offset_, last = first_ + length_] {
        if (source->cancelled)
            return;
        QString error;
        Pcm samples(voice::sampleRate);
        try {
            if (!source->reader)
                source->reader =
                    std::make_unique<voice::ClipReader>(directory.toStdWString(), first, last);
            samples.resize(source->reader->read(samples));
        } catch (const std::exception&) {
            error = "无法读取这段录音，请检查批注库中的音频文件";
        }
        if (source->cancelled)
            return;
        QMetaObject::invokeMethod(
            qApp,
            [view, source, samples = std::move(samples), error]() mutable {
                if (!view || view->source_ != source)
                    return;
                source->pending = false;
                if (!error.isEmpty()) {
                    view->finish(error);
                    return;
                }
                try {
                    if (!view->output_) {
                        view->output_ = std::make_unique<Output>();
                        if (view->paused_)
                            view->output_->pause(true);
                    }
                    view->output_->write(std::move(samples));
                } catch (const std::exception& ex) {
                    view->finish(QString::fromUtf8(ex.what()));
                    return;
                }
                if (view->preparing()) {
                    view->show();
                    view->poll_.start();
                    if (view->onStarted)
                        view->onStarted();
                }
                if (view->source_ == source)
                    view->refill();
            },
            Qt::QueuedConnection);
    });
}
void Playback::stop() {
    poll_.stop();
    if (source_)
        source_->cancelled = true;
    source_.reset();
    output_.reset();
    hide();
}
void Playback::finish(const QString& error) {
    stop();
    if (onFinished)
        onFinished(error);
}
void Playback::setTime(int ms) {
    time_->setText(stamp(ms) + " / " + stamp(progress_->maximum()));
}
void Playback::togglePause() {
    if (!active())
        return;
    try {
        if (output_)
            output_->pause(!paused_);
    } catch (const std::exception& error) {
        finish(QString::fromUtf8(error.what()));
        return;
    }
    paused_ = !paused_;
    pause_->setText(paused_ ? "继续" : "暂停");
    if (paused_)
        poll_.stop();
    else
        poll_.start();
}
void Playback::updatePosition() {
    if (!output_)
        return;
    if (output_->submitted + offset_ >= length_ && output_->drained() && !progress_->isSliderDown()) {
        finish();
        return;
    }
    refill();
    if (progress_->isSliderDown())
        return;
    try {
        const QSignalBlocker block(progress_);
        progress_->setValue(int((offset_ + output_->position()) / samplesPerMs));
        setTime(progress_->value());
    } catch (const std::exception& error) {
        finish(QString::fromUtf8(error.what()));
    }
}
