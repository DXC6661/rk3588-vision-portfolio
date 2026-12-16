#include "protocol.h"
#include <QtEndian>
#include <cmath>
#include <stdexcept>

namespace {
void ids(int x, int y) {
    if (x < 1 || x > 4 || y < 1 || y > 4 || x == y)
        throw std::invalid_argument("X/Y ID must be distinct and within 1..4");
}
qint16 scaled(double v, double scale) {
    if (!std::isfinite(v) || v * scale < -32768 || v * scale > 32767)
        throw std::out_of_range("Broadcast parameter exceeds int16 range");
    return qint16(std::llround(v * scale));
}
template<class T> void appendLE(QByteArray &b, T v) {
    const auto n = b.size(); b.resize(n + int(sizeof(T)));
    qToLittleEndian<T>(v, reinterpret_cast<uchar *>(b.data() + n));
}
}
namespace Motor {
quint8 piReadCommand(PiProtocol protocol) {
    return protocol == PiProtocol::V235 ? 0x40 : 0xc0;
}
quint8 piWriteCommand(PiProtocol protocol, bool saveToRom) {
    if (protocol == PiProtocol::V236) return saveToRom ? 0 : 0xc1;
    return saveToRom ? 0x44 : 0x42;
}
quint8 piParameter(PiLoop loop, PiProtocol protocol) {
    return quint8((protocol == PiProtocol::V235 ? 0x96 : 0x0a) + int(loop));
}
QByteArray readPi(quint8 id, PiLoop loop, PiProtocol protocol) {
    QByteArray data(protocol == PiProtocol::V235 ? 2 : 7, 0);
    data[0] = char(piParameter(loop, protocol));
    return unicast(id, piReadCommand(protocol), data);
}
QByteArray writePi(quint8 id, PiLoop loop, PiGains gains, PiProtocol protocol, bool saveToRom) {
    const auto command = piWriteCommand(protocol, saveToRom);
    if (!command) throw std::invalid_argument("Unsupported PI write command");
    QByteArray data(1, char(piParameter(loop, protocol)));
    appendLE(data, gains.kp);
    appendLE(data, gains.ki);
    appendLE(data, gains.kd);
    return unicast(id, command, data);
}
bool decodePi(const QByteArray &payload, PiLoop loop, PiProtocol protocol, PiGains &gains) {
    if (payload.size() != 7 || payload.at(0) != char(piParameter(loop, protocol))) return false;
    const auto data = reinterpret_cast<const uchar *>(payload.constData());
    gains = {qFromLittleEndian<quint16>(data+1), qFromLittleEndian<quint16>(data+3), qFromLittleEndian<quint16>(data+5)};
    return true;
}
QByteArray channel(quint8 port,const QByteArray &motorFrame){
    QByteArray out(111,0);
    const size_t size=MhfChannelEncode(port,reinterpret_cast<const uint8_t*>(motorFrame.constData()),motorFrame.size(),reinterpret_cast<uint8_t*>(out.data()),out.size());
    if(!size)throw std::invalid_argument("Invalid motor frame/channel");
    out.resize(int(size));return out;
}
QVector<ChannelFrame> ChannelParser::feed(const QByteArray &bytes){
    QVector<ChannelFrame> frames;
    auto sink=[](uint8_t port,const uint8_t *payload,size_t,void *context){
        if(!port)return;
        auto output=static_cast<QVector<ChannelFrame>*>(context);
        output->append(ChannelFrame{port,Frame{payload[1],payload[2],QByteArray(reinterpret_cast<const char*>(payload+5),payload[3])}});
    };
    MhfChannelFeed(&stream,reinterpret_cast<const uint8_t*>(bytes.constData()),bytes.size(),uint32_t(clock.elapsed()),sink,&frames);
    return frames;
}
QByteArray singleVelocity(quint8 id,double speed) {
    if(!std::isfinite(speed)||std::abs(speed)>100)throw std::out_of_range("Speed outside supported range");
    QByteArray d;appendLE<qint32>(d,qint32(std::llround(speed*100)));return unicast(id,0xa2,d);
}
QByteArray singleStep(quint8 id,double angle,double speed) {
    if(!std::isfinite(angle)||std::abs(angle)>20||!std::isfinite(speed)||speed<=0||speed>100)
        throw std::out_of_range("Step outside supported range");
    QByteArray d;appendLE<qint32>(d,qint32(std::llround(angle*100)));
    appendLE<quint32>(d,quint32(std::llround(speed*100)));return unicast(id,0xa8,d);
}
quint8 sum(const QByteArray &data) {
    quint8 s = 0; for (char c : data) s = quint8(s + quint8(c)); return s;
}
QByteArray broadcast(quint8 command, const std::array<qint16,4> &values) {
    QByteArray b; b.append(char(0x02)); b.append(char(command));
    for (qint16 v : values) appendLE<qint16>(b, v);
    b.append(char(sum(b))); return b;
}
QByteArray mixed(int xId, int yId, quint8 command) {
    ids(xId,yId); std::array<qint16,4> v{};
    v[xId-1] = command; v[yId-1] = command; return broadcast(0x88,v);
}
QByteArray position(int xId, int yId, double x, double y) {
    ids(xId,yId); std::array<qint16,4> v{};
    v[xId-1] = scaled(x,100); v[yId-1] = scaled(y,100); return broadcast(0x82,v);
}
QByteArray velocity(int xId, int yId, double x, double y) {
    ids(xId,yId); std::array<qint16,4> v{};
    v[xId-1] = scaled(x,1); v[yId-1] = scaled(y,1); return broadcast(0x81,v);
}
QByteArray unicast(quint8 id, quint8 command, const QByteArray &data) {
    if (id < 1 || id > 32 || data.size() > 100) throw std::invalid_argument("Invalid unicast ID/data");
    QByteArray b; b.append(char(0x3e)); b.append(char(command)); b.append(char(id));
    b.append(char(data.size())); b.append(char(sum(b)));
    if (!data.isEmpty()) { b += data; b.append(char(sum(data))); }
    return b;
}
QByteArray singlePosition(quint8 id, double angle, double speed) {
    if (!std::isfinite(angle) || !std::isfinite(speed) || std::abs(angle)>1e9 || speed<0 || speed>1000)
        throw std::out_of_range("Position/speed out of UI supported range");
    QByteArray d; appendLE<qint64>(d,qint64(std::llround(angle*100)));
    appendLE<quint32>(d,quint32(std::llround(speed*100))); return unicast(id,0xa4,d);
}
QVector<Frame> Parser::feed(const QByteArray &bytes) {
    buffer += bytes; QVector<Frame> frames;
    while (!buffer.isEmpty()) {
        const int start = buffer.indexOf(char(0x3e));
        if (start < 0) { buffer.clear(); break; }
        if (start) buffer.remove(0,start);
        if (buffer.size()<5) break;
        const auto len=quint8(buffer[3]); const auto id=quint8(buffer[2]);
        if (len>100 || id<1 || id>32 || sum(buffer.left(4))!=quint8(buffer[4])) {
            buffer.remove(0,1); continue;
        }
        const int total=5+len+(len?1:0); if(buffer.size()<total) break;
        const auto data=buffer.mid(5,len);
        if (len && sum(data)!=quint8(buffer[5+len])) { buffer.remove(0,1); continue; }
        frames.append(Frame{quint8(buffer[1]),id,data}); buffer.remove(0,total);
    }
    return frames;
}
}
