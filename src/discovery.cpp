#include "discovery.h"
#include "../firmware_reference/discovery_protocol.h"
#include <QNetworkInterface>
#include <QSet>
DiscoveryAnnouncer::DiscoveryAnnouncer(QObject *parent):QObject(parent){
    timer.setInterval(1000);connect(&timer,&QTimer::timeout,this,&DiscoveryAnnouncer::announce);
}
void DiscoveryAnnouncer::start(const QHostAddress &localAddress,quint16 tcpPort){
    stop();uint8_t raw[MHF_DISCOVERY_PACKET_SIZE];
    if(!MhfDiscovery_Encode(raw,tcpPort,MHF_DISCOVERY_GROUP))return;
    packet=QByteArray(reinterpret_cast<const char*>(raw),sizeof(raw));QSet<quint32> seen;
    for(const auto &iface:QNetworkInterface::allInterfaces()){
        if(!(iface.flags()&QNetworkInterface::IsUp) || !(iface.flags()&QNetworkInterface::CanBroadcast) || (iface.flags()&QNetworkInterface::IsLoopBack))continue;
        for(const auto &entry:iface.addressEntries()){
            if(entry.ip().protocol()!=QAbstractSocket::IPv4Protocol)continue;
            const auto ip=entry.ip().toIPv4Address();
            if(localAddress!=QHostAddress::AnyIPv4 && localAddress.toIPv4Address()!=0 && entry.ip()!=localAddress)continue;
            const auto mask=entry.netmask().toIPv4Address();const auto hostMask=~mask;
            if(seen.contains(ip) || !mask || hostMask<3u || (hostMask&(hostMask+1u)) ||
               !(ip&hostMask) || (ip&hostMask)==hostMask)continue;
            seen.insert(ip);auto socket=new QUdpSocket(this);
            if(!socket->bind(entry.ip(),0)){emit message("自动发现无法绑定网卡："+entry.ip().toString());delete socket;continue;}
            auto broadcast=entry.broadcast();
            if(broadcast.isNull())broadcast=QHostAddress(ip|~entry.netmask().toIPv4Address());
            routes.append(Route{socket,broadcast,false});
        }
    }
    if(routes.isEmpty()){emit message("当前接口没有可用的IPv4广播网卡，仍可等待已配置目标IP的主控接入。");return;}
    emit message(QString("UDP自动发现已启动（端口%1），等待支持发现协议的主控连接。").arg(MHF_DISCOVERY_UDP_PORT));
    announce();timer.start();
}
void DiscoveryAnnouncer::stop(){timer.stop();for(const auto &route:routes)delete route.socket;routes.clear();packet.clear();}
void DiscoveryAnnouncer::announce(){
    for(auto &route:routes)if(route.socket->writeDatagram(packet,route.broadcast,MHF_DISCOVERY_UDP_PORT)!=packet.size() && !route.reported){
        route.reported=true;emit message("自动发现广播发送失败："+route.socket->errorString());
    }
}
