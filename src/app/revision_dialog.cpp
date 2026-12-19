#include "revision_dialog.hpp"
#include "playback.hpp"
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScreen>
#include <QShortcut>
#include <QTextDocument>
#include <QVBoxLayout>
#include <QTextDocumentFragment>

RevisionDialog::RevisionDialog(const Note& note, bool fromOriginal, bool readOnly,
                               const QString& audioDirectory, Save save, QWidget* parent)
    : QDialog(parent), persist_(std::move(save)) {
    setObjectName("revisionDialog");
    setWindowFlag(Qt::WindowMaximizeButtonHint);
    setWindowTitle(readOnly ? "查看批注" : "修订批注");
    const auto work = parent->screen()->availableGeometry();
    setMinimumSize(QSize(520, 380).boundedTo(work.size()));
    resize(qMin(940, work.width() * 4 / 5), qMin(690, work.height() * 4 / 5));
    move(work.center() - rect().center());

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(24, 20, 24, 20);
    layout->setSpacing(12);
    auto* heading = new QHBoxLayout;
    auto* title = new QLabel(readOnly ? (fromOriginal ? "原始转写" : "人工修订")
                                      : (fromOriginal ? "从原始转写修订" : "编辑人工修订"));
    title->setObjectName("heading");
    heading->addWidget(title);
    heading->addStretch();
    auto* compare = new QPushButton(fromOriginal ? "对照现有修订" : "对照原稿");
    compare->setObjectName("compareText");
    compare->setCheckable(true);
    const auto reference = fromOriginal ? note.correction : note.raw;
    compare->setVisible(!reference.isEmpty());
    heading->addWidget(compare);
    layout->addLayout(heading);
    auto* source = new QLabel;
    source->setObjectName("muted");
    source->setTextFormat(Qt::PlainText);
    const auto origin = QFileInfo(note.document).fileName() + "   /   " +
                        (note.kind == "full" ? QString("全局录音") : note.location);
    source->setText(source->fontMetrics().elidedText(origin, Qt::ElideMiddle, width() - 70));
    source->setToolTip(Qt::convertFromPlainText(origin));
    layout->addWidget(source);

    auto* panes = new QHBoxLayout;
    panes->setSpacing(14);
    auto* referencePane = new QWidget;
    auto* column = new QVBoxLayout(referencePane);
    column->setContentsMargins(0, 0, 0, 0);
    column->addWidget(new QLabel(fromOriginal ? "当前人工修订 · 只读" : "原始转写 · 只读"));
    auto* original = new QPlainTextEdit(reference);
    original->setObjectName("revisionReference");
    original->setReadOnly(true);
    column->addWidget(original, 1);
    panes->addWidget(referencePane, 1);
    referencePane->hide();
    connect(compare, &QPushButton::toggled, referencePane, &QWidget::setVisible);
    auto* main = new QVBoxLayout;
    main->setSpacing(8);
    column->setSpacing(8);
    auto* draftLabel = new QLabel(readOnly ? "回收站 · 只读" : "修订稿");
    draftLabel->setObjectName("sectionTitle");
    main->addWidget(draftLabel);
    draft_ = new QPlainTextEdit;
    draft_->setObjectName("revisionDraft");
    draft_->setAccessibleName("修订稿");
    draft_->setReadOnly(readOnly);
    draft_->setPlaceholderText(readOnly ? "暂无内容" : "在这里写下修订意见…");
    draft_->setPlainText(fromOriginal ? note.raw : note.correction);
    draft_->document()->setModified(false);
    main->addWidget(draft_, 1);
    panes->addLayout(main, 1);
    layout->addLayout(panes, 1);
    auto* tools = new QHBoxLayout;
    if (note.end > note.start) {
        auto* play = new QPushButton("回听录音");
        auto* playback = new Playback;
        tools->addWidget(play);
        tools->addWidget(playback, 1);
        connect(play, &QPushButton::clicked, this, [=, first = note.start, last = note.end] {
            if (playback->active()) {
                playback->stop();
                play->setText("回听录音");
            } else {
                play->setText("停止回听");
                playback->start(audioDirectory, first, last);
            }
        });
        playback->onFinished = [this, play](const QString& error) {
            play->setText("回听录音");
            if (!error.isEmpty())
                status_->setText(error);
        };
    }
    tools->addStretch();
    auto* count = new QLabel;
    count->setObjectName("muted");
    auto countText = [this, count] {
        count->setText(QString("%1 字符").arg(draft_->document()->characterCount() - 1));
    };
    connect(draft_, &QPlainTextEdit::textChanged, this, countText);
    countText();
    tools->addWidget(count);
    layout->addLayout(tools);

    auto* footer = new QHBoxLayout;
    status_ = new QLabel;
    status_->setObjectName("revisionStatus");
    status_->setTextFormat(Qt::PlainText);
    status_->setWordWrap(true);
    const auto hint = fromOriginal && !note.correction.isNull()
                          ? tr("已有人工修订，保存后将替换它。原稿保留。")
                          : tr("Ctrl+S 保存并继续编辑，原稿保留。");
    status_->setText(readOnly ? tr("还原批注后可继续修订。") : hint);
    footer->addWidget(status_, 1);
    auto* close = new QPushButton("关闭");
    connect(close, &QPushButton::clicked, this, &RevisionDialog::reject);
    footer->addWidget(close);
    submit_ = new QPushButton("保存到人工修订");
    submit_->setObjectName("saveRevision");
    submit_->setToolTip("保存并关闭。按 Ctrl+S 保存并继续编辑");
    submit_->setVisible(!readOnly);
    footer->addWidget(submit_);
    layout->addLayout(footer);
    if (!readOnly) {
        connect(draft_->document(), &QTextDocument::modificationChanged, this,
                [this, hint](bool changed) {
                    status_->setText(changed ? tr("尚未保存  ·  Ctrl+S 保存") : hint);
                });
        connect(submit_, &QPushButton::clicked, this, [this] {
            if (saveRevision())
                accept();
        });
        new QShortcut(QKeySequence::Save, this, [this] { saveRevision(); });
    }
    for (auto* button : findChildren<QPushButton*>())
        button->setAutoDefault(false);
    setStyleSheet(
        "QPlainTextEdit{background:palette(base);border:1px solid palette(mid);border-radius:9px;"
        "padding:14px;font-size:17px;selection-background-color:#126c5f}"
        "QPlainTextEdit:focus{border-color:#198475}"
        "QPlainTextEdit#revisionReference{font-size:15px}"
        "QPushButton#compareText{padding:7px 15px;font-weight:600}"
        "QPushButton#saveRevision,QPushButton#compareText:checked{background:#126c5f;color:white;"
        "border:0;padding:8px 16px;font-weight:600}"
        "QPushButton#saveRevision:hover{background:#095548}");
    draft_->setFocus();
}

bool RevisionDialog::saveRevision() {
    if (draft_->isReadOnly())
        return false;
    try {
        persist_(draft_->toPlainText());
        draft_->document()->setModified(false);
        status_->setToolTip({});
        status_->setText("已保存到人工修订  ·  Ctrl+S 继续保存");
        return true;
    } catch (const std::exception& error) {
        status_->setText("未能保存，请重试或复制文字。");
        status_->setToolTip(QString::fromUtf8(error.what()));
        return false;
    }
}

void RevisionDialog::reject() {
    if (!draft_->isReadOnly() && draft_->document()->isModified()) {
        QMessageBox message(QMessageBox::Question, "修订尚未保存", "关闭前保存到人工修订吗？",
                            QMessageBox::NoButton, this);
        auto* save = message.addButton("保存", QMessageBox::AcceptRole);
        auto* discard = message.addButton("放弃修改", QMessageBox::DestructiveRole);
        message.addButton("继续编辑", QMessageBox::RejectRole);
        message.setDefaultButton(save);
        message.exec();
        if (message.clickedButton() != discard && (message.clickedButton() != save || !saveRevision()))
            return;
    }
    QDialog::reject();
}
