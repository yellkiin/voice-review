#include "sidebar.hpp"
#include "settings.hpp"
#include "guide.hpp"
#include "window_document.hpp"
#include <QShortcut>
#include "pdf/reader.hpp"
#include "host/highlights.hpp"
#include <QApplication>
#include <QCloseEvent>
#include <QCursor>
#include <QComboBox>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QDialog>
#include <QLabel>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QScrollArea>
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
#include <mmsystem.h>
#include <objbase.h>
#include <stdexcept>
#include <algorithm>

namespace {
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
    resize(336, 640);
    buildUi();
    QFile::remove(db_.root() + "/tmp/playback.wav");
    auto recover = [this] {
        for (const auto& r : db_.interruptedRecordings()) {
            if (r != recording_)
                db_.recover(r, voice::readableSamples(db_.audioDir(r).toStdWString()));
        }
        for (const auto& r : db_.emptyRecordings())
            if (r != recording_)
                db_.discardEmptyRecording(r);
    };
    guard(recover);
    menu_->addAction("重试恢复中断录音", this, [this, recover] {
        guard([&] {
            recover();
            refresh();
            status("已检查中断录音");
        });
    });
    auto handle = reinterpret_cast<HWND>(winId());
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
    connect(&clock_, &QTimer::timeout, this, [this] { guard([this] { tick(); }); });
    playbackEnd_.setSingleShot(true);
    playbackEnd_.setTimerType(Qt::PreciseTimer);
    connect(&playbackEnd_, &QTimer::timeout, this, [this] {
        display();
        if (showingPlaybackStatus_)
            status("回听结束");
    });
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
        document_ = docs_->currentData().toString();
        documentId_ = docs_->currentData(Qt::UserRole + 1).toString();
        refresh();
    } else
        display();
    updateControls();
}
Sidebar::~Sidebar() {
    if (pdf_) {
        pdf_->onWindowChanged = {};
        pdf_->onSelectionChanged = {};
        disconnect(pdf_, nullptr, this, nullptr);
        delete pdf_.data();
    }
    if (shortcutRegistered_)
        UnregisterHotKey(reinterpret_cast<HWND>(winId()), shortcutId_);
    PlaySoundW(nullptr, nullptr, 0);
    QFile::remove(db_.root() + "/tmp/playback.wav");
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
    status_->setText(s);
    status_->setToolTip(s);
    compactStatus_->setText(compactStatus_->fontMetrics().elidedText(s, Qt::ElideRight, 202));
    compactStatus_->setToolTip(s);
}
bool Sidebar::eventFilter(QObject* sender, QEvent* event) {
    if (event->type() == QEvent::MouseButtonPress &&
        static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton && !host_ && windowHandle()) {
        windowHandle()->startSystemMove();
        return true;
    }
    return QWidget::eventFilter(sender, event);
}
void Sidebar::buildUi() {
    QApplication::setStyle(QStyleFactory::create("Fusion"));
    auto* outer = new QVBoxLayout(this);
    outer->setSizeConstraint(QLayout::SetNoConstraint);
    outer->setContentsMargins(0, 0, 0, 0);
    body_ = new QWidget;
    outer->addWidget(body_);
    auto* bounds = new QVBoxLayout(body_);
    bounds->setContentsMargins(14, 12, 14, 10);
    bounds->setSpacing(7);
    auto* top = new QHBoxLayout;
    auto* heading = new QLabel("语音批注");
    heading->setObjectName("heading");
    heading->installEventFilter(this);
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
    menu_ = new QMenu(this);
    auto* more = new QToolButton;
    more->setText("更多");
    more->setMenu(menu_);
    more->setPopupMode(QToolButton::InstantPopup);
    bounds->addLayout(top);
    auto run = [this](auto f) { return [this, f] { guard([this, f] { (this->*f)(); }); }; };
    menu_->addAction("绑定已打开的窗口…", this, run(&Sidebar::chooseWindow));
    file_ = new QLabel("打开文件或绑定正在编辑的窗口");
    file_->setObjectName("muted");
    labelText(file_);
    bounds->addWidget(file_);
    docs_ = new QComboBox;
    docs_->setAccessibleName("已审阅文档");
    docs_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    auto* files = new QHBoxLayout;
    files->addWidget(docs_, 1);
    auto* open = button("打开", files);
    connect(open, &QPushButton::clicked, this, run(&Sidebar::chooseFile));
    files->addWidget(more);
    bounds->addLayout(files);
    connect(docs_, &QComboBox::activated, this, [this](int i) {
        if (!recording_.isEmpty()) {
            status("请先结束当前录音，再切换文档");
            loadDocumentGroups();
            return;
        }
        ++selectionGeneration_;
        opening_.clear();
        openTimer_.stop();
        document_ = docs_->itemData(i).toString();
        documentId_ = docs_->itemData(i, Qt::UserRole + 1).toString();
        sourceBound_ = false;
        host_ = nullptr;
        frozen_.reset();
        selectionPopup_->hide();
        follower_->attach(nullptr);
        refresh();
        selection_->setText("打开文件或绑定窗口后可添加新录音");
    });
    auto* row = new QHBoxLayout;
    global_ = button("开始全局录音", row);
    global_->setFocusPolicy(Qt::TabFocus);
    time_ = new QLabel("00:00");
    time_->setObjectName("time");
    row->addStretch();
    row->addWidget(time_);
    bounds->addLayout(row);
    connect(global_, &QPushButton::clicked, this, run(&Sidebar::startGlobal));
    selection_ = new QLabel("在原软件中选取文字或单元格");
    labelText(selection_);
    selection_->setObjectName("muted");
    selection_->setMaximumHeight(44);
    bounds->addWidget(selection_);
    local_ = button("开始选区批注", bounds);
    local_->setFocusPolicy(Qt::TabFocus);
    local_->setObjectName("primary");
    connect(local_, &QPushButton::clicked, this, run(&Sidebar::toggleClip));
    list_ = new QListWidget;
    list_->setAccessibleName("批注列表");
    list_->setMinimumHeight(45);
    bounds->addWidget(list_, 2);
    connect(list_, &QListWidget::currentRowChanged, this, [this] {
        if (!editingView_)
            display();
    });
    quote_ = new QLabel;
    labelText(quote_);
    quote_->setObjectName("quote");
    quote_->setMaximumHeight(52);
    bounds->addWidget(quote_);
    auto* actions = new QHBoxLayout;
    play_ = button("回听", actions);
    asr_ = button("转文字", actions);
    auto* find = button("定位原文", actions);
    bounds->addLayout(actions);
    connect(play_, &QPushButton::clicked, this, run(&Sidebar::play));
    connect(asr_, &QPushButton::clicked, this, run(&Sidebar::transcribe));
    connect(find, &QPushButton::clicked, this, run(&Sidebar::goTo));
    bounds->addWidget(new QLabel("原始转写"));
    auto* area = new QScrollArea;
    area->setObjectName("transcriptPane");
    area->setWidgetResizable(true);
    area->setMaximumHeight(85);
    area->setMinimumHeight(28);
    raw_ = new QLabel;
    labelText(raw_);
    raw_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    area->setWidget(raw_);
    bounds->addWidget(area, 1);
    bounds->addWidget(new QLabel("人工修订"));
    correction_ = new QTextEdit;
    correction_->setAcceptRichText(false);
    correction_->setAccessibleName("人工修订");
    correction_->setPlaceholderText("写下或校正这条意见…");
    correction_->setMinimumHeight(48);
    bounds->addWidget(correction_, 1);
    connect(correction_, &QTextEdit::textChanged, this, [this] {
        if (!editingView_ && !selected_.isEmpty())
            guard([this] { db_.correct(selected_, correction_->toPlainText()); });
    });
    auto* bottom = new QHBoxLayout;
    auto* exp = button("导出报告…", bottom);
    bounds->addLayout(bottom);
    connect(exp, &QPushButton::clicked, this, run(&Sidebar::exportNotes));
    status_ = new QLabel("就绪");
    labelText(status_);
    status_->setObjectName("muted");
    status_->setMaximumHeight(48);
    bounds->addWidget(status_);
    menu_->addAction("取消后台任务", this, [this] {
        if (preparingPlayback_) {
            stopPlayback();
            status("回听已取消");
        }
        if (working_) {
            jobs_.cancel();
            status("正在取消…");
        }
    });
    menu_->addAction("读取当前选区", this, [this] { requestSelection(); });
    menu_->addAction("收起贴边栏", this, [this] {
        if (follower_)
            follower_->fold();
    });
    menu_->addSeparator();
    copyTranscript_ = menu_->addAction("原稿复制到修订稿", this, [this] {
        auto n = current();
        if (!n || n->raw.isEmpty() || trash_)
            return;
        auto cursor = correction_->textCursor();
        cursor.select(QTextCursor::Document);
        cursor.insertText(n->raw);
        correction_->setTextCursor(cursor);
    });
    menu_->addAction("查看历次转写", this, [this] {
        if (auto n = current()) {
            auto history = db_.transcriptHistory(n->id);
            QMessageBox::information(this, "机器原稿记录",
                                     history.isEmpty() ? "尚未转写" : history.join("\n\n"));
        }
    });
    menu_->addAction("重新绑定当前选区", this, run(&Sidebar::rebind));
    menu_->addAction("在编辑器中查看候选位置…", this, [this] {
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
    menu_->addAction("删除这条批注", this, [this] { guard([this] { changeNote(false); }); });
    menu_->addAction("查看／离开回收站", this, [this] {
        trash_ = !trash_;
        refresh();
    });
    menu_->addAction("还原这条批注", this, [this] { guard([this] { changeNote(true); }); });
    menu_->addSeparator();
    menu_->addAction("退出语音批注", this, &QWidget::close);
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
    compactStatus_->installEventFilter(this);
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
    tm->addAction("显示批注栏", this, [this] {
        show();
        follower_->align(true);
        raise();
    });
    tm->addAction("结束录音", this, run(&Sidebar::finishRecording));
    tm->addAction("退出", this, [this] { close(); });
    tray_->setContextMenu(tm);
    tray_->show();
    connect(tray_, &QSystemTrayIcon::activated, this, [this](auto r) {
        if (r == QSystemTrayIcon::Trigger) {
            show();
            follower_->align(true);
        }
    });
    applyTheme();
    connect(qApp->styleHints(), &QStyleHints::colorSchemeChanged, this, [this] { applyTheme(); });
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
    const QString bg = dark ? "#1C222C" : "#F7F8FB", surface = dark ? "#252D39" : "#FFFFFF",
                  line = dark ? "#3B4757" : "#D6DDE7";
    const QString ink = dark ? "#E7EDF6" : "#1C2B40", muted = dark ? "#AAB8CB" : "#53667D",
                  selected = dark ? "#344D73" : "#E4EDFF";
    auto pal = qApp->palette();
    pal.setColor(QPalette::Window, QColor(bg));
    pal.setColor(QPalette::Base, QColor(surface));
    pal.setColor(QPalette::Text, QColor(ink));
    pal.setColor(QPalette::WindowText, QColor(ink));
    pal.setColor(QPalette::ButtonText, QColor(ink));
    pal.setColor(QPalette::Button, QColor(surface));
    pal.setColor(QPalette::Highlight, QColor("#235FC9"));
    pal.setColor(QPalette::HighlightedText, Qt::white);
    qApp->setPalette(pal);
    setStyleSheet(
        QString("QWidget{font-family:'Microsoft YaHei UI';font-size:13px;color:%1} "
                "QLabel#heading{font-size:21px;font-weight:700} QLabel#muted{color:%2;font-size:12px} "
                "QLabel#time{font-family:Consolas;font-size:16px;font-weight:600;color:%2} "
                "QLabel#quote{border-left:3px solid #6290E3;padding:3px 8px;color:%2} "
                "QPushButton,QToolButton,QComboBox{background:%3;border:1px solid "
                "%4;border-radius:6px;padding:5px 8px} "
                "QToolButton::menu-indicator{image:none;width:0px} "
                "QPushButton:hover,QToolButton:hover{border-color:#7297D3} "
                "QWidget#readingToolbar{background:%3;border:1px solid %4;} "
                "QPushButton#compactClip{background:#245BCC;color:white;border-color:#245BCC;font-"
                "weight:600} "
                "QPushButton[recording=true]{background:#a93441;color:white;border-color:#a93441} "
                "QPushButton#compactClip[recording=true]{background:#a93441;border-color:#a93441} "
                "QPushButton#primary{color:white;background:#245BCC;border:1px solid "
                "#245BCC;padding:7px;font-weight:600} "
                "QPushButton:disabled,QPushButton#primary:disabled{color:%2;background:%5;border:1px "
                "solid %4} "
                "QListWidget,QTextEdit,QScrollArea{background:%3;border:1px solid "
                "%4;border-radius:6px;padding:4px} "
                "QScrollArea#transcriptPane QLabel{background:%3} QListWidget::item{padding:5px 4px} "
                "QListWidget::item:selected{background:%5;color:%1;border-radius:4px} "
                "QPushButton:focus,QToolButton:focus,QTextEdit:focus{border-color:#4779CB}")
            .arg(ink, muted, surface, line, selected));
}
void Sidebar::chooseFile() {
    auto file = QFileDialog::getOpenFileName(
        this, "打开审阅文件", {},
        "审阅文件 (*.pdf *.docx *.doc *.xlsx *.xls *.pptx *.ppt *.m *.py "
        "*.md *.markdown *.cpp *.cc *.cxx *.h *.hh *.hpp *.hxx *.c *.txt);;所有文件 (*)");
    if (!file.isEmpty())
        openFile(file);
}
void Sidebar::openFile(const QString& file) {
    if (!recording_.isEmpty()) {
        status("请先结束当前录音");
        return;
    }
    auto p = normal(file);
    auto ext = QFileInfo(p).suffix().toLower();
    if (ext == "pdf") {
        auto reader = std::make_unique<PdfReader>(p);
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
            if (IsIconic(window))
                hide();
            else {
                if (GetForegroundWindow() == window)
                    show();
                follower_->align();
            }
        };
        connect(pdf_, &QObject::destroyed, this, [this, window] {
            if (host_ == window) {
                closeSource();
                show();
            }
        });
        pdf_->show();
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
    if (code.contains(ext)) {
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
    ++selectionGeneration_;
    host_ = nullptr;
    frozen_.reset();
    follower_->attach(nullptr);
    document_ = p;
    documentId_ = Store::fileIdentity(p);
    sourceBound_ = !documentId_.isEmpty();
    opening_ = p;
    waitingForCode_ = false;
    openTimer_.start(250);
    refresh();
    status("正在等待文档窗口…");
    QTimer::singleShot(15000, this, [this, p, gen = selectionGeneration_] {
        if (opening_ == p && gen == selectionGeneration_) {
            if (waitingForCode_) {
                status("请重新加载 VS Code 窗口，侧栏会自动连接这份文件");
                return;
            }
            opening_.clear();
            openTimer_.stop();
            status("请从“更多”绑定已打开的窗口");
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
void Sidebar::bind(HWND w) {
    ++selectionGeneration_;
    frozen_.reset();
    host_ = w;
    follower_->attach(w);
    syncHighlights();
    gestureTimer_.start();
    updateControls();
}
void Sidebar::foreground(HWND w) {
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
        show();
        follower_->align();
        selectionTimer_.start();
        return;
    }
    if (host_) {
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (pid != GetCurrentProcessId()) {
            selectionPopup_->hide();
            if (!IsWindow(host_))
                closeSource();
            else
                hide();
        }
    }
}
void Sidebar::closeSource() {
    ++selectionGeneration_;
    host_ = nullptr;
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
std::function<std::optional<voice::Selection>()> Sidebar::selectionReader(HWND window,
                                                                          bool identifyDocument) {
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
    if (host_ && sourceBound_ && documentId_ == Store::fileIdentity(document_)) {
        for (const auto& n : db_.groupItems(document_, documentId_)) {
            if (n.kind == "clip" && !n.token.isEmpty() && n.anchorState != "原文已删除")
                marks.push_back({n.document.toStdWString(), n.host.toStdWString(),
                                 n.location.toStdWString(), n.quote.toStdWString(),
                                 n.token.toStdWString()});
        }
    }
    bool localPdf = pdf_ && reinterpret_cast<HWND>(pdf_->winId()) == host_;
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
    auto read = selectionReader(window, document_.isEmpty() || (!forClip && recording_.isEmpty()));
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
                if (a.host_ == window && a.selectionGeneration_ == gen) {
                    if (s && !s->path.empty() &&
                        (a.document_.isEmpty() ||
                         (a.recording_.isEmpty() && !same(a.document_, q(s->path))))) {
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
                            a.file_->setText(QFileInfo(a.document_).fileName());
                            if (a.rail_->isVisible() && !a.pendingClip_ && a.clip_.isEmpty()) {
                                const auto preview = q(s->quote).simplified();
                                a.compactStatus_->setText(a.compactStatus_->fontMetrics().elidedText(
                                    preview, Qt::ElideRight, 202));
                                a.compactStatus_->setToolTip(a.selection_->text());
                            }
                            if (forClip && a.pendingClip_ && action == a.operation_) {
                                a.guard([&] { a.accepted(*s); });
                            } else if (!a.pendingClip_ && a.clip_.isEmpty() && !a.rail_->isVisible() &&
                                       GetForegroundWindow() == window) {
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
                                a.abandonPending();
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
                                : QStringLiteral("请选择原文");
                        a.selection_->setText(hint);
                        if (forClip) {
                            a.abandonPending();
                            a.status(codeUnavailable || error.isEmpty() ? hint : error);
                        }
                        if (codeUnavailable && !a.codeSetupAttempted_)
                            a.installCodeBridge();
                    }
                }
                if (forClip && a.pendingClip_ && action == a.operation_ &&
                    a.selectionGeneration_ != gen) {
                    a.abandonPending();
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
    bool running = !recording_.isEmpty();
    global_->setText(checkingGlobal_ ? "正在读取文档…"
                                     : (full_.isEmpty() ? "开始全局录音" : "结束全局录音"));
    global_->setEnabled(!checkingGlobal_ &&
                        (!full_.isEmpty() || (host_ && (sourceBound_ || document_.isEmpty()))));
    local_->setText(pendingClip_ || !clip_.isEmpty() ? "结束这条批注" : "开始选区批注");
    local_->setEnabled((host_ && (sourceBound_ || document_.isEmpty())) || pendingClip_ ||
                       !clip_.isEmpty());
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
}
void Sidebar::syncToolbar() {
    auto sync = [](QPushButton* small, QPushButton* full, bool active, const QString& text) {
        small->setText(text);
        small->setToolTip(full->text());
        small->setAccessibleName(full->text());
        small->setEnabled(full->isEnabled());
        if (small->property("recording").toBool() != active) {
            small->setProperty("recording", active);
            small->style()->unpolish(small);
            small->style()->polish(small);
        }
    };
    sync(compactGlobal_, global_, !full_.isEmpty(),
         checkingGlobal_ ? "连接中" : (full_.isEmpty() ? "全局录音" : "结束全局"));
    bool active = pendingClip_ || !clip_.isEmpty();
    sync(compactClip_, local_, active, active ? "结束选区" : "选区批注");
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
        return g.path == document_ && g.fileId == documentId_;
    };
    if (!document_.isEmpty() && std::none_of(groups.begin(), groups.end(), chosen))
        groups.prepend({document_, documentId_, 0,
                        !documentId_.isEmpty() && documentId_ == Store::fileIdentity(document_)});
    QSet<QString> historicalPaths;
    for (const auto& group : groups)
        if (!group.current)
            historicalPaths.insert(group.path);
    int selected = -1;
    for (const auto& g : groups) {
        auto text = QFileInfo(g.path).fileName();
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
void Sidebar::refresh(const QString& prefer) {
    editingView_ = true;
    auto old = prefer.isEmpty() ? selected_ : prefer;
    if (!document_.isEmpty()) {
        loadDocumentGroups();
        file_->setVisible(trash_);
        file_->setText(trash_ ? "回收站" : "当前文档");
        docs_->setToolTip(document_);
    } else
        docs_->setCurrentIndex(-1);
    list_->clear();
    int row = -1;
    for (const auto& n : db_.groupItems(document_, documentId_, trash_)) {
        auto title = n.kind == "full" ? QString("全局录音") : n.location + "  " + n.quote.left(28);
        if (sourceBound_ && !trash_ && n.kind == "clip" && n.token.isEmpty() &&
            (n.host == "Microsoft Word" || n.host == "Microsoft Excel" ||
             n.host == "Microsoft PowerPoint" || n.host == "VS Code"))
            title += " · 待绑定高亮";
        if (n.interrupted)
            title += " · 已中断";
        auto* item = new QListWidgetItem(ts(n.start) + "   " + title, list_);
        item->setData(Qt::UserRole, n.id);
        if (n.id == old)
            row = list_->count() - 1;
    }
    list_->setCurrentRow(row >= 0 ? row : list_->count() - 1);
    editingView_ = false;
    display();
    updateControls();
    syncHighlights();
}
std::optional<Note> Sidebar::current() const {
    if (!list_->currentItem())
        return {};
    auto selected = list_->currentItem()->data(Qt::UserRole).toString();
    for (const auto& n : db_.groupItems(document_, documentId_, trash_))
        if (n.id == selected)
            return n;
    return {};
}
void Sidebar::display() {
    bool before = editingView_;
    editingView_ = true;
    auto n = current();
    const auto id = n ? n->id : QString();
    if (selected_ != id && (preparingPlayback_ || playbackEnd_.isActive())) {
        stopPlayback();
        if (showingPlaybackStatus_)
            status("回听已停止");
    }
    quote_->setText(n ? (n->kind == "full" ? "全局审阅" : n->quote.left(250)) : QString());
    raw_->setText(n && !n->raw.isEmpty() ? n->raw : "尚未转写");
    const auto revision = n ? n->correction : QString();
    if (selected_ != id || correction_->toPlainText() != revision)
        correction_->setPlainText(revision);
    selected_ = id;
    correction_->setEnabled(n.has_value() && !trash_);
    copyTranscript_->setEnabled(n && !n->raw.isEmpty() && !trash_);
    play_->setEnabled(n && n->end > n->start);
    play_->setText(preparingPlayback_ ? "取消回听" : (playbackEnd_.isActive() ? "停止回听" : "回听"));
    asr_->setEnabled(!working_ && n && n->end > n->start && !trash_);
    editingView_ = before;
}
void Sidebar::startGlobal() {
    if (checkingGlobal_)
        return;
    if (!full_.isEmpty()) {
        if (clip_.isEmpty() && !pendingClip_)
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
    if (pdf_ && reinterpret_cast<HWND>(pdf_->winId()) == host_) {
        beginGlobal(start);
        return;
    }
    checkingGlobal_ = true;
    updateControls();
    status("正在读取当前文档");
    auto window = host_;
    auto session = recording_;
    auto opened = document_;
    QPointer<Sidebar> view(this);
    QThreadPool::globalInstance()->start([view, window, session, opened, start] {
        QString path, error;
        try {
            path = q(voice::documentPath(window));
        } catch (const std::exception& ex) {
            error = QString::fromUtf8(ex.what());
        }
        QMetaObject::invokeMethod(
            qApp,
            [view, window, session, opened, start, path, error] {
                if (!view)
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
        if (stopAt_ < 0) {
            stopAt_ = recording_.isEmpty() ? 0 : recorder_.mark();
            status("已记下结束位置");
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
void Sidebar::abandonPending() {
    if (!pendingClip_)
        return;
    pendingClip_ = false;
    ++operation_;
    if (full_.isEmpty() && !recording_.isEmpty()) {
        auto id = recording_;
        db_.closeRecording(id, recorder_.stop());
        recording_.clear();
        db_.discardEmptyRecording(id);
    }
    updateControls();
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
    if (recording_.isEmpty())
        return;
    if (pendingClip_)
        abandonPending();
    if (recording_.isEmpty())
        return;
    auto r = recording_, last = clip_;
    auto e = recorder_.position();
    if (!clip_.isEmpty())
        db_.requestEnd(clip_, e);
    if (!full_.isEmpty())
        db_.requestEnd(full_, e);
    auto committed = recorder_.stop();
    if (!clip_.isEmpty())
        db_.finish(clip_, qMin<qint64>(e, committed));
    if (!full_.isEmpty())
        db_.finish(full_, qMin<qint64>(e, committed));
    db_.closeRecording(r, committed);
    clip_.clear();
    full_.clear();
    recording_.clear();
    stopAt_ = -1;
    status("录音已保存");
    refresh(last.isEmpty() ? r : last);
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
    if (preparingPlayback_)
        playbackCancel_.request_stop();
    if (playbackEnd_.isActive()) {
        playbackEnd_.stop();
        PlaySoundW(nullptr, nullptr, 0);
        play_->setText("回听");
    }
}
void Sidebar::play() {
    if (preparingPlayback_ || playbackEnd_.isActive()) {
        stopPlayback();
        status("回听已停止");
        return;
    }
    auto n = current();
    if (!n || n->end <= n->start)
        return;
    QDir().mkpath(db_.root() + "/tmp");
    auto file = db_.root() + "/tmp/playback.wav";
    PlaySoundW(nullptr, nullptr, 0);
    preparingPlayback_ = true;
    playbackCancel_ = std::stop_source{};
    play_->setText("取消回听");
    status("正在准备回听…", true);
    QPointer<Sidebar> view(this);
    auto directory = db_.audioDir(n->recording);
    QThreadPool::globalInstance()->start(
        [view, file, directory, note = *n, cancel = playbackCancel_.get_token()] {
            QString error;
            try {
                voice::renderWave(directory.toStdWString(), note.start, note.end, file.toStdWString(),
                                  cancel);
            } catch (const std::exception& ex) {
                error = QString::fromUtf8(ex.what());
            }
            QMetaObject::invokeMethod(
                qApp,
                [view, file, note, error, cancel] {
                    if (!view)
                        return;
                    view->preparingPlayback_ = false;
                    view->play_->setText("回听");
                    if (view->closeAfterPlayback_) {
                        view->closeAfterPlayback_ = false;
                        view->close();
                        return;
                    }
                    if (view->selected_ != note.id || cancel.stop_requested())
                        return;
                    if (!error.isEmpty()) {
                        view->status(error);
                        return;
                    }
                    if (PlaySoundW(file.toStdWString().c_str(), nullptr,
                                   SND_FILENAME | SND_ASYNC | SND_NODEFAULT)) {
                        view->playbackEnd_.start(int((note.end - note.start + 15) / 16));
                        view->play_->setText("停止回听");
                        view->status("正在回听 " + ts(note.end - note.start), true);
                    } else
                        view->status("播放设备不可用");
                },
                Qt::QueuedConnection);
        });
}
void Sidebar::changeNote(bool restore) {
    auto n = current();
    if (!n || n->end < 0)
        return;
    db_.trash(n->id, !restore);
    refresh();
    status(restore ? "批注已还原" : "批注已移入回收站");
}
void Sidebar::goTo() {
    auto n = current();
    if (!n)
        return;
    if (n->token.isEmpty() || !host_ || !checkSource()) {
        status("创建时的位置 · " + n->location + "，可在原软件中重新选取并绑定");
        return;
    }
    voice::Selection s{n->document.toStdWString(), n->host.toStdWString(), n->location.toStdWString(),
                       n->quote.toStdWString(), n->token.toStdWString()};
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
    const int nextId = shortcutId_ == 1 ? 2 : 1;
    if (!RegisterHotKey(window, nextId, mods | MOD_NOREPEAT, key))
        return "这个快捷键已被占用，请换一个组合";
    if (shortcutRegistered_)
        UnregisterHotKey(window, shortcutId_);
    shortcutRegistered_ = true;
    shortcutId_ = nextId;
    shortcutMods_ = mods;
    shortcutKey_ = key;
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
                            [this] { setup("SetKey", {}); }, [this] { installCodeBridge(); },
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
    jobs_.settings(action, model, [this, model, local](bool ok, const QString& msg) {
        working_ = false;
        display();
        settingsStatus(
            ok ? (local ? QString("%1 模型已就绪，可以离线转写").arg(model) : "DeepSeek 密钥已保存")
               : msg);
    });
}

void Sidebar::transcribe() {
    auto n = current();
    if (!n || n->end <= n->start || working_)
        return;
    QStringList choices = {"本地免费", "DeepSeek 云端"};
    bool ok = false;
    auto choice =
        QInputDialog::getItem(this, "转文字", "本条录音使用", choices,
                              settings_.value("provider", "local") == "local" ? 0 : 1, false, &ok);
    if (!ok)
        return;
    QString provider = choice == choices.front() ? "local" : "deepseek";
    working_ = true;
    display();
    status("正在转写 " + ts(n->end - n->start) + "…");
    jobs_.transcribe(*n, provider, settings_.value("model", "base").toString(),
                     [this, id = n->id, provider](bool ok, const QString& result) {
                         working_ = false;
                         guard([&] {
                             if (ok) {
                                 db_.addTranscript(id, result, provider);
                                 if (provider == "deepseek") {
                                     QDir dir(db_.root() + "/jobs");
                                     auto checkpoint = id + "-deepseek.json";
                                     for (const auto& file : dir.entryList(
                                              {checkpoint, checkpoint + ".part-*"}, QDir::Files))
                                         dir.remove(file);
                                 }
                             }
                             display();
                             status(ok ? "转写已保存" : result);
                         });
                     });
}
void Sidebar::exportNotes() {
    if (document_.isEmpty() || working_)
        return;
    QList<Note> notes;
    for (const auto& n : db_.groupItems(document_, documentId_))
        if (n.end > n.start)
            notes << n;
    if (notes.isEmpty()) {
        status("请先完成一条录音");
        return;
    }
    bool ok = false;
    QStringList scopes = {"本文档全部批注", "当前选中的批注"};
    auto scope = QInputDialog::getItem(this, "导出范围", "包含哪些录音", scopes, 0, false, &ok);
    if (!ok)
        return;
    if (scope == scopes.back()) {
        auto n = current();
        if (!n || n->end <= n->start)
            return;
        notes = {*n};
    }
    QStringList formats = {"Markdown 和 Word", "Markdown", "Word"};
    auto format = QInputDialog::getItem(this, "导出格式", "报告格式", formats, 0, false, &ok);
    if (!ok)
        return;
    bool clipFiles = true;
    if (scope == scopes.front() &&
        std::any_of(notes.begin(), notes.end(), [](const Note& n) { return n.kind == "full"; }) &&
        notes.size() > 1)
        clipFiles =
            QMessageBox::question(this, "音频附件", "除整场录音外，也为每条批注生成独立的声音文件？") ==
            QMessageBox::Yes;
    auto parent = QFileDialog::getExistingDirectory(this, "选择报告存放位置");
    if (parent.isEmpty())
        return;
    auto dest = QDir(parent).filePath("语音批注-" +
                                      QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz"));
    working_ = true;
    display();
    status("正在导出报告与原声…");
    jobs_.exportNotes(notes, dest,
                      format == formats[0]   ? "both"
                      : format == formats[1] ? "md"
                                             : "docx",
                      clipFiles, [this, dest](bool ok, auto msg) {
                          working_ = false;
                          display();
                          status(ok ? "已导出到 " + dest : msg);
                          if (ok)
                              QDesktopServices::openUrl(QUrl::fromLocalFile(dest));
                      });
}
bool Sidebar::nativeEvent(const QByteArray& type, void* ptr, qintptr* result) {
    auto* m = static_cast<MSG*>(ptr);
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
    if (m->message == WM_HOTKEY && int(m->wParam) == shortcutId_) {
        const bool editingShortcut =
            settingsPanel_ && settingsPanel_->captureRegisteredShortcut(shortcutMods_, shortcutKey_);
        if (!editingShortcut && !QApplication::activeModalWidget() &&
            ((host_ && GetAncestor(GetForegroundWindow(), GA_ROOT) == host_) || pendingClip_ ||
             !clip_.isEmpty()))
            guard([this] { toggleClip(); });
        *result = 0;
        return true;
    }
    return QWidget::nativeEvent(type, ptr, result);
}
void Sidebar::closeEvent(QCloseEvent* e) {
    if (working_) {
        status("后台任务正在运行，完成后可退出");
        e->ignore();
        return;
    }
    if (preparingPlayback_) {
        closeAfterPlayback_ = true;
        stopPlayback();
        e->ignore();
        return;
    }
    if (!recording_.isEmpty()) {
        try {
            finishRecording();
        } catch (const std::exception& ex) {
            status(QString::fromUtf8(ex.what()));
            e->ignore();
            return;
        }
    }
    e->accept();
    qApp->quit();
}
