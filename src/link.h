#pragma once
#include <QObject>
#include <QTcpSocket>
#include <QTcpServer>
#ifdef MHF_HAS_SERIALPORT
#include <QSerialPort>
#endif
#include <QQueue>
#include <QTimer>
class Link : public QObject {
    Q_OBJECT
    friend class ProtocolTests;
public:
    explicit Link(QObject *parent=nullptr);
    bool online() const;
    bool active() const;
    bool listening() const { return server.isListening(); }
    void open(int mode, const QString &host, quint16 port, const QString &serial, int baud);
    void close();
    bool send(const QByteArray &frame, bool urgent=false, bool periodicPoll=false);
    bool sendRealtime(const QByteArray &frames);
    void clearRealtime(){realtime.clear();}
    quint64 receivedBytes() const {return rxBytes;}
    quint64 transmittedBytes() const {return txBytes;}
    quint64 receiveChunks() const {return rxChunks;}
    bool busy() const;
signals:
    void stateChanged(bool connected, const QString &description);
    void received(const QByteArray &bytes);
    void transmitted(const QByteArray &bytes, bool periodicPoll);
    void message(const QString &text);
    void trafficChanged();
private:
    QTcpSocket *socket=nullptr;
    QTcpServer server;
#ifdef MHF_HAS_SERIALPORT
    QSerialPort serialPort;
#endif
    QTimer pace;
    struct OutboundFrame { QByteArray bytes; bool periodicPoll; };
    QQueue<OutboundFrame> queue;
    QByteArray realtime;
    quint64 rxBytes=0,txBytes=0,rxChunks=0;
    void attach(QTcpSocket *s);
    void readSocket(QTcpSocket *s);
    void deliverReceived(const QByteArray &bytes);
    void pump();
};
