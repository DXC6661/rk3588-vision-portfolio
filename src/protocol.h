#pragma once
#include <QByteArray>
#include <QVector>
#include <array>
#include <QElapsedTimer>
#include "../firmware_reference/channel_delivery/mhf_channel.h"

namespace Motor {
struct Frame { quint8 command; quint8 id; QByteArray data; };
quint8 sum(const QByteArray &data);
QByteArray broadcast(quint8 command, const std::array<qint16,4> &values);
QByteArray mixed(int xId, int yId, quint8 command);
QByteArray position(int xId, int yId, double x, double y);
QByteArray velocity(int xId, int yId, double x, double y);
QByteArray unicast(quint8 id, quint8 command, const QByteArray &data = {});
enum class PiLoop : quint8 { Angle, Speed, Current };
enum class PiProtocol { V235, V236 };
struct PiGains { quint16 kp=0, ki=0, kd=0; };
quint8 piReadCommand(PiProtocol protocol);
quint8 piWriteCommand(PiProtocol protocol, bool saveToRom);
quint8 piParameter(PiLoop loop, PiProtocol protocol);
QByteArray readPi(quint8 id, PiLoop loop, PiProtocol protocol);
QByteArray writePi(quint8 id, PiLoop loop, PiGains gains, PiProtocol protocol, bool saveToRom);
bool decodePi(const QByteArray &payload, PiLoop loop, PiProtocol protocol, PiGains &gains);
QByteArray singlePosition(quint8 id, double angle, double speed);
QByteArray singleVelocity(quint8 id, double speed);
QByteArray singleStep(quint8 id, double angle, double speed);
QByteArray channel(quint8 port,const QByteArray &motorFrame);
struct ChannelFrame {quint8 port;Frame motor;};
class ChannelParser {
public:
    ChannelParser(){clock.start();}
    QVector<ChannelFrame> feed(const QByteArray &bytes);
    int bufferedBytes() const {return int(stream.used);}
    void reset(){MhfChannelReset(&stream);}
private:
    MhfChannelParser stream{};
    QElapsedTimer clock;
};
class Parser {
public:
    QVector<Frame> feed(const QByteArray &bytes);
    void reset() { buffer.clear(); }
private:
    QByteArray buffer;
};
}
