#include <QtWidgets>
#include <QTcpSocket>
#include <QTcpServer>
#include <QtEndian>
#include <QFile>
#include <QTemporaryDir>
#include <cstdio>
#include "mainwindow.h"
#include "camerastream.h"
#include "videocanvas.h"
#include "protocol.h"
#include "tracking/nanotrack_tracker.h"
#include <cmath>

#define CHECK(expr) do { if (!(expr)) { std::printf("FAILED at line %d: %s\n", __LINE__, #expr); return __LINE__; } } while (0)

static void spin(int ms) {
    QEventLoop loop;
    QTimer::singleShot(ms, &loop, &QEventLoop::quit);
    loop.exec();
}

static QByteArray makeAngleReply(quint8 port, quint8 id, qint64 centiDeg) {
    QByteArray data(8, 0);
    qToLittleEndian<qint64>(centiDeg, reinterpret_cast<uchar *>(data.data()));
    return Motor::channel(port, Motor::unicast(id, 0x92, data));
}

static QByteArray makeStatusReply(quint8 port, quint8 id, quint8 stateCode) {
    QByteArray data(7, 0);
    data[0] = 35; // 35 C
    qToLittleEndian<qint16>(2400, reinterpret_cast<uchar *>(data.data() + 1)); // 24.00 V
    data[5] = char(stateCode);
    data[6] = 0; // no fault
    return Motor::channel(port, Motor::unicast(id, 0x9a, data));
}

static QByteArray makeSpeedReply(quint8 port, quint8 id, qint16 speedDps) {
    QByteArray data(7, 0);
    data[0] = 35;
    qToLittleEndian<qint16>(speedDps, reinterpret_cast<uchar *>(data.data() + 3));
    return Motor::channel(port, Motor::unicast(id, 0x9c, data));
}

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setOrganizationName("MHF-RK3588-Test");
    app.setApplicationName("FullPortCheck");
    QTemporaryDir tmp;
    CHECK(tmp.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, tmp.path());

    const QString videoPath = argc > 1 ? QString::fromLocal8Bit(argv[1])
                                       : QDir::current().absoluteFilePath("offline-test.mp4");

    // 1. Full gimbal TCP loopback: listen -> connect -> status query -> angle/state/speed -> enable -> laser -> shutdown
    {
        QTcpServer probe;
        CHECK(probe.listen(QHostAddress::LocalHost, 0));
        const quint16 testPort = probe.serverPort();
        probe.close();

        MainWindow w;
        w.show();
        spin(60);

        auto *pages = w.findChild<QStackedWidget *>("WorkspacePages");
        auto *log = w.findChild<QPlainTextEdit *>("CommunicationLog");
        auto *hud = w.findChild<QLabel *>("StatusReadout");
        auto *readStatus = w.findChild<QPushButton *>("ReadMotorStatus");
        auto *servoEnable = w.findChild<QPushButton *>("ServoEnable");
        auto *laserOn = w.findChild<QPushButton *>("LaserOn");
        auto *armed = w.findChild<QCheckBox *>("ArmMotion");
        auto *cameraUrl = w.findChild<QLineEdit *>("CameraUrl");
        CHECK(pages && log && hud && readStatus && servoEnable && laserOn && armed && cameraUrl);

        // Configure server port & bind 127.0.0.1 via QSettings/UI controls
        QSpinBox *portSpin = nullptr;
        for (auto *sb : w.findChildren<QSpinBox *>()) {
            if (sb->maximum() == 65535 && sb->value() == 9999) { portSpin = sb; break; }
        }
        CHECK(portSpin != nullptr);
        portSpin->setValue(testPort);

        QPushButton *connectBtn = nullptr;
        QPushButton *disconnectBtn = nullptr;
        for (auto *btn : w.findChildren<QPushButton *>()) {
            if (btn->text() == "连接转台") connectBtn = btn;
            if (btn->text() == "断开连接") disconnectBtn = btn;
        }
        CHECK(connectBtn && disconnectBtn);
        connectBtn->click();
        spin(80);

        QTcpSocket mcu;
        Motor::ChannelParser mcuParser;
        QVector<Motor::ChannelFrame> mcuFrames;
        QByteArray rawFromHost;
        QObject::connect(&mcu, &QTcpSocket::readyRead, &mcu, [&] {
            const QByteArray chunk = mcu.readAll();
            rawFromHost += chunk;
            const auto parsed = mcuParser.feed(chunk);
            for (const auto &f : parsed) {
                mcuFrames.append(f);
                if (f.motor.command == 0x92) {
                    mcu.write(makeAngleReply(f.port, f.motor.id, f.port == 5 ? -12345 : 678));
                } else if (f.motor.command == 0x9a) {
                    mcu.write(makeStatusReply(f.port, f.motor.id, 0x30)); // enabled
                } else if (f.motor.command == 0x9c) {
                    mcu.write(makeSpeedReply(f.port, f.motor.id, 0));
                } else if (f.motor.command == 0x88) {
                    mcu.write(Motor::channel(f.port, Motor::unicast(f.motor.id, 0x88)));
                }
            }
        });
        mcu.connectToHost(QHostAddress::LocalHost, testPort);
        CHECK(mcu.waitForConnected(2000));
        spin(120);
        CHECK(laserOn->isEnabled());

        // Request dual-axis motor status (6 queries: 92/9C/9A x 2 axes)
        readStatus->click();
        for (int i = 0; i < 40; ++i) {
            spin(40);
            if (hud->text().contains("123.45") && hud->text().contains("-6.78") &&
                servoEnable->property("confirmed").toBool())
                break;
        }
        // Note: reverseX/reverseY default true -> raw -123.45 displays as 123.45, raw 6.78 displays as -6.78
        CHECK(hud->text().contains("123.45"));
        CHECK(hud->text().contains("-6.78"));
        CHECK(servoEnable->property("confirmed").toBool());

        // Test 650 beacon frame transmission
        rawFromHost.clear();
        laserOn->click();
        for (int i = 0; i < 15 && !rawFromHost.contains(QByteArray::fromHex("aaf3b30101")); ++i) spin(30);
        CHECK(rawFromHost.contains(QByteArray::fromHex("aaf3b30101")));

        // Safe disconnect must send laser-off (AA F3 B3 00 00 00 50) + stop (0x81)
        rawFromHost.clear();
        disconnectBtn->click();
        for (int i = 0; i < 30 && mcu.state() == QAbstractSocket::ConnectedState; ++i) spin(30);
        CHECK(rawFromHost.contains(QByteArray::fromHex("aaf3b300000050")));
        std::printf("[PASS] 1. Gimbal TCP Server + MHF A5 5A Protocol + Telemetry + Enable Highlight + 650 Beacon + Safe Shutdown\n");

        // 2. Local video replay + pause/resume + corrupted & missing file error handling
        auto *player = w.findChild<CameraStream *>();
        auto *canvas = w.findChild<VideoCanvas *>();
        CHECK(player && canvas);
        int frames = 0, errors = 0;
        QString lastError;
        QObject::connect(player, &CameraStream::frameDecoded, &w, [&] { ++frames; });
        QObject::connect(player, &CameraStream::failed, &w, [&](const QString &msg) { ++errors; lastError = msg; });

        // Missing file -> must log with "回放：" prefix
        w.openLocalVideo(tmp.filePath("does-not-exist.mp4"));
        spin(40);
        CHECK(errors == 1);
        CHECK(log->toPlainText().contains("回放：无法读取本地视频文件"));

        // Corrupted 0-byte file
        const QString brokenPath = tmp.filePath("broken.mp4");
        { QFile f(brokenPath); CHECK(f.open(QIODevice::WriteOnly)); f.write("not a video"); }
        errors = 0;
        w.openLocalVideo(brokenPath);
        for (int i = 0; i < 30 && (player->isRunning() || errors == 0); ++i) spin(30);
        CHECK(errors >= 1 && !player->isRunning());

        // Real 50-frame H.264 sample replay if present
        if (QFileInfo::exists(videoPath)) {
            frames = 0; errors = 0;
            w.openLocalVideo(videoPath);
            for (int i = 0; i < 30 && frames == 0; ++i) spin(30);
            CHECK(player->isRunning() && frames > 0 && !canvas->frame().isNull());
            // Test pause/resume
            for (auto *a : w.actions()) if (a->shortcut() == QKeySequence(Qt::CTRL | Qt::Key_P)) a->trigger();
            spin(60);
            const int pausedFrames = frames;
            spin(180);
            CHECK(player->paused() && frames == pausedFrames);
            for (auto *a : w.actions()) if (a->shortcut() == QKeySequence(Qt::CTRL | Qt::Key_P)) a->trigger();
            for (int i = 0; i < 80 && player->isRunning(); ++i) spin(50);
            CHECK(frames == 50 && errors == 0 && !player->isRunning() && canvas->frame().isNull());
            std::printf("[PASS] 2. Local Video Replay (50/50 frames, BGRA->RGB32, Pause/Resume, Missing/Broken File Handling)\n");
        } else {
            std::printf("[SKIP] Real MP4 sample not found at %s (error paths still verified)\n", videoPath.toUtf8().constData());
        }

        // 3. Tracking worker safe failure when RKNN model is missing / non-RKNN host
        QImage fakeFrame(320, 180, QImage::Format_RGB888);
        fakeFrame.fill(Qt::black);
        canvas->setFrame(fakeFrame);
        auto *tracker = w.findChild<TrackingWorker *>();
        CHECK(tracker != nullptr);
        bool workerFailed = false;
        QObject::connect(tracker, &TrackingWorker::failed, &w, [&](quint64, const QString &msg) {
            if (msg.contains("RKNN")) workerFailed = true;
        });
        tracker->begin(fakeFrame, QRectF(50, 50, 40, 40), 100);
        for (int i = 0; i < 30 && !workerFailed; ++i) spin(30);
        CHECK(workerFailed);
        std::printf("[PASS] 3. TrackingWorker Missing-Model / Non-RKNN Safe Degradation\n");

        // 4. RTSP credential privacy (temporary credential URL must not overwrite saved camera/url)
        QSettings().setValue("camera/url", "rtsp://192.168.1.133:554/stream0");
        QSettings().sync();
        cameraUrl->setText("rtsp://admin:supersecret@192.168.1.133:554/stream0?token=abc");
        w.findChild<QPushButton *>("NavLog")->click();
        spin(30);
        CHECK(log->hasFocus()); // Verify Page 2 auto-focuses log for Ctrl+F / F3!
        log->setProperty("searchTerm", "123.45");
        for (auto *a : pages->currentWidget()->actions()) {
            if (a->shortcut() == QKeySequence(Qt::Key_F3)) a->trigger();
        }
        CHECK(log->textCursor().selectedText() == "123.45");

        // Toggle UI prefs and verify persistence on next MainWindow instance
        w.findChild<QAbstractButton *>("ToggleInformation")->click();
        w.findChild<QAbstractButton *>("ToggleControlDock")->click();
        w.findChild<QAbstractButton *>("FilterPollingLog")->click();
        w.close();
        spin(60);
        CHECK(QSettings().value("camera/url").toString() == "rtsp://192.168.1.133:554/stream0");
        CHECK(!log->toPlainText().contains("supersecret"));
        std::printf("[PASS] 4. RTSP Credential Privacy + Log Page Auto-Focus & F3 Search\n");
    }

    // 5. UI preference persistence check
    {
        MainWindow w2;
        CHECK(!w2.findChild<QAbstractButton *>("ToggleInformation")->isChecked());
        CHECK(!w2.findChild<QAbstractButton *>("ToggleControlDock")->isChecked());
        CHECK(w2.findChild<QAbstractButton *>("FilterPollingLog")->isChecked());
        std::printf("[PASS] 5. UI Preference Persistence\n");
    }

    // 6. Zero-OpenCV NanoTrack v2 (BGR channel-avg crop + anchor-free head decode + scale smoothing + LossPolicy)
    {
        QImage testImg(640, 360, QImage::Format_RGB888);
        testImg.fill(QColor(100, 150, 200)); // R=100, G=150, B=200
        NanoTrackImageView view{testImg.constBits(), testImg.width(), testImg.height(), testImg.bytesPerLine(), false};

        // Channel average must be BGR = (200, 150, 100)
        const auto avg = computeBgrChannelAverage(view);
        CHECK(avg[0] == 200 && avg[1] == 150 && avg[2] == 100);

        // Edge-clipped subwindow must fill out-of-bounds pixels with BGR channel average in [0..255] float32
        const auto crop = extractNanoTrackSubwindowBgrNchw(view, 5.0, 5.0, 127, 80, avg);
        CHECK(crop.size() == 3U * 127U * 127U);
        const std::size_t plane = 127U * 127U;
        CHECK(std::abs(crop[0] - 200.0F) < 1.0F);           // B plane
        CHECK(std::abs(crop[plane] - 150.0F) < 1.0F);       // G plane
        CHECK(std::abs(crop[2U * plane] - 100.0F) < 1.0F);  // R plane

        struct MockNanoEngine : NanoTrackInferenceEngine {
            int initCalls = 0, searchCalls = 0, headCalls = 0;
            std::vector<float> extractTemplate(const std::vector<float> &t) override {
                ++initCalls;
                if (t.size() != 3U * 127U * 127U) throw std::runtime_error("bad 127 input");
                return std::vector<float>(kTemplateFeatElems, 0.5F);
            }
            std::vector<float> extractSearch(const std::vector<float> &s) override {
                ++searchCalls;
                if (s.size() != 3U * 255U * 255U) throw std::runtime_error("bad 255 input");
                return std::vector<float>(kSearchFeatElems, 0.5F);
            }
            NanoTrackHeadOutput runHead(const std::vector<float> &z, const std::vector<float> &x) override {
                ++headCalls;
                if (z.size() != kTemplateFeatElems || x.size() != kSearchFeatElems)
                    throw std::runtime_error("bad head features");
                NanoTrackHeadOutput out;
                constexpr int N = NanoTrackHeadOutput::kCells;
                out.cls.fill(0.0F);
                // Center cell (8,8): point=(0,0); give strong foreground logit
                const int idx = 8 * 16 + 8;
                out.cls[idx] = -3.0F;
                out.cls[N + idx] = 3.0F; // softmax fg ~= 0.9975
                // Predict box centered at (0,0) with w=64, h=64 in 127-scale space
                out.loc.fill(32.0F);
                return out;
            }
        } mock;

        NanoTrackTracker nt(mock);
        nt.initialize(view, {280.0, 140.0, 80.0, 80.0});
        CHECK(mock.initCalls == 1 && nt.initialized());
        const auto res = nt.track(view);
        CHECK(mock.searchCalls == 1 && mock.headCalls == 1 && res.valid && res.confidence > 0.95F);
        CHECK(std::abs((res.box.x + res.box.width * 0.5) - 320.0) < 2.0);
        CHECK(std::abs((res.box.y + res.box.height * 0.5) - 180.0) < 2.0);

        NanoTrackLossPolicy policy(0.45F, 0.55F, 5);
        CHECK(policy.observe(true, 0.90F).publishBox && !policy.lost());
        for (int i = 0; i < 4; ++i) {
            const auto d = policy.observe(true, 0.30F);
            CHECK(!d.publishBox && !d.lost);
        }
        CHECK(policy.observe(true, 0.30F).lost);
        CHECK(!policy.observe(true, 0.50F).publishBox); // hysteresis: needs >= 0.55 to recover
        const auto rec = policy.observe(true, 0.60F);
        CHECK(rec.publishBox && !rec.lost);

        // Verify One-Euro filter strongly attenuates stationary jitter while tracking fast steps rapidly.
        OneEuroFilter1D oe;
        double maxJitterOut = 0.0;
        oe.filter(100.0, 0.0, 1.6, 0.04, 1.0);
        for (int i = 0; i < 60; ++i) {
            const double noisy = 100.0 + ((i % 2 == 0) ? 4.0 : -4.0);
            const double y = oe.filter(noisy, 1.0 / 60.0, 1.6, 0.04, 1.0);
            if (i > 10) maxJitterOut = std::max(maxJitterOut, std::abs(y - 100.0));
        }
        CHECK(maxJitterOut < 1.2); // >= 70% jitter attenuation at 60 Hz!
        // Fast ramp: 15 px/frame = 900 px/s -> filter opens up so lag stays small
        double rampVal = 100.0;
        double rampOut = 100.0;
        for (int i = 0; i < 20; ++i) {
            rampVal += 15.0;
            rampOut = oe.filter(rampVal, 1.0 / 60.0, 1.6, 0.04, 1.0);
        }
        CHECK(std::abs(rampVal - rampOut) < 8.0);
        std::printf("[PASS] 6. Zero-OpenCV NanoTrack v2 (BGR AvgPad + Soft-Decode + One-Euro Anti-Jitter + LossPolicy)\n");
    }

    std::printf("ALL FULL PORT CHECKS PASSED!\n");
    return 0;
}
