#pragma once
#include <QThread>
#include <QImage>
#include <QString>
#include <QMutex>
#include <atomic>

// FFmpeg contexts belong exclusively to run(); the GUI receives owned QImages.
class CameraStream : public QThread {
    Q_OBJECT
public:
    explicit CameraStream(QObject *parent=nullptr);
    ~CameraStream() override;
    bool open(const QString &url);
    bool openFile(const QString &path);
    bool localPlayback() const { return local.load(); }
    bool paused() const { return pauseRequested.load(); }
    void setPaused(bool pause) { if(local.load()) pauseRequested=pause; }
    void stop();
    bool stopping() const {return stopRequested.load();}
    QImage takeLatestFrame(qint64 &decodedAt);
signals:
    void frameDecoded(const QImage &image,qint64 decodedAt);
    void frameReady();
    void opened(const QString &description);
    void failed(const QString &description);
    void frameRate(double decodedFps);
protected:
    void run() override;
private:
    friend class ServerRoleTests;
    void publishFrame(QImage image,qint64 decodedAt);
    bool beginPlayback(const QString &input, bool file);
    std::atomic<bool> local{false};
    std::atomic<bool> pauseRequested{false};
    QString source;
    std::atomic<bool> stopRequested{true};
    std::atomic<qint64> deadlineUs{0};
    QMutex frameMutex;
    QImage latestFrame;
    qint64 latestFrameAt=0;
    bool framePending=false;
    static int interrupt(void *context);
};
