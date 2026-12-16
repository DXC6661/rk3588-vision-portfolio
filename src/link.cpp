#include "link.h"
#include <QPointer>
#include <algorithm>
Link::Link(QObject *parent):QObject(parent) {
    pace.setTimerType(Qt::PreciseTimer);pace.setInterval(20); connect(&pace,&QTimer::timeout,this,&Link::pump); pace.start();
    connect(&server,&QTcpServer::newConnection,this,[this]{
        while(server.hasPendingConnections()) {
            auto s=server.nextPendingConnection();
            if(socket) { emit message("已有主控接入，拒绝额外客户端："+s->peerAddress().toString());s->abort();s->deleteLater();continue; }
            attach(s); emit stateChanged(true,QString("主控已接入 %1:%2").arg(s->peerAddress().toString()).arg(s->peerPort()));
        }
    });
#ifdef MHF_HAS_SERIALPORT
    connect(&serialPort,&QSerialPort::readyRead,this,[this]{deliverReceived(serialPort.readAll());});
    connect(&serialPort,&QSerialPort::errorOccurred,this,[this](QSerialPort::SerialPortError e){
        if(e!=QSerialPort::NoError) emit message(serialPort.errorString());
        if(e==QSerialPort::ResourceError) close();
    });
#endif
}
bool Link::online() const {
#ifdef MHF_HAS_SERIALPORT
    if(serialPort.isOpen()) return true;
#endif
    return socket && socket->state()==QAbstractSocket::ConnectedState;
}
bool Link::active() const {
#ifdef MHF_HAS_SERIALPORT
    if(serialPort.isOpen()) return true;
#endif
    return server.isListening() || socket;
}
bool Link::busy() const {
    if(!queue.isEmpty() || !realtime.isEmpty()) return true;
    if(socket && socket->bytesToWrite()>0) return true;
#ifdef MHF_HAS_SERIALPORT
    if(serialPort.bytesToWrite()>0) return true;
#endif
    return false;
}
void Link::attach(QTcpSocket *s) {
    socket=s; s->setParent(this);rxBytes=txBytes=rxChunks=0;emit trafficChanged();
    s->setSocketOption(QAbstractSocket::LowDelayOption,1);
    connect(s,&QTcpSocket::connected,this,[this,s]{emit stateChanged(true,QString("TCP已连接 %1:%2").arg(s->peerAddress().toString()).arg(s->peerPort()));});
    connect(s,&QTcpSocket::readyRead,this,[this,s]{readSocket(s);});
    // readyRead may have happened while this socket was still pending in QTcpServer.
    // Drain after the accepted-session notification, so UI reset cannot discard its first frame.
    const QPointer<QTcpSocket> pending=s;
    QTimer::singleShot(0,this,[this,pending]{if(pending&&socket==pending.data())readSocket(pending.data());});
    connect(s,&QTcpSocket::disconnected,this,[this,s]{
        if(socket==s)readSocket(s);
        if(socket==s) {socket=nullptr;queue.clear();realtime.clear();emit stateChanged(false,server.isListening()?QString("主控已断开；继续监听 %1:%2").arg(server.serverAddress().toString()).arg(server.serverPort()):"连接已断开");}
        s->deleteLater();
    });
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
    connect(s,&QAbstractSocket::errorOccurred,this,[this,s](QAbstractSocket::SocketError){
#else
    connect(s,QOverload<QAbstractSocket::SocketError>::of(&QTcpSocket::error),this,[this,s]{
#endif
        if(socket==s)readSocket(s);
        emit message(s->errorString());
        if(socket==s && s->state()==QAbstractSocket::UnconnectedState){socket=nullptr;queue.clear();realtime.clear();s->deleteLater();emit stateChanged(false,server.isListening()?"继续监听，等待主控连接":"连接失败");}
    });
}
void Link::open(int mode,const QString &host,quint16 port,const QString &serial,int baud) {
    close();
    rxBytes=txBytes=rxChunks=0;emit trafficChanged();
    if(mode==2) {
#ifdef MHF_HAS_SERIALPORT
        serialPort.setPortName(serial);serialPort.setBaudRate(baud);
        serialPort.setDataBits(QSerialPort::Data8);serialPort.setParity(QSerialPort::NoParity);
        serialPort.setStopBits(QSerialPort::OneStop);serialPort.setFlowControl(QSerialPort::NoFlowControl);
        if(serialPort.open(QIODevice::ReadWrite)) emit stateChanged(true,"串口已连接（8N1）");
        else emit message(serialPort.errorString());
#else
        Q_UNUSED(serial);Q_UNUSED(baud);
        emit message("当前 ARM64 构建未启用 QtSerialPort（需在板端安装 libqt5serialport5-dev 并同步至 Sysroot）。");
#endif
    } else if(mode==1) {
        QHostAddress address;
        if(!address.setAddress(host)) {emit message("监听地址必须为本机IP，或0.0.0.0");return;}
        if(server.listen(address,port)) emit stateChanged(false,QString("正在监听 %1:%2，等待主控").arg(address.toString()).arg(server.serverPort()));
        else {emit message(server.errorString());emit stateChanged(false,"监听失败，请检查端口占用及本机IP");}
    } else {
        attach(new QTcpSocket(this));socket->connectToHost(host,port);
        emit stateChanged(false,"正在连接主控…");
    }
}
void Link::close() {
    queue.clear();realtime.clear();server.close();
    if(socket) {auto s=socket;socket=nullptr;s->disconnect(this);s->abort();s->deleteLater();}
#ifdef MHF_HAS_SERIALPORT
    if(serialPort.isOpen()) serialPort.close();
#endif
    emit stateChanged(false,"未连接");
}
bool Link::send(const QByteArray &frame,bool urgent,bool periodicPoll) {
    if(!online()) {emit message("未连接，命令未发送");return false;}
    if(urgent) {
        realtime.clear();
        // A motor stop must not discard an already requested laser-off command.
        const auto laserOff=QByteArray::fromHex("aaf3b300000050");
        const bool pendingLaserOff=std::any_of(queue.cbegin(),queue.cend(),[&](const OutboundFrame &pending){return pending.bytes==laserOff;});
        queue.clear();if(pendingLaserOff)queue.enqueue(OutboundFrame{laserOff,false});
    }
    if(queue.size()>=8) {emit message("发送队列繁忙，拒绝积压命令");return false;}
    const bool wrapped=frame.size()==10&&frame.left(2)==QByteArray::fromHex("a55a")&&(quint8(frame[2])==4||quint8(frame[2])==5)&&quint8(frame[3])==5;
    const auto inner=wrapped?frame.mid(4,5):frame;
    const bool motorStop=inner.size()==5&&quint8(inner[0])==0x3e&&(quint8(inner[1])==0x81||quint8(inner[1])==0x80);
    const OutboundFrame outbound{frame,periodicPoll};
    if(urgent)queue.prepend(outbound);
    else if(motorStop){
        // Preserve the order of previously queued stop/off commands.
        int position=0;
        while(position<queue.size()){
            const auto &queued=queue[position].bytes;
            const auto payload=queued.left(2)==QByteArray::fromHex("a55a")?queued.mid(4,5):queued;
            if(queued!=QByteArray::fromHex("aaf3b300000050") && !(payload.size()==5&&quint8(payload[0])==0x3e&&(quint8(payload[1])==0x81||quint8(payload[1])==0x80)))break;
            ++position;
        }
        queue.insert(position,outbound);
    }else queue.enqueue(outbound);
    if(urgent)pump();return true;
}
void Link::pump() {
    if(!online()) {queue.clear();realtime.clear();return;}
    QIODevice *device=nullptr;
    qint64 pending=0;
#ifdef MHF_HAS_SERIALPORT
    if(serialPort.isOpen()){device=&serialPort;pending=serialPort.bytesToWrite();}
    else
#endif
    {device=socket;pending=socket->bytesToWrite();}
    if(pending>0 || (queue.isEmpty()&&realtime.isEmpty())) return;
    const bool queued=!queue.isEmpty();
    const OutboundFrame frame=queued?queue.dequeue():OutboundFrame{realtime,false};
    if(!queued)realtime.clear();
    if(device->write(frame.bytes)!=frame.bytes.size()) {emit message("写入不完整，断开以避免残帧继续发送");close();return;}
    txBytes+=quint64(frame.bytes.size());emit trafficChanged();emit transmitted(frame.bytes,frame.periodicPoll);
}
void Link::readSocket(QTcpSocket *s){if(socket==s)deliverReceived(s->readAll());}
void Link::deliverReceived(const QByteArray &bytes){
    if(bytes.isEmpty())return;
    rxBytes+=quint64(bytes.size());++rxChunks;emit received(bytes);emit trafficChanged();
}
bool Link::sendRealtime(const QByteArray &frames){
    if(!online())return false;
    // The two independent channel frames share one TCP write. MCU Feed accepts concatenation.
    // A slow network retains only the latest setpoint, never a backlog of old commands.
    realtime=frames;
    if(queue.isEmpty())pump(); // An idle link need not add another 0..20 ms to the visual loop.
    return true;
}
