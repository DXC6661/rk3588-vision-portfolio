#pragma once
#include <QThread>
#include <QImage>
#include <QRectF>
#include <QMutex>
#include <QWaitCondition>
#include <atomic>

struct TrackingResult {
    quint64 generation=0;
    qint64 capturedAt=0;
    QSize frameSize;
    QRectF box;
    float confidence=0;
    double inferenceMs=0,totalMs=0;
    bool usable=false,lost=false,frozen=false;
    QString trackerName;
};
Q_DECLARE_METATYPE(TrackingResult)

// One pending input frame and one pending GUI result; no video-latency queue.
class TrackingWorker : public QThread {
    Q_OBJECT
public:
    explicit TrackingWorker(QObject *parent=nullptr);
    ~TrackingWorker() override;
    quint64 begin(const QImage &,const QRectF &,qint64 capturedAt);
    void submit(const QImage &,qint64 capturedAt);
    void cancel();
    void shutdown();
    void acknowledge(){resultPending_=false;}
    static QString modelPath();
signals:
    void resultReady(const TrackingResult &result);
    void message(quint64 generation,const QString &message);
    void failed(quint64 generation,const QString &message);
protected:
    void run() override;
private:
    QMutex mutex_;
    QWaitCondition wake_;
    QImage latest_,initial_;
    QRectF selection_;
    qint64 captured_=0,initialCaptured_=0;
    quint64 generation_=0;
    bool abort_=false,active_=false,initialize_=false;
    std::atomic<bool> resultPending_{false};
};
