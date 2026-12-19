#pragma once
#include <QWidget>
#include <QTimer>
#include <QSystemTrayIcon>
#include <QSettings>
#include <QPointer>
#include <QHash>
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
class QListWidgetItem;
class QLineEdit;
class QTextEdit;
class QToolButton;
class QMenu;
class PdfReader;
class Playback;
class SumatraReview;
class SettingsDialog;
class RevisionDialog;
class GuideDialog;
namespace voice {
class HostHighlights;
}
class Sidebar : public QWidget {
  public:
    explicit Sidebar(QString project);
    ~Sidebar() override;
    void openFile(const QString& path, bool compatibilityPdf = false);
    void setVisible(bool visible) override;
    static bool restoreInstance(qint64 processId);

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
    quint64 globalRequest_ = 0;
    bool checkingOpen_ = false;
    bool hiddenToTray_ = false, exitingAfterJob_ = false;
    QTimer exitTimer_;
    HWND host_{};
    std::unique_ptr<Follower> follower_;
    std::unique_ptr<voice::HostHighlights> highlights_;
    QPointer<PdfReader> pdf_;
    std::shared_ptr<SumatraReview> sumatra_;
    QString pendingPdfNote_;
    QTimer sumatraSync_;
    QPointer<GuideDialog> guide_;
    std::optional<voice::Selection> frozen_;
    bool codeSetupAttempted_ = false, codeSetupRunning_ = false, waitingForCode_ = false;
    quint64 selectionGeneration_ = 0, operation_ = 0;
    bool busyCapture_ = false, captureAgain_ = false, pendingClip_ = false, editingView_ = false,
         working_ = false, trash_ = false;
    qint64 start_ = 0, stopAt_ = -1;
    QString stoppedClip_;
    QTimer selectionTimer_, clock_, openTimer_, gestureTimer_;
    Playback* playback_;
    bool showingPlaybackStatus_ = false;
    bool selecting_ = false;
    struct PanelDrag {
        QPointer<QWidget> source;
        QPoint press, origin;
        bool moving = false;
        bool exclusive = false;
    } drag_;
    QPushButton* selectionPopup_{};
    QWidget *body_ = nullptr, *rail_ = nullptr;
    QLabel *file_, *selection_, *status_, *time_, *raw_, *quote_;
    QComboBox* docs_;
    QPushButton *global_, *local_, *play_, *asr_, *asrAll_, *compactGlobal_, *compactClip_;
    QLabel *compactStatus_, *compactTime_;
    QListWidget* list_;
    QHash<QString, QListWidgetItem*> displayedNotes_;
    QHash<QString, Note> notes_;
    QHash<QString, QString> unsaved_;
    QPushButton* retryDrafts_;
    QLineEdit* search_;
    QPushButton *searchToggle_, *missingOnly_, *trashToggle_, *restoreSelected_;
    QLabel *listTitle_, *saveHint_;
    QString listDocument_, listIdentity_;
    bool listTrash_ = false;
    int visibleCount_ = 0;
    QTextEdit* correction_;
    QPushButton *editRaw_, *editRevision_;
    QPointer<RevisionDialog> revision_;
    QAction* copyTranscript_;
    QPushButton *locateButton_, *exportButton_, *resumeDocument_;
    QLabel* emptyList_;
    QPushButton* bindEmpty_;
    QWidget* details_;
    QSystemTrayIcon* tray_;
    QMenu *menu_, *noteMenu_;
    QSettings settings_;
    QPointer<SettingsDialog> settingsPanel_;
    int shortcutId_ = 1;
    bool shortcutRegistered_ = false;
    bool globalShortcut_ = false;
    unsigned shortcutMods_{}, shortcutKey_{};
    void buildUi();
    void buildShortcuts();
    void syncGlobalShortcut();
    void filterNotes();
    void showSearch(bool show);
    void updateRow(QListWidgetItem*, const Note&);
    void changeTrashView();
    bool retryDrafts();
    void updateSaveState();
    void openRevision(bool fromOriginal);
    void hideToTray();
    void restoreSidebar();
    void showHelp(const QString& topic = {}, QWidget* owner = nullptr);
    void applyTheme();
    void syncToolbar();
    void updateControls();
    void refresh(const QString& prefer = {});
    void loadDocumentGroups();
    bool checkSource();
    void status(QString, bool playback = false);
    void display();
    void bind(HWND);
    bool showSumatra(HWND reader, bool maximize = false);
    std::function<std::optional<voice::Selection>()> selectionReader(HWND, bool identifyDocument,
                                                                     bool forClip);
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
    void savePendingEnd(qint64 end);
    bool abandonPending();
    void closeSource();
    void tick();
    void chooseWindow();
    void chooseFile();
    void exportNotes();
    struct TranscriptionBatch {
        QStringList notes, failures, keywords;
        QString provider, model, documentName;
        int started = 0, saved = 0, skipped = 0;
        bool cancelled = false;
    };
    std::optional<TranscriptionBatch> batch_;
    void transcribe(bool wholeDocument, bool chooseOptions = false);
    void nextTranscription();
    void updateTranscriptionButtons();
    void cancelBackground();
    void play();
    void stopPlayback();
    void changeNotes(bool restore);
    void startInput(const QString& id);
    QString registerShortcut(unsigned mods, unsigned key);
    void settingsStatus(const QString& message);
    void rebind();
    void goTo();
    void setup(const QString& action, const QString& model);
    void editSettings();
    void guard(std::function<void()>);
    std::optional<Note> current() const;
};
