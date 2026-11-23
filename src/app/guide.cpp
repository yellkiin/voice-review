#include "guide.hpp"
#include <QFile>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QRegularExpression>
#include <QScreen>
#include <QShortcut>
#include <QSignalBlocker>
#include <QTextBrowser>
#include <QVBoxLayout>

GuideDialog::GuideDialog(QWidget* parent) : QDialog(parent) {
    setObjectName("usageGuide");
    setWindowTitle("使用帮助 · 语音批注");
    setAttribute(Qt::WA_DeleteOnClose);
    setAttribute(Qt::WA_QuitOnClose, false);

    QFile guide(":/guide/使用教程.md");
    if (guide.open(QIODevice::ReadOnly | QIODevice::Text)) {
        const auto markdown = QString::fromUtf8(guide.readAll());
        const QRegularExpression heading("^## ([^\\n]+)\\n<!-- ([a-z]+) -->\\n",
                                         QRegularExpression::MultilineOption);
        auto sections = heading.globalMatch(markdown);
        qsizetype start = 0;
        while (sections.hasNext()) {
            auto section = sections.next();
            if (!pages_.isEmpty())
                pages_.last().body = markdown.mid(start, section.capturedStart() - start).trimmed();
            pages_.append({section.captured(2), section.captured(1), {}});
            start = section.capturedEnd();
        }
        if (!pages_.isEmpty())
            pages_.last().body = markdown.mid(start).trimmed();
    }
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 14);
    layout->setSpacing(12);
    auto* title = new QLabel("使用帮助");
    title->setObjectName("heading");
    layout->addWidget(title);
    auto* columns = new QHBoxLayout;
    columns->setSpacing(14);
    layout->addLayout(columns, 1);
    auto* navigation = new QVBoxLayout;
    columns->addLayout(navigation);
    search_ = new QLineEdit;
    search_->setObjectName("guideSearch");
    search_->setPlaceholderText("搜索按钮或设置");
    search_->setAccessibleName("搜索教程");
    search_->setClearButtonEnabled(true);
    navigation->addWidget(search_);
    topics_ = new QListWidget;
    topics_->setObjectName("guideTopics");
    topics_->setAccessibleName("教程目录");
    topics_->setFixedWidth(164);
    navigation->addWidget(topics_);
    text_ = new QTextBrowser;
    text_->setObjectName("guideText");
    text_->setAccessibleName("教程内容");
    text_->setOpenExternalLinks(false);
    text_->setFrameShape(QFrame::NoFrame);
    text_->document()->setDocumentMargin(14);
    columns->addWidget(text_, 1);
    auto* footer = new QHBoxLayout;
    layout->addLayout(footer);
    progress_ = new QLabel;
    progress_->setObjectName("muted");
    footer->addWidget(progress_);
    footer->addStretch();
    back_ = new QPushButton("上一步");
    next_ = new QPushButton("下一步");
    auto* close = new QPushButton("关闭");
    back_->setObjectName("guideBack");
    next_->setObjectName("guideNext");
    for (auto* b : {back_, next_, close}) {
        b->setAutoDefault(false);
        footer->addWidget(b);
    }
    connect(search_, &QLineEdit::textChanged, this, &GuideDialog::filter);
    connect(topics_, &QListWidget::currentRowChanged, this, &GuideDialog::display);
    connect(back_, &QPushButton::clicked, this,
            [this] { topics_->setCurrentRow(topics_->currentRow() - 1); });
    connect(next_, &QPushButton::clicked, this,
            [this] { topics_->setCurrentRow(topics_->currentRow() + 1); });
    connect(close, &QPushButton::clicked, this, &QDialog::close);
    new QShortcut(QKeySequence::Find, this, [this] {
        search_->setFocus();
        search_->selectAll();
    });
    resize(QSize(730, 474).boundedTo(screen()->availableGeometry().size()));
    filter({});
}

void GuideDialog::openTopic(const QString& key) {
    if (key.isEmpty())
        return;
    search_->clear();
    for (int i = 0; i < topics_->count(); ++i) {
        if (pages_[topics_->item(i)->data(Qt::UserRole).toInt()].key == key) {
            topics_->setCurrentRow(i);
            return;
        }
    }
}

void GuideDialog::filter(const QString& input) {
    const auto term = input.trimmed();
    {
        QSignalBlocker block(topics_);
        topics_->clear();
        for (int i = 0; i < pages_.size(); ++i) {
            const auto& p = pages_[i];
            if (p.title.contains(term, Qt::CaseInsensitive) ||
                p.body.contains(term, Qt::CaseInsensitive)) {
                auto* item = new QListWidgetItem(p.title, topics_);
                item->setData(Qt::UserRole, i);
            }
        }
        topics_->setCurrentRow(topics_->count() ? 0 : -1);
    }
    display();
}

void GuideDialog::display() {
    const int row = topics_->currentRow();
    back_->setEnabled(row > 0);
    next_->setEnabled(row >= 0 && row + 1 < topics_->count());
    if (row < 0) {
        progress_->clear();
        text_->setPlainText("没有找到相关教程。试试“录音”“高亮”或“导出”。");
        return;
    }
    const auto& page = pages_[topics_->currentItem()->data(Qt::UserRole).toInt()];
    text_->setMarkdown("## " + page.title + "\n\n" + page.body);
    text_->moveCursor(QTextCursor::Start);
    const auto term = search_->text().trimmed();
    if (!term.isEmpty())
        text_->find(term);
    progress_->setText(QString("%1 / %2").arg(row + 1).arg(topics_->count()));
}
