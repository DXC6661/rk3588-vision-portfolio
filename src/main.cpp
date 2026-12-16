#include <QApplication>
#include <QFont>
#include <QFontDatabase>
#include <QTimer>
#include <QStackedWidget>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QPixmap>
#include <cstdio>
#include <memory>
#include "camerastream.h"
#include "mainwindow.h"

namespace {
QFont pickUiFont(const QApplication &app) {
    QFont font = app.font();
#ifdef Q_OS_WIN
    if (app.platformName() == "offscreen") {
        const int id = QFontDatabase::addApplicationFont(qEnvironmentVariable("WINDIR") + "/Fonts/msyh.ttc");
        const auto names = QFontDatabase::applicationFontFamilies(id);
        if (!names.isEmpty()) font.setFamily(names.first());
    } else {
        font.setFamily("Microsoft YaHei UI");
    }
#else
    const QStringList families = QFontDatabase().families();
    const QStringList preferred = {
        "Noto Sans CJK SC", "WenQuanYi Micro Hei", "WenQuanYi Zen Hei", "Source Han Sans CN"
    };
    for (const auto &candidate : preferred) {
        if (families.contains(candidate)) {
            font.setFamily(candidate);
            break;
        }
    }
#endif
    font.setPixelSize(13);
    return font;
}
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setOrganizationName("MHF-Lab");
    app.setApplicationName("MHF_GimbalQt_RK3588");
    // Offline preview must never read or overwrite the operator's saved settings.
    std::unique_ptr<QTemporaryDir> previewSettings;
    if (app.arguments().contains("--preview")) {
        previewSettings.reset(new QTemporaryDir);
        if (!previewSettings->isValid()) return 4;
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, previewSettings->path());
    }
    app.setStyle("Fusion");
    app.setFont(pickUiFont(app));
    MainWindow window;
    const int preview = app.arguments().indexOf("--preview");
    const int livePreview = app.arguments().indexOf("--camera-preview");
    if (preview >= 0 || livePreview >= 0) window.show();
    else window.showMaximized();
    // Explicit camera-only verification mode; never opens the motor TCP connection.
    if (livePreview >= 0 && livePreview + 1 < app.arguments().size()) {
        const auto path = app.arguments()[livePreview + 1];
        auto camera = window.findChild<CameraStream*>();
        auto captured = std::make_shared<bool>(false);
        QObject::connect(camera, &CameraStream::frameReady, &app, [&window, &app, path, captured] {
            if (*captured) return;
            *captured = true;
            QTimer::singleShot(2500, &app, [&window, &app, path] { app.exit(window.grab().save(path) ? 0 : 2); });
        });
        QTimer::singleShot(15000, &app, [&app] { app.exit(3); });
        QTimer::singleShot(0, &window, [&window] {
            for (auto b : window.findChildren<QPushButton*>())
                if (b->text() == "打开画面") { b->click(); break; }
        });
    }
    if (preview >= 0 && preview + 1 < app.arguments().size()) {
        const int page = app.arguments().indexOf("--page");
        if (page >= 0 && page + 1 < app.arguments().size())
            window.findChild<QStackedWidget*>("WorkspacePages")->setCurrentIndex(app.arguments()[page + 1].toInt());
        const auto path = app.arguments()[preview + 1];
        QTimer::singleShot(800, &app, [&window, &app, path] { app.exit(window.grab().save(path) ? 0 : 2); });
    }
    const int replay = app.arguments().indexOf("--replay");
    if (replay >= 0 && preview < 0 && livePreview < 0) {
        if (replay + 1 >= app.arguments().size() || app.arguments().at(replay + 1).trimmed().isEmpty()) {
            std::fprintf(stderr, "Usage: MHF_GimbalQt --replay <video_file>\n");
            return 2;
        }
        const auto path = app.arguments().at(replay + 1);
        QTimer::singleShot(0, &window, [&window, path] { window.openLocalVideo(path); });
    }
    return app.exec();
}
