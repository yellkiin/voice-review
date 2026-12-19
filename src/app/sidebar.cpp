#include "sidebar.hpp"
#include "export_dialog.hpp"
#include "revision_dialog.hpp"
#include "local_links.hpp"
#include "playback.hpp"
#include "note_style.hpp"
#include <QLineEdit>
#include <QKeyEvent>
#include "settings.hpp"
#include "guide.hpp"
#include "window_document.hpp"
#include <QShortcut>
#include "pdf/reader.hpp"
#include "host/highlights.hpp"
#include <QAbstractSlider>
#include <QApplication>
#include <QCloseEvent>
#include <QCheckBox>
#include <QCursor>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
#include <QScreen>
#include <QSignalBlocker>
#include <QSet>
#include <QStandardPaths>
#include <QStyleHints>
#include <QStyleFactory>
#include <QStyle>
#include <QTextEdit>
#include <QThreadPool>
#include <QToolButton>
#include <QVBoxLayout>
#include <QUrl>
#include <QPointer>
#include <QMouseEvent>
#include <QWindow>
#include <objbase.h>
#include <stdexcept>
#include <algorithm>
#include <utility>

namespace {
constexpr wchar_t sidebarWindowProperty[] = L"VoiceReview.Sidebar.Window";
constexpr UINT restoreMessage = WM_APP + 49;
constexpr int globalShortcutId = 3;
class ReviewPage final : public QWidget {
  public:
    int heightForWidth(int width) const override {
        // Scroll only when the controls and wrapped text can no longer fit.
        return layout() ? layout()->totalMinimumHeightForWidth(width) : 0;
    }
};
constexpr int readyToTranscribe = Qt::UserRole + 1;
constexpr int hasTranscript = Qt::UserRole + 2;
bool matchesFilter(const Note& note, const QListWidgetItem& item, const QString& query, bool pending) {
    if (pending && (note.end <= note.start || !note.raw.isNull()))
        return false;
    return query.isEmpty() || note.quote.contains(query, Qt::CaseInsensitive) ||
           note.raw.contains(query, Qt::CaseInsensitive) ||
           note.correction.contains(query, Qt::CaseInsensitive) ||
           item.text().contains(query, Qt::CaseInsensitive);
}
QString q(const std::wstring& s) {
    return QString::fromStdWString(s);
}
QString normal(QString file) {
    return QDir::cleanPath(QFileInfo(file).absoluteFilePath());
}
bool same(const QString& a, const QString& b) {
    return normal(a).compare(normal(b), Qt::CaseInsensitive) == 0;
}
QString ts(qint64 samples) {
    auto sec = qMax<qint64>(0, samples) / 16000;
    return QString("%1:%2").arg(sec / 60, 2, 10, QChar('0')).arg(sec % 60, 2, 10, QChar('0'));
}
QString caption(HWND w) {
    wchar_t title[512]{};
    GetWindowTextW(w, title, 512);
    return QString::fromWCharArray(title);
}
void labelText(QLabel* l) {
    l->setTextFormat(Qt::PlainText);
    l->setWordWrap(true);
}
QPushButton* button(const QString& s, QLayout* l) {
    auto* b = new QPushButton(s);
    l->addWidget(b);
    return b;
}
} // namespace
Sidebar::Sidebar(QString project) : db_(project), jobs_(this, project) {
    highlights_ = std::make_unique<voice::HostHighlights>();
    setWindowTitle("语音批注");
    setWindowFlags(Qt::Tool | Qt::WindowStaysOnTopHint | Qt::FramelessWindowHint);
    setAttribute(Qt::WA_ShowWithoutActivating);
    auto* screen = QGuiApplication::screenAt(QCursor::pos());
    const auto work = (screen ? screen : QGuiApplication::primaryScreen())->availableGeometry();
    constexpr int inset = 8;
    resize(366, qMin(688, work.height() - 2 * inset));
    move(qMax(work.left(), work.right() + 1 - width() - inset), work.top() + inset);
    buildUi();
    qApp->installEventFilter(this);
    QFile::remove(db_.root() + "/tmp/playback.wav");
    auto* retryRecovery = menu_->addAction("重试恢复中断录音");
    auto recover = [this, retryRecovery] {
        int failed = 0, recovered = 0;
        for (const auto& r : db_.interruptedRecordings()) {
            if (r == recording_)
                continue;
            try {
                db_.recover(r, voice::readableSamples(db_.audioDir(r).toStdWString()));
                ++recovered;
            } catch (const std::exception&) {
                ++failed;
            }
        }
        for (const auto& r : db_.emptyRecordings()) {
            if (r == recording_)
                continue;
            try {
                db_.discardEmptyRecording(r);
            } catch (const std::exception&) {
                ++failed;
            }
        }
        retryRecovery->setVisible(failed > 0);
        if (failed)
            status(QString("%1 条录音待恢复，可从「更多」重试").arg(failed));
        else if (recovered)
            status(QString("已检查 %1 条中断录音").arg(recovered));
    };
    guard(recover);
    connect(retryRecovery, &QAction::triggered, this, [this, recover] {
        guard([&] {
            status("已检查中断录音");
            recover();
            refresh();
        });
    });
    menu_->addSeparator();
    menu_->addAction("退出语音批注", this, &QWidget::close);
    auto handle = reinterpret_cast<HWND>(winId());
    connect(qApp, &QGuiApplication::focusWindowChanged, this, [this] { syncGlobalShortcut(); });
    SetPropW(handle, sidebarWindowProperty, reinterpret_cast<HANDLE>(1));
    exitTimer_.setInterval(100);
    connect(&exitTimer_, &QTimer::timeout, this, [this] {
        if (!working_ && !pendingClip_) {
            exitTimer_.stop();
            exitingAfterJob_ = false;
            close();
        }
    });
    follower_ = std::make_unique<Follower>(
        handle, [this](HWND w) { foreground(w); }, [this] { selectionTimer_.start(); });
    follower_->setCompactCallback([this](bool compact) {
        body_->setVisible(!compact);
        rail_->setVisible(compact);
        if (compact)
            selectionPopup_->hide();
    });
    selectionTimer_.setSingleShot(true);
    selectionTimer_.setInterval(90);
    connect(&selectionTimer_, &QTimer::timeout, this, [this] { requestSelection(); });
    sumatraSync_.setSingleShot(true);
    connect(&sumatraSync_, &QTimer::timeout, this, [this] { syncHighlights(); });
    connect(&clock_, &QTimer::timeout, this, [this] { guard([this] { tick(); }); });
    clock_.setInterval(250);
    connect(&openTimer_, &QTimer::timeout, this, [this] { foreground(GetForegroundWindow()); });
    openTimer_.setInterval(250);
    shortcutMods_ = settings_.value("hotMods", MOD_ALT | MOD_CONTROL).toUInt();
    shortcutKey_ = settings_.value("hotKey", int('J')).toUInt();
    shortcutRegistered_ =
        RegisterHotKey(handle, shortcutId_, shortcutMods_ | MOD_NOREPEAT, shortcutKey_);
    if (!shortcutRegistered_)
        status("快捷键已被占用，可在「设置 → 录音与快捷键」中更改");
    gestureTimer_.setInterval(85);
    connect(&gestureTimer_, &QTimer::timeout, this, [this] {
        // A background reader may close without any change to the foreground window.
        if (host_ && !IsWindow(host_))
            closeSource();
        if (!host_ || GetAncestor(GetForegroundWindow(), GA_ROOT) != host_) {
            selecting_ = false;
            return;
        }
        bool down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        if (down && !selecting_) {
            POINT point{};
            GetCursorPos(&point);
            if (GetAncestor(WindowFromPoint(point), GA_ROOT) != host_)
                return;
            frozen_.reset();
            ++selectionGeneration_;
            selectionPopup_->hide();
        }
        if (!down && selecting_)
            selectionTimer_.start();
        selecting_ = down;
    });
    loadDocumentGroups();
    if (docs_->count()) {
        docs_->setCurrentIndex(0);
        document_ = docs_->currentData().toString();
        documentId_ = docs_->currentData(Qt::UserRole + 1).toString();
        refresh();
    } else
        display();
    updateControls();
}
Sidebar::~Sidebar() {
    qApp->removeEventFilter(this);
    disconnect(qApp, nullptr, this, nullptr);
    if (globalShortcut_)
        UnregisterHotKey(reinterpret_cast<HWND>(winId()), globalShortcutId);
    RemovePropW(reinterpret_cast<HWND>(winId()), sidebarWindowProperty);
    if (pdf_) {
        pdf_->onWindowChanged = {};
        pdf_->onSelectionChanged = {};
        disconnect(pdf_, nullptr, this, nullptr);
        delete pdf_.data();
    }
    if (shortcutRegistered_)
        UnregisterHotKey(reinterpret_cast<HWND>(winId()), shortcutId_);
    playback_->stop();
}
void Sidebar::guard(std::function<void()> f) {
    try {
        f();
    } catch (const std::exception& e) {
        status(QString::fromUtf8(e.what()));
        updateControls();
    }
}
void Sidebar::status(QString s, bool playback) {
    showingPlaybackStatus_ = playback;
    status_->setVisible(!s.isEmpty());
    status_->setText(s);
    status_->setToolTip(s);
    compactStatus_->setText(compactStatus_->fontMetrics().elidedText(s, Qt::ElideRight, 202));
    compactStatus_->setToolTip(s);
}
bool Sidebar::restoreInstance(qint64 processId) {
    struct Search {
        DWORD pid;
        HWND window;
    } search{DWORD(processId), nullptr};
    EnumWindows(
        [](HWND w, LPARAM context) -> BOOL {
            auto* match = reinterpret_cast<Search*>(context);
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            if (pid != match->pid || !GetPropW(w, sidebarWindowProperty))
                return TRUE;
            match->window = w;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&search));
    if (!search.window)
        return false;
    AllowSetForegroundWindow(search.pid);
    return PostMessageW(search.window, restoreMessage, 0, 0);
}
void Sidebar::setVisible(bool visible) {
    if (!visible || !hiddenToTray_)
        QWidget::setVisible(visible);
}
void Sidebar::hideToTray() {
    drag_ = {};
    hiddenToTray_ = true;
    syncGlobalShortcut();
    follower_->suspend(true);
    selectionPopup_->hide();
    if (guide_)
        guide_->hide();
    selectionTimer_.stop();
    gestureTimer_.stop();
    selecting_ = false;
    if (shortcutRegistered_) {
        UnregisterHotKey(reinterpret_cast<HWND>(winId()), shortcutId_);
        shortcutRegistered_ = false;
    }
    hide();
    syncHighlights();
}
void Sidebar::restoreSidebar() {
    hiddenToTray_ = false;
    follower_->suspend(false);
    if (host_ && !IsWindow(host_))
        closeSource();
    if (host_) {
        gestureTimer_.start();
        selectionTimer_.start();
    }
    show();
    follower_->align(true);
    raise();
    activateWindow();
    syncGlobalShortcut();
    syncHighlights();
    if (!shortcutRegistered_) {
        auto issue = registerShortcut(shortcutMods_, shortcutKey_);
        if (!issue.isEmpty())
            status(issue);
    }
}
bool Sidebar::eventFilter(QObject* sender, QEvent* event) {
    const auto type = event->type();
    if (type == QEvent::MouseButtonDblClick &&
        static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton) {
        auto* target = qobject_cast<QWidget*>(sender);
        if (target && target->window() == this) {
            if (target == raw_ || target->objectName() == "rawTitle" ||
                target->objectName() == "rawCard") {
                openRevision(true);
                return true;
            }
            if (target == correction_->viewport() || target == correction_ ||
                target->objectName() == "correctionTitle" || target->objectName() == "correctionCard") {
                openRevision(false);
                return true;
            }
        }
    }
    if (type == QEvent::ContextMenu && sender == list_->viewport()) {
        auto* context = static_cast<QContextMenuEvent*>(event);
        const bool keyboard = context->reason() == QContextMenuEvent::Keyboard;
        auto* item = keyboard ? list_->currentItem() : list_->itemAt(context->pos());
        if (!item || item->isHidden())
            return true;
        if (!item->isSelected())
            list_->setCurrentItem(item, QItemSelectionModel::ClearAndSelect);
        list_->setFocus();
        const auto point = keyboard ? list_->visualItemRect(item).center() : context->pos();
        noteMenu_->popup(list_->viewport()->mapToGlobal(point));
        return true;
    }
    if (type != QEvent::MouseButtonPress && type != QEvent::MouseMove &&
        type != QEvent::MouseButtonRelease)
        return false;
    auto* area = qobject_cast<QWidget*>(sender);
    if (!area || area->window() != this)
        return false;
    auto* mouse = static_cast<QMouseEvent*>(event);
    const auto pointer = mouse->globalPosition().toPoint();
    if (type == QEvent::MouseButtonPress && mouse->button() == Qt::LeftButton) {
        // Text selection and seeking keep their usual gestures. Alt overrides them.
        const bool exclusive = mouse->modifiers().testFlag(Qt::AltModifier);
        drag_ = {};
        if (!exclusive &&
            (area == raw_ || area == search_ || search_->isAncestorOf(area) || area == correction_ ||
             correction_->isAncestorOf(area) || qobject_cast<QAbstractSlider*>(area)))
            return false;
        drag_ = {area, pointer, pos(), false, exclusive};
        // Delay controls that normally open a menu on press until the click is confirmed.
        return exclusive || area == docs_ || qobject_cast<QToolButton*>(area);
    }
    if (!drag_.source)
        return false;
    if (type == QEvent::MouseMove && (mouse->buttons() & Qt::LeftButton)) {
        const QPoint delta = pointer - drag_.press;
        if (!drag_.moving && delta.manhattanLength() < QApplication::startDragDistance())
            return drag_.exclusive;
        if (!drag_.moving) {
            if (auto* button = qobject_cast<QAbstractButton*>(drag_.source.data()))
                button->setDown(false);
            drag_.moving = true;
        }
        auto next = drag_.origin + delta;
        if (auto* screen = QGuiApplication::screenAt(pointer)) {
            const auto work = screen->availableGeometry();
            next.setX(qBound(work.left(), next.x(), qMax(work.left(), work.right() + 1 - width())));
            next.setY(qBound(work.top(), next.y(), qMax(work.top(), work.bottom() + 1 - height())));
        }
        move(next);
        follower_->rememberPosition();
        return true;
    }
    if (type == QEvent::MouseButtonRelease && mouse->button() == Qt::LeftButton) {
        const auto drag = drag_;
        drag_ = {};
        if (drag.moving || drag.exclusive)
            return true;
        if (drag.source == docs_ && docs_->isEnabled()) {
            docs_->showPopup();
            return true;
        }
        if (auto* tool = qobject_cast<QToolButton*>(drag.source.data())) {
            tool->showMenu();
            return true;
        }
    }
    return false;
}
void Sidebar::buildUi() {
    QApplication::setStyle(QStyleFactory::create("Fusion"));
    auto* outer = new QVBoxLayout(this);
    outer->setSizeConstraint(QLayout::SetNoConstraint);
    outer->setContentsMargins(0, 0, 0, 0);
    body_ = new QWidget;
    outer->addWidget(body_);
    auto* bounds = new QVBoxLayout(body_);
    bounds->setContentsMargins(13, 10, 13, 10);
    bounds->setSpacing(8);
    auto* top = new QHBoxLayout;
    top->setSpacing(3);
    auto* mark = new QLabel;
    mark->setPixmap(reviewMark(26));
    mark->setFixedSize(26, 26);
    top->addWidget(mark);
    top->addSpacing(4);
    auto* heading = new QLabel("语音批注");
    heading->setObjectName("heading");
    top->addWidget(heading);
    top->addStretch();
    auto* settingsButton = button("设置", top);
    settingsButton->setObjectName("openSettings");
    connect(settingsButton, &QPushButton::clicked, this, [this] { guard([this] { editSettings(); }); });
    auto* help = button("帮助", top);
    help->setObjectName("openGuide");
    help->setToolTip("使用教程（F1）");
    connect(help, &QPushButton::clicked, this, [this] { showHelp(); });
    new QShortcut(QKeySequence(Qt::Key_F1), this, [this] { showHelp(); });
    auto* fold = button("收起", top);
    fold->setObjectName("foldToolbar");
    fold->setToolTip("收起为悬浮录音栏");
    connect(fold, &QPushButton::clicked, this, [this] { follower_->fold(); });
    auto closeButton = [this](QLayout* layout, const char* name) {
        auto* hide = button(QStringLiteral("×"), layout);
        hide->setObjectName(name);
        hide->setProperty("windowClose", true);
        hide->setFixedSize(28, 28);
        hide->setToolTip("关闭到托盘");
        hide->setAccessibleName("关闭到托盘");
        connect(hide, &QPushButton::clicked, this, &Sidebar::hideToTray);
    };
    closeButton(top, "hideToTray");
    new QShortcut(QKeySequence(Qt::ALT | Qt::Key_F4), this, [this] { hideToTray(); });
    menu_ = new QMenu(this);
    menu_->setObjectName("moreMenu");
    auto* more = new QToolButton;
    more->setText("更多");
    more->setMenu(menu_);
    more->setPopupMode(QToolButton::InstantPopup);
    bounds->addLayout(top);
    auto* scroll = new QScrollArea;
    scroll->setObjectName("sidebarScroll");
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* page = new ReviewPage;
    scroll->setWidget(page);
    bounds->addWidget(scroll, 1);
    bounds = new QVBoxLayout(page);
    bounds->setContentsMargins(1, 3, 2, 2);
    bounds->setSpacing(6);
    bounds->setSizeConstraint(QLayout::SetMinimumSize);
    auto run = [this](auto f) { return [this, f] { guard([this, f] { (this->*f)(); }); }; };
    menu_->addAction("绑定已打开的窗口…", this, run(&Sidebar::chooseWindow));
    menu_->addAction("用兼容阅读器打开 PDF…", this, [this] {
        auto file = QFileDialog::getOpenFileName(this, "用兼容阅读器打开 PDF", {}, "PDF (*.pdf)");
        if (!file.isEmpty())
            guard([this, file] { openFile(file, true); });
    });
    menu_->addAction("打开批注库文件夹", this,
                     [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(db_.root())); });
    file_ = new QLabel("审阅文档");
    file_->setObjectName("sectionTitle");
    labelText(file_);
    auto* sourceHeader = new QHBoxLayout;
    sourceHeader->addWidget(file_, 1);
    resumeDocument_ = button("重新打开原文", sourceHeader);
    resumeDocument_->setObjectName("resumeDocument");
    connect(resumeDocument_, &QPushButton::clicked, this, [this] {
        if (host_ && sumatra_)
            showSumatra(host_);
        else
            guard([this] { openFile(document_); });
    });
    bounds->addLayout(sourceHeader);
    docs_ = new QComboBox;
    docs_->setAccessibleName("已审阅文档");
    docs_->setPlaceholderText("最近审阅的文档");
    docs_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    auto* files = new QHBoxLayout;
    files->addWidget(docs_, 1);
    auto* open = button("打开文件", files);
    open->setObjectName("openDocument");
    open->setToolTip("打开文件  Ctrl+O");
    connect(open, &QPushButton::clicked, this, run(&Sidebar::chooseFile));
    files->addWidget(more);
    bounds->addLayout(files);
    connect(docs_, &QComboBox::activated, this, [this](int i) {
        const auto path = docs_->itemData(i).toString();
        const auto id = docs_->itemData(i, Qt::UserRole + 1).toString();
        if (!recording_.isEmpty()) {
            status("请先结束当前录音，再切换文档");
            loadDocumentGroups();
            return;
        }
        if (QFileInfo(path).suffix().compare("pdf", Qt::CaseInsensitive) == 0 && !id.isEmpty() &&
            Store::fileIdentity(path) == id) {
            guard([this, path] { openFile(path); });
            loadDocumentGroups();
            return;
        }
        if (host_ && path == document_ && id == documentId_ && IsWindow(host_))
            return;
        ++selectionGeneration_;
        opening_.clear();
        openTimer_.stop();
        document_ = path;
        documentId_ = id;
        sourceBound_ = false;
        host_ = nullptr;
        gestureTimer_.stop();
        selectionTimer_.stop();
        frozen_.reset();
        selectionPopup_->hide();
        follower_->attach(nullptr);
        refresh();
    });
    auto groupHeading = [](const QString& text) {
        auto* title = new QLabel(text);
        title->setObjectName("sectionTitle");
        return title;
    };
    auto* recordHeader = new QHBoxLayout;
    recordHeader->addWidget(groupHeading("录音"));
    recordHeader->addStretch();
    time_ = new QLabel("00:00");
    time_->setObjectName("time");
    recordHeader->addWidget(time_);
    bounds->addLayout(recordHeader);
    auto* row = new QHBoxLayout;
    global_ = button("开始全局录音", row);
    global_->setFocusPolicy(Qt::TabFocus);
    connect(global_, &QPushButton::clicked, this, run(&Sidebar::startGlobal));
    selection_ = new QLabel("在原软件中选取文字或单元格");
    labelText(selection_);
    selection_->setObjectName("muted");
    selection_->setMaximumHeight(44);
    local_ = button("开始选区批注", row);
    bounds->addLayout(row);
    bounds->addWidget(selection_);
    local_->setFocusPolicy(Qt::TabFocus);
    local_->setObjectName("primary");
    connect(local_, &QPushButton::clicked, this, run(&Sidebar::toggleClip));
    auto* listHeading = new QHBoxLayout;
    listHeading->setSpacing(3);
    listTitle_ = groupHeading("批注列表");
    listHeading->addWidget(listTitle_);
    listHeading->addStretch();
    trashToggle_ = button("回收站", listHeading);
    trashToggle_->setObjectName("trashToggle");
    connect(trashToggle_, &QPushButton::clicked, this, &Sidebar::changeTrashView);
    restoreSelected_ = button("还原", listHeading);
    restoreSelected_->setObjectName("restoreSelected");
    restoreSelected_->hide();
    connect(restoreSelected_, &QPushButton::clicked, this,
            [this] { guard([this] { changeNotes(true); }); });
    searchToggle_ = button("查找", listHeading);
    searchToggle_->setObjectName("findNote");
    searchToggle_->setCheckable(true);
    searchToggle_->setToolTip("查找原文、位置、转写或修订  Ctrl+F");
    connect(searchToggle_, &QPushButton::clicked, this, &Sidebar::showSearch);
    missingOnly_ = button("待转写", listHeading);
    missingOnly_->setObjectName("missingOnly");
    missingOnly_->setCheckable(true);
    missingOnly_->setToolTip("只显示已录完且没有原稿的批注");
    connect(missingOnly_, &QPushButton::toggled, this, &Sidebar::filterNotes);
    asrAll_ = button("全部转写", listHeading);
    asrAll_->setObjectName("transcribeAll");
    bounds->addLayout(listHeading);
    search_ = new QLineEdit;
    search_->setObjectName("noteSearch");
    search_->setAccessibleName("查找批注");
    search_->setPlaceholderText("查找原文、位置、转写或修订");
    search_->setClearButtonEnabled(true);
    search_->hide();
    bounds->addWidget(search_);
    connect(search_, &QLineEdit::textChanged, this, &Sidebar::filterNotes);
    connect(search_, &QLineEdit::returnPressed, this, [this] { list_->setFocus(); });
    list_ = new QListWidget;
    list_->setItemDelegate(new NoteStyle(list_));
    list_->setMouseTracking(true);
    list_->setUniformItemSizes(true);
    list_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list_->setAccessibleName("批注列表");
    list_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    list_->setToolTip("右键查看操作 · Delete 移入回收站 · Ctrl 多选 · Shift 连选");
    list_->setMinimumHeight(95);
    auto* emptyLayout = new QVBoxLayout(list_->viewport());
    emptyLayout->setContentsMargins(8, 0, 8, 0);
    emptyLayout->addStretch();
    emptyList_ = new QLabel;
    emptyList_->setObjectName("emptyList");
    emptyList_->setAlignment(Qt::AlignCenter);
    emptyList_->setWordWrap(true);
    emptyList_->setAttribute(Qt::WA_TransparentForMouseEvents);
    emptyLayout->addWidget(emptyList_);
    bindEmpty_ = new QPushButton("绑定已打开的窗口…");
    bindEmpty_->setObjectName("bindEmpty");
    connect(bindEmpty_, &QPushButton::clicked, this, run(&Sidebar::chooseWindow));
    emptyLayout->addWidget(bindEmpty_, 0, Qt::AlignHCenter);
    emptyLayout->addStretch();
    bounds->addWidget(list_, 3);
    connect(list_, &QListWidget::currentRowChanged, this, [this] {
        if (!editingView_)
            display();
    });
    connect(list_, &QListWidget::itemSelectionChanged, this, [this] {
        if (!editingView_)
            display();
    });
    auto* content = bounds;
    details_ = new ReviewPage;
    details_->setMaximumHeight(244);
    content->addWidget(details_, 4);
    bounds = new QVBoxLayout(details_);
    bounds->setContentsMargins(0, 0, 0, 0);
    bounds->setSpacing(5);
    quote_ = new QLabel;
    labelText(quote_);
    quote_->setObjectName("quote");
    quote_->setMaximumHeight(52);
    bounds->addWidget(quote_);
    auto* actions = new QHBoxLayout;
    play_ = button("回听", actions);
    asr_ = button("转文字", actions);
    asr_->setObjectName("transcribeSelected");
    locateButton_ = button("定位原文", actions);
    locateButton_->setObjectName("locateOriginal");
    locateButton_->setToolTip("在原文中显示这条批注  Enter");
    play_->setToolTip("在列表按空格回听、暂停或继续");
    asr_->setToolTip("转写选中录音  Ctrl+T");
    bounds->addLayout(actions);
    playback_ = new Playback;
    bounds->addWidget(playback_);
    playback_->onStarted = [this] {
        details_->setMaximumHeight(290);
        play_->setText("停止回听");
        if (showingPlaybackStatus_)
            status("正在回听 · 拖动进度条定位", true);
    };
    playback_->onFinished = [this](const QString& error) {
        details_->setMaximumHeight(244);
        play_->setText("回听");
        if (showingPlaybackStatus_ || !error.isEmpty())
            status(error.isEmpty() ? "回听结束" : error);
    };
    connect(play_, &QPushButton::clicked, this, run(&Sidebar::play));
    connect(asr_, &QPushButton::clicked, this, [this] { guard([this] { transcribe(false); }); });
    connect(asrAll_, &QPushButton::clicked, this, [this] {
        guard([this] {
            if (batch_)
                cancelBackground();
            else
                transcribe(true);
        });
    });
    auto* options =
        menu_->addAction("全文档转写选项…", this, [this] { guard([this] { transcribe(true, true); }); });
    connect(locateButton_, &QPushButton::clicked, this, run(&Sidebar::goTo));
    auto preview = [&](bool original, QWidget* body) {
        auto* card = new QFrame;
        card->setObjectName(original ? "rawCard" : "correctionCard");
        auto* column = new QVBoxLayout(card);
        column->setContentsMargins(9, 4, 8, 5);
        column->setSpacing(2);
        auto* header = new QHBoxLayout;
        auto* title = new QLabel(original ? "原始转写" : "人工修订");
        title->setObjectName(original ? "rawTitle" : "correctionTitle");
        header->addWidget(title);
        header->addStretch();
        if (!original) {
            saveHint_ = new QLabel;
            saveHint_->setObjectName("quietLabel");
            header->addWidget(saveHint_);
        }
        auto* expand = button(original ? "从原稿修订" : "展开编辑", header);
        expand->setObjectName(original ? "editRaw" : "editRevision");
        expand->setCursor(Qt::PointingHandCursor);
        connect(expand, &QPushButton::clicked, this, [this, original] { openRevision(original); });
        column->addLayout(header);
        column->addWidget(body, 1);
        bounds->addWidget(card, 1);
        return expand;
    };
    raw_ = new QLabel;
    raw_->setObjectName("rawPreview");
    labelText(raw_);
    raw_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    raw_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    raw_->setMinimumHeight(32);
    raw_->setCursor(Qt::PointingHandCursor);
    raw_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    editRaw_ = preview(true, raw_);
    correction_ = new QTextEdit;
    correction_->setObjectName("correctionPreview");
    correction_->setAcceptRichText(false);
    correction_->setAccessibleName("人工修订");
    correction_->setPlaceholderText("双击展开，写下修订意见…");
    correction_->setMinimumHeight(32);
    correction_->document()->setDocumentMargin(0);
    correction_->setFocusPolicy(Qt::TabFocus);
    editRevision_ = preview(false, correction_);
    connect(correction_, &QTextEdit::textChanged, this, [this] {
        if (editingView_ || selected_.isEmpty() || trash_)
            return;
        auto text = correction_->toPlainText();
        if (text.isNull())
            text = QStringLiteral("");
        auto& note = notes_[selected_];
        note.correction = text;
        correction_->setToolTip(Qt::convertFromPlainText(text.left(800)));
        updateRow(displayedNotes_.value(selected_), note);
        try {
            db_.correct(selected_, text);
            unsaved_.remove(selected_);
        } catch (const std::exception& error) {
            unsaved_.insert(selected_, text);
            retryDrafts_->setToolTip(QString::fromUtf8(error.what()));
        }
        updateSaveState();
    });
    bounds = content;
    retryDrafts_ = button("重试保存", bounds);
    retryDrafts_->setObjectName("retryDrafts");
    retryDrafts_->hide();
    connect(retryDrafts_, &QPushButton::clicked, this, &Sidebar::retryDrafts);
    auto* bottom = new QHBoxLayout;
    exportButton_ = button("导出报告…", bottom);
    exportButton_->setObjectName("exportNotes");
    exportButton_->setToolTip("导出语音、原稿和修订  Ctrl+Shift+E");
    bounds->addLayout(bottom);
    connect(exportButton_, &QPushButton::clicked, this, run(&Sidebar::exportNotes));
    status_ = new QLabel;
    status_->hide();
    labelText(status_);
    status_->setObjectName("status");
    status_->setMaximumHeight(48);
    bounds->addWidget(status_);
    auto* cancel = menu_->addAction("取消后台任务", this, [this] { cancelBackground(); });
    auto* read = menu_->addAction("读取当前选区", this, [this] { requestSelection(); });
    auto* align = menu_->addAction("恢复自动贴边", this, [this] { follower_->resetPosition(); });
    connect(menu_, &QMenu::aboutToShow, this, [this, options, cancel, read, align] {
        options->setVisible(!trash_ && !working_ && list_->count() > 0);
        cancel->setVisible(working_ || playback_->preparing());
        read->setVisible(host_ && !trash_);
        align->setVisible(host_ != nullptr);
    });
    noteMenu_ = new QMenu(this);
    noteMenu_->setObjectName("noteMenu");
    auto* playNote = noteMenu_->addAction("回听", play_, &QPushButton::click);
    auto* locate = noteMenu_->addAction("定位原文", locateButton_, &QPushButton::click);
    auto* transcribeNotes = noteMenu_->addAction("转文字", asr_, &QPushButton::click);
    copyTranscript_ = noteMenu_->addAction("原稿复制到修订稿", this, [this] {
        auto n = current();
        if (!n || n->raw.isEmpty() || trash_)
            return;
        auto cursor = correction_->textCursor();
        cursor.select(QTextCursor::Document);
        cursor.insertText(n->raw);
        correction_->setTextCursor(cursor);
        correction_->setFocus();
    });
    auto* history = noteMenu_->addAction("查看历次转写", this, [this] {
        if (auto n = current()) {
            auto history = db_.transcriptHistory(n->id);
            QMessageBox::information(this, "机器原稿记录",
                                     history.isEmpty() ? "尚未转写" : history.join("\n\n"));
        }
    });
    auto* rebind = noteMenu_->addAction("重新绑定当前选区", this, run(&Sidebar::rebind));
    auto* candidate = noteMenu_->addAction("在编辑器中查看候选位置…", this, [this] {
        auto n = current();
        if (!n || n->token.isEmpty() || !host_ || !checkSource()) {
            status("此记录仅保留创建时的位置");
            return;
        }
        if (QMessageBox::question(this, "查看候选位置",
                                  "在编辑器中打开候选选区，然后核对摘录？\n" + n->quote.left(160)) !=
            QMessageBox::Yes)
            return;
        if (!checkSource())
            return;
        voice::Selection original{n->document.toStdWString(),
                                  {},
                                  n->location.toStdWString(),
                                  n->quote.toStdWString(),
                                  n->token.toStdWString()};
        status(voice::revealCandidate(host_, original) ? "已显示候选位置，请核对原文"
                                                       : "候选位置已失效");
    });
    noteMenu_->addSeparator();
    auto* remove =
        noteMenu_->addAction("删除这条批注", this, [this] { guard([this] { changeNotes(false); }); });
    remove->setObjectName("deleteNotes");
    auto* restore = noteMenu_->addAction("还原", restoreSelected_, &QPushButton::click);
    restore->setObjectName("restoreNotes");
    connect(noteMenu_, &QMenu::aboutToShow, this, [=, this] {
        const auto n = current();
        const auto items = list_->selectedItems();
        const bool one = n && items.size() == 1;
        const bool clip = one && n->kind == "clip" && n->end >= 0;
        playNote->setVisible(one && play_->isEnabled());
        playNote->setText(play_->text());
        locate->setVisible(clip);
        transcribeNotes->setVisible(asr_->isEnabled());
        transcribeNotes->setText(asr_->text());
        history->setVisible(one && !n->raw.isNull());
        rebind->setVisible(!trash_ && clip && host_ && n->id != stoppedClip_);
        candidate->setVisible(!trash_ && clip && host_ && n->token.startsWith("vsc."));
        remove->setVisible(!trash_);
        remove->setText(one ? "删除这条批注\tDelete"
                            : QString("删除所选 %1 条批注\tDelete").arg(items.size()));
        remove->setEnabled(!items.isEmpty() &&
                           std::all_of(items.begin(), items.end(), [this](auto* row) {
                               const auto id = row->data(Qt::UserRole).toString();
                               return id != stoppedClip_ && notes_.value(id).end >= 0;
                           }));
        restore->setVisible(trash_);
        restore->setText(one ? "还原这条批注" : QString("还原所选 %1 条批注").arg(items.size()));
    });
    rail_ = new QWidget;
    rail_->setObjectName("readingToolbar");
    auto* railLayout = new QVBoxLayout(rail_);
    railLayout->setContentsMargins(8, 5, 8, 5);
    railLayout->setSpacing(2);
    auto* buttons = new QHBoxLayout;
    buttons->setSpacing(5);
    railLayout->addLayout(buttons);
    compactGlobal_ = button("全局录音", buttons);
    compactClip_ = button("选区批注", buttons);
    auto* expand = button("展开", buttons);
    closeButton(buttons, "compactHideToTray");
    compactGlobal_->setObjectName("compactGlobal");
    compactClip_->setObjectName("compactClip");
    expand->setObjectName("expandToolbar");
    expand->setToolTip("展开完整批注栏");
    for (auto* b : {compactGlobal_, compactClip_, expand})
        b->setFocusPolicy(Qt::NoFocus);
    connect(compactGlobal_, &QPushButton::clicked, this, run(&Sidebar::startGlobal));
    connect(compactClip_, &QPushButton::clicked, this, run(&Sidebar::toggleClip));
    connect(expand, &QPushButton::clicked, this, [this] { follower_->align(true); });
    auto* recordState = new QHBoxLayout;
    compactStatus_ = new QLabel("在原文中选取内容");
    compactStatus_->setTextFormat(Qt::PlainText);
    compactStatus_->setObjectName("muted");
    compactStatus_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    compactTime_ = new QLabel("00:00");
    compactTime_->setObjectName("time");
    recordState->addWidget(compactStatus_, 1);
    recordState->addWidget(compactTime_);
    railLayout->addLayout(recordState);
    outer->addWidget(rail_);
    rail_->hide();
    selectionPopup_ = new QPushButton("语音批注", this);
    selectionPopup_->setWindowFlags(Qt::ToolTip | Qt::WindowDoesNotAcceptFocus);
    selectionPopup_->setAttribute(Qt::WA_ShowWithoutActivating);
    selectionPopup_->setFocusPolicy(Qt::NoFocus);
    selectionPopup_->setAccessibleName("给所选内容添加语音批注");
    selectionPopup_->adjustSize();
    selectionPopup_->hide();
    connect(selectionPopup_, &QPushButton::clicked, this, [this] {
        selectionPopup_->hide();
        guard([this] { toggleClip(); });
    });
    tray_ = new QSystemTrayIcon(qApp->windowIcon(), this);
    tray_->setToolTip("语音批注");
    auto* tm = new QMenu(this);
    tm->addAction("显示批注栏", this, &Sidebar::restoreSidebar)->setObjectName("restoreSidebar");
    tm->addAction("结束录音", this, run(&Sidebar::finishRecording));
    tm->addAction("退出", this, [this] { close(); });
    tray_->setContextMenu(tm);
    tray_->show();
    connect(tray_, &QSystemTrayIcon::activated, this, [this](auto r) {
        if (r == QSystemTrayIcon::Trigger)
            restoreSidebar();
    });
    buildShortcuts();
    applyTheme();
    connect(qApp->styleHints(), &QStyleHints::colorSchemeChanged, this, [this] { applyTheme(); });
}
void Sidebar::buildShortcuts() {
    auto shortcut = [](QWidget* target, QKeySequence keys, std::function<void()> run,
                       Qt::ShortcutContext context = Qt::WindowShortcut) {
        auto* binding = new QShortcut(keys, target, std::move(run));
        binding->setContext(context);
        binding->setAutoRepeat(false);
    };
    shortcut(this, QKeySequence::Open, [this] { guard([this] { chooseFile(); }); });
    shortcut(this, QKeySequence::Find, [this] { showSearch(true); });
    shortcut(this, QKeySequence("Ctrl+Shift+E"), [this] { exportButton_->click(); });
    shortcut(this, QKeySequence("Ctrl+T"), [this] { asr_->click(); });
    shortcut(this, QKeySequence("Ctrl+,"), [this] { guard([this] { editSettings(); }); });
    shortcut(this, QKeySequence(Qt::Key_F2), [this] {
        if (correction_->isEnabled())
            correction_->setFocus();
    });
    shortcut(search_, QKeySequence(Qt::Key_Escape), [this] { showSearch(false); }, Qt::WidgetShortcut);
    shortcut(
        correction_, QKeySequence(Qt::Key_Escape), [this] { list_->setFocus(); }, Qt::WidgetShortcut);
    shortcut(
        list_, QKeySequence(Qt::Key_Delete), [this] { guard([this] { changeNotes(false); }); },
        Qt::WidgetShortcut);
    shortcut(
        list_, QKeySequence(Qt::Key_Escape),
        [this] {
            showSearch(false);
            missingOnly_->setChecked(false);
        },
        Qt::WidgetShortcut);
    shortcut(
        list_, QKeySequence(Qt::Key_Space),
        [this] {
            if (playback_->isVisible())
                playback_->togglePause();
            else
                play_->click();
        },
        Qt::WidgetShortcut);
    auto openNote = [this] {
        if (locateButton_->isEnabled())
            locateButton_->click();
        else
            play_->click();
    };
    shortcut(list_, QKeySequence(Qt::Key_Return), openNote, Qt::WidgetShortcut);
    shortcut(list_, QKeySequence(Qt::Key_Enter), openNote, Qt::WidgetShortcut);
    connect(list_, &QListWidget::itemDoubleClicked, this, openNote);
}
void Sidebar::syncGlobalShortcut() {
    const auto window = reinterpret_cast<HWND>(winId());
    const auto foreground = GetAncestor(GetForegroundWindow(), GA_ROOT);
    const bool use = !hiddenToTray_ && host_ && IsWindow(host_) &&
                     (foreground == host_ || foreground == window) &&
                     !(shortcutMods_ == (MOD_CONTROL | MOD_ALT) && shortcutKey_ == 'G');
    if (use == globalShortcut_)
        return;
    if (use)
        globalShortcut_ =
            RegisterHotKey(window, globalShortcutId, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'G');
    else {
        UnregisterHotKey(window, globalShortcutId);
        globalShortcut_ = false;
    }
    global_->setToolTip(globalShortcut_
                            ? "开始或结束全局录音  Ctrl+Alt+G"
                            : (use ? "Ctrl+Alt+G 已被占用，可用此按钮操作" : "开始或结束全局录音"));
}
void Sidebar::showHelp(const QString& topic, QWidget* owner) {
    if (!owner)
        owner = this;
    if (guide_ && guide_->parentWidget() != owner)
        delete guide_.data();
    if (!guide_)
        guide_ = new GuideDialog(owner);
    guide_->openTopic(topic);
    guide_->show();
    guide_->raise();
    guide_->activateWindow();
}

void Sidebar::applyTheme() {
    const bool dark = qApp->styleHints()->colorScheme() == Qt::ColorScheme::Dark;
    const QString bg = dark ? "#162128" : "#F3F6F7";
    const QString surface = dark ? "#1E2C34" : "#FFFFFF";
    const QString ink = dark ? "#EAF2F3" : "#172E36";
    const QString muted = dark ? "#A5BCC3" : "#586F79";
    const QString line = dark ? "#374C55" : "#D6E0E4";
    const QString tint = dark ? "#25443F" : "#DCF1EA";
    const QString accent = dark ? "#8BE3C7" : "#08695B";
    auto pal = qApp->palette();
    pal.setColor(QPalette::Window, QColor(bg));
    pal.setColor(QPalette::Base, QColor(surface));
    for (const auto role : {QPalette::Text, QPalette::WindowText, QPalette::ButtonText})
        pal.setColor(role, QColor(ink));
    pal.setColor(QPalette::Button, QColor(surface));
    pal.setColor(QPalette::Highlight, QColor("#157366"));
    pal.setColor(QPalette::HighlightedText, Qt::white);
    pal.setColor(QPalette::PlaceholderText, QColor(muted));
    qApp->setPalette(pal);
    setStyleSheet(QString(R"(
        QWidget { font-family:'Microsoft YaHei UI';font-size:13px;color:%1 }
        QLabel#heading { font-size:18px;font-weight:700 }
        QLabel#sectionTitle, QLabel#rawTitle, QLabel#correctionTitle { font-weight:600 }
        QLabel#quietLabel { color:%2;font-size:11px }
        QLabel#muted, QLabel#status, QLabel#emptyList { color:%2;font-size:12px }
        QLabel#time { font-family:Consolas;font-size:15px;font-weight:600;color:%6 }
        QLabel#quote { border-left:3px solid %6;padding:2px 7px;color:%2;font-size:12px }
        QPushButton, QToolButton, QComboBox, QLineEdit {
            background:%3;border:1px solid %4;border-radius:7px;padding:5px 9px
        }
        QPushButton:hover, QToolButton:hover, QComboBox:hover { border-color:%6 }
        QPushButton:pressed, QToolButton:pressed { background:%5 }
        QToolButton::menu-indicator { image:none;width:0px }
        QPushButton#openSettings,QPushButton#openGuide,QPushButton#foldToolbar,
        QPushButton#findNote,QPushButton#missingOnly,QPushButton#trashToggle,QPushButton#restoreSelected,
        QPushButton#editRaw,QPushButton#editRevision,QPushButton#transcribeAll,QPushButton#resumeDocument {
            padding:3px 5px;color:%2;background:transparent;border:1px solid transparent;font-size:12px
        }
        QPushButton#editRaw, QPushButton#editRevision, QPushButton#transcribeAll, QPushButton#resumeDocument,
        QPushButton#restoreSelected { color:%6;font-weight:600 }
        QPushButton#openSettings:hover,QPushButton#openGuide:hover,QPushButton#foldToolbar:hover,
        QPushButton#findNote:hover,QPushButton#missingOnly:hover,QPushButton#trashToggle:hover,
        QPushButton#restoreSelected:hover,
        QPushButton#editRaw:hover,QPushButton#editRevision:hover,QPushButton#transcribeAll:hover,QPushButton#resumeDocument:hover,
        QPushButton#findNote:checked,QPushButton#missingOnly:checked { background:%5;color:%6 }
        QPushButton[windowClose=true] {font:20px 'Segoe UI';border:0;background:transparent;padding:0;color:%2}
        QPushButton[windowClose=true]:hover { background:#B33442;color:white }
        QWidget#readingToolbar { background:%3;border:1px solid %4 }
        QPushButton#openDocument, QPushButton#primary, QPushButton#compactClip {
            background:#126C5F;border-color:#126C5F;color:#FFFFFF;font-weight:600
        }
        QPushButton#openDocument:hover, QPushButton#primary:hover, QPushButton#compactClip:hover {
            background:#095548
        }
        QPushButton#exportNotes { background:%5;border-color:%5;color:%6;font-weight:600;padding:7px }
        QPushButton#exportNotes:hover { border-color:%6 }
        QPushButton#retryDrafts { color:#B2353B;background:%3;border:1px solid #B2353B }
        QPushButton#bindEmpty { color:%6;border-color:%4 }
        QPushButton[recording=true], QPushButton#primary[recording=true], QPushButton#compactClip[recording=true] {
            background:#B23443;color:white;border-color:#B23443
        }
        QPushButton:disabled, QPushButton#primary:disabled, QPushButton#compactClip:disabled,
        QPushButton#exportNotes:disabled { color:%2;background:%7;border:1px solid %4 }
        QPushButton#transcribeAll:disabled,QPushButton#editRaw:disabled { color:%2;font-weight:400 }
        QListWidget,QTextEdit,QScrollArea { background:%3;border:1px solid %4;border-radius:8px;padding:4px }
        QFrame#rawCard, QFrame#correctionCard {background:%3;border:1px solid %4;border-radius:8px}
        QFrame#rawCard:hover, QFrame#correctionCard:hover {border-color:%6}
        QTextEdit#correctionPreview {background:%3;border:0;padding:0}
        QLabel#rawPreview {color:%2}
        QScrollArea#sidebarScroll { background:transparent;border:0;padding:0 }
        QMenu#moreMenu, QMenu#noteMenu { background:%3; border:1px solid %4; padding:4px }
        QMenu::item { padding:6px 18px 6px 12px; border-radius:5px }
        QMenu::item:selected { background:%5; color:%6 }
        QMenu::item:disabled { color:%2 }
        QMenu::separator { height:1px; background:%4; margin:4px 8px }
        QPushButton:focus,QToolButton:focus,QLineEdit:focus,QTextEdit:focus,QListWidget:focus { border-color:%6 }
        QSlider#playbackProgress::groove:horizontal { height:4px;background:%4;border-radius:2px }
        QSlider#playbackProgress::sub-page:horizontal { background:%6;border-radius:2px }
        QSlider#playbackProgress::handle:horizontal { background:%6;width:12px;margin:-4px 0;border-radius:6px }
    )")
                      .arg(ink, muted, surface, line, tint, accent, bg));
}
void Sidebar::chooseFile() {
    auto file = QFileDialog::getOpenFileName(
        this, "打开审阅文件", {},
        "审阅文件 (*.pdf *.docx *.doc *.xlsx *.xls *.pptx *.ppt *.m *.py "
        "*.md *.markdown *.cpp *.cc *.cxx *.h *.hh *.hpp *.hxx *.c *.txt);;所有文件 (*)");
    if (!file.isEmpty())
        openFile(file);
}
void Sidebar::openFile(const QString& file, bool compatibilityPdf) {
    if (!recording_.isEmpty()) {
        status("请先结束当前录音");
        return;
    }
    auto p = normal(file);
    auto ext = QFileInfo(p).suffix().toLower();
    if (ext == "pdf" && !compatibilityPdf && SumatraReview::executable().isEmpty()) {
        QMessageBox choice(QMessageBox::Question, "打开 PDF", "未找到 SumatraPDF，请选择阅读器。",
                           QMessageBox::Cancel, this);
        auto* locate = choice.addButton("选择 SumatraPDF.exe…", QMessageBox::AcceptRole);
        auto* fallback = choice.addButton("使用兼容阅读器", QMessageBox::ActionRole);
        choice.exec();
        if (choice.clickedButton() == locate) {
            auto exe = QFileDialog::getOpenFileName(this, "选择 SumatraPDF 程序", {},
                                                    "SumatraPDF (SumatraPDF.exe)");
            if (exe.isEmpty())
                return;
            if (QFileInfo(exe).fileName().compare("SumatraPDF.exe", Qt::CaseInsensitive) != 0) {
                status("请选择 SumatraPDF.exe");
                return;
            }
            settings_.setValue("sumatraExecutable", exe);
        } else if (choice.clickedButton() == fallback)
            compatibilityPdf = true;
        else
            return;
    }
    const bool nativePdf = ext == "pdf" && !compatibilityPdf;
    if (nativePdf && sumatra_ && !opening_.isEmpty() && same(p, opening_)) {
        foreground(GetForegroundWindow());
        return;
    }
    if (nativePdf && sumatra_ && sumatra_->isSource(p) && sumatra_->owns(host_) && sourceBound_ &&
        documentId_ == Store::fileIdentity(p)) {
        // Re-enter the current native reader with its zoom, viewport and selection intact.
        show();
        showSumatra(host_, true);
        return;
    }
    if (ext == "pdf" && !nativePdf) {
        auto reader = std::make_unique<PdfReader>(p);
        sumatra_.reset();
        if (pdf_)
            pdf_->close();
        pdf_ = reader.release();
        pdf_->setAttribute(Qt::WA_DeleteOnClose);
        auto window = reinterpret_cast<HWND>(pdf_->winId());
        opening_.clear();
        openTimer_.stop();
        document_ = p;
        documentId_ = Store::fileIdentity(p);
        sourceBound_ = !documentId_.isEmpty();
        pdf_->onSelectionChanged = [this, window] {
            if (host_ == window)
                selectionTimer_.start();
        };
        pdf_->onWindowChanged = [this, window] {
            if (host_ != window)
                return;
            if (!IsIconic(window)) {
                if (GetForegroundWindow() == window)
                    follower_->keepAbove();
                follower_->align();
            }
        };
        connect(pdf_, &QObject::destroyed, this, [this, window, reader = pdf_.data()] {
            if (pdf_ && pdf_.data() != reader)
                return;
            // QWidget can emit destroyed after the reader's PDF document has already gone.
            pdf_.clear();
            if (host_ == window) {
                closeSource();
                show();
            }
        });
        pdf_->showMaximized();
        pdf_->raise();
        pdf_->activateWindow();
        bind(window);
        show();
        refresh();
        status("在 PDF 页面上拖选文字");
        return;
    }
    const QStringList code = {"py", "md", "markdown", "cpp", "cc", "cxx", "h", "hh", "hpp", "hxx", "c"};
    bool ok = false;
    std::shared_ptr<SumatraReview> native;
    if (nativePdf) {
        native = std::make_shared<SumatraReview>(p, db_.root());
        QList<voice::Selection> marks;
        for (const auto& n : db_.groupItems(p, Store::fileIdentity(p)))
            if (n.kind == "clip" && !n.token.isEmpty() && n.anchorState != "原文已删除")
                marks.append({n.document.toStdWString(), n.host.toStdWString(),
                              n.location.toStdWString(), n.quote.toStdWString(),
                              n.token.toStdWString()});
        native->open(marks);
        ok = true;
    } else if (code.contains(ext)) {
        auto exe = QStandardPaths::findExecutable("code.exe");
        if (exe.isEmpty()) {
            auto cmd = QStandardPaths::findExecutable("code.cmd");
            if (!cmd.isEmpty())
                exe = QDir(QFileInfo(cmd).absolutePath()).absoluteFilePath("../Code.exe");
        }
        if (exe.isEmpty() || !QFileInfo::exists(exe))
            exe = QFileDialog::getOpenFileName(this, "选择代码编辑器程序", {}, "编辑器 (*.exe)");
        if (!exe.isEmpty())
            ok = QProcess::startDetached(exe, {p});
    } else
        ok = QDesktopServices::openUrl(QUrl::fromLocalFile(p));
    if (!ok) {
        status("未能打开文件，请从原软件打开后绑定窗口");
        return;
    }
    if (pdf_)
        pdf_->close();
    sumatra_ = std::move(native);
    ++selectionGeneration_;
    host_ = nullptr;
    frozen_.reset();
    follower_->attach(nullptr);
    document_ = p;
    documentId_ = Store::fileIdentity(p);
    sourceBound_ = !documentId_.isEmpty();
    opening_ = p;
    pendingPdfNote_.clear();
    waitingForCode_ = false;
    openTimer_.start(250);
    refresh();
    status(nativePdf ? "正在连接 SumatraPDF…" : "正在等待文档窗口…");
    if (nativePdf)
        foreground(GetForegroundWindow());
    QTimer::singleShot(15000, this, [this, p, gen = selectionGeneration_] {
        if (opening_ == p && gen == selectionGeneration_) {
            if (waitingForCode_) {
                status("请重新加载 VS Code 窗口，侧栏会自动连接这份文件");
                return;
            }
            opening_.clear();
            openTimer_.stop();
            updateControls();
            status(sumatra_ ? "未找到对应的 SumatraPDF 窗口，请点「重新打开原文」重试"
                            : "请从“更多”绑定已打开的窗口");
        }
    });
}
void Sidebar::chooseWindow() {
    if (!recording_.isEmpty()) {
        status("请先结束当前录音");
        return;
    }
    struct Windows {
        QStringList names;
        QList<HWND> ids;
    } windows;
    EnumWindows(
        [](HWND w, LPARAM arg) -> BOOL {
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            if (!IsWindowVisible(w) || pid == GetCurrentProcessId())
                return TRUE;
            auto title = caption(w);
            if (title.isEmpty())
                return TRUE;
            auto* list = reinterpret_cast<Windows*>(arg);
            list->names << QString("%1  ·  %2").arg(title).arg(quintptr(w), 0, 16);
            list->ids << w;
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&windows));
    bool ok = false;
    auto name =
        QInputDialog::getItem(this, "绑定窗口", "选择正在编辑的文档窗口", windows.names, 0, false, &ok);
    if (ok) {
        const HWND chosen = windows.ids.at(windows.names.indexOf(name));
        wchar_t type[48]{};
        GetClassNameW(chosen, type, 48);
        if (wcscmp(type, L"SUMATRA_PDF_FRAME") == 0) {
            if (sumatra_ && sumatra_->owns(chosen) && sumatra_->isSource(document_)) {
                if (showSumatra(chosen))
                    bind(chosen);
                return;
            }
            auto displayed = caption(chosen);
            const auto suffix = displayed.lastIndexOf(" - SumatraPDF", -1, Qt::CaseInsensitive);
            if (suffix >= 0)
                displayed.truncate(suffix);
            if (!QFileInfo(displayed).isAbsolute() || !QFileInfo(displayed).isFile())
                displayed =
                    QFileDialog::getOpenFileName(this, "选择该窗口对应的 PDF 原件", {}, "PDF (*.pdf)");
            if (!displayed.isEmpty())
                openFile(displayed);
            return;
        }
        opening_.clear();
        openTimer_.stop();
        document_.clear();
        documentId_.clear();
        sourceBound_ = false;
        refresh();
        file_->setText("正在读取新窗口的文档");
        bind(windows.ids.at(windows.names.indexOf(name)));
        SetForegroundWindow(host_);
        requestSelection();
    }
}
bool Sidebar::showSumatra(HWND reader, bool maximize) {
    if (!sumatra_->present(reader, reinterpret_cast<HWND>(winId()), maximize)) {
        status("无法显示 SumatraPDF 窗口，请重新打开原文");
        return false;
    }
    if (reader == host_) {
        follower_->align();
        follower_->keepAbove();
    }
    return true;
}
void Sidebar::bind(HWND w) {
    ++selectionGeneration_;
    frozen_.reset();
    host_ = w;
    syncGlobalShortcut();
    follower_->attach(w);
    follower_->keepAbove();
    syncHighlights();
    if (!hiddenToTray_)
        gestureTimer_.start();
    updateControls();
}
void Sidebar::foreground(HWND w) {
    syncGlobalShortcut();
    if (host_ && !IsWindow(host_))
        closeSource();
    if (!opening_.isEmpty() && sumatra_) {
        // A file picker or another application may still own the foreground. Match the
        // exact review copy in any Sumatra frame, never a filename or a foreground guess.
        auto reader = sumatra_->owns(w) ? w : sumatra_->window();
        if (!reader || !IsWindowVisible(reader) ||
            !FindWindowExW(reader, nullptr, L"SUMATRA_PDF_CANVAS", nullptr))
            return;
        if (!hiddenToTray_ && !showSumatra(reader, true))
            return;
        const bool current =
            sumatra_->isSource(opening_) && Store::fileIdentity(opening_) == documentId_;
        opening_.clear();
        openTimer_.stop();
        if (!current) {
            sourceBound_ = false;
            updateControls();
            status("打开期间原 PDF 已变化，请重新打开文件");
            return;
        }
        bind(reader);
        selection_->setText("已连接 SumatraPDF，选好原文后点开始选区批注");
        status("SumatraPDF · 高亮保存在审阅副本");
        if (!pendingPdfNote_.isEmpty()) {
            auto id = std::exchange(pendingPdfNote_, {});
            if (!hiddenToTray_ && id == selected_)
                guard([this] { goTo(); });
        }
        return;
    }
    if (!w)
        return;
    if (!opening_.isEmpty() &&
        caption(w).contains(QFileInfo(opening_).completeBaseName(), Qt::CaseInsensitive)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (pid == GetCurrentProcessId() || checkingOpen_)
            return;
        checkingOpen_ = true;
        QPointer<Sidebar> view(this);
        QThreadPool::globalInstance()->start(
            [view, w, pid, path = opening_, gen = selectionGeneration_] {
                QString nativePath;
                bool readable = true;
                bool needsCodeBridge = false;
                try {
                    nativePath = q(voice::documentPath(w));
                } catch (const std::exception& error) {
                    needsCodeBridge = QString::fromUtf8(error.what()) == "VS Code bridge unavailable";
                    readable = needsCodeBridge;
                }
                QMetaObject::invokeMethod(
                    qApp,
                    [view, w, pid, path, gen, nativePath, readable, needsCodeBridge] {
                        if (!view)
                            return;
                        view->checkingOpen_ = false;
                        DWORD currentPid = 0;
                        GetWindowThreadProcessId(w, &currentPid);
                        if (!readable || view->opening_ != path || view->selectionGeneration_ != gen ||
                            currentPid != pid || GetForegroundWindow() != w)
                            return;
                        if (needsCodeBridge) {
                            view->waitingForCode_ = true;
                            view->openTimer_.setInterval(1000);
                            if (!view->codeSetupAttempted_)
                                view->installCodeBridge();
                            return;
                        }
                        if (!matchesDocumentWindow(path, caption(w), nativePath))
                            return;
                        view->opening_.clear();
                        view->openTimer_.stop();
                        if (view->waitingForCode_) {
                            view->waitingForCode_ = false;
                            view->status("VS Code 已连接，可以开始批注");
                        }
                        view->bind(w);
                        view->show();
                        view->requestSelection();
                    },
                    Qt::QueuedConnection);
            });
        return;
    }
    if (host_ && (w == host_ || GetAncestor(w, GA_ROOTOWNER) == host_)) {
        follower_->align();
        follower_->keepAbove();
        selectionTimer_.start();
        return;
    }
    if (host_)
        selectionPopup_->hide();
}
void Sidebar::closeSource() {
    ++selectionGeneration_;
    host_ = nullptr;
    syncGlobalShortcut();
    sourceBound_ = false;
    frozen_.reset();
    selectionPopup_->hide();
    selectionTimer_.stop();
    gestureTimer_.stop();
    follower_->attach(nullptr);
    syncHighlights();
    updateControls();
    status("原窗口已关闭，批注仍可回听");
    guard([this] { abandonPending(); });
}
std::function<std::optional<voice::Selection>()>
Sidebar::selectionReader(HWND window, bool identifyDocument, bool forClip) {
    if (sumatra_ && sumatra_->owns(window)) {
        auto session = sumatra_;
        auto path = document_.toStdWString();
        return [session, window, forClip, path]() -> std::optional<voice::Selection> {
            if (forClip)
                return session->capture(window);
            return voice::Selection{path, L"SumatraPDF", {}, {}, {}};
        };
    }
    if (pdf_ && reinterpret_cast<HWND>(pdf_->winId()) == window) {
        auto selected = pdf_->selection();
        return [selected = std::move(selected)] { return selected; };
    }
    return [window, identifyDocument]() -> std::optional<voice::Selection> {
        try {
            return voice::captureSelection(window);
        } catch (const std::exception& error) {
            if (!identifyDocument || QString::fromUtf8(error.what()) == "VS Code bridge unavailable")
                throw;
            auto path = voice::documentPath(window);
            if (path.empty())
                throw;
            return voice::Selection{std::move(path), {}, {}, {}, {}};
        }
    };
}
void Sidebar::syncHighlights() {
    std::vector<voice::Selection> marks;
    if (!hiddenToTray_ && host_ && sourceBound_ && documentId_ == Store::fileIdentity(document_)) {
        for (const auto& n : db_.groupItems(document_, documentId_)) {
            if (n.kind == "clip" && !n.token.isEmpty() && n.anchorState != "原文已删除")
                marks.push_back({n.document.toStdWString(), n.host.toStdWString(),
                                 n.location.toStdWString(), n.quote.toStdWString(),
                                 n.token.toStdWString()});
        }
    }
    bool localPdf = pdf_ && reinterpret_cast<HWND>(pdf_->winId()) == host_;
    if (!hiddenToTray_ && sumatra_ && sumatra_->owns(host_)) {
        QList<voice::Selection> list;
        list.assign(marks.begin(), marks.end());
        guard([&] {
            if (!sumatra_->setHighlights(host_, list) && !sumatraSync_.isActive())
                sumatraSync_.start(250);
        });
    }
    if (pdf_) {
        QList<voice::Selection> pdfMarks;
        if (localPdf)
            pdfMarks.assign(marks.begin(), marks.end());
        pdf_->setHighlights(pdfMarks);
    }
    if (localPdf) {
        highlights_->set(nullptr, {}, {});
        return;
    }
    std::erase_if(marks, [](const voice::Selection& s) {
        return !s.token.starts_with(L"of2.") && !s.token.starts_with(L"vsc.");
    });
    highlights_->set(host_, document_.toStdWString(), std::move(marks));
}
void Sidebar::installCodeBridge() {
    if (codeSetupRunning_) {
        settingsStatus("正在安装 VS Code 适配…");
        return;
    }
    codeSetupAttempted_ = true;
    const auto root = QCoreApplication::applicationDirPath();
    const auto script = QDir(root).filePath("scripts/install-editor.ps1");
    if (!QFileInfo::exists(script)) {
        settingsStatus("便携包中缺少 VS Code 适配安装组件");
        return;
    }
    codeSetupRunning_ = true;
    settingsStatus("正在连接 VS Code · 安装本地选区适配");
    auto* installer = new QProcess(this);
    installer->setCreateProcessArgumentsModifier(
        [](QProcess::CreateProcessArguments* a) { a->flags |= CREATE_NO_WINDOW; });
    connect(installer, &QProcess::errorOccurred, this, [this, installer](QProcess::ProcessError err) {
        if (err == QProcess::FailedToStart) {
            codeSetupRunning_ = false;
            settingsStatus("无法启动 VS Code 适配安装 · " + installer->errorString());
            installer->deleteLater();
        }
    });
    connect(installer, &QProcess::finished, this, [this, installer](int code, QProcess::ExitStatus) {
        codeSetupRunning_ = false;
        if (code == 0) {
            if (settingsPanel_ || waitingForCode_ || recording_.isEmpty())
                settingsStatus("VS Code 适配已就绪，如仍待连接，请重新加载编辑器窗口");
            selectionTimer_.start();
        } else {
            settingsStatus("VS Code 适配安装失败 · " +
                           QString::fromLocal8Bit(installer->readAllStandardError()).right(180));
        }
        installer->deleteLater();
    });
    installer->start("powershell.exe", {"-NoProfile", "-ExecutionPolicy", "Bypass", "-File", script,
                                        "-Editor", "VSCode", "-SourceRoot", root});
}
void Sidebar::requestSelection(bool forClip) {
    if (hiddenToTray_ && !forClip)
        return;
    if (!host_ || !IsWindow(host_)) {
        if (forClip)
            abandonPending();
        return;
    }
    if (busyCapture_) {
        captureAgain_ = true;
        return;
    }
    busyCapture_ = true;
    auto window = host_;
    auto read =
        selectionReader(window, document_.isEmpty() || (!forClip && recording_.isEmpty()), forClip);
    auto gen = selectionGeneration_;
    auto action = operation_;
    QPointer<Sidebar> self(this);
    QThreadPool::globalInstance()->start([self, window, gen, action, forClip, read] {
        auto init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        std::optional<voice::Selection> s;
        QString error;
        try {
            s = read();
        } catch (const std::exception& e) {
            error = QString::fromUtf8(e.what());
        }
        if (SUCCEEDED(init))
            CoUninitialize();
        QMetaObject::invokeMethod(
            qApp,
            [self, s, error, window, gen, action, forClip] {
                if (!self)
                    return;
                auto& a = *self;
                a.busyCapture_ = false;
                const bool currentClip = forClip && a.pendingClip_ && action == a.operation_;
                if (a.host_ == window && a.selectionGeneration_ == gen && (!forClip || currentClip)) {
                    if (s && !s->path.empty() &&
                        (a.document_.isEmpty() || (a.recording_.isEmpty() && a.stoppedClip_.isEmpty() &&
                                                   !same(a.document_, q(s->path))))) {
                        a.document_ = normal(q(s->path));
                        a.documentId_ = Store::fileIdentity(a.document_);
                        a.sourceBound_ = !a.documentId_.isEmpty();
                        a.refresh();
                        if (s->quote.empty() && a.sourceBound_)
                            a.status("已连接文档，可开始全局录音");
                    }
                    if (s && !s->path.empty() && !s->quote.empty()) {
                        if (same(a.document_, q(s->path)) && a.checkSource()) {
                            a.frozen_ = s;
                            if (a.waitingForCode_ && s->host == L"VS Code") {
                                a.waitingForCode_ = false;
                                if (a.recording_.isEmpty())
                                    a.status("VS Code 已连接，可以开始选区批注");
                            }
                            a.selection_->setText(q(s->location) + "  " + q(s->quote).left(80));
                            if (a.rail_->isVisible() && !a.pendingClip_ && a.clip_.isEmpty()) {
                                const auto preview = q(s->quote).simplified();
                                a.compactStatus_->setText(a.compactStatus_->fontMetrics().elidedText(
                                    preview, Qt::ElideRight, 202));
                                a.compactStatus_->setToolTip(a.selection_->text());
                            }
                            if (currentClip) {
                                a.guard([&] { a.accepted(*s); });
                            } else if (!a.hiddenToTray_ && !a.pendingClip_ && a.clip_.isEmpty() &&
                                       !a.rail_->isVisible() && GetForegroundWindow() == window) {
                                POINT pt;
                                GetCursorPos(&pt);
                                if (GetAncestor(WindowFromPoint(pt), GA_ROOT) == window) {
                                    a.selectionPopup_->move(QCursor::pos() + QPoint(12, 16));
                                    a.selectionPopup_->show();
                                    QTimer::singleShot(4500, a.selectionPopup_, &QWidget::hide);
                                }
                            }
                        } else {
                            a.frozen_.reset();
                            a.selection_->setText("当前文件身份已变化或无法确认，请重新绑定");
                            if (forClip) {
                                if (!a.abandonPending())
                                    a.status("当前选区属于其他文件，请打开该文件再录音");
                            }
                        }
                    } else {
                        a.frozen_.reset();
                        const bool codeUnavailable = error == "VS Code bridge unavailable";
                        if (codeUnavailable)
                            a.waitingForCode_ = true;
                        auto hint =
                            codeUnavailable
                                ? QStringLiteral("VS Code 适配待连接，请重新加载编辑器窗口并显示状态栏")
                                : (s && s->host == L"SumatraPDF"
                                       ? QStringLiteral("已连接 SumatraPDF，选好原文后点开始选区批注")
                                       : QStringLiteral("请选择原文"));
                        a.selection_->setText(hint);
                        if (forClip) {
                            if (!a.abandonPending())
                                a.status(codeUnavailable || error.isEmpty() ? hint : error);
                        }
                        if (codeUnavailable && !a.codeSetupAttempted_)
                            a.installCodeBridge();
                    }
                }
                if (forClip && a.pendingClip_ && action == a.operation_ &&
                    a.selectionGeneration_ != gen) {
                    if (!a.abandonPending())
                        a.status("选区已变化");
                }
                if (a.captureAgain_) {
                    a.captureAgain_ = false;
                    a.requestSelection(a.pendingClip_);
                }
                a.updateControls();
            },
            Qt::QueuedConnection);
    });
}
void Sidebar::updateControls() {
    syncGlobalShortcut();
    bool running = !recording_.isEmpty();
    global_->setText(checkingGlobal_ ? "正在读取文档…"
                                     : (full_.isEmpty() ? "开始全局录音" : "结束全局录音"));
    global_->setEnabled(!checkingGlobal_ && (stoppedClip_.isEmpty() || !full_.isEmpty()) &&
                        (!full_.isEmpty() || (host_ && (sourceBound_ || document_.isEmpty()))));
    local_->setText(!stoppedClip_.isEmpty()
                        ? "已存 · 定位中"
                        : (pendingClip_ || !clip_.isEmpty() ? "结束这条批注" : "开始选区批注"));
    local_->setEnabled(stoppedClip_.isEmpty() && ((host_ && (sourceBound_ || document_.isEmpty())) ||
                                                  pendingClip_ || !clip_.isEmpty()));
    syncToolbar();
    if (running && !clock_.isActive())
        clock_.start();
    else if (!running)
        clock_.stop();
    if (!running) {
        time_->setText("00:00");
        compactTime_->setText("00:00");
    }
    tray_->setToolTip(running ? "正在录音 · " + QFileInfo(document_).fileName() : "语音批注");
    docs_->setEnabled(!running);
    const bool canReopen = !host_ && opening_.isEmpty() && !running && !documentId_.isEmpty() &&
                           Store::fileIdentity(document_) == documentId_;
    const bool connectedPdf = host_ && sumatra_ && sumatra_->owns(host_);
    resumeDocument_->setText(connectedPdf ? "显示 PDF" : "重新打开原文");
    resumeDocument_->setVisible(canReopen || connectedPdf);
    if (!host_ && !running) {
        if (canReopen)
            selection_->setText("点「重新打开原文」可继续录音");
        else if (document_.isEmpty())
            selection_->setText("打开文件后可开始录音");
        else if (opening_.isEmpty())
            selection_->setText("可回听和校对这份文件的历史批注");
        else
            selection_->setText("正在连接原文窗口…");
    }
}
void Sidebar::syncToolbar() {
    auto sync = [](QPushButton* small, QPushButton* full, bool active, const QString& text) {
        small->setText(text);
        small->setToolTip(full->text());
        small->setAccessibleName(full->text());
        small->setEnabled(full->isEnabled());
        for (auto* b : {small, full}) {
            if (b->property("recording").toBool() != active) {
                b->setProperty("recording", active);
                b->style()->unpolish(b);
                b->style()->polish(b);
            }
        }
    };
    sync(compactGlobal_, global_, !full_.isEmpty(),
         checkingGlobal_ ? "连接中" : (full_.isEmpty() ? "全局录音" : "结束全局"));
    bool active = (pendingClip_ && stoppedClip_.isEmpty()) || !clip_.isEmpty();
    sync(compactClip_, local_, active,
         !stoppedClip_.isEmpty() ? "定位中" : (active ? "结束选区" : "选区批注"));
}
bool Sidebar::checkSource() {
    if (sourceBound_ && !documentId_.isEmpty() && documentId_ == Store::fileIdentity(document_))
        return true;
    if (sourceBound_) {
        sourceBound_ = false;
        loadDocumentGroups();
        syncHighlights();
    }
    frozen_.reset();
    selectionPopup_->hide();
    updateControls();
    status("文件身份已改变或未绑定，请重新打开或绑定后录音");
    return false;
}
void Sidebar::loadDocumentGroups() {
    const QSignalBlocker block(docs_);
    docs_->clear();
    auto groups = db_.documentGroups();
    const auto chosen = [this](const DocumentGroup& g) {
        return same(g.path, document_) && g.fileId == documentId_;
    };
    if (!document_.isEmpty() && std::none_of(groups.begin(), groups.end(), chosen))
        groups.prepend({document_, documentId_, 0,
                        !documentId_.isEmpty() && documentId_ == Store::fileIdentity(document_)});
    QSet<QString> historicalPaths;
    QHash<QString, QSet<QString>> folders;
    for (const auto& group : groups) {
        QFileInfo source(group.path);
        folders[source.fileName().toCaseFolded()].insert(source.absolutePath());
        if (!group.current)
            historicalPaths.insert(group.path);
    }
    int selected = -1;
    for (const auto& g : groups) {
        auto text = QFileInfo(g.path).fileName();
        const auto& names = folders.value(text.toCaseFolded());
        if (names.size() > 1) {
            const auto directory = QFileInfo(g.path).absoluteDir();
            const auto leaf = directory.dirName();
            const bool unique = std::count_if(names.begin(), names.end(), [&](const QString& path) {
                                    return QDir(path).dirName().compare(leaf, Qt::CaseInsensitive) == 0;
                                }) == 1;
            text += " · " + (unique ? leaf : QDir::toNativeSeparators(directory.absolutePath()));
        }
        if (!g.current)
            text += g.fileId.isEmpty() ? QStringLiteral(" · 历史（身份未验证）")
                                       : QString(" · 历史 #%1").arg(g.firstRecording);
        else if (historicalPaths.contains(g.path))
            text += " · 当前文件";
        docs_->addItem(text, g.path);
        const int index = docs_->count() - 1;
        docs_->setItemData(index, g.fileId, Qt::UserRole + 1);
        docs_->setItemData(index, g.path, Qt::ToolTipRole);
        if (chosen(g))
            selected = index;
    }
    if (selected >= 0)
        docs_->setCurrentIndex(selected);
}
void Sidebar::openRevision(bool fromOriginal) {
    auto note = current();
    if (!note || (fromOriginal && note->raw.isEmpty()))
        return;
    if (revision_) {
        revision_->raise();
        revision_->activateWindow();
        return;
    }
    stopPlayback();
    auto save = [this, id = note->id](const QString& text) {
        const auto value = text.isNull() ? QStringLiteral("") : text;
        db_.correct(id, value);
        unsaved_.remove(id);
        auto it = notes_.find(id);
        if (it != notes_.end()) {
            it->correction = value;
            updateRow(displayedNotes_.value(id), *it);
        }
        display();
    };
    revision_ = new RevisionDialog(*note, fromOriginal, trash_, db_.audioDir(note->recording),
                                   std::move(save), this);
    revision_->setAttribute(Qt::WA_DeleteOnClose);
    revision_->open();
}
void Sidebar::updateSaveState() {
    retryDrafts_->setVisible(!unsaved_.isEmpty());
    if (!unsaved_.isEmpty())
        retryDrafts_->setText(QString("%1 条修订未写入磁盘 · 重试保存").arg(unsaved_.size()));
    if (unsaved_.contains(selected_))
        saveHint_->setText("尚未保存");
    else
        saveHint_->setText(notes_.value(selected_).correction.isNull() ? "" : "已保存");
}
bool Sidebar::retryDrafts() {
    for (auto it = unsaved_.begin(); it != unsaved_.end();) {
        try {
            db_.correct(it.key(), it.value());
            it = unsaved_.erase(it);
        } catch (const std::exception& error) {
            retryDrafts_->setToolTip(QString::fromUtf8(error.what()));
            ++it;
        }
    }
    updateSaveState();
    return unsaved_.isEmpty();
}
void Sidebar::updateRow(QListWidgetItem* item, const Note& note) {
    const bool global = note.kind == "full";
    const bool playable = note.end > note.start;
    QString text = global ? QStringLiteral("全局录音") : note.quote.left(120).simplified();
    if (text.isEmpty())
        text = note.location;
    QString detail = global ? QStringLiteral("整场审阅") : note.location;
    if (playable) {
        const auto length = note.end - note.start;
        detail += "  ·  " + (length < 16000 ? QStringLiteral("不足 1 秒") : ts(length));
    }
    if (note.interrupted && playable)
        detail += "  ·  中断恢复";
    if (!global && note.token.isEmpty() && !note.host.isEmpty() && sourceBound_)
        detail += "  ·  待绑定高亮";
    QString state;
    if (note.interrupted && note.end == note.start)
        state = "仅文字";
    else if (note.end < 0)
        state = "录音中";
    else if (!note.correction.isEmpty())
        state = "已修订";
    else if (!note.raw.isNull())
        state = "已转写";
    else
        state = "待转写";
    const QString at = ts(note.start);
    item->setText(at + "   " + text + "  " + detail + " · " + state);
    item->setData(NoteStyle::Time, at);
    item->setData(NoteStyle::Title, text);
    item->setData(NoteStyle::Detail, detail);
    item->setData(NoteStyle::State, state);
    item->setData(readyToTranscribe, playable);
    item->setData(hasTranscript, !note.raw.isNull());
    item->setToolTip(Qt::convertFromPlainText(detail + "\n" + (global ? text : note.quote.left(500))));
}
void Sidebar::changeTrashView() {
    trash_ = !trash_;
    refresh();
    list_->setFocus();
}
void Sidebar::showSearch(bool show) {
    searchToggle_->setChecked(show);
    search_->setVisible(show);
    if (show) {
        search_->setFocus();
        search_->selectAll();
    } else {
        search_->clear();
        list_->setFocus();
    }
}
void Sidebar::filterNotes() {
    const auto query = search_->text().trimmed();
    const bool pending = missingOnly_->isChecked();
    list_->setProperty("filtered", pending || !query.isEmpty());
    const QSignalBlocker block(list_);
    const auto previous = list_->selectedItems();
    auto* keep = list_->currentItem();
    visibleCount_ = 0;
    QListWidgetItem* first = nullptr;
    for (int i = 0; i < list_->count(); ++i) {
        auto* item = list_->item(i);
        const auto note = notes_.constFind(item->data(Qt::UserRole).toString());
        const bool matches = matchesFilter(*note, *item, query, pending);
        if (matches) {
            ++visibleCount_;
            if (!first)
                first = item;
        }
        item->setHidden(!matches);
    }
    // The view may move selection while hiding its current row. Preserve only explicit matches.
    list_->clearSelection();
    for (auto* item : previous)
        if (!item->isHidden())
            item->setSelected(true);
    if (!keep || !keep->isSelected())
        keep = list_->selectedItems().value(0, first);
    list_->setCurrentItem(keep, QItemSelectionModel::NoUpdate);
    if (keep) {
        keep->setSelected(true);
        list_->scrollToItem(keep);
    }
    if (!editingView_)
        display();
}
void Sidebar::refresh(const QString& prefer) {
    noteMenu_->close();
    editingView_ = true;
    if (listIdentity_ != documentId_ || listDocument_ != document_ || listTrash_ != trash_ ||
        (!prefer.isEmpty() && !recording_.isEmpty())) {
        listIdentity_ = documentId_;
        listDocument_ = document_;
        listTrash_ = trash_;
        const QSignalBlocker searchBlock(search_), pendingBlock(missingOnly_);
        search_->clear();
        search_->hide();
        searchToggle_->setChecked(false);
        missingOnly_->setChecked(false);
    }
    asrAll_->setVisible(!trash_ || batch_.has_value());
    missingOnly_->setVisible(!trash_);
    trashToggle_->setText(trash_ ? "返回批注" : "回收站");
    restoreSelected_->setVisible(trash_);
    auto old = prefer.isEmpty() ? selected_ : prefer;
    QSet<QString> selection;
    if (prefer.isEmpty())
        for (auto* item : list_->selectedItems())
            selection.insert(item->data(Qt::UserRole).toString());
    if (!document_.isEmpty()) {
        loadDocumentGroups();
        file_->setText(trash_ ? "回收站" : "审阅文档");
        docs_->setToolTip(document_);
    } else
        docs_->setCurrentIndex(-1);
    displayedNotes_.clear();
    notes_.clear();
    list_->clear();
    int row = -1;
    for (auto n : db_.groupItems(document_, documentId_, trash_)) {
        if (unsaved_.contains(n.id))
            n.correction = unsaved_.value(n.id);
        auto* item = new QListWidgetItem(list_);
        notes_.insert(n.id, n);
        displayedNotes_.insert(n.id, item);
        item->setData(Qt::UserRole, n.id);
        updateRow(item, n);
        if (selection.contains(n.id))
            item->setSelected(true);
        if (n.id == old)
            row = list_->count() - 1;
    }
    const auto remaining = list_->selectedItems();
    if (!remaining.isEmpty())
        list_->setCurrentRow(row >= 0 && list_->item(row)->isSelected() ? row
                                                                        : list_->row(remaining.front()),
                             QItemSelectionModel::NoUpdate);
    else
        list_->setCurrentRow(row >= 0 ? row : list_->count() - 1);
    filterNotes();
    editingView_ = false;
    display();
    updateControls();
    syncHighlights();
}
std::optional<Note> Sidebar::current() const {
    auto* item = list_->currentItem();
    if (!item || !item->isSelected() || item->isHidden())
        item = list_->selectedItems().value(0);
    if (!item || item->isHidden())
        return {};
    const auto it = notes_.constFind(item->data(Qt::UserRole).toString());
    return it == notes_.cend() ? std::optional<Note>{} : *it;
}
void Sidebar::display() {
    bool before = editingView_;
    editingView_ = true;
    auto n = current();
    const auto id = n ? n->id : QString();
    const auto chosen = list_->selectedItems().size();
    listTitle_->setText(
        chosen > 1 ? QString("已选 %1 条").arg(chosen)
                   : (trash_ ? QString("回收站  %1") : QString("批注列表  %1")).arg(visibleCount_));
    restoreSelected_->setEnabled(trash_ && chosen > 0);
    quote_->setVisible(n && (n->kind == "clip" || n->interrupted));
    quote_->setToolTip(n ? Qt::convertFromPlainText(n->quote.left(800)) : QString());
    if (selected_ != id && playback_->active()) {
        stopPlayback();
        if (showingPlaybackStatus_)
            status("回听已停止");
    }
    if (selected_ != id && correction_->hasFocus())
        list_->setFocus();
    QString quote;
    if (n) {
        if (n->interrupted && n->start == n->end)
            quote = "音频不可用 · 原文和文字仍可导出";
        else if (n->kind == "clip")
            quote = n->quote.isEmpty() ? n->location : n->quote.left(250).simplified();
        else
            quote = "已保留中断前的录音";
    }
    quote_->setText(quote);
    const auto original = n ? n->raw : QString();
    raw_->setText(original.isNull() ? "尚未转写" : original.isEmpty() ? "未识别到语音" : original);
    auto hint = [](const QString& text) {
        return Qt::convertFromPlainText(text.size() > 800 ? text.left(800) + "…\n双击查看全文" : text);
    };
    raw_->setToolTip(hint(original));
    editRaw_->setVisible(!original.isEmpty());
    editRaw_->setText(trash_ ? "查看全文" : "从原稿修订");
    editRevision_->setText(trash_ ? "查看全文" : "展开编辑");
    editRevision_->setEnabled(n.has_value());
    const auto revision = n ? n->correction : QString();
    correction_->setToolTip(hint(revision));
    if (selected_ != id || correction_->toPlainText() != revision) {
        correction_->setPlainText(revision);
    }
    saveHint_->setVisible(n && !trash_);
    selected_ = id;
    updateSaveState();
    correction_->setEnabled(n.has_value() && !trash_);
    const bool canCopy = chosen == 1 && n && !n->raw.isEmpty() && !trash_;
    copyTranscript_->setVisible(canCopy);
    copyTranscript_->setEnabled(canCopy);
    locateButton_->setEnabled(n && n->kind == "clip");
    exportButton_->setEnabled(
        !working_ && !trash_ && std::any_of(notes_.cbegin(), notes_.cend(), [this](const Note& note) {
            return !displayedNotes_.value(note.id)->isHidden() &&
                   (note.end > note.start || (note.interrupted && note.end == note.start));
        }));
    emptyList_->setVisible(visibleCount_ == 0);
    bindEmpty_->setVisible(document_.isEmpty() && !host_ && !trash_);
    searchToggle_->setEnabled(list_->count() > 0 || !search_->text().isEmpty());
    missingOnly_->setEnabled(list_->count() > 0 || missingOnly_->isChecked());
    details_->setVisible(visibleCount_ > 0);
    exportButton_->setVisible(list_->count() > 0 && !trash_);
    if (!visibleCount_)
        emptyList_->setText(list_->count() ? "没有匹配的批注，按 Esc 清除筛选"
                            : trash_       ? "回收站里还没有批注"
                            : document_.isEmpty() ? "打开文件，选中一句话\n点「开始选区批注」录下意见"
                                                  : "这份文档还没有批注");
    play_->setEnabled(n && n->end > n->start);
    updateTranscriptionButtons();
    editingView_ = before;
}
void Sidebar::startGlobal() {
    if (checkingGlobal_)
        return;
    if (!full_.isEmpty()) {
        if (clip_.isEmpty() && (!pendingClip_ || !stoppedClip_.isEmpty()))
            finishRecording();
        else {
            const auto id = full_;
            db_.requestEnd(id, recorder_.position());
            db_.finish(id, recorder_.mark());
            full_.clear();
            refresh(clip_);
            status("全局录音已保存 · 选区批注继续");
        }
        return;
    }
    const qint64 start = recording_.isEmpty() ? 0 : recorder_.position();
    if (!host_ || !IsWindow(host_)) {
        status("请先打开文件或绑定原软件窗口");
        return;
    }
    if ((pdf_ && reinterpret_cast<HWND>(pdf_->winId()) == host_) ||
        (sumatra_ && sumatra_->isSource(document_) && sumatra_->owns(host_))) {
        beginGlobal(start);
        return;
    }
    checkingGlobal_ = true;
    const auto request = ++globalRequest_;
    updateControls();
    status("正在读取当前文档");
    auto window = host_;
    auto session = recording_;
    auto opened = document_;
    QPointer<Sidebar> view(this);
    QThreadPool::globalInstance()->start([view, window, session, opened, start, request] {
        QString path, error;
        try {
            path = q(voice::documentPath(window));
        } catch (const std::exception& ex) {
            error = QString::fromUtf8(ex.what());
        }
        QMetaObject::invokeMethod(
            qApp,
            [view, window, session, opened, start, path, error, request] {
                if (!view || view->globalRequest_ != request)
                    return;
                auto& a = *view;
                a.checkingGlobal_ = false;
                a.updateControls();
                if (window != a.host_ || session != a.recording_ || !IsWindow(window)) {
                    a.status("当前文档或录音已切换，请重新开始");
                    return;
                }
                if (path.isEmpty()) {
                    // A global-only editor can still record the file explicitly opened in this window.
                    bool named = !opened.isEmpty() && same(opened, a.document_) &&
                                 matchesDocumentWindow(opened, caption(window), {});
                    if (!named || (!error.isEmpty() && error != "VS Code bridge unavailable")) {
                        a.status("请从批注栏打开要录音的文件");
                        return;
                    }
                } else if (a.document_.isEmpty() || !same(a.document_, path)) {
                    if (!a.recording_.isEmpty()) {
                        a.status("选区仍在原文件录制，请结束后切换文档");
                        return;
                    }
                    a.document_ = normal(path);
                    a.documentId_ = Store::fileIdentity(a.document_);
                    a.sourceBound_ = !a.documentId_.isEmpty();
                    ++a.selectionGeneration_;
                    a.frozen_.reset();
                    a.refresh();
                }
                a.guard([&] { a.beginGlobal(start); });
            },
            Qt::QueuedConnection);
    });
}
void Sidebar::beginGlobal(qint64 start) {
    if (document_.isEmpty() || !checkSource())
        return;
    if (!recording_.isEmpty()) {
        full_ = db_.addGlobal(recording_, start);
        refresh(clip_);
        status("全局和选区正在录音");
        return;
    }
    auto id = db_.begin(document_, true, documentId_);
    try {
        startInput(id);
    } catch (...) {
        db_.recover(id, 0);
        throw;
    }
    recording_ = full_ = id;
    refresh(id);
    status("全局录音进行中");
    updateControls();
}
void Sidebar::toggleClip() {
    if (pendingClip_) {
        if (!stoppedClip_.isEmpty())
            return;
        if (full_.isEmpty())
            finishRecording();
        else {
            savePendingEnd(recorder_.mark());
            refresh(stoppedClip_);
            status(stoppedClip_.isEmpty() ? "选区录音太短 · 全局录音继续"
                                          : "选区录音已保存，正在定位原文 · 全局录音继续");
        }
        return;
    }
    if (!clip_.isEmpty()) {
        endClip();
        return;
    }
    if (!document_.isEmpty() && !checkSource())
        return;
    if (!host_ || !IsWindow(host_)) {
        status("请先绑定原软件窗口");
        return;
    }
    if (sourceBound_)
        beginClipAudio();
    stopAt_ = -1;
    ++operation_;
    pendingClip_ = true;
    selectionPopup_->hide();
    status("正在获取本次批注的选区…");
    updateControls();
    requestSelection(true);
}
void Sidebar::beginClipAudio() {
    if (recording_.isEmpty()) {
        auto id = db_.begin(document_, false, documentId_);
        try {
            startInput(id);
        } catch (...) {
            db_.recover(id, 0);
            throw;
        }
        recording_ = id;
        start_ = 0;
    } else
        start_ = recorder_.position();
}
void Sidebar::startInput(const QString& id) {
    stopPlayback();
    auto dir = db_.audioDir(id).toStdWString();
    if (settings_.value("audioMode", "compatible") == "wasapi")
        recorder_.start(dir);
    else
        recorder_.startCompatible(dir);
}
void Sidebar::accepted(const voice::Selection& s) {
    if (!pendingClip_)
        return;
    if (!checkSource()) {
        abandonPending();
        return;
    }
    if (!stoppedClip_.isEmpty()) {
        const auto id = stoppedClip_;
        try {
            db_.rebind(id, q(s.location), q(s.quote), q(s.token), q(s.host));
        } catch (...) {
            abandonPending();
            throw;
        }
        pendingClip_ = false;
        stoppedClip_.clear();
        stopAt_ = -1;
        refresh(id);
        status(full_.isEmpty() ? "已保存批注" : "已保存批注 · 全局录音继续");
        return;
    }
    try {
        if (recording_.isEmpty())
            beginClipAudio();
        clip_ =
            db_.addClip(recording_, document_, q(s.location), q(s.quote), q(s.token), start_, q(s.host));
    } catch (...) {
        abandonPending();
        throw;
    }
    pendingClip_ = false;
    if (stopAt_ >= 0)
        endClip();
    else {
        status("正在录制这条批注");
        refresh(clip_);
    }
}
void Sidebar::savePendingEnd(qint64 end) {
    if (!stoppedClip_.isEmpty())
        return;
    stopAt_ = end;
    if (end > start_)
        stoppedClip_ = db_.saveUnlocatedClip(recording_, start_, end);
    else {
        pendingClip_ = false;
        ++operation_;
    }
}
bool Sidebar::abandonPending() {
    if (!pendingClip_)
        return false;
    const bool saved = !stoppedClip_.isEmpty();
    stoppedClip_.clear();
    stopAt_ = -1;
    pendingClip_ = false;
    ++operation_;
    if (full_.isEmpty() && !recording_.isEmpty()) {
        auto id = recording_;
        db_.closeRecording(id, recorder_.stop());
        recording_.clear();
        db_.discardEmptyRecording(id);
    }
    updateControls();
    if (saved)
        status("录音已保存 · 未取得原文位置");
    return saved;
}
void Sidebar::endClip() {
    if (clip_.isEmpty())
        return;
    auto id = clip_;
    auto end = stopAt_ >= 0 ? stopAt_ : recorder_.position();
    db_.requestEnd(id, end);
    auto committed = full_.isEmpty() ? recorder_.stop() : recorder_.mark();
    const auto finalSample = qMin<qint64>(end, committed);
    db_.finish(id, finalSample);
    if (full_.isEmpty()) {
        db_.closeRecording(recording_, committed);
        if (finalSample <= start_)
            db_.discardEmptyRecording(recording_);
        recording_.clear();
    }
    clip_.clear();
    stopAt_ = -1;
    if (finalSample <= start_)
        status(full_.isEmpty() ? "录音太短，请再录一次" : "选区录音太短 · 全局录音继续");
    else
        status(full_.isEmpty() ? "已保存批注" : "已保存批注 · 全局录音继续");
    refresh(id);
}
void Sidebar::finishRecording() {
    const bool wasChecking = checkingGlobal_;
    ++globalRequest_;
    checkingGlobal_ = false;
    if (recording_.isEmpty()) {
        if (pendingClip_ && stoppedClip_.isEmpty()) {
            abandonPending();
            status("尚未采集到录音");
        } else if (wasChecking)
            status("已取消开始全局录音");
        updateControls();
        return;
    }
    const bool provisionalOnly = pendingClip_ && full_.isEmpty();
    auto r = recording_, last = clip_;
    auto e = recorder_.position();
    if (!clip_.isEmpty())
        db_.requestEnd(clip_, e);
    if (!full_.isEmpty())
        db_.requestEnd(full_, e);
    auto committed = recorder_.stop();
    if (pendingClip_)
        savePendingEnd(qMin<qint64>(e, committed));
    if (!clip_.isEmpty())
        db_.finish(clip_, qMin<qint64>(e, committed));
    if (!full_.isEmpty())
        db_.finish(full_, qMin<qint64>(e, committed));
    db_.closeRecording(r, committed);
    if (provisionalOnly && stoppedClip_.isEmpty())
        db_.discardEmptyRecording(r);
    clip_.clear();
    full_.clear();
    recording_.clear();
    stopAt_ = -1;
    refresh(stoppedClip_.isEmpty() ? (last.isEmpty() ? r : last) : stoppedClip_);
    status(!stoppedClip_.isEmpty()
               ? QString("录音已保存，正在定位原文…")
               : (provisionalOnly ? QString("尚未采集到录音") : QString("录音已保存")));
}
void Sidebar::tick() {
    if (recording_.isEmpty())
        return;
    auto err = recorder_.error();
    if (!err.empty()) {
        auto r = recording_;
        try {
            recorder_.stop();
        } catch (const std::exception&) {
        }
        db_.recover(r, voice::readableSamples(db_.audioDir(r).toStdWString()));
        recording_.clear();
        full_.clear();
        clip_.clear();
        pendingClip_ = false;
        refresh();
        status("录音中断 · " + QString::fromUtf8(err.c_str()));
        return;
    }
    time_->setText("● " + ts(recorder_.position()));
    compactTime_->setText(time_->text());
}
void Sidebar::stopPlayback() {
    details_->setMaximumHeight(244);
    playback_->stop();
    play_->setText("回听");
}
void Sidebar::play() {
    if (playback_->active()) {
        stopPlayback();
        status("回听已停止");
        return;
    }
    auto n = current();
    if (!n || n->end <= n->start)
        return;
    playback_->start(db_.audioDir(n->recording), n->start, n->end);
    play_->setText("取消回听");
    status("正在准备回听…", true);
}
void Sidebar::changeNotes(bool restore) {
    if (restore != trash_)
        return;
    QStringList ids;
    QString before, after;
    for (int row = 0; row < list_->count(); ++row) {
        auto* item = list_->item(row);
        if (item->isHidden())
            continue;
        const auto id = item->data(Qt::UserRole).toString();
        if (item->isSelected()) {
            if (id == stoppedClip_ || notes_.value(id).end < 0) {
                status("请先结束录音，等批注保存后再删除");
                return;
            }
            ids << id;
        } else if (ids.isEmpty())
            before = id;
        else if (after.isEmpty())
            after = id;
    }
    if (ids.isEmpty())
        return;
    db_.trash(ids, !restore);
    if (restore && ids.size() == list_->count()) {
        trash_ = false;
        refresh(ids.front());
    } else
        refresh(after.isEmpty() ? before : after);
    list_->setFocus();
    status(restore ? QString("已还原 %1 条批注").arg(ids.size())
                   : QString("已删除 %1 条批注，可在「回收站」还原").arg(ids.size()));
}
void Sidebar::goTo() {
    auto n = current();
    if (!n)
        return;
    if (!host_ && !n->token.isEmpty() && !documentId_.isEmpty() &&
        QFileInfo(document_).suffix().compare("pdf", Qt::CaseInsensitive) == 0 &&
        Store::fileIdentity(document_) == documentId_) {
        if (opening_.isEmpty())
            openFile(document_);
        if (!host_) {
            if (!opening_.isEmpty()) {
                pendingPdfNote_ = n->id;
                status("正在打开 PDF 并定位批注…");
            }
            return;
        }
    }
    if (n->token.isEmpty() || !host_ || !checkSource()) {
        status("创建时的位置 · " + n->location + "，可在原软件中重新选取并绑定");
        return;
    }
    voice::Selection s{n->document.toStdWString(), n->host.toStdWString(), n->location.toStdWString(),
                       n->quote.toStdWString(), n->token.toStdWString()};
    if (sumatra_ && sumatra_->owns(host_)) {
        if (!showSumatra(host_))
            return;
        status(sumatra_->reveal(host_, s) ? "已定位到 SumatraPDF 原文"
                                          : "这条 PDF 批注的版本或位置已变化");
        return;
    }
    if (pdf_ && reinterpret_cast<HWND>(pdf_->winId()) == host_) {
        status(pdf_->reveal(s) ? "已定位到 PDF 原文" : "这条批注属于其他版本的 PDF");
        return;
    }
    if (s.token.starts_with(L"of2.")) {
        status(voice::revealOffice(host_, s) ? "已定位到原文" : "文档已变更，请核对原文并重新绑定");
        return;
    }
    if (s.token.starts_with(L"src2.")) {
        status(voice::revealSource(host_, s) ? "已在编辑器中选中原文" : "请核对当前文件版本并重新绑定");
        return;
    }
    if (s.token.starts_with(L"vsc.") && voice::revealCandidate(host_, s)) {
        status("已显示编辑器中的批注位置");
    } else if (voice::anchorState(host_, s) == voice::AnchorState::Deleted) {
        db_.markSourceDeleted(n->id);
        refresh(n->id);
        status("原文已删除，可保留记录或删除此条批注");
    } else
        status("当前无法确认原位置 · " + n->location);
}
void Sidebar::rebind() {
    auto n = current();
    if (n && n->kind == "clip" && !trash_ && sumatra_ && sumatra_->owns(host_) && checkSource()) {
        if (QMessageBox::question(this, "重新绑定", "将这条批注移到 SumatraPDF 中当前选中的原文？") !=
            QMessageBox::Yes)
            return;
        const auto session = sumatra_;
        const auto w = host_;
        QPointer<Sidebar> view(this);
        QThreadPool::globalInstance()->start([view, session, w, id = n->id] {
            std::optional<voice::Selection> mark;
            QString error;
            try {
                mark = session->capture(w);
            } catch (const std::exception& e) {
                error = QString::fromUtf8(e.what());
            }
            QMetaObject::invokeMethod(
                qApp,
                [view, session, w, id, mark, error] {
                    if (!view || view->sumatra_ != session || view->host_ != w)
                        return;
                    view->guard([&] {
                        if (mark && view->checkSource()) {
                            view->db_.rebind(id, q(mark->location), q(mark->quote), q(mark->token),
                                             q(mark->host));
                            view->refresh(id);
                            view->status("已记录新的 PDF 绑定位置");
                        } else {
                            view->syncHighlights();
                            view->status(error.isEmpty() ? "请重新选择 PDF 原文" : error);
                        }
                    });
                },
                Qt::QueuedConnection);
        });
        return;
    }
    if (!n || n->kind != "clip" || !frozen_ || !same(document_, q(frozen_->path)) || !checkSource())
        return;
    const auto chosen = *frozen_;
    if (QMessageBox::question(this, "重新绑定",
                              "原位置：" + n->location + "\n新位置：" + q(chosen.location) + "\n" +
                                  q(chosen.quote).left(160)) != QMessageBox::Yes)
        return;
    if (!frozen_ || !checkSource())
        return;
    if (frozen_->location != chosen.location || frozen_->quote != chosen.quote ||
        frozen_->token != chosen.token) {
        status("选区已变化，请重新确认");
        return;
    }
    db_.rebind(n->id, q(chosen.location), q(chosen.quote), q(chosen.token), q(chosen.host));
    refresh(n->id);
    status("已记录新的绑定位置");
}
QString Sidebar::registerShortcut(unsigned mods, unsigned key) {
    if (shortcutRegistered_ && mods == shortcutMods_ && key == shortcutKey_)
        return {};
    const auto window = reinterpret_cast<HWND>(winId());
    if (globalShortcut_ && mods == (MOD_CONTROL | MOD_ALT) && key == 'G') {
        UnregisterHotKey(window, globalShortcutId);
        globalShortcut_ = false;
    }
    const int nextId = shortcutId_ == 1 ? 2 : 1;
    if (!RegisterHotKey(window, nextId, mods | MOD_NOREPEAT, key))
        return "这个快捷键已被占用，请换一个组合";
    if (shortcutRegistered_)
        UnregisterHotKey(window, shortcutId_);
    shortcutRegistered_ = true;
    shortcutId_ = nextId;
    shortcutMods_ = mods;
    shortcutKey_ = key;
    syncGlobalShortcut();
    return {};
}

void Sidebar::settingsStatus(const QString& message) {
    status(message);
    if (settingsPanel_)
        settingsPanel_->report(message);
}

void Sidebar::editSettings() {
    if (settingsPanel_) {
        settingsPanel_->show();
        settingsPanel_->raise();
        settingsPanel_->activateWindow();
        return;
    }
    SettingsActions actions{[this](unsigned mods, unsigned key) { return registerShortcut(mods, key); },
                            [this](const QString& model) { setup("InstallLocal", model); },
                            [this](const QString& service) { setup("SetKey", service); },
                            [this] { installCodeBridge(); },
                            [this](const QString& topic) { showHelp(topic, settingsPanel_); }};
    settingsPanel_ =
        new SettingsDialog(settings_, std::move(actions), shortcutMods_, shortcutKey_, this);
    settingsPanel_->setAttribute(Qt::WA_DeleteOnClose);
    if (!shortcutRegistered_ && !registerShortcut(shortcutMods_, shortcutKey_).isEmpty())
        settingsPanel_->report("当前快捷键已被占用，可在「录音与快捷键」中更换组合");
    connect(settingsPanel_, &QDialog::accepted, this, [this] { status("设置已保存"); });
    settingsPanel_->open();
}

void Sidebar::setup(const QString& action, const QString& model) {
    if (working_) {
        settingsStatus("请等待当前任务完成");
        return;
    }
    working_ = true;
    display();
    const bool local = action == "InstallLocal";
    settingsStatus(local ? QString("正在安装 %1 模型…").arg(model) : "正在打开凭据设置…");
    const QString success = local ? QString("%1 模型已就绪，可以离线转写").arg(model)
                                  : (model == "openai" ? "OpenAI 密钥已保存" : "DeepSeek 密钥已保存");
    jobs_.settings(action, model, [this, success](bool ok, const QString& msg) {
        working_ = false;
        display();
        settingsStatus(ok ? success : msg);
    });
}

void Sidebar::updateTranscriptionButtons() {
    asrAll_->setVisible(!trash_ || batch_.has_value());
    int chosen = 0;
    for (auto* item : list_->selectedItems())
        chosen += !item->isHidden() && item->data(readyToTranscribe).toBool();
    asr_->setText(chosen > 1 ? QString("转文字 (%1)").arg(chosen) : QString("转文字"));
    asr_->setEnabled(!working_ && !trash_ && chosen > 0);
    if (batch_) {
        asrAll_->setText(batch_->cancelled
                             ? "正在取消…"
                             : QString("取消转写 %1/%2").arg(batch_->started).arg(batch_->notes.size()));
        asrAll_->setEnabled(!batch_->cancelled);
        asrAll_->setToolTip(QString("取消《%1》的转写，已完成的原稿会保留。").arg(batch_->documentName));
    } else {
        const bool filtered = list_->property("filtered").toBool();
        asrAll_->setText(filtered ? "转写匹配项" : "全部转写");
        asrAll_->setToolTip(
            "使用默认引擎转写本文档所有已结束的录音。更多 → 全文档转写选项可筛选无原稿的批注。");
        asrAll_->setEnabled(
            !working_ && !trash_ &&
            std::any_of(displayedNotes_.cbegin(), displayedNotes_.cend(), [](auto* item) {
                return !item->isHidden() && item->data(readyToTranscribe).toBool();
            }));
        if (filtered)
            asrAll_->setToolTip("只转写当前筛选结果中已结束的录音");
    }
}
void Sidebar::cancelBackground() {
    if (playback_->preparing()) {
        stopPlayback();
        status("回听已取消");
    }
    if (working_) {
        if (batch_) {
            batch_->cancelled = true;
            updateTranscriptionButtons();
        }
        jobs_.cancel();
        status("正在取消…");
    }
}
void Sidebar::transcribe(bool wholeDocument, bool chooseOptions) {
    if (working_ || trash_)
        return;
    QStringList ids, missing;
    for (int row = 0; row < list_->count(); ++row) {
        auto* item = list_->item(row);
        if ((chooseOptions || !item->isHidden()) && (wholeDocument || item->isSelected()) &&
            item->data(readyToTranscribe).toBool()) {
            const auto id = item->data(Qt::UserRole).toString();
            ids << id;
            if (!item->data(hasTranscript).toBool())
                missing << id;
        }
    }
    if (ids.isEmpty())
        return;
    const auto file = QFileInfo(document_).fileName();
    settings_.sync();
    auto provider = settings_.value("provider", "local").toString();
    auto localModel = settings_.value("model", "base").toString();
    const auto keywords = settings_.value("openaiKeywords").toStringList();
    if (!wholeDocument || chooseOptions || provider != "local") {
        QDialog dialog(this);
        dialog.setWindowTitle(wholeDocument && !chooseOptions && list_->property("filtered").toBool()
                                  ? "转写匹配项"
                                  : (wholeDocument ? "全文档转写" : "转写所选批注"));
        dialog.setMinimumWidth(370);
        auto* layout = new QVBoxLayout(&dialog);
        auto* scope = new QLabel(QString("%1 · %2 条已结束的录音").arg(file).arg(ids.size()));
        labelText(scope);
        layout->addWidget(scope);
        layout->addWidget(new QLabel("识别引擎"));
        auto* engine = new QComboBox;
        engine->setObjectName("transcriptionProvider");
        engine->addItem("本地免费", "local");
        engine->addItem("OpenAI · GPT-Transcribe", "openai");
        engine->addItem("DeepSeek 云端", "deepseek");
        engine->setCurrentIndex(std::max(0, engine->findData(provider)));
        layout->addWidget(engine);
        auto* localLabel = new QLabel("本地模型");
        auto* model = SettingsDialog::localModels(settings_);
        model->setObjectName("transcriptionModel");
        localLabel->setBuddy(model);
        layout->addWidget(localLabel);
        layout->addWidget(model);
        auto* cloud = new QLabel(&dialog);
        labelText(cloud);
        layout->addWidget(cloud);
        auto* onlyMissing =
            new QCheckBox(QString("仅转写尚无原稿的 %1 条").arg(missing.size()), &dialog);
        onlyMissing->setObjectName("onlyUntranscribed");
        onlyMissing->setVisible((wholeDocument || ids.size() > 1) && missing.size() < ids.size());
        layout->addWidget(onlyMissing);
        auto describeUpload = [=, this] {
            const auto service = engine->currentData().toString();
            model->setVisible(service == "local");
            localLabel->setVisible(service == "local");
            cloud->setVisible(service != "local");
            if (service == "local")
                return;
            const auto& selected = onlyMissing->isChecked() ? missing : ids;
            qint64 samples = 0;
            for (const auto& id : selected) {
                const auto note = notes_.value(id);
                samples += note.end - note.start;
            }
            const auto seconds = (samples + voice::sampleRate - 1) / voice::sampleRate;
            const auto duration = QString("%1 分 %2 秒").arg(seconds / 60).arg(seconds % 60);
            const auto name = service == "openai" ? QString("OpenAI") : QString("DeepSeek");
            QString message = QString("将上传到 %1 的录音共 %2 条，合计约 %3。费用计入对应的 API 账户。")
                                  .arg(name)
                                  .arg(selected.size())
                                  .arg(duration);
            if (service == "openai" && !keywords.isEmpty())
                message += "\n随录音发送的术语为 " + keywords.join("、");
            cloud->setText(message);
        };
        connect(engine, &QComboBox::currentIndexChanged, &dialog, describeUpload);
        connect(onlyMissing, &QCheckBox::toggled, &dialog, describeUpload);
        describeUpload();
        auto* remember = new QLabel("下次沿用本次选择");
        remember->setObjectName("muted");
        layout->addWidget(remember);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        auto* begin = buttons->button(QDialogButtonBox::Ok);
        begin->setText("开始转写");
        buttons->button(QDialogButtonBox::Cancel)->setText("取消");
        layout->addWidget(buttons);
        connect(onlyMissing, &QCheckBox::toggled, &dialog,
                [=](bool checked) { begin->setEnabled(!checked || !missing.isEmpty()); });
        connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        if (dialog.exec() != QDialog::Accepted)
            return;
        if (onlyMissing->isChecked())
            ids = missing;
        if (ids.isEmpty())
            return;
        provider = engine->currentData().toString();
        settings_.setValue("provider", provider);
        if (provider == "local") {
            localModel = model->currentData().toString();
            settings_.setValue("model", localModel);
        }
        settings_.sync();
    }
    batch_.emplace();
    batch_->notes = ids;
    batch_->documentName = file;
    batch_->provider = provider;
    if (provider == "openai") {
        batch_->model = "gpt-transcribe";
        batch_->keywords = keywords;
    } else if (provider == "local") {
        batch_->model = localModel;
    }
    working_ = true;
    display();
    nextTranscription();
}
void Sidebar::nextTranscription() {
    auto& batch = *batch_;
    while (!batch.cancelled && batch.started < batch.notes.size()) {
        const auto id = batch.notes.at(batch.started++);
        try {
            const auto note = db_.transcriptionTarget(id);
            if (!note) {
                ++batch.skipped;
                continue;
            }
            const auto title = QString("第 %1 条 · %2")
                                   .arg(batch.started)
                                   .arg(note->kind == "full" ? QString("全局录音") : note->location);
            updateTranscriptionButtons();
            status(QString("%1 · 正在转写 %2/%3")
                       .arg(batch.documentName)
                       .arg(batch.started)
                       .arg(batch.notes.size()));
            jobs_.transcribe(
                *note, batch.provider, batch.model, batch.keywords,
                [this, id, title](bool ok, const QString& result) {
                    auto& batch = *batch_;
                    try {
                        if (ok) {
                            if (db_.addTranscript(id, result, batch.provider)) {
                                ++batch.saved;
                                if (auto* item = displayedNotes_.value(id)) {
                                    auto& note = notes_[id];
                                    note.raw = result.isNull() ? QStringLiteral("") : result;
                                    updateRow(item, note);
                                }
                                if (id == selected_)
                                    display();
                            } else {
                                ++batch.skipped;
                            }
                            if (batch.provider == "deepseek" || batch.provider == "openai") {
                                QDir dir(db_.root() + "/jobs");
                                const auto name = id + "-" + batch.provider + ".json";
                                for (const auto& file :
                                     dir.entryList({name, name + ".part-*"}, QDir::Files))
                                    dir.remove(file);
                            }
                        } else if (!batch.cancelled) {
                            batch.failures << title + "：" + result;
                        }
                    } catch (const std::exception& ex) {
                        batch.failures << title + "：" + QString::fromUtf8(ex.what());
                    }
                    nextTranscription();
                });
            return;
        } catch (const std::exception& ex) {
            batch.failures
                << QString("第 %1 条：%2").arg(batch.started).arg(QString::fromUtf8(ex.what()));
        }
    }
    QString summary =
        QString("%1 · %2 · 已保存 %3 条")
            .arg(batch.documentName, batch.cancelled ? QString("已取消") : QString("转写完成"))
            .arg(batch.saved);
    if (batch.skipped)
        summary += QString("，跳过 %1 条").arg(batch.skipped);
    if (!batch.failures.isEmpty())
        summary += QString("，失败 %1 条\n%2").arg(batch.failures.size()).arg(batch.failures.front());
    const auto details = batch.failures.join('\n');
    batch_.reset();
    working_ = false;
    if ((revision_ || focusWidget() == correction_) && list_->property("filtered").toBool()) {
        // A completed transcript can remove the very row whose revision is being typed.
        // Retire the filter instead of redirecting the next keystroke to the next note.
        const auto note = notes_.constFind(selected_);
        const auto term = search_->text().trimmed();
        const auto* item = displayedNotes_.value(selected_);
        if (note != notes_.cend() && item &&
            !matchesFilter(*note, *item, term, missingOnly_->isChecked())) {
            const QSignalBlocker searchBlock(search_), pendingBlock(missingOnly_);
            search_->clear();
            missingOnly_->setChecked(false);
            summary += " · 已清除筛选，继续编辑当前条目";
        }
    }
    filterNotes();
    status(summary);
    if (!details.isEmpty())
        status_->setToolTip(details);
}
void Sidebar::exportNotes() {
    if (document_.isEmpty() || working_ || trash_)
        return;
    if (!unsaved_.isEmpty() && !retryDrafts()) {
        status("请先保存修订，再导出报告");
        return;
    }
    QSet<QString> selected;
    std::optional<QSet<QString>> visible;
    if (list_->property("filtered").toBool())
        visible.emplace();
    for (int row = 0; row < list_->count(); ++row) {
        const auto* item = list_->item(row);
        if (item->isHidden())
            continue;
        const auto id = item->data(Qt::UserRole).toString();
        if (visible)
            visible->insert(id);
        if (item->isSelected())
            selected.insert(id);
    }
    QList<Note> notes;
    for (const auto& n : db_.groupItems(document_, documentId_))
        if (n.end > n.start || (n.interrupted && n.end == n.start))
            notes << n;
    if (notes.isEmpty()) {
        status("请先完成一条录音");
        return;
    }
    settings_.sync();
    ExportDialog dialog(notes, selected, visible, settings_.value("exportFolder").toString(), this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    const auto prefs = dialog.preferences();
    if (!prefs.withAudio && std::any_of(dialog.notes().cbegin(), dialog.notes().cend(),
                                        [](const Note& n) { return n.end > n.start; })) {
        LocalLinks::registerPlayer(false);
        LocalLinks::rememberLibrary(db_.root());
    }
    const auto dest =
        QDir(prefs.directory)
            .filePath("语音批注-" + QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz"));
    working_ = true;
    display();
    status(QString("正在导出 %1 条批注…").arg(dialog.notes().size()));
    jobs_.exportNotes(dialog.notes(), dest, prefs.format, prefs.audioMode(),
                      [this, dest, prefs](bool ok, const QString& msg) {
                          working_ = false;
                          display();
                          status(ok ? "已导出到 " + QDir::toNativeSeparators(dest) : msg);
                          if (ok) {
                              prefs.save(settings_);
                              if (prefs.openFolder && !hiddenToTray_)
                                  QDesktopServices::openUrl(QUrl::fromLocalFile(dest));
                          }
                      });
}
bool Sidebar::nativeEvent(const QByteArray& type, void* ptr, qintptr* result) {
    auto* m = static_cast<MSG*>(ptr);
    if (m->message == restoreMessage && follower_) {
        restoreSidebar();
        *result = 0;
        return true;
    }
    if (m->message == WM_SYSCOMMAND && (m->wParam & 0xfff0) == SC_CLOSE && follower_) {
        hideToTray();
        *result = 0;
        return true;
    }
    if (m->message == WM_MOUSEACTIVATE && rail_) {
        auto* hit = childAt(mapFromGlobal(QCursor::pos()));
        if (rail_->isVisible() || hit == local_ || hit == global_) {
            *result = MA_NOACTIVATE;
            return true;
        }
    }
    if (follower_ && m->message == Follower::eventMessage) {
        follower_->dispatch(UINT(m->wParam), reinterpret_cast<HWND>(m->lParam));
        *result = 0;
        return true;
    }
    if (m->message == WM_HOTKEY && int(m->wParam) == globalShortcutId) {
        const auto foreground = GetAncestor(GetForegroundWindow(), GA_ROOT);
        if (globalShortcut_ && !hiddenToTray_ && !QApplication::activeModalWidget() &&
            (foreground == host_ || foreground == reinterpret_cast<HWND>(winId())))
            global_->click();
        *result = 0;
        return true;
    }
    if (m->message == WM_HOTKEY && int(m->wParam) == shortcutId_) {
        const bool editingShortcut =
            settingsPanel_ && settingsPanel_->captureRegisteredShortcut(shortcutMods_, shortcutKey_);
        if (!hiddenToTray_ && !editingShortcut && !QApplication::activeModalWidget() &&
            ((host_ && GetAncestor(GetForegroundWindow(), GA_ROOT) == host_) || pendingClip_ ||
             !clip_.isEmpty()))
            guard([this] { toggleClip(); });
        *result = 0;
        return true;
    }
    return QWidget::nativeEvent(type, ptr, result);
}
void Sidebar::closeEvent(QCloseEvent* e) {
    if (revision_ && !revision_->close()) {
        e->ignore();
        return;
    }
    try {
        finishRecording();
    } catch (const std::exception& ex) {
        status(QString::fromUtf8(ex.what()));
        e->ignore();
        return;
    }
    if (!unsaved_.isEmpty() && !retryDrafts()) {
        e->ignore();
        restoreSidebar();
        status("还有修订尚未写入磁盘，请重试保存或复制文字后再退出");
        return;
    }
    if (working_ || pendingClip_) {
        if (!exitingAfterJob_) {
            exitingAfterJob_ = true;
            if (working_)
                cancelBackground();
            if (!stoppedClip_.isEmpty()) {
                // Audio is already durable. Give the host time to return its selection on exit.
                QTimer::singleShot(5000, this, [this, id = stoppedClip_] {
                    if (exitingAfterJob_ && stoppedClip_ == id)
                        abandonPending();
                });
            }
            status("正在结束后台任务并退出…");
            exitTimer_.start();
        }
        e->ignore();
        return;
    }
    stopPlayback();
    e->accept();
    qApp->quit();
}
