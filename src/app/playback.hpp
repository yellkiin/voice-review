#pragma once
#include <QTimer>
#include <QWidget>
#include <functional>
#include <memory>

class QLabel;
class QPushButton;
class QSlider;

class Playback final : public QWidget {
  public:
    explicit Playback(QWidget* parent = nullptr);
    ~Playback() override;
    void start(const QString& directory, qint64 first, qint64 last);
    void stop();
    void togglePause();
    bool active() const {
        return bool(source_);
    }
    bool preparing() const {
        return active() && isHidden();
    }
    std::function<void()> onStarted;
    std::function<void(const QString&)> onFinished;

  private:
    struct Source;
    struct Output;
    std::shared_ptr<Source> source_;
    std::unique_ptr<Output> output_;
    QTimer poll_;
    QSlider* progress_;
    QPushButton* pause_;
    QLabel* time_;
    QString directory_;
    qint64 first_ = 0, length_ = 0, offset_ = 0;
    bool paused_ = false;
    void seekTo(qint64 offset);
    void refill();
    void updatePosition();
    void setTime(int milliseconds);
    void finish(const QString& error = {});
};
