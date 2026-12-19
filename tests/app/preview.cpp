#include "app/sidebar.hpp"
#include "app/export_dialog.hpp"
#include "audio/stream.hpp"
#include "store.hpp"
#include <QApplication>
#include <QDir>
#include <QDialog>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QLineEdit>
#include <QSettings>
#include <QPushButton>
#include <QTabWidget>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>
#include <vector>

class PreviewWindows : public QObject {
    bool eventFilter(QObject* object, QEvent* event) override {
        if (event->type() == QEvent::Polish)
            if (auto* dlg = qobject_cast<QDialog*>(object))
                dlg->setAttribute(Qt::WA_DontShowOnScreen, true);
        return false;
    }
};

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    const auto page = app.arguments().value(2, "sidebar");
    if (app.arguments().size() < 2 || app.arguments().size() > 3 ||
        !QStringList{"sidebar", "settings", "guide", "empty", "export", "dark"}.contains(page)) {
        std::fprintf(stderr,
                     "Usage: sidebar_preview <output.png> [sidebar|settings|guide|empty|export|dark]\n");
        return 2;
    }
    PreviewWindows windows;
    app.installEventFilter(&windows);
    const QString output = QFileInfo(app.arguments().at(1)).absoluteFilePath();
    QTemporaryDir project;
    if (!project.isValid())
        return 1;
    app.setOrganizationName("VoiceReviewPreview");
    app.setApplicationName("VoiceReviewPreview");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, project.path());
    QSettings prefs;
    if (page == "settings") {
        prefs.setValue("provider", "openai");
        prefs.setValue("model", "large-v3-turbo-q5_0");
    }
    prefs.setValue("hotMods", MOD_CONTROL | MOD_ALT | MOD_SHIFT);
    prefs.setValue("hotKey", int('Y'));
    app.styleHints()->setColorScheme(page == "dark" ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);
    try {
        QList<Note> notes;
        if (page != "empty") {
            Store db(project.path());
            const QString doc = project.filePath("实验报告初稿.md");
            QFile source(doc);
            const QByteArray draft =
                QStringLiteral("# 实验结果\n重复测量三次\n横轴为采样时间\n").toUtf8();
            if (!source.open(QIODevice::WriteOnly) || source.write(draft) != draft.size())
                return 1;
            source.close();
            const QString full = db.begin(doc, true);
            voice::ChunkWriter writer(db.audioDir(full).toStdWString());
            const std::vector<qint16> second(16000, 0);
            for (int i = 0; i < 48; ++i)
                writer.append(second);
            const auto end = writer.seal();
            const QString first =
                db.addClip(full, doc, "2,1 – 2,7", "重复测量三次", {}, 8 * 16000, "VS Code");
            db.finish(first, 14 * 16000);
            db.addTranscript(first, "请说明三次测量是否独立。", "local");
            db.correct(first, "请说明三次测量是否独立，并注明取平均值的方法。");
            const QString last =
                db.addClip(full, doc, "3,1 – 3,8", "横轴为采样时间", {}, 31 * 16000, "VS Code");
            db.finish(last, 39 * 16000);
            db.addTranscript(last, "这里补一下时间单位，读图会更清楚。", "local");
            db.correct(last, "请在图 2 横轴标注单位“秒”，并在图注中说明采样间隔。");
            db.closeRecording(full, end);
            notes = db.items(doc);
        }
        Sidebar sidebar(project.path());
        sidebar.setAttribute(Qt::WA_DontShowOnScreen, true);
        sidebar.show();
        QWidget* subject = &sidebar;
        if (page == "export") {
            subject = new ExportDialog(notes, {}, std::nullopt, "D:/Reports", &sidebar);
            subject->findChild<QLineEdit*>("exportDirectory")->setText(QStringLiteral("D:\\审阅报告"));
            subject->show();
        } else if (page == "guide" || page == "settings") {
            auto* button =
                sidebar.findChild<QPushButton*>(page == "guide" ? "openGuide" : "openSettings");
            button->click();
            subject = sidebar.findChild<QDialog*>(page == "guide" ? "usageGuide" : "settingsDialog");
            if (!subject)
                return 1;
            if (page == "settings")
                subject->findChild<QTabWidget*>("settingsTabs")->setCurrentIndex(1);
        }
        QTimer::singleShot(200, &sidebar, [&] {
            // Qt renders this QWidget and its children. No screen or host window is sampled.
            const QImage image = subject->grab().toImage();
            const bool ok = QDir().mkpath(QFileInfo(output).absolutePath()) && !image.isNull() &&
                            image.save(output, "PNG");
            std::fprintf(ok ? stdout : stderr, "%s PNG (%d x %d)\n", ok ? "Saved" : "Failed",
                         image.width(), image.height());
            app.exit(ok ? 0 : 1);
        });
        return app.exec();
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL %s\n", error.what());
        return 1;
    }
}
