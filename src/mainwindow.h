#pragma once
#include <QMainWindow>
#include <QTimer>
#include <QMap>
#include <QElapsedTimer>
#include <atomic>
#include "protocol.h"
#include "link.h"
#include "discovery.h"
#include "tracking/trackingworker.h"
#include "tracking/followcontroller.h"
class VideoCanvas;class QPushButton;class CameraZoomController;
class QComboBox; class QLineEdit; class QSpinBox; class QDoubleSpinBox;
class QCheckBox; class QLabel; class QPlainTextEdit; class CameraStream; class QDialog;
class MotorPiPanel;
class MainWindow : public QMainWindow {
    Q_OBJECT
    friend class ServerRoleTests;
public:
    MainWindow();
    ~MainWindow() override;
public slots:
    void openLocalVideo(const QString &path);
signals:
    void replayRequested(const QString &path);
protected:
    bool eventFilter(QObject *object,QEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    void changeEvent(QEvent *event) override;
private:
    Link link;
    DiscoveryAnnouncer discovery;
    Motor::ChannelParser parser;
    MotorPiPanel *motorPi=nullptr;
    QComboBox *mode,*protocol,*baud;
    QComboBox *motionMode;
    QLineEdit *host,*serial,*cameraUrl;
    QSpinBox *port,*xId,*yId;
    QDoubleSpinBox *x,*y,*jogSpeedControl,*step,*limit;
    QCheckBox *armed;
    QComboBox *xChannel;
    QCheckBox *reverseX,*reverseY;
    double zeroRaw[2]={0,0};
    double stepTargetRaw[2]={0,0};
    bool stepTargetValid[2]={false,false};
    void clearStepTargets();
    bool hasFreshAngle(int axis,int maxAgeMs) const;
    bool zeroSet=false,laserRequestedOn=false,shutdownPending=false,exitAfterShutdown=false;
    QMap<int,double> rawAngle;
    QLabel *status,*feedback,*target;
    QPushButton *servoEnable,*servoDisable;
    QPushButton *fullScreenButton=nullptr;
    QPlainTextEdit *log;
    QPushButton *pauseLog;
    QCheckBox *filterPollingLog;
    struct LogEntry { QString text; bool periodicPoll; };
    QQueue<LogEntry> logHistory;
    QStringList logBatch;
    bool logDirty=false,updatingLog=false;
    QString logText(bool hidePolling) const;
    void refreshLog();
    void flushLogBatch();
    void recordTraffic(const QByteArray &bytes,bool periodicPoll);
    void record(const QString &text,bool periodicPoll=false,bool deferView=false);
    struct PendingStatusReply { quint8 port,id,command; bool periodicPoll; qint64 sentAt; };
    QList<PendingStatusReply> pendingStatusReplies;
    void expireStatusReplies();
    bool isPollingReply(const Motor::ChannelFrame &frame);
    CameraStream *player;
    QString localVideoName;
    bool localPlaybackFailed=false;
    CameraZoomController *cameraZoom=nullptr;
    QSpinBox *cameraHttpPort=nullptr;
    void configureCameraZoom();
    QDoubleSpinBox *calibrationX=nullptr,*calibrationY=nullptr;
    QPushButton *calibrationPick=nullptr;
    QLabel *calibrationStatus=nullptr;
    QPointF savedCalibration{.5,.5};
    void applyCalibration(const QPointF &normalized);
    QTimer jogTimer;
    QTimer telemetryTimer;
    QTimer readoutTimer;
    bool readoutsDirty=true;
    qint64 readoutsRefreshedAt=-1000;
    QString latestFeedbackText;
    QTimer statusQueryTimer;
    QQueue<QPair<int,quint8>> statusQueries;
    quint64 validRxFrames=0,axisRxFrames[2]={0,0},queryGeneration=0;
    qint64 lastRawRxAt=-10000,lastParserNoticeAt=-10000;
    QLabel *communicationReadout=nullptr;
    void requestMotorStatus();
    void pumpStatusQueries();
    void refreshCommunication();
    QElapsedTimer clock;
    QMap<int,qint64> lastFeedback;
    QMap<int,QString> motorState, motorSpeed, motorAngle, motorFault;
    QMap<int,qint64> angleTime,stateTime,enableTime,speedTime;
    QLabel *telemetry,*motionHint;
    QLabel *informationReadout=nullptr;
    double decodedFps=0;
    qint64 lastVideoFrameAt=-10000;
    std::atomic<qint64> lastDecodedVideoAt{-10000};
    qint64 latestVideoAt() const;
    int pollIndex=0,heldKey=0;
    bool holding=false,closing=false;
    TrackingWorker *tracker=nullptr;
    VideoCanvas *video=nullptr;
    QCheckBox *autoFollow=nullptr;
    QLabel *trackingStatus=nullptr;
    QPushButton *selectTracking=nullptr;
    QDoubleSpinBox *trackingFovH=nullptr,*trackingFovV=nullptr,*trackingSpeed=nullptr;
    QDoubleSpinBox *pidGains[2][3]={{nullptr,nullptr,nullptr},{nullptr,nullptr,nullptr}};
    QDoubleSpinBox *pidDeadband=nullptr,*pidFilter=nullptr,*pidIntegralLimit=nullptr;
    QDialog *pidDialog=nullptr;
    QLabel *pidReadout=nullptr;
    void applyVisualPid();
    void saveVisualPid();
    void refreshPidReadout();
    QTimer followTimer;
    TrackingResult tracked;
    FollowController follow;
    quint64 trackingGeneration=0;
    bool trackingActive=false,followDriving=false;
    qint64 previousDetectionAt=-1,lastFollowTick=-1;
    qint64 lastFollowAngleQuery[2]={-1,-1};
    double trackingFps=0;
    int trackingFreshMs(double inferenceMs=-1.) const;
    void selectTarget();
    void stopTracking();
    void pauseFollow();
    void trackingResult(const TrackingResult &result);
    void followTick();
    enum class JogStop { Idle, Decelerating, WaitingForZeroSpeed, WaitingForAngle };
    JogStop jogStop=JogStop::Idle;
    int jogAxis=0;
    double jogSpeed=0;
    qint64 jogStopStarted=0;
    bool jogSpeedQuerySent=false;
    bool ready(bool motion);
    void action(quint8 cmd);
    bool sendAxis(int axis,const QByteArray &frame,bool urgent=false,bool periodicPoll=false);
    void move();
    void jog(int dx,int dy);
    void releaseJog();
    void advanceJogStop();
    void finishJogStop(double measuredAngle);
    void clearJog();
    void stopJog();
    void stopMotion();
    void direction(int dx,int dy);
    void refreshTelemetry();
    QString confirmedServoState() const;
    void refreshServoButtons();
    void refreshTrackingStatus();
    void refreshInformation();
    void receive(const QByteArray &bytes);
    void save();
    int axisPort(int axis) const;
    int axisSign(int axis) const;
    void captureZero();
    void resetAxes();
    void beginShutdown(bool exit);
    void finishShutdown(qint64 deadline);
};
