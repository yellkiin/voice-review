#pragma once
#include <QWidget>
#include <QTimer>
#include <QSystemTrayIcon>
#include <QSettings>
#include <QPointer>
#include <optional>
#include <memory>
#include "store.hpp"
#include "audio/audio.hpp"
#include "host/hosts.hpp"
#include "follower.hpp"
#include "jobs.hpp"
class QComboBox;
class QLabel;
class QPushButton;
class QListWidget;
class QTextEdit;
class QToolButton;
class QMenu;
class PdfReader;
namespace voice {
class HostHighlights;
}
class Sidebar : public QWidget {
  public:
    explicit Sidebar(QString project);
    ~Sidebar() override;
    void openFile(const QString& path);

  protected:
    bool nativeEvent(const QByteArray&, void*, qintptr*) override;
    bool eventFilter(QObject*, QEvent*) override;
    void closeEvent(QCloseEvent*) override;

  private:
    Store db_;
    ServiceJobs jobs_;
    voice::Recorder recorder_;
    QString document_, recording_, full_, clip_, selected_, opening_;
    QString documentId_;
    bool sourceBound_ = false;
    bool checkingGlobal_ = false;
    HWND host_{};
    std::unique_ptr<Follower> follower_;
    std::unique_ptr<voice::HostHighlights> highlights_;
    QPointer<PdfReader> pdf_;
    std::optional<voice::Selection> frozen_;
    bool codeSetupAttempted_ = false, codeSetupRunning_ = false, waitingForCode_ = false;
    quint64 selectionGeneration_ = 0, operation_ = 0;
    bool busyCapture_ = false, captureAgain_ = false, pendingClip_ = false, editingView_ = false,
         working_ = false, trash_ = false, preparingPlayback_ = false;
    qint64 start_ = 0, stopAt_ = -1;
    QTimer selectionTimer_, clock_, openTimer_, gestureTimer_;
    bool selecting_ = false;
    QPushButton* selectionPopup_{};
    QWidget *body_ = nullptr, *rail_ = nullptr;
    QLabel *file_, *selection_, *status_, *time_, *raw_, *quote_;
    QComboBox* docs_;
    QPushButton *global_, *local_, *play_, *asr_, *compactGlobal_, *compactClip_;
    QLabel *compactStatus_, *compactTime_;
    QListWidget* list_;
    QTextEdit* correction_;
    QSystemTrayIcon* tray_;
    QMenu* menu_;
    QSettings settings_;
    void buildUi();
    void applyTheme();
    void syncToolbar();
    void updateControls();
    void refresh(const QString& prefer = {});
    void loadDocumentGroups();
    bool checkSource();
    void status(QString);
    void display();
    void bind(HWND);
    std::function<std::optional<voice::Selection>()> selectionReader(HWND);
    void syncHighlights();
    void foreground(HWND);
    void requestSelection(bool forClip = false);
    void startGlobal();
    void beginGlobal(qint64 start);
    void installCodeBridge();
    void beginClipAudio();
    void toggleClip();
    void accepted(const voice::Selection&);
    void endClip();
    void finishRecording();
    void abandonPending();
    void closeSource();
    void tick();
    void chooseWindow();
    void chooseFile();
    void exportNotes();
    void transcribe();
    void play();
    void changeNote(bool restore);
    void startInput(const QString& id);
    void setShortcut();
    void rebind();
    void goTo();
    void setup(QString action);
    void editSettings();
    void guard(std::function<void()>);
    std::optional<Note> current() const;
};
