#include "trackingworker.h"
#include "nanotrack_rknn_session.h"
#include "nanotrack_tracker.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <memory>

namespace {

struct NanoTrackModelTriplet {
    QString backbone127;
    QString backbone255;
    QString head;

    bool complete() const
    {
        return !backbone127.isEmpty() && !backbone255.isEmpty() && !head.isEmpty() &&
               QFileInfo::exists(backbone127) && QFileInfo::exists(backbone255) && QFileInfo::exists(head);
    }
};

NanoTrackImageView rgbView(const QImage &image)
{
    return {image.constBits(), image.width(), image.height(), image.bytesPerLine(), false};
}

NanoTrackModelTriplet findNanoTrackModels()
{
    const QString envDir = qEnvironmentVariable("MHF_NANOTRACK_DIR").trimmed();
    const QString exe = QCoreApplication::applicationDirPath();
    QStringList dirs;
    if (!envDir.isEmpty()) dirs << envDir;
    dirs << QDir(exe).absoluteFilePath("models")
         << QDir(exe).absoluteFilePath("../models")
         << QDir(QDir::homePath()).absoluteFilePath("models")
         << QDir(exe).absoluteFilePath("../../models");

    for (const auto &dir : dirs) {
        const QDir d(dir);
        NanoTrackModelTriplet t{
            QDir::cleanPath(d.absoluteFilePath("nanotrack_v2_backbone_127.rknn")),
            QDir::cleanPath(d.absoluteFilePath("nanotrack_v2_backbone_255.rknn")),
            QDir::cleanPath(d.absoluteFilePath("nanotrack_v2_head.rknn")),
        };
        if (t.complete()) return t;
    }
    const QDir homeModels(QDir(QDir::homePath()).absoluteFilePath("models"));
    return {
        QDir::cleanPath(homeModels.absoluteFilePath("nanotrack_v2_backbone_127.rknn")),
        QDir::cleanPath(homeModels.absoluteFilePath("nanotrack_v2_backbone_255.rknn")),
        QDir::cleanPath(homeModels.absoluteFilePath("nanotrack_v2_head.rknn")),
    };
}

float resolveMinScore()
{
    bool ok = false;
    const float v = qEnvironmentVariable("MHF_NANOTRACK_MIN_SCORE").toFloat(&ok);
    if (ok && v > 0.05F && v < 0.95F) return v;
    return 0.45F;
}

} // namespace

TrackingWorker::TrackingWorker(QObject *parent) : QThread(parent)
{
    qRegisterMetaType<TrackingResult>();
}

TrackingWorker::~TrackingWorker()
{
    shutdown();
    wait();
}

QString TrackingWorker::modelPath()
{
    return findNanoTrackModels().backbone255;
}

quint64 TrackingWorker::begin(const QImage &image, const QRectF &box, qint64 capturedAt)
{
    QMutexLocker lock(&mutex_);
    ++generation_;
    active_ = initialize_ = true;
    initial_ = image;
    selection_ = box;
    initialCaptured_ = capturedAt;
    latest_ = QImage();
    resultPending_ = false;
    wake_.wakeOne();
    if (!isRunning()) start();
    return generation_;
}

void TrackingWorker::submit(const QImage &image, qint64 capturedAt)
{
    QMutexLocker lock(&mutex_);
    if (active_ && !abort_) {
        latest_ = image;
        captured_ = capturedAt;
        wake_.wakeOne();
    }
}

void TrackingWorker::cancel()
{
    QMutexLocker lock(&mutex_);
    ++generation_;
    active_ = initialize_ = false;
    latest_ = initial_ = QImage();
    wake_.wakeOne();
}

void TrackingWorker::shutdown()
{
    QMutexLocker lock(&mutex_);
    abort_ = true;
    wake_.wakeOne();
}

void TrackingWorker::run()
{
    std::unique_ptr<NanoTrackRknnSession> engine;
    std::unique_ptr<NanoTrackTracker> tracker;
    NanoTrackLossPolicy loss(resolveMinScore(), qMin(0.95F, resolveMinScore() + 0.10F), 45);
    QSize dimensions;

    for (;;) {
        QImage image;
        QRectF roi;
        qint64 timestamp = 0;
        quint64 generation = 0;
        bool init = false;
        {
            QMutexLocker lock(&mutex_);
            while (!abort_ && (!active_ || (!initialize_ && latest_.isNull())))
                wake_.wait(&mutex_);
            if (abort_) return;
            generation = generation_;
            init = initialize_;
            initialize_ = false;
            if (init) {
                image = initial_;
                roi = selection_;
                timestamp = initialCaptured_;
                initial_ = QImage();
            } else {
                image = latest_;
                timestamp = captured_;
                latest_ = QImage();
            }
        }

        try {
            if (image.format() != QImage::Format_RGB888)
                image = image.convertToFormat(QImage::Format_RGB888);
            const auto view = rgbView(image);

            if (init) {
                if (!engine) {
                    const auto models = findNanoTrackModels();
                    if (!models.complete()) {
                        throw std::runtime_error(
                            QString("未找到 NanoTrack v2 RKNN 模型，请将 nanotrack_v2_backbone_127.rknn / "
                                    "nanotrack_v2_backbone_255.rknn / nanotrack_v2_head.rknn 放到 ~/models/（期望：%1）")
                                .arg(models.backbone255).toUtf8().toStdString());
                    }
                    emit message(generation, "正在加载 NanoTrack v2 · RK3588 NPU (RKNN)…");
                    engine.reset(new NanoTrackRknnSession(
                        models.backbone127.toUtf8().toStdString(),
                        models.backbone255.toUtf8().toStdString(),
                        models.head.toUtf8().toStdString()));
                }
                {
                    QMutexLocker lock(&mutex_);
                    if (!active_ || generation != generation_) continue;
                }
                tracker.reset(new NanoTrackTracker(*engine, NanoTrackConfig::fromEnvironment()));
                loss.reset();
                dimensions = image.size();
                tracker->initialize(view, {roi.x(), roi.y(), roi.width(), roi.height()});
                emit message(generation, QString("NanoTrack v2 已就绪 · RK3588 NPU core=%1 · 框选跟踪中")
                    .arg(QString::fromStdString(engine->coreMaskName())));
                continue;
            }

            if (!tracker) continue;
            if (image.size() != dimensions)
                throw std::runtime_error("相机分辨率变化，请重新框选目标。");

            const auto out = tracker->track(view);
            const auto decision = loss.observe(out.valid, out.confidence);

            TrackingResult result;
            result.generation = generation;
            result.capturedAt = timestamp;
            result.frameSize = image.size();
            result.box = QRectF(out.box.x, out.box.y, out.box.width, out.box.height);
            result.confidence = out.confidence;
            result.usable = decision.publishBox;
            result.lost = decision.lost;
            result.frozen = false;
            result.totalMs = out.totalMilliseconds;
            result.inferenceMs = out.inferenceMilliseconds;
            result.trackerName = "NanoTrack v2";

            {
                QMutexLocker lock(&mutex_);
                if (!active_ || generation != generation_) continue;
            }
            if (!resultPending_.exchange(true)) emit resultReady(result);
        } catch (const std::exception &e) {
            {
                QMutexLocker lock(&mutex_);
                if (generation != generation_) continue;
                active_ = false;
                latest_ = QImage();
            }
            tracker.reset();
            engine.reset();
            emit failed(generation, QString::fromUtf8(e.what()));
        }
    }
}
