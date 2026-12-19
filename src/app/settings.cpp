#include "settings.hpp"
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QHBoxLayout>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QRegularExpression>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QShortcut>
#include <QTabWidget>
#include <QVBoxLayout>
#include <windows.h>
#include <algorithm>

namespace {
QVBoxLayout* page(QTabWidget* tabs, const QString& name) {
    auto* scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* widget = new QWidget;
    widget->setObjectName("settingsPage");
    auto* layout = new QVBoxLayout(widget);
    layout->setContentsMargins(20, 17, 20, 17);
    layout->setSpacing(7);
    scroll->setWidget(widget);
    tabs->addTab(scroll, name);
    return layout;
}
QLabel* hint(QVBoxLayout* layout, const QString& text) {
    auto* label = new QLabel(text);
    label->setObjectName("muted");
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    layout->addWidget(label);
    return label;
}
QHBoxLayout* field(QVBoxLayout* layout, const QString& title, QWidget* input) {
    auto* label = new QLabel(title);
    label->setObjectName("settingsField");
    label->setBuddy(input);
    if (!qobject_cast<QPushButton*>(input))
        input->setAccessibleName(title);
    layout->addWidget(label);
    auto* row = new QHBoxLayout;
    row->setSpacing(8);
    row->addWidget(input, 1);
    layout->addLayout(row);
    return row;
}
QComboBox* choices(QSettings& prefs, const QString& key,
                   std::initializer_list<std::pair<QString, QString>> items) {
    auto* combo = new QComboBox;
    combo->setObjectName(key);
    for (const auto& [title, value] : items)
        combo->addItem(title, value);
    combo->setCurrentIndex(std::max(0, combo->findData(prefs.value(key))));
    combo->setProperty("initialValue", combo->currentData());
    return combo;
}
QPushButton* action(const QString& name, const QString& title) {
    auto* button = new QPushButton(title);
    button->setObjectName(name);
    button->setAutoDefault(false);
    return button;
}
QKeySequence keySequence(unsigned mods, unsigned key) {
    Qt::KeyboardModifiers qtMods;
    if (mods & MOD_CONTROL)
        qtMods |= Qt::ControlModifier;
    if (mods & MOD_ALT)
        qtMods |= Qt::AltModifier;
    if (mods & MOD_SHIFT)
        qtMods |= Qt::ShiftModifier;
    return QKeyCombination(qtMods, Qt::Key(key));
}
} // namespace

QComboBox* SettingsDialog::localModels(QSettings& preferences) {
    return choices(preferences, "model",
                   {{"Base · 轻量", "base"},
                    {"Small · 标准", "small"},
                    {"Turbo · 精细识别", "large-v3-turbo-q5_0"}});
}

SettingsDialog::SettingsDialog(QSettings& preferences, SettingsActions actions, unsigned shortcutMods,
                               unsigned shortcutKey, QWidget* parent)
    : QDialog(parent), preferences_(preferences), actions_(std::move(actions)) {
    setObjectName("settingsDialog");
    setWindowTitle("设置 · 语音批注");
    resize(530, 545);
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(17, 16, 17, 14);
    outer->setSpacing(10);
    tabs_ = new QTabWidget;
    tabs_->setObjectName("settingsTabs");
    outer->addWidget(tabs_, 1);
    auto* recording = page(tabs_, "录音与快捷键");
    audio_ = choices(preferences_, "audioMode",
                     {{"Windows 兼容输入", "compatible"}, {"WASAPI 严格检测", "wasapi"}});
    field(recording, "麦克风输入", audio_);
    auto* inputHint = hint(recording, {});
    auto explainInput = [this, inputHint] {
        inputHint->setText(audio_->currentData() == "wasapi"
                               ? "从系统默认麦克风采集。侦测到音频缺口时会停止并保留已录部分。"
                               : "使用系统默认麦克风，适合日常录音。更改会在下次打开麦克风时生效。");
    };
    explainInput();
    connect(audio_, &QComboBox::currentIndexChanged, this, explainInput);
    recording->addSpacing(8);
    shortcut_ = new QKeySequenceEdit;
    shortcut_->setObjectName("shortcut");
    shortcut_->setMaximumSequenceLength(1);
    originalShortcut_ = keySequence(shortcutMods, shortcutKey);
    shortcut_->setKeySequence(originalShortcut_);
    field(recording, "选区批注快捷键", shortcut_);
    hint(recording, "点上方输入框，按下一个英文字母和 Ctrl、Alt 或 Shift "
                    "的组合。在原文窗口按一次开始批注，再按一次结束。");
    hint(recording, "已绑定的原文窗口可用 Ctrl+Alt+G "
                    "开始或结束全局录音。若把这个组合设为选区快捷键，选区批注优先。");
    recording->addStretch();

    auto* speech = page(tabs_, "语音转写");
    provider_ = choices(preferences_, "provider",
                        {{"本地 Whisper", "local"},
                         {"OpenAI · GPT-Transcribe", "openai"},
                         {"DeepSeek 云端", "deepseek"}});
    field(speech, "默认识别引擎", provider_);
    hint(speech, "开始转写后，所选引擎和本地模型会成为下次的默认值。");
    speech->addSpacing(5);
    model_ = localModels(preferences_);
    auto* install = action("installModel", "安装所选模型");
    field(speech, "离线模型", model_)->addWidget(install);
    auto* modelHint = hint(speech, {});
    auto explainModel = [this, modelHint] {
        const auto model = model_->currentData().toString();
        if (model == "large-v3-turbo-q5_0")
            modelHint->setText("Whisper large-v3-turbo 量化版，下载约 547 "
                               "MiB。适合尝试中文和中英混合批注，使用 CPU 转写时需要更多内存和时间。");
        else if (model == "small")
            modelHint->setText("Small 下载约 465 MiB，转写时使用的算力高于 Base。");
        else
            modelHint->setText("Base 下载约 141 MiB，适合首次使用和配置较低的电脑。");
    };
    explainModel();
    connect(model_, &QComboBox::currentIndexChanged, this, explainModel);
    connect(install, &QPushButton::clicked, this,
            [this] { actions_.installModel(model_->currentData().toString()); });
    speech->addSpacing(5);
    auto* openai = action("setOpenAIKey", "设置 OpenAI API Key…");
    auto* key = action("setDeepSeekKey", "设置 DeepSeek API Key…");
    field(speech, "云端转写", openai)->addWidget(key, 1);
    connect(openai, &QPushButton::clicked, this, [this] { actions_.setCloudKey("openai"); });
    connect(key, &QPushButton::clicked, this, [this] { actions_.setCloudKey("deepseek"); });
    hint(speech, "密钥分开存入 Windows 凭据管理器。云端转写会在确认后上传所选录音。");
    openaiKeywords_ = new QLineEdit(preferences_.value("openaiKeywords").toStringList().join("，"));
    openaiKeywords_->setObjectName("openaiKeywords");
    openaiKeywords_->setPlaceholderText("例如 MATLAB，Python，卡尔曼滤波");
    openaiKeywords_->setMaxLength(800);
    field(speech, "OpenAI 专业术语（可选）", openaiKeywords_);
    hint(speech, "用逗号分隔。填写的术语会随录音传给 OpenAI，帮助识别专有名词。");
    speech->addStretch();

    auto* editors = page(tabs_, "编辑器连接");
    auto* code = action("installVSCode", "安装 VS Code 适配");
    field(editors, "VS Code", code)->addStretch();
    hint(editors, "本地扩展读取源码选区并显示高亮。安装后，在已打开的 VS Code "
                  "命令面板执行「开发人员：重新加载窗口」。");
    connect(code, &QPushButton::clicked, this, [this] { actions_.installEditor(); });
    editors->addSpacing(8);
    auto* matlab = action("copyMatlab", "复制连接命令");
    field(editors, "MATLAB", matlab)->addStretch();
    hint(editors, "把命令粘贴到当前 MATLAB 命令窗口运行，即可为普通 .m 文件的选区做批注。每次新建 "
                  "MATLAB 会话时运行一次。");
    connect(matlab, &QPushButton::clicked, this, [this] {
        auto bridge = QDir(QCoreApplication::applicationDirPath())
                          .absoluteFilePath("bridges/matlab")
                          .replace("'", "''");
        QApplication::clipboard()->setText("addpath('" + bridge + "'); voice_review_bridge");
        report("已复制，请粘贴到 MATLAB 命令窗口运行");
    });
    editors->addStretch();

    status_ = new QLabel;
    status_->setObjectName("settingsStatus");
    status_->setWordWrap(true);
    status_->setTextFormat(Qt::PlainText);
    status_->hide();
    outer->addWidget(status_);
    auto* footer = new QHBoxLayout;
    auto* help = action("settingsHelp", "使用帮助");
    footer->addWidget(help);
    footer->addStretch();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    buttons->setObjectName("settingsButtons");
    buttons->button(QDialogButtonBox::Save)->setText("保存设置");
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    footer->addWidget(buttons);
    outer->addLayout(footer);
    connect(buttons, &QDialogButtonBox::accepted, this, &SettingsDialog::save);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(help, &QPushButton::clicked, this, &SettingsDialog::showHelp);
    new QShortcut(QKeySequence(Qt::Key_F1), this, [this] { showHelp(); });
    setStyleSheet(
        "QTabWidget::pane{border:1px solid palette(mid);border-radius:6px;background:palette(base)}"
        "QTabBar::tab{padding:8px 11px;border-bottom:2px solid transparent}"
        "QTabBar::tab:selected{border-bottom:2px solid #198475;font-weight:600}"
        "QScrollArea{border:0;padding:0} QWidget#settingsPage{background:palette(base)} "
        "QLabel#settingsField{font-weight:600}");
}

void SettingsDialog::showHelp() {
    const QStringList topics = {"recording", "transcription", "documents"};
    actions_.help(topics.at(tabs_->currentIndex()));
}

void SettingsDialog::report(const QString& message) {
    status_->setText(message);
    status_->setVisible(!message.isEmpty());
}
bool SettingsDialog::captureRegisteredShortcut(unsigned mods, unsigned key) {
    auto* focus = QApplication::focusWidget();
    if (!isActiveWindow() || !focus || (focus != shortcut_ && !shortcut_->isAncestorOf(focus)))
        return false;
    shortcut_->setKeySequence(keySequence(mods, key));
    return true;
}

void SettingsDialog::save() {
    QStringList terms;
    if (openaiKeywords_->isModified()) {
        for (const auto& value : openaiKeywords_->text().split(QRegularExpression("[,，、;；]"))) {
            const auto term = value.trimmed();
            if (!term.isEmpty() && !terms.contains(term, Qt::CaseInsensitive))
                terms.append(term);
        }
        if (openaiKeywords_->text().contains(QRegularExpression("[<>\r\n]"))) {
            tabs_->setCurrentIndex(1);
            openaiKeywords_->setFocus();
            report("专业术语中请去掉尖括号和换行符");
            return;
        }
    }
    const auto sequence = shortcut_->keySequence();
    const auto key = sequence.isEmpty() ? QKeyCombination{} : sequence[0];
    const auto modifiers = key.keyboardModifiers();
    const unsigned mods = (modifiers.testFlag(Qt::ControlModifier) ? MOD_CONTROL : 0) |
                          (modifiers.testFlag(Qt::AltModifier) ? MOD_ALT : 0) |
                          (modifiers.testFlag(Qt::ShiftModifier) ? MOD_SHIFT : 0);
    if (!mods || (modifiers & ~(Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier)) ||
        key.key() < Qt::Key_A || key.key() > Qt::Key_Z) {
        tabs_->setCurrentIndex(0);
        shortcut_->setFocus();
        report("请使用 Ctrl、Alt 或 Shift 加一个英文字母");
        return;
    }
    const bool shortcutChanged = sequence != originalShortcut_;
    if (shortcutChanged) {
        const auto error = actions_.registerShortcut(mods, key.key());
        if (!error.isEmpty()) {
            tabs_->setCurrentIndex(0);
            report(error);
            return;
        }
    }
    // Different project windows share launch defaults, while Windows assigns hotkeys per window.
    preferences_.sync();
    if (shortcutChanged || (!preferences_.contains("hotKey") && !preferences_.contains("hotMods"))) {
        preferences_.setValue("hotKey", int(key.key()));
        preferences_.setValue("hotMods", mods);
    }
    for (auto* choice : {audio_, provider_, model_}) {
        if (choice->currentData() != choice->property("initialValue") ||
            !preferences_.contains(choice->objectName()))
            preferences_.setValue(choice->objectName(), choice->currentData());
    }
    if (openaiKeywords_->isModified())
        preferences_.setValue("openaiKeywords", terms);
    preferences_.sync();
    if (preferences_.status() != QSettings::NoError) {
        report("Windows 未能写入当前用户的设置");
        return;
    }
    accept();
}
