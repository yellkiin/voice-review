#include "export_dialog.hpp"
#include "export_audio.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStandardPaths>
#include <QVBoxLayout>

namespace {
QString duration(qint64 samples) {
    const auto seconds = (samples + 8000) / 16000;
    if (!seconds)
        return "不足 1 秒";
    auto result =
        QString("%1:%2").arg(seconds / 60 % 60, 2, 10, QChar('0')).arg(seconds % 60, 2, 10, QChar('0'));
    if (seconds >= 3600)
        result.prepend(QString::number(seconds / 3600) + ':');
    return result;
}
} // namespace

ExportDialog::ExportDialog(const QList<Note>& notes, const QSet<QString>& selected,
                           const std::optional<QSet<QString>>& visible, const QString& directory,
                           QWidget* parent)
    : QDialog(parent) {
    setWindowTitle("导出报告");
    setObjectName("exportDialog");
    setMinimumWidth(410);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(20, 18, 20, 16);
    layout->setSpacing(9);
    auto* title = new QLabel(QFileInfo(notes.front().document).fileName());
    title->setObjectName("exportDocument");
    title->setToolTip(notes.front().document);
    title->setTextFormat(Qt::PlainText);
    title->setWordWrap(true);
    layout->addWidget(title);
    summary_ = new QLabel;
    summary_->setObjectName("exportSummary");
    summary_->setWordWrap(true);
    layout->addWidget(summary_);
    layout->addSpacing(5);

    scope_ = new QComboBox;
    scope_->setObjectName("exportScope");
    auto addScope = [&](const QString& name, const QString& key, const QSet<QString>* ids) {
        QList<Note> included;
        for (const auto& note : notes)
            if (!ids || ids->contains(note.id))
                included << note;
        if (!included.isEmpty()) {
            scope_->addItem(QString("%1（%2 条）").arg(name).arg(included.size()), key);
            scopes_.append(std::move(included));
        }
    };
    addScope("本文档全部", "all", nullptr);
    if (visible)
        addScope("筛选结果", "visible", &*visible);
    addScope("仅导出所选", "selected", &selected);
    if (selected.size() > 1 || visible)
        scope_->setCurrentIndex(scope_->count() - 1);
    format_ = new QComboBox;
    format_->setObjectName("exportFormat");
    format_->addItem("Markdown 和 Word", "both");
    format_->addItem("Markdown（.md）", "md");
    format_->addItem("Word（.docx）", "docx");
    auto* row = new QHBoxLayout;
    auto field = [&](const QString& label, QComboBox* input) {
        auto* column = new QVBoxLayout;
        auto* name = new QLabel(label);
        name->setBuddy(input);
        name->setObjectName("sectionTitle");
        input->setAccessibleName(label);
        column->addWidget(name);
        column->addWidget(input);
        row->addLayout(column, 1);
    };
    field("导出范围", scope_);
    field("报告格式", format_);
    layout->addLayout(row);
    clips_ = new QCheckBox("全局录音内的选区也另存为独立 WAV");
    clips_->setObjectName("exportClips");
    clips_->setChecked(true);
    layout->addWidget(clips_);
    connect(scope_, &QComboBox::currentIndexChanged, this, [this] { updateSummary(); });
    connect(clips_, &QCheckBox::toggled, this, [this] { updateSummary(); });
    updateSummary();

    layout->addSpacing(5);
    auto* label = new QLabel("保存到");
    label->setObjectName("sectionTitle");
    layout->addWidget(label);
    auto* path = new QHBoxLayout;
    auto folder = QDir(directory).exists() && !directory.isEmpty()
                      ? directory
                      : QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    directory_ = new QLineEdit(QDir::toNativeSeparators(folder));
    directory_->setObjectName("exportDirectory");
    directory_->setAccessibleName("保存到");
    label->setBuddy(directory_);
    path->addWidget(directory_, 1);
    auto* browse = new QPushButton("选择文件夹…");
    browse->setAutoDefault(false);
    connect(browse, &QPushButton::clicked, this, [this] {
        auto folder = QFileDialog::getExistingDirectory(this, "选择报告存放位置", this->directory());
        if (!folder.isEmpty())
            directory_->setText(QDir::toNativeSeparators(folder));
    });
    path->addWidget(browse);
    layout->addLayout(path);
    error_ = new QLabel;
    error_->setObjectName("exportError");
    error_->setWordWrap(true);
    error_->hide();
    layout->addWidget(error_);
    connect(directory_, &QLineEdit::textChanged, error_, &QLabel::hide);
    layout->addSpacing(6);
    auto* footer = new QHBoxLayout;
    open_ = new QCheckBox("导出后打开文件夹");
    open_->setObjectName("openAfterExport");
    open_->setChecked(true);
    footer->addWidget(open_);
    footer->addStretch();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    auto* submit = buttons->button(QDialogButtonBox::Save);
    submit->setObjectName("exportSubmit");
    submit->setText("导出");
    submit->setDefault(true);
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    connect(buttons, &QDialogButtonBox::accepted, this, &ExportDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    footer->addWidget(buttons);
    layout->addLayout(footer);
    setStyleSheet(
        "QLabel#exportDocument{font-size:17px;font-weight:600}"
        "QLabel#exportSummary{color:palette(text)}"
        "QLineEdit{background:palette(base);border:1px solid palette(mid);border-radius:6px;padding:6px}"
        "QLineEdit:focus{border-color:#198475}"
        "QPushButton#exportSubmit{background:#126c5f;color:white;padding:6px "
        "18px;border:0;font-weight:600}"
        "QPushButton#exportSubmit:hover{background:#095548}");
    resize(490, sizeHint().height());
}

const QList<Note>& ExportDialog::notes() const {
    return scopes_.at(scope_->currentIndex());
}
QString ExportDialog::format() const {
    return format_->currentData().toString();
}
bool ExportDialog::separateClips() const {
    return clips_->isEnabled() && clips_->isChecked();
}
bool ExportDialog::openFolder() const {
    return open_->isChecked();
}
QString ExportDialog::directory() const {
    return QDir::fromNativeSeparators(directory_->text().trimmed());
}
void ExportDialog::updateSummary() {
    const auto& included = notes();
    const ExportAudio coverage(included);
    qint64 samples = 0, files = 0;
    int missing = 0;
    bool anyCovered = false;
    for (const auto& note : included) {
        if (note.end == note.start) {
            ++missing;
            continue;
        }
        if (coverage.covered(note)) {
            anyCovered = true;
            if (!clips_->isChecked())
                continue;
        }
        const auto length = note.end - note.start;
        samples += length;
        files += 1 + (length - 1) / ExportAudio::volumeSamples;
    }
    clips_->setEnabled(anyCovered);
    clips_->setVisible(anyCovered);
    auto message = QString("%1 条批注").arg(included.size());
    if (files)
        message += QString("  ·  %1 个 WAV，合计 %2").arg(files).arg(duration(samples));
    if (missing)
        message += QString("  ·  %1 条音频不可用，仅导出文字").arg(missing);
    summary_->setText(message);
}
void ExportDialog::accept() {
    const QFileInfo dir(directory());
    if (!dir.isAbsolute() || !dir.isDir()) {
        error_->setText("请选择已有文件夹，或输入文件夹的完整路径。");
        error_->show();
        directory_->setFocus();
        return;
    }
    QDialog::accept();
}
