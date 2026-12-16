#include "camerazoomcontroller.h"
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QNetworkProxy>
#include <QUrlQuery>

CameraZoomController::CameraZoomController(QObject *parent)
    : QObject(parent), network(this)
{
    network.setProxy(QNetworkProxy::NoProxy);
    refresh.setSingleShot(true);
    connect(&refresh, &QTimer::timeout, this, &CameraZoomController::pump);
}

CameraZoomController::~CameraZoomController()
{
    refresh.stop();
    if(currentReply){
        disconnect(currentReply, nullptr, this, nullptr);
        currentReply->abort();
    }
}

bool CameraZoomController::sameSettings(const Settings &a, const Settings &b)
{
    return a.endpoint==b.endpoint && a.user==b.user && a.password==b.password;
}

bool CameraZoomController::configured() const
{
    return settings.endpoint.isValid() && !settings.endpoint.host().isEmpty()
            && (settings.endpoint.scheme()=="http" || settings.endpoint.scheme()=="https");
}

bool CameraZoomController::busy() const
{
    return currentReply || pendingStop || pendingPreset!=0;
}

bool CameraZoomController::moving() const
{
    return direction!=0 || currentCommand==Command::Zoom || refresh.isActive();
}

void CameraZoomController::announceActivity()
{
    const bool active=busy() || moving();
    if(active!=lastActivity){lastActivity=active;emit activityChanged(active);}
}

void CameraZoomController::configure(const QUrl &rtsp, const QUrl &endpoint,
                                     const QString &user, const QString &password)
{
    Settings next;
    if(endpoint.isEmpty()){
        next.endpoint.setScheme("http");
        next.endpoint.setHost(rtsp.host());
    }else next.endpoint=endpoint;
    next.endpoint.setUserInfo(QString());
    next.endpoint.setPath(QString());
    next.endpoint.setQuery(QString());
    next.endpoint.setFragment(QString());
    next.user=user.isEmpty()?rtsp.userName():user;
    next.password=password.isEmpty()?rtsp.password():password;
    if(sameSettings(next,settings) && !hasPendingSettings)return;
    // Complete an outstanding stop at the OLD camera before changing endpoint.
    direction=0;pendingPreset=0;refresh.stop();zoomAcknowledged=false;
    pendingSettings=next;hasPendingSettings=true;
    if(needsStop || currentCommand==Command::Zoom || currentCommand==Command::Preset)
        pendingStop=true;
    pump();
}

void CameraZoomController::startZoom(int requestedDirection)
{
    if(!configured() || hasPendingSettings){emit message("请先设置有效的相机控制地址。");return;}
    if(requestedDirection!=1 && requestedDirection!=-1)return;
    if(direction==requestedDirection)return;
    const bool changingDirection=direction!=0 && direction!=requestedDirection;
    direction=requestedDirection;pendingPreset=0;refresh.stop();zoomAcknowledged=false;
    if(changingDirection || currentCommand==Command::Preset)pendingStop=true;
    pump();
}

void CameraZoomController::stop()
{
    direction=0;pendingPreset=0;refresh.stop();zoomAcknowledged=false;
    if(needsStop || currentCommand==Command::Zoom || currentCommand==Command::Preset)
        pendingStop=true;
    pump();
}

void CameraZoomController::setPreset(int preset)
{
    if(!configured() || hasPendingSettings){emit message("请先设置有效的相机控制地址。");return;}
    if(preset<1 || preset>30){emit message("相机倍率预置档位范围为 1–30。");return;}
    direction=0;refresh.stop();zoomAcknowledged=false;pendingPreset=preset;
    if(needsStop || currentCommand==Command::Zoom || currentCommand==Command::Preset)
        pendingStop=true;
    pump();
}

void CameraZoomController::pump()
{
    if(currentReply){announceActivity();return;}
    if(pendingStop){
        pendingStop=false;
        if(configured()){send(Command::Stop);return;}
        needsStop=false;
    }
    if(hasPendingSettings){
        settings=pendingSettings;pendingSettings=Settings();hasPendingSettings=false;
    }
    if(!configured()){announceActivity();return;}
    if(pendingPreset){const int preset=pendingPreset;pendingPreset=0;send(Command::Preset,preset);return;}
    if(direction && !refresh.isActive()){send(Command::Zoom,direction);return;}
    announceActivity();
}

void CameraZoomController::send(Command command, int value)
{
    QUrl url=settings.endpoint;
    QUrlQuery query;
    query.addQueryItem("username",settings.user);
    query.addQueryItem("password",settings.password);
    if(command==Command::Zoom){
        url.setPath("/HAPI/V1.0/ptz_ctrl/zoom");
        query.addQueryItem("direction",value>0?"in":"out");
        // Bounded motion survives a lost stop request without an endless zoom.
        query.addQueryItem("autostop","400");
        needsStop=true;
    }else if(command==Command::Preset){
        url.setPath("/HAPI/V1.0/ptz_ctrl/preset");
        query.addQueryItem("method","call");
        query.addQueryItem("presetno",QString::number(value));
        needsStop=true;
    }else{
        url.setPath("/HAPI/V1.0/ptz_ctrl/stop");
        needsStop=false;
    }
    url.setQuery(query);
    QNetworkRequest request(url);
    // Never forward credential-bearing query strings to an HTTP redirect.
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
    request.setRawHeader("Cache-Control","no-store");
    currentCommand=command;
    auto reply=network.get(request);
    currentReply=reply;
    auto timeout=new QTimer(reply);
    timeout->setSingleShot(true);
    connect(timeout,&QTimer::timeout,reply,[reply]{reply->setProperty("zoomTimedOut",true);reply->abort();});
    connect(reply,&QNetworkReply::finished,this,[this,reply,command,value]{finished(reply,command,value);});
    timeout->start(1200);
    announceActivity();
}

void CameraZoomController::finished(QNetworkReply *reply, Command command, int value)
{
    if(currentReply!=reply){reply->deleteLater();return;}
    const int status=reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const bool success=reply->error()==QNetworkReply::NoError && status>=200 && status<300;
    const bool timedOut=reply->property("zoomTimedOut").toBool();
    const int networkError=int(reply->error());
    currentReply.clear();currentCommand=Command::None;
    reply->deleteLater();
    if(!success){
        // errorString often embeds the URL/password, so report numeric codes only.
        emit message(timedOut?QString("相机控制超时，请检查相机网络和控制端口。"):
                     QString("相机控制失败（HTTP %1，网络错误 %2），请检查地址和认证信息。").arg(status).arg(networkError));
        direction=0;pendingPreset=0;refresh.stop();
        if(command!=Command::Stop && needsStop)pendingStop=true;
    }else if(command==Command::Zoom){
        if(direction && !pendingStop && !hasPendingSettings){
            if(!zoomAcknowledged){emit message(value>0?"相机已响应拉近请求；松开停止。":"相机已响应拉远请求；松开停止。");zoomAcknowledged=true;}
            refresh.start(180);
        }
    }else if(command==Command::Preset){
        emit message(QString("相机已响应 %1X 预置请求；实际倍率以画面为准。").arg(value));
    }else{
        emit message("相机已响应停止变倍请求。");
    }
    pump();
}
