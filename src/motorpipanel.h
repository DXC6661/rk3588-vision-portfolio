#pragma once

#include "protocol.h"
#include <QGroupBox>
#include <QTimer>
#include <functional>

class Link;
class QComboBox;
class QLabel;
class QPushButton;
class QSpinBox;

class MotorPiPanel : public QGroupBox {
public:
    explicit MotorPiPanel(Link &link, std::function<QString(int)> writeRestriction,
                          std::function<void(const QString &)> logMessage, QWidget *parent=nullptr);
    void setAxisChannels(int horizontal, int vertical, int horizontalId, int verticalId);
    void resetConnection();
    bool busy() const;
    bool receive(const Motor::ChannelFrame &frame);

private:
    enum class Operation { Idle, Read, ProbeStatus, CheckPresetStop, WriteRam, VerifyRam, WriteRom, VerifyRom };
    struct PresetEntry { int axis; Motor::PiLoop loop; quint16 kp,ki; };
    void refreshControls();
    void invalidate(const QString &message);
    void report(const QString &message);
    void send(Operation next, const QByteArray &frame, int axis=-1);
    void startRead();
    void readParameters(Motor::PiProtocol protocol);
    void handleTimeout();
    void fail(const QString &message);
    void startWrite(bool saveToRom);
    QString presetKey(int axis, Motor::PiLoop loop) const;
    QVector<PresetEntry> loadPreset() const;
    void savePresetEntry();
    void applyPreset();
    void readNextPresetEntry();
    void queryPresetStop(int axis);
    void writePresetEntry();
    QString presetRestriction() const;
    Motor::PiLoop selectedLoop() const;
    QString targetDescription() const;

    Link &link_;
    std::function<QString(int)> writeRestriction_;
    std::function<void(const QString &)> logMessage_;
    QComboBox *axis_;
    QComboBox *loop_;
    QSpinBox *kp_;
    QSpinBox *ki_;
    QLabel *feedback_;
    QLabel *target_;
    QLabel *readback_;
    QPushButton *read_;
    QPushButton *write_;
    QPushButton *save_;
    QPushButton *savePreset_;
    QPushButton *applyPreset_;
    QLabel *presetStatus_;
    QTimer deadline_;
    int ports_[2]={5,4};
    int ids_[2]={1,1};
    unsigned targetRevision_=0;
    Operation operation_=Operation::Idle;
    Motor::PiProtocol protocol_=Motor::PiProtocol::V235;
    Motor::PiGains lastRead_, desired_;
    bool hasRead_=false;
    bool verifiedRam_=false;
    QVector<PresetEntry> preset_;
    int presetIndex_=0;
    int presetStopAxis_=-1;
};
