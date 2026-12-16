#pragma once
#include <QObject>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QTimer>
#include <QUrl>

class QNetworkReply;

// Optical lens control for the HAPI camera already used by TrackAim-dev.
// A successful HTTP exchange is an acknowledgement, not measured lens position.
class CameraZoomController : public QObject {
    Q_OBJECT
public:
    explicit CameraZoomController(QObject *parent=nullptr);
    ~CameraZoomController() override;
    void configure(const QUrl &rtsp, const QUrl &endpoint=QUrl(),
                   const QString &user=QString(), const QString &password=QString());
    bool configured() const;
    bool busy() const;
    bool moving() const;
    void startZoom(int direction); // +1 = tele/in; -1 = wide/out
    void stop();
    void setPreset(int preset);    // Same camera presets 1..30 as TrackAim-dev.
signals:
    void message(const QString &text);
    void activityChanged(bool active);
private:
    enum class Command { None, Zoom, Stop, Preset };
    struct Settings { QUrl endpoint; QString user; QString password; };
    void pump();
    void send(Command command, int value=0);
    void finished(QNetworkReply *reply, Command command, int value);
    void announceActivity();
    static bool sameSettings(const Settings &a, const Settings &b);
    QNetworkAccessManager network;
    QPointer<QNetworkReply> currentReply;
    QTimer refresh;
    Settings settings, pendingSettings;
    Command currentCommand=Command::None;
    int direction=0, pendingPreset=0;
    bool needsStop=false, pendingStop=false, hasPendingSettings=false;
    bool zoomAcknowledged=false, lastActivity=false;
};
