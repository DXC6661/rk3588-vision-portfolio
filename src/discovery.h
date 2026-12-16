#pragma once
#include <QObject>
#include <QHostAddress>
#include <QUdpSocket>
#include <QTimer>
#include <QList>
class DiscoveryAnnouncer:public QObject {
    Q_OBJECT
public:
    explicit DiscoveryAnnouncer(QObject *parent=nullptr);
    void start(const QHostAddress &localAddress,quint16 tcpPort);
    void stop();
signals:
    void message(const QString &text);
private:
    struct Route {QUdpSocket *socket;QHostAddress broadcast;bool reported;};
    QList<Route> routes;
    QByteArray packet;
    QTimer timer;
    void announce();
};
