#include "mainwindow.h"
#include <QtWidgets>
#include "camerastream.h"
#include "camerazoomcontroller.h"
#include "motorpipanel.h"
#include "videocanvas.h"
#include <QtEndian>
#include <QNetworkInterface>
#include <QScopedValueRollback>
#include <QWindow>
#include <QScreen>
#include <QFontDatabase>
#include <QStandardPaths>
#include <QFileInfo>
#include <QDir>
#include <QInputDialog>
#include <QMenu>
#include <QAction>
#include <cmath>
#include <memory>

namespace {
QFont pickReadoutFont() {
#ifdef Q_OS_WIN
    QFont font("Consolas");
#else
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    const QStringList families = QFontDatabase().families();
    for (const auto &candidate : QStringList{"DejaVu Sans Mono", "Noto Sans Mono CJK SC", "Liberation Mono"}) {
        if (families.contains(candidate)) { font.setFamily(candidate); break; }
    }
#endif
    font.setPixelSize(12);
    font.setWeight(QFont::DemiBold);
    font.setStyleHint(QFont::Monospace);
    return font;
}
void hardenSettingsPermissions(QSettings &settings) {
#ifdef Q_OS_UNIX
    settings.sync();
    const QString path = settings.fileName();
    if (!path.isEmpty() && QFile::exists(path))
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
#else
    Q_UNUSED(settings);
#endif
}
bool isTemporaryCameraUrl(const QString &text) {
    const QUrl url(text.trimmed(), QUrl::StrictMode);
    return !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment();
}
constexpr int jogRampMs=120;
constexpr int jogTickMs=30;
constexpr int jogStopTimeoutMs=600;
// A low A4 speed can latch MaxSpeed (0x20) on MHF9025 firmware 23.7.
constexpr double positionSpeedDps=15.;
constexpr int logHistorySize=5000;
constexpr int followFreshMs=350;
constexpr int followKeepaliveMs=50;
constexpr int followAngleIntervalMs=250;
constexpr int followAngleReplyWindowMs=33;
constexpr int followAngleFreshMs=1500;
constexpr int servoStateFreshMs=3000;
const QString servoEnabled=QString::fromUtf8("已使能");
const QString servoDisabled=QString::fromUtf8("已失能");
bool isStatusQuery(quint8 command) { return command==0x92 || command==0x9c || command==0x9a; }
QDoubleSpinBox *number(double min,double max,double value,int digits=2) {
    auto n=new QDoubleSpinBox; n->setRange(min,max);n->setDecimals(digits);n->setValue(value);
    n->setSingleStep(digits?0.1:1);return n;
}
QSpinBox *integer(int lo,int hi,int value) {auto n=new QSpinBox;n->setRange(lo,hi);n->setValue(value);return n;}
QPushButton *button(const QString &s,QGridLayout *grid,int r,int c) {
    auto b=new QPushButton(s);grid->addWidget(b,r,c);return b;
}
}
MainWindow::MainWindow() {
    clock.start();
    tracker=new TrackingWorker(this);
    setWindowTitle("MHF 转台 · 通道04/05配套版");resize(1380,900);setMinimumSize(1080,740);
    QFile theme(":/theme.qss");if(theme.open(QIODevice::ReadOnly))setStyleSheet(QString::fromUtf8(theme.readAll()));
    auto central=new QWidget;central->setObjectName("Workspace");setCentralWidget(central);
    auto shell=new QHBoxLayout(central);shell->setContentsMargins(0,0,0,0);shell->setSpacing(0);
    auto sidebar=new QWidget;sidebar->setObjectName("Sidebar");sidebar->setFixedWidth(210);
    auto side=new QVBoxLayout(sidebar);side->setContentsMargins(18,28,18,22);side->setSpacing(7);
    auto brand=new QLabel("MHF Studio");brand->setObjectName("Brand");side->addWidget(brand);
    auto sub=new QLabel("自研双轴转台");sub->setObjectName("Muted");side->addWidget(sub);side->addSpacing(32);
    auto workspace=new QWidget;auto root=new QVBoxLayout(workspace);root->setContentsMargins(0,0,0,0);root->setSpacing(0);
    auto topTools=new QWidget;topTools->setObjectName("OverlayTools");topTools->setFixedHeight(35);
    auto header=new QHBoxLayout(topTools);header->setContentsMargins(10,4,10,4);header->setSpacing(4);
    auto pidToggle=new QPushButton("视觉 PID");pidToggle->setObjectName("ToggleVisualPid");pidToggle->setCheckable(true);header->addWidget(pidToggle);
    auto pages=new QStackedWidget;pages->setObjectName("WorkspacePages");
    status=new QLabel("未监听",topTools);status->setObjectName("Status");status->setTextFormat(Qt::PlainText);status->setMaximumWidth(350);
    auto globalStop=new QPushButton("停止两轴 Esc",topTools);globalStop->setObjectName("Stop");globalStop->setShortcut(QKeySequence(Qt::Key_Escape));
    root->addWidget(topTools);root->addWidget(pages,1);
    shell->addWidget(sidebar);shell->addWidget(workspace,1);
    auto overview=new QWidget;auto overviewLayout=new QVBoxLayout(overview);overviewLayout->setContentsMargins(0,0,0,0);overviewLayout->setSpacing(12);pages->addWidget(overview);
    auto intro=new QLabel("双轴转台");intro->setObjectName("HeroTitle");overviewLayout->addWidget(intro);
    auto description=new QLabel("连接设备，设置两轴目标，然后开始运动。");description->setObjectName("Muted");overviewLayout->addWidget(description);overviewLayout->addSpacing(4);
    auto columns=new QHBoxLayout;columns->setSpacing(20);overviewLayout->addLayout(columns,1);
    auto visual=new QVBoxLayout;visual->setSpacing(14);columns->addLayout(visual,1);
    auto camera=new QGroupBox("相机画面");auto camLayout=new QVBoxLayout(camera);camLayout->setSpacing(12);
    auto cameraStack=new QStackedWidget;cameraStack->setMinimumSize(350,230);
    auto empty=new QWidget;empty->setStyleSheet("background:#f5f5f1;border-radius:10px;");
    auto emptyLayout=new QVBoxLayout(empty);emptyLayout->addStretch();auto glyph=new QLabel("◎");glyph->setAlignment(Qt::AlignCenter);glyph->setStyleSheet("font-size:42px;color:#acaca0;");emptyLayout->addWidget(glyph);
    auto emptyTitle=new QLabel("等待连接相机");emptyTitle->setAlignment(Qt::AlignCenter);emptyTitle->setStyleSheet("font-size:17px;color:#57574f;");emptyLayout->addWidget(emptyTitle);
    auto emptySub=new QLabel("打开视频流，查看转台实时画面");emptySub->setObjectName("Muted");emptySub->setAlignment(Qt::AlignCenter);emptyLayout->addWidget(emptySub);emptyLayout->addStretch();cameraStack->addWidget(empty);
    video=new VideoCanvas;cameraStack->addWidget(video);camLayout->addWidget(cameraStack,1);
    auto cameraBottom=new QHBoxLayout;auto cameraLabel=new QLabel("相机  ·  192.168.1.133");cameraLabel->setObjectName("Muted");cameraBottom->addWidget(cameraLabel);cameraBottom->addStretch();
    auto play=new QPushButton("打开画面");auto pause=new QPushButton("关闭");cameraBottom->addWidget(play);cameraBottom->addWidget(pause);camLayout->addLayout(cameraBottom);visual->addWidget(camera,1);
    player=new CameraStream(this);
    cameraZoom=new CameraZoomController(this);
    connect(player,&CameraStream::frameDecoded,this,[this](const QImage &image,qint64 decodedAt){
        if(player->stopping())return;
        const auto capturedAt=decodedAt-clock.msecsSinceReference();
        lastDecodedVideoAt.store(capturedAt,std::memory_order_relaxed);
        tracker->submit(image,capturedAt);
    },Qt::DirectConnection);
    connect(player,&CameraStream::frameReady,this,[this,cameraStack]{
        qint64 decodedAt=0;
        const auto image=player->takeLatestFrame(decodedAt);
        if(image.isNull()||player->stopping())return;
        lastVideoFrameAt=decodedAt-clock.msecsSinceReference();
        cameraStack->setCurrentWidget(video);video->setFrame(image);readoutsDirty=true;
    });
    connect(player,&QThread::finished,this,[this,cameraStack]{
        lastDecodedVideoAt.store(-10000,std::memory_order_relaxed);lastVideoFrameAt=-10000;
        if(player->localPlayback()&&!player->stopping()&&!localPlaybackFailed)record("本地视频回放结束。");
        localVideoName.clear();
        stopTracking();cameraStack->setCurrentIndex(0);video->setFrame(QImage());readoutsDirty=true;
    });
    connect(player,&CameraStream::opened,this,[this,cameraLabel](const QString &description){
        cameraLabel->setText((player->localPlayback()?"本地视频 · ":"相机 · ")+description);
        record((player->localPlayback()?"本地视频已解码：":"相机画面已解码：")+description);
        readoutsDirty=true;
    });
    connect(player,&CameraStream::failed,this,[this](const QString &message){
        if(player->localPlayback())localPlaybackFailed=true;
        record((player->localPlayback()?"回放：":"相机：")+message);
        readoutsDirty=true;
    });
    auto info=new QGroupBox("电机遥测");auto il=new QVBoxLayout(info);il->setSpacing(10);target=new QLabel("尚未发送位置目标");feedback=new QLabel("等待电机反馈");feedback->setWordWrap(true);feedback->setObjectName("Muted");telemetry=new QLabel("X / Y · 等待电机反馈");telemetry->setWordWrap(true);telemetry->setObjectName("Telemetry");il->addWidget(telemetry);il->addWidget(target);il->addWidget(feedback);visual->addWidget(info);
    auto laser=new QGroupBox("650激光器");auto laserLayout=new QVBoxLayout(laser);
    auto laserRow=new QHBoxLayout;
    auto laserLevel=new QComboBox;laserLevel->setObjectName("LaserLevel");for(int level=1;level<=10;++level)laserLevel->addItem(QString::number(level)+" 档",level);
    auto laserOn=new QPushButton("开启 / 应用档位");laserOn->setObjectName("LaserOn");
    auto laserOff=new QPushButton("关闭激光");laserOff->setObjectName("LaserOff");
    laserRow->addWidget(new QLabel("输出档位"));laserRow->addWidget(laserLevel);laserRow->addStretch();laserRow->addWidget(laserOn);laserRow->addWidget(laserOff);
    laserLayout->addLayout(laserRow);
    auto laserStatus=new QLabel("状态未知 · 等待主控连接");laserStatus->setObjectName("LaserStatus");laserStatus->setWordWrap(true);laserLayout->addWidget(laserStatus);visual->addWidget(laser);
    laserOn->setEnabled(false);laserOff->setEnabled(false);
    connect(&link,&Link::stateChanged,this,[laserOn,laserOff,laserStatus](bool online,const QString &){
        laserOn->setEnabled(online);laserOff->setEnabled(online);
        laserStatus->setText(online?"状态未知 · 可发送开关命令":"状态未知 · 等待主控连接");
    });
    auto sendLaser=[this,laserLevel,laserStatus](bool on){
        if(!link.online() || shutdownPending)return;
        if(on && motorPi && motorPi->busy()){record("电机 PI 参数操作中，请稍后开启信标光。");return;}
        if(!on || laserRequestedOn)link.send(QByteArray::fromHex("aaf3b300000050"),true);
        // APD650 examples and existing F405 parser use seven bytes, without CR/LF.
        QByteArray frame=QByteArray::fromHex("aaf3b3000000");
        frame[3]=char(on?1:0);frame[4]=char(on?laserLevel->currentData().toInt():0);
        frame.append(char(Motor::sum(frame)));
        if(on){if(link.send(frame)){laserRequestedOn=true;laserStatus->setText("开启/重新应用档位命令已排队");}}else{laserRequestedOn=false;laserStatus->setText("关闭命令已排队");}
    };
    connect(laserOn,&QPushButton::clicked,this,[sendLaser]{sendLaser(true);});
    connect(laserOff,&QPushButton::clicked,this,[sendLaser]{sendLaser(false);});
    connect(&link,&Link::transmitted,this,[laserStatus](const QByteArray &frame){
        if(frame.size()!=7 || frame.left(3)!=QByteArray::fromHex("aaf3b3"))return;
        laserStatus->setText(quint8(frame[3])?
            QString("已发送开启%1档命令 · 未收到设备状态确认").arg(quint8(frame[4])):
            "已发送关闭命令 · 未收到设备状态确认");
    });
    auto axes=new QGroupBox("伺服控制");axes->setObjectName("ServoPanel");axes->setFixedWidth(280);auto f=new QVBoxLayout(axes);f->setSpacing(8);columns->addWidget(axes);
    motionMode=new QComboBox;motionMode->setObjectName("MotionMode");motionMode->addItems({"速度模式 · 按住移动","位置模式 · 点击走一步"});f->addWidget(motionMode);
    motionHint=new QLabel("按住方向键移动，松开减速并保持");motionHint->setWordWrap(true);f->addWidget(motionHint);
    xId=integer(1,32,1);yId=integer(1,32,1);xId->setObjectName("XMotorId");yId->setObjectName("YMotorId");x=number(-180,180,0);y=number(-180,180,0);
    jogSpeedControl=number(.01,20,5);step=number(.01,20,.5);limit=number(.01,327.67,180);
    for(auto control:{jogSpeedControl,step}){control->setParent(axes);control->hide();}
    armed=new QCheckBox("允许运动");armed->setObjectName("ArmMotion");f->addWidget(armed);
    auto go=new QPushButton("发送双轴绝对目标");go->setObjectName("Primary");
    auto grid=new QGridLayout;grid->setSpacing(8);f->addLayout(grid);
    auto yp=button("↑ 上",grid,0,1);auto xm=button("← 左",grid,1,0);
    auto center=button("停止",grid,1,1);center->setObjectName("DirectionStop");
    auto xp=button("右 →",grid,1,2);auto ym=button("↓ 下",grid,2,1);
    xm->setObjectName("DirectionLeft");xp->setObjectName("DirectionRight");ym->setObjectName("DirectionDown");yp->setObjectName("DirectionUp");
    for(auto b:{xm,xp,ym,yp}){b->setAutoRepeat(false);b->setFocusPolicy(Qt::NoFocus);}
    servoEnable=button("转台使能",grid,3,0);servoEnable->setObjectName("ServoEnable");
    servoDisable=button("转台失能",grid,3,2);servoDisable->setObjectName("ServoDisable");
    f->addStretch();auto stop=new QPushButton("停止两轴");stop->setObjectName("Stop");f->addWidget(stop);
    auto bottom=new QLabel("绝对位置控制  ·  未连接时不会发送命令");bottom->setObjectName("Muted");overviewLayout->addWidget(bottom);

    // Video is the canvas; translucent panels sit over it, as in TrackAim.
    overviewLayout->removeWidget(intro);intro->hide();overviewLayout->removeWidget(description);description->hide();
    overviewLayout->removeWidget(bottom);bottom->hide();overviewLayout->removeItem(columns);
    visual->removeWidget(camera);visual->removeWidget(info);visual->removeWidget(laser);
    columns->removeWidget(axes);columns->removeItem(visual);delete visual;delete columns;
    auto stage=new QWidget;stage->setObjectName("VideoStage");auto stageLayout=new QGridLayout(stage);stageLayout->setContentsMargins(0,0,0,0);
    camLayout->removeWidget(cameraStack);stageLayout->addWidget(cameraStack,0,0);
    auto overlay=new QWidget;overlay->setObjectName("VideoOverlay");overlay->setFocusPolicy(Qt::ClickFocus);overlay->setMouseTracking(true);overlay->installEventFilter(this);auto ol=new QGridLayout(overlay);ol->setContentsMargins(16,16,16,16);ol->setSpacing(14);
    connect(motionMode,QOverload<int>::of(&QComboBox::activated),overlay,[overlay](int){overlay->setFocus();});
    auto fps=new QLabel("解码 — FPS / 显示 — FPS");fps->setObjectName("CameraFps");
    info->setTitle("运行信息");info->setObjectName("InformationPanel");info->setFixedWidth(330);
    il->insertWidget(0,cameraLabel);il->insertWidget(1,fps);target->hide();feedback->hide();
    auto nowLabel=new QLabel;il->insertWidget(0,nowLabel);
    auto clockTimer=new QTimer(this);connect(clockTimer,&QTimer::timeout,this,[nowLabel]{nowLabel->setText(QDateTime::currentDateTime().toString("yyyy-MM-dd  HH:mm:ss"));});clockTimer->start(1000);
    auto addressNote=new QLabel;addressNote->setWordWrap(true);f->insertWidget(1,addressNote);
    auto updateAddress=[this,addressNote]{addressNote->setText(QString("水平X电机ID %1 / 俯仰Y电机ID %2 · 通道见连接设置").arg(xId->value()).arg(yId->value()));};
    connect(xId,QOverload<int>::of(&QSpinBox::valueChanged),this,[updateAddress](int){updateAddress();});
    connect(yId,QOverload<int>::of(&QSpinBox::valueChanged),this,[updateAddress](int){updateAddress();});updateAddress();
    laserOn->setText("开启 / 应用");laserOff->setText("关闭");laserRow->removeWidget(laserOn);laserRow->removeWidget(laserOff);
    auto laserButtons=new QHBoxLayout;laserButtons->addWidget(laserOn);laserButtons->addWidget(laserOff);laserLayout->insertLayout(1,laserButtons);
    laser->setTitle("650信标光");f->insertWidget(f->count()-2,laser);
    stageLayout->addWidget(overlay,0,0);overlay->raise();
    camera->hide();overviewLayout->addWidget(stage,1);
    auto rendered=std::make_shared<int>(0);auto decoded=std::make_shared<double>(0);auto frameClock=std::make_shared<QElapsedTimer>();frameClock->start();
    connect(player,&CameraStream::frameRate,this,[this,decoded](double value){*decoded=value;decodedFps=value;readoutsDirty=true;});
    connect(player,&CameraStream::frameReady,this,[rendered]{++*rendered;});
    auto fpsTimer=new QTimer(this);fpsTimer->setInterval(1000);
    connect(fpsTimer,&QTimer::timeout,this,[fps,rendered,decoded,frameClock,this]{
        fps->setText(player->isRunning()?QString("解码 %1 FPS / 显示 %2 FPS").arg(*decoded,0,'f',1).arg(*rendered*1000.0/qMax<qint64>(1,frameClock->restart()),0,'f',1):"相机未播放");
        *rendered=0;if(!player->isRunning()){*decoded=0;frameClock->restart();}
    });fpsTimer->start();

    auto settingsPage=new QWidget;auto settingsLayout=new QVBoxLayout(settingsPage);settingsLayout->setContentsMargins(0,0,0,0);settingsLayout->setSpacing(16);
    auto settingsScroll=new QScrollArea;settingsScroll->setWidgetResizable(true);settingsScroll->setWidget(settingsPage);pages->addWidget(settingsScroll);
    auto settingsTitle=new QLabel("连接你的设备");settingsTitle->setObjectName("HeroTitle");settingsLayout->addWidget(settingsTitle);
    auto settingsSub=new QLabel("主控作为TCP客户端接入，上位机启动服务器监听。");settingsSub->setObjectName("Muted");settingsLayout->addWidget(settingsSub);
    auto settingsColumns=new QHBoxLayout;settingsColumns->setSpacing(20);settingsLayout->addLayout(settingsColumns);
    auto net=new QGroupBox("主控连接");auto form=new QFormLayout(net);form->setVerticalSpacing(14);form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    mode=new QComboBox(this);mode->addItems({"TCP客户端（已停用）","TCP服务器（主控主动接入）","串口调试（已停用）"});mode->setCurrentIndex(1);mode->setVisible(false);
#ifdef Q_OS_WIN
    const QString defaultSerial="COM3";
#else
    const QString defaultSerial="/dev/ttyUSB0";
#endif
    host=new QLineEdit("0.0.0.0",this);host->hide();auto hostPicker=new QComboBox;hostPicker->setObjectName("LocalInterfaceCombo");port=integer(1,65535,9999);serial=new QLineEdit(defaultSerial);
    baud=new QComboBox;baud->addItems({"115200","1000000","2000000","4000000"});baud->setCurrentIndex(1);
    protocol=new QComboBox;protocol->setObjectName("MotorProtocol");protocol->addItems({"广播 / 当前板卡不支持","单播 / 常规协议 · 115200"});
    qobject_cast<QStandardItemModel*>(protocol->model())->item(0)->setEnabled(false);protocol->setCurrentIndex(1);
    auto hostLabel=new QLabel("电脑本机IP");auto portLabel=new QLabel("通信端口");
    auto role=new QLabel("TCP服务器 · 主控主动连接");role->setObjectName("ServerRole");form->addRow("上位机角色",role);form->addRow(hostLabel,hostPicker);form->addRow(portLabel,port);
    form->addRow("串口",serial);form->addRow("波特率",baud);form->addRow("协议",protocol);
    auto baudHint=new QLabel("通道协议 A5 5A：04=串口4，05=串口5；水平/俯仰对应关系在右侧选择。电机115200、8N1，两轴实际ID可以相同。");
    baudHint->setObjectName("MotorBaudHint");baudHint->setProperty("class","Muted");baudHint->setWordWrap(true);form->addRow(baudHint);
    auto networkHint=new QLabel;networkHint->setObjectName("Muted");networkHint->setWordWrap(true);form->addRow(networkHint);
    communicationReadout=new QLabel;communicationReadout->setObjectName("CommunicationReadout");communicationReadout->setWordWrap(true);form->addRow(communicationReadout);
    auto autoDiscover=new QCheckBox("自动发现主控（需主控固件支持）");autoDiscover->setObjectName("AutoDiscovery");
    autoDiscover->setChecked(QSettings().value("server/autoDiscovery",false).toBool());form->addRow(autoDiscover);
    connect(autoDiscover,&QCheckBox::toggled,this,[](bool on){QSettings().setValue("server/autoDiscovery",on);});
    auto refreshIps=new QPushButton("刷新网卡");
    auto loadOld=new QPushButton("沿用旧转台连接配置");
    loadOld->setToolTip("读取TrackAim保存的电脑IP和端口；没有历史设置时使用旧程序默认0.0.0.0:2000。需与当前主控目标配置匹配。");
    connect(loadOld,&QPushButton::clicked,this,[this]{
        QSettings old("TrackAim","TrackAim");
        host->setText(old.value("startup/motorLocalIp","0.0.0.0").toString());
        port->setValue(old.value("startup/motorListenPort",2000).toInt());
        record("已载入旧转台的电脑IP和端口，请确认主控客户端配置的目标地址与之相同。");
    });
    auto enumerateIps=[this,hostPicker]{
        const QSignalBlocker blocker(hostPicker);const QString selected=host->text();hostPicker->clear();
        hostPicker->addItem("自动 · 所有IPv4网卡（0.0.0.0）","0.0.0.0");
        for(const auto &iface:QNetworkInterface::allInterfaces()){
            const bool up=iface.flags()&QNetworkInterface::IsUp;bool hasIp=false;
            for(const auto &entry:iface.addressEntries())if(entry.ip().protocol()==QAbstractSocket::IPv4Protocol){
                hasIp=true;const auto ip=entry.ip().toString();
                const auto label=iface.humanReadableName()+"  ·  "+ip+(up?"":"  [未启用]");
                hostPicker->addItem(label,ip);hostPicker->setItemData(hostPicker->count()-1,label,Qt::ToolTipRole);
            }
            if(!hasIp){const auto label=iface.humanReadableName()+"  ·  无IPv4地址";
                hostPicker->addItem(label,QVariant());
                qobject_cast<QStandardItemModel*>(hostPicker->model())->item(hostPicker->count()-1)->setEnabled(false);
            }
        }
        int selectedIndex=hostPicker->findData(selected);
        if(selectedIndex<0){hostPicker->addItem("已保存地址（本机未检测到） · "+selected,selected);selectedIndex=hostPicker->count()-1;}
        hostPicker->setCurrentIndex(selectedIndex);
    };
    connect(hostPicker,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this,hostPicker](int index){
        if(index>=0 && hostPicker->itemData(index).isValid())host->setText(hostPicker->itemData(index).toString());
    });
    connect(host,&QLineEdit::textChanged,this,[enumerateIps](const QString &){enumerateIps();});
    auto ipTools=new QHBoxLayout;ipTools->addWidget(refreshIps);ipTools->addWidget(loadOld);form->addRow(ipTools);
    connect(refreshIps,&QPushButton::clicked,this,enumerateIps);enumerateIps();
    auto nicTimer=new QTimer(this);nicTimer->setInterval(5000);
    connect(nicTimer,&QTimer::timeout,this,[this,enumerateIps]{if(!link.active())enumerateIps();});nicTimer->start();
    auto buttons=new QHBoxLayout;auto open=new QPushButton("连接转台");open->setObjectName("Primary");auto close=new QPushButton("断开连接");buttons->addWidget(open);buttons->addWidget(close);form->addRow(buttons);settingsColumns->addWidget(net,1);
    auto motorSettings=new QGroupBox("电机参数");auto mf=new QFormLayout(motorSettings);mf->setVerticalSpacing(14);mf->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    mf->addRow("水平X电机实际ID",xId);mf->addRow("俯仰Y电机实际ID",yId);mf->addRow("目标限位 / ±°",limit);
    xChannel=new QComboBox;xChannel->setObjectName("HorizontalChannel");xChannel->addItem("水平X=05，俯仰Y=04",5);xChannel->addItem("水平X=04，俯仰Y=05",4);
    reverseX=new QCheckBox("反转水平左右");reverseX->setObjectName("ReverseHorizontal");reverseY=new QCheckBox("反转俯仰上下");reverseY->setObjectName("ReversePitch");
    QSettings calibration;xChannel->setCurrentIndex(qMax(0,xChannel->findData(calibration.value("mapping/xPort",5).toInt())));reverseX->setChecked(calibration.value("mapping/reverseX",true).toBool());reverseY->setChecked(calibration.value("mapping/reverseY",true).toBool());
    zeroSet=calibration.value("zero/valid",false).toBool();zeroRaw[0]=calibration.value("zero/xRaw",0).toDouble();zeroRaw[1]=calibration.value("zero/yRaw",0).toDouble();
    mf->addRow("物理通道映射",xChannel);mf->addRow(reverseX);mf->addRow(reverseY);
    auto calibrate=new QPushButton("将当前位置标定为正前方 / 水平零点");calibrate->setObjectName("CaptureZero");mf->addRow(calibrate);connect(calibrate,&QPushButton::clicked,this,&MainWindow::captureZero);
    auto mappingChanged=[this]{stopMotion();armed->setChecked(false);zeroSet=false;rawAngle.clear();motorAngle.clear();angleTime.clear();lastFeedback.clear();stateTime.clear();enableTime.clear();speedTime.clear();save();refreshTelemetry();record("轴映射/方向已保存；原标定已清除，请重新标定正前方。");};
    connect(xChannel,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[mappingChanged](int){mappingChanged();});connect(reverseX,&QCheckBox::toggled,this,[mappingChanged](bool){mappingChanged();});connect(reverseY,&QCheckBox::toggled,this,[mappingChanged](bool){mappingChanged();});
    mf->addRow("X轴绝对目标 / °",x);mf->addRow("Y轴绝对目标 / °",y);mf->addRow(go);
    auto state=new QPushButton("读取状态");state->setObjectName("ReadMotorStatus");auto clear=new QPushButton("清除错误");mf->addRow(state);mf->addRow(clear);
    auto settingsNote=new QLabel("目标限位仅作用于位置指令。请根据转台的实际行程设置。");settingsNote->setObjectName("Muted");settingsNote->setWordWrap(true);mf->addRow(settingsNote);settingsColumns->addWidget(motorSettings,1);
    motorPi = new MotorPiPanel(link, [this](int axis) -> QString {
        if (shutdownPending || !link.online()) return "连接不可用，请重新连接后读取。";
        if (armed->isChecked() || holding || followDriving || (autoFollow && autoFollow->isChecked()))
            return "请先停稳转台，取消自动跟瞄及允许运动。";
        if (laserRequestedOn) return "请先关闭 650 信标光。";
        const int key = axis + 1;
        if (!speedTime.contains(key) || clock.elapsed() - speedTime.value(key) > 2000 || motorSpeed.value(key) != "0")
            return "等待所选轴回传近期的零转速，再写入参数。";
        return {};
    }, [this](const QString &message) { record(message); }, settingsPage);
    settingsLayout->addWidget(motorPi);
    const auto syncPiAxes = [this] {
        motorPi->setAxisChannels(axisPort(0), axisPort(1), xId->value(), yId->value());
    };
    connect(xChannel, QOverload<int>::of(&QComboBox::currentIndexChanged), this, syncPiAxes);
    for (auto id : {xId, yId}) connect(id, QOverload<int>::of(&QSpinBox::valueChanged), this, syncPiAxes);
    syncPiAxes();
    auto cameraSettings=new QGroupBox("网络摄像头");auto cf=new QFormLayout(cameraSettings);cameraUrl=new QLineEdit(QSettings().value("camera/url","rtsp://192.168.1.133:554/stream0").toString());cameraUrl->setObjectName("CameraUrl");cf->addRow("视频流地址",cameraUrl);settingsLayout->addWidget(cameraSettings);settingsLayout->addStretch();
    cameraHttpPort=integer(1,65535,QSettings().value("camera/httpPort",80).toInt());cameraHttpPort->setObjectName("CameraHttpPort");
    cf->addRow("镜头控制 HTTP 端口",cameraHttpPort);
    auto zoomConfigNote=new QLabel("光学变倍沿用视频地址中的相机IP、用户名和密码；控制端口通常为80。与 TrackAim-dev 使用同一 HAPI 接口。");zoomConfigNote->setWordWrap(true);cf->addRow(zoomConfigNote);
    connect(cameraUrl,&QLineEdit::editingFinished,this,&MainWindow::configureCameraZoom);
    connect(cameraHttpPort,QOverload<int>::of(&QSpinBox::valueChanged),this,[this]{configureCameraZoom();});
    configureCameraZoom();
    auto trackSettings=new QGroupBox("MixFormerV2 跟瞄参数");auto tf=new QFormLayout(trackSettings);
    QSettings trackingSettings;
    trackingFovH=number(1,170,trackingSettings.value("tracking/fovH",59.).toDouble());trackingFovH->setObjectName("TrackingFovH");
    trackingFovV=number(1,170,trackingSettings.value("tracking/fovV",33.6).toDouble());trackingFovV->setObjectName("TrackingFovV");
    const double oldSpeed=trackingSettings.value("tracking/maxSpeed",5.).toDouble();
    trackingSpeed=number(.1,visualPidSpeedCeiling,trackingSettings.value("pid/maxSpeed",qFuzzyCompare(oldSpeed,5.)?15.:oldSpeed).toDouble());trackingSpeed->setObjectName("TrackingMaxSpeed");
    tf->addRow("水平视场角 / °",trackingFovH);tf->addRow("垂直视场角 / °",trackingFovV);
    auto trackNote=new QLabel(QString("在控制画面左上角点击「视觉 PID」调整参数和跟瞄限速。位置跟瞄用 PID 输出计算步进量，电机位置走速固定为 %1°/s。视场角用于角度误差显示，默认 59°×33.6°，请按当前镜头实际视场校准。").arg(positionSpeedDps,0,'f',2));trackNote->setWordWrap(true);tf->addRow(trackNote);settingsLayout->insertWidget(settingsLayout->count()-1,trackSettings);
    for(auto control:{trackingFovH,trackingFovV})connect(control,QOverload<double>::of(&QDoubleSpinBox::valueChanged),this,[this]{if(autoFollow)autoFollow->setChecked(false);follow.reset();save();});
    auto serialRows=[this,form](int index){const bool on=index==2;serial->setVisible(on);baud->setVisible(on);form->labelForField(serial)->setVisible(on);form->labelForField(baud)->setVisible(on);};
    connect(mode,QOverload<int>::of(&QComboBox::currentIndexChanged),this,serialRows);serialRows(0);
    auto connectionLabels=[this,hostPicker,hostLabel,portLabel,networkHint,open,close](int index){
        const bool serverMode=index==1;
        hostLabel->setText("电脑本机IP");portLabel->setText("服务器端口");
        host->setToolTip(serverMode?"0.0.0.0表示监听本机所有IPv4网卡；不要填写主控IP。":"主控TCP服务器的地址。");
        networkHint->setText(serverMode?"选择电脑网卡，服务器端口设9999。主控客户端的目标地址须设为该电脑真实IP:9999；主控自身192.168.1.200不是这里的监听地址。":"备用连接方式：仅在主控作为TCP服务器时使用。");
        open->setText("连接转台");close->setText("断开连接");
        hostPicker->setVisible(index!=2);port->setVisible(index!=2);hostLabel->setVisible(index!=2);portLabel->setVisible(index!=2);networkHint->setVisible(index!=2);
    };
    connect(mode,QOverload<int>::of(&QComboBox::currentIndexChanged),this,connectionLabels);
    mode->setProperty("profileMode",1);
    connect(mode,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this](int next){
        QSettings settings;const int previous=mode->property("profileMode").toInt();
        const auto oldPrefix=previous==1?"server/":"client/";
        if(previous!=2){settings.setValue(QString(oldPrefix)+"host",host->text());settings.setValue(QString(oldPrefix)+"port",port->value());}
        if(next!=2){const auto prefix=next==1?"server/":"client/";host->setText(settings.value(QString(prefix)+"host",next==1?"0.0.0.0":"192.168.1.134").toString());port->setValue(settings.value(QString(prefix)+"port",9999).toInt());}
        mode->setProperty("profileMode",next);
    });

    auto logsPage=new QWidget;auto logsLayout=new QVBoxLayout(logsPage);logsLayout->setContentsMargins(0,0,0,0);logsLayout->setSpacing(16);pages->addWidget(logsPage);
    auto logsTitle=new QLabel("通信记录");logsTitle->setObjectName("HeroTitle");logsLayout->addWidget(logsTitle);
    auto logsSub=new QLabel("查看命令发送与设备回复，或导出记录用于联调。");logsSub->setObjectName("Muted");logsLayout->addWidget(logsSub);
    log=new QPlainTextEdit;log->setObjectName("CommunicationLog");log->setReadOnly(true);log->setMaximumBlockCount(logHistorySize);logsLayout->addWidget(log,1);
    auto logRow=new QHBoxLayout;
    pauseLog=new QPushButton("暂停显示");pauseLog->setObjectName("PauseLog");pauseLog->setCheckable(true);
    filterPollingLog=new QCheckBox("隐藏周期轮询");filterPollingLog->setObjectName("FilterPollingLog");
    auto latestLog=new QPushButton("跳到最新");latestLog->setObjectName("LatestLog");
    auto erase=new QPushButton("清空");auto exportLog=new QPushButton("导出记录");
    logRow->addWidget(pauseLog);logRow->addWidget(filterPollingLog);logRow->addWidget(latestLog);
    logRow->addStretch();logRow->addWidget(erase);logRow->addWidget(exportLog);logsLayout->addLayout(logRow);
    connect(pauseLog,&QPushButton::toggled,this,[this,logsSub,latestLog](bool paused){
        pauseLog->setText(paused?"继续显示":"暂停显示");latestLog->setEnabled(!paused);
        logsSub->setText(paused?"已暂停显示（后台继续记录）":"查看命令发送与设备回复，或导出记录用于联调。");
        if(!paused)refreshLog();
    });
    connect(filterPollingLog,&QCheckBox::toggled,this,[this]{refreshLog();});
    connect(latestLog,&QPushButton::clicked,this,&MainWindow::refreshLog);
    connect(log->verticalScrollBar(),&QScrollBar::valueChanged,this,[this](int value){
        if(logDirty && !updatingLog && value==log->verticalScrollBar()->maximum())refreshLog();
    });
    auto findLog=[this,logsSub](bool ask,bool backwards){
        QString term=log->property("searchTerm").toString();
        if(ask || term.isEmpty()){
            bool ok=false;
            term=QInputDialog::getText(this,"查找通信记录","查找内容",QLineEdit::Normal,term,&ok);
            if(!ok || term.isEmpty())return;
            log->setProperty("searchTerm",term);
        }
        const auto original=log->textCursor();
        const QTextDocument::FindFlags flags=backwards?QTextDocument::FindBackward:QTextDocument::FindFlags{};
        auto match=log->document()->find(term,original,flags);
        if(match.isNull()){
            const int start=backwards?qMax(0,log->document()->characterCount()-1):0;
            match=log->document()->find(term,start,flags);
        }
        if(match.isNull()){
            QApplication::beep();
            logsSub->setText(QString("未找到匹配项：“%1”").arg(term));
            return;
        }
        logsSub->setText(pauseLog->isChecked()?"已暂停显示（后台继续记录）":"查看命令发送与设备回复，或导出记录用于联调。");
        log->setTextCursor(match);
        log->ensureCursorVisible();
        log->setFocus();
    };
    auto logAction=[this,logsPage,findLog](const QString &name,const QKeySequence &key,bool ask,bool backwards){
        auto action=new QAction(name,logsPage);
        action->setShortcut(key);
        action->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        logsPage->addAction(action);
        connect(action,&QAction::triggered,this,[=]{findLog(ask,backwards);});
        return action;
    };
    auto findAct=logAction("查找",QKeySequence::Find,true,false);
    auto nextAct=logAction("下一条",QKeySequence(Qt::Key_F3),false,false);
    auto prevAct=logAction("上一条",QKeySequence(Qt::SHIFT|Qt::Key_F3),false,true);
    log->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(log,&QWidget::customContextMenuRequested,this,[this,findAct,nextAct,prevAct](const QPoint &pos){
        auto menu=log->createStandardContextMenu();
        menu->addSeparator();
        menu->addActions({findAct,nextAct,prevAct});
        menu->exec(log->viewport()->mapToGlobal(pos));
        delete menu;
    });
    connect(pages,&QStackedWidget::currentChanged,this,[this](int index){if(index==2)log->setFocus();});
    auto navGroup=new QButtonGroup(this);navGroup->setExclusive(true);
    const QStringList navNames={"转台控制","连接与设置","通信记录"};
    for(int i=0;i<navNames.size();++i){auto nav=new QPushButton(navNames[i]);nav->setObjectName("Nav");nav->setCheckable(true);nav->setChecked(i==0);navGroup->addButton(nav,i);side->addWidget(nav);connect(nav,&QPushButton::clicked,this,[pages,i]{pages->setCurrentIndex(i);});}
    connect(pages,&QStackedWidget::currentChanged,this,[navGroup](int i){if(auto nav=navGroup->button(i))nav->setChecked(true);});
    side->addStretch();auto sideLine=new QFrame;sideLine->setFrameShape(QFrame::HLine);sideLine->setStyleSheet("color:#deded6;");side->addWidget(sideLine);
    auto sideNote=new QLabel("MHF9025  /  X + Y\n转台工作台  v0.1");sideNote->setObjectName("Muted");sideNote->setStyleSheet("font-size:11px;line-height:1.5;");side->addWidget(sideNote);
    auto quickConnect=new QPushButton("连接设备");quickConnect->setObjectName("Primary");side->insertWidget(3,quickConnect);
    sidebar->hide();
    const QStringList topNames={"控制画面","连接设置","通信记录"};
    auto topNavGroup=new QButtonGroup(this);topNavGroup->setExclusive(true);
    const QStringList topNavIds={"NavControl","NavSettings","NavLog"};
    for(int i=0;i<topNames.size();++i){
        auto navigation=new QPushButton(topNames[i]);navigation->setObjectName(topNavIds[i]);navigation->setCheckable(true);
        topNavGroup->addButton(navigation,i);navigation->setChecked(i==pages->currentIndex());
        header->addWidget(navigation);
        connect(navigation,&QPushButton::clicked,this,[pages,i]{pages->setCurrentIndex(i);});
    }
    connect(pages,&QStackedWidget::currentChanged,this,[topNavGroup](int index){
        if(auto navigation=topNavGroup->button(index))navigation->setChecked(true);
    });
    connect(quickConnect,&QPushButton::clicked,this,[pages]{pages->setCurrentIndex(1);});
    connect(erase,&QPushButton::clicked,this,[this]{logHistory.clear();logBatch.clear();logDirty=false;log->clear();});
    connect(exportLog,&QPushButton::clicked,this,[this]{
        QString defaultDir=QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        if(defaultDir.isEmpty())defaultDir=QDir::homePath();
        QString name=QFileDialog::getSaveFileName(this,"导出日志",QDir(defaultDir).filePath("MHF_GimbalQt_log.txt"),"日志 (*.txt)");
        if(name.isEmpty())return;
        if(!name.endsWith(".txt",Qt::CaseInsensitive))name+=".txt";
        const auto data=logText(false).toUtf8();QSaveFile file(name);
        if(!file.open(QIODevice::WriteOnly)||file.write(data)!=data.size()||!file.commit())record("导出失败："+file.errorString());
        else record("通信记录已导出："+QFileInfo(name).fileName());
    });
    connect(play,&QPushButton::clicked,this,[this]{
        save();
        if(isTemporaryCameraUrl(cameraUrl->text()))record("当前视频流地址含认证/查询参数，仅本次使用，未覆盖已保存地址。");
        localVideoName.clear();localPlaybackFailed=false;
        if(player->open(cameraUrl->text().trimmed()))record("正在打开相机视频流（FFmpeg/TCP）…");
    });
    connect(pause,&QPushButton::clicked,this,[this,cameraStack]{cameraZoom->stop();stopTracking();player->stop();cameraStack->setCurrentIndex(0);});
    auto openLocalAction=new QAction("打开本地视频…",this);
    openLocalAction->setShortcut(QKeySequence::Open);
    addAction(openLocalAction);
    play->setContextMenuPolicy(Qt::ActionsContextMenu);
    play->addAction(openLocalAction);
    play->setToolTip("打开视频流 · 右键或 Ctrl+O 打开本地视频");
    auto pauseLocalAction=new QAction("暂停 / 继续回放",this);
    pauseLocalAction->setShortcut(QKeySequence(Qt::CTRL|Qt::Key_P));
    addAction(pauseLocalAction);
    auto closeVideoAction=new QAction("关闭画面",this);
    closeVideoAction->setShortcut(QKeySequence(Qt::CTRL|Qt::Key_W));
    addAction(closeVideoAction);
    connect(closeVideoAction,&QAction::triggered,pause,&QPushButton::click);
    connect(openLocalAction,&QAction::triggered,this,[this]{
        if(player->isRunning()){record("画面正在播放，请先关闭后再打开本地视频。");return;}
        QString startDir=QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
        if(startDir.isEmpty())startDir=QDir::homePath();
        const auto path=QFileDialog::getOpenFileName(this,"打开本地视频",startDir,"视频文件 (*.mp4 *.m4v *.mov *.mkv *.webm *.avi *.ts);;所有文件 (*)");
        if(!path.isEmpty())openLocalVideo(path);
    });
    connect(this,&MainWindow::replayRequested,this,&MainWindow::openLocalVideo);
    connect(pauseLocalAction,&QAction::triggered,this,[this]{
        if(!player->localPlayback()||!player->isRunning()||player->stopping())return;
        player->setPaused(!player->paused());
        if(player->paused())decodedFps=0;
        record(player->paused()?"本地回放已暂停":"本地回放已继续");
        readoutsDirty=true;
    });
    connect(open,&QPushButton::clicked,this,[this]{save();link.open(1,host->text().trimmed(),quint16(port->value()),{},0);});
    connect(close,&QPushButton::clicked,this,[this]{beginShutdown(false);});
    auto updateDiscovery=[this,autoDiscover]{
        discovery.stop();
        if(link.listening() && !link.online() && autoDiscover->isChecked())discovery.start(QHostAddress(host->text()),quint16(port->value()));
    };
    connect(autoDiscover,&QCheckBox::toggled,this,[updateDiscovery](bool){updateDiscovery();});
    connect(&discovery,&DiscoveryAnnouncer::message,this,[this](const QString &message){record(message);});
    connect(&link,&Link::stateChanged,this,[this,open,hostPicker,refreshIps,loadOld,updateDiscovery](bool online,const QString &s){
        updateDiscovery();
        motorPi->resetConnection();
        statusQueryTimer.stop();statusQueries.clear();++queryGeneration;
        pendingStatusReplies.clear();clearStepTargets();
        lastFollowAngleQuery[0]=lastFollowAngleQuery[1]=-1;
        validRxFrames=axisRxFrames[0]=axisRxFrames[1]=0;lastRawRxAt=lastParserNoticeAt=-10000;
        if(autoFollow)autoFollow->setChecked(false);
        status->setText(s);status->setToolTip(s);status->setProperty("online",online);status->style()->unpolish(status);status->style()->polish(status);clearJog();armed->setChecked(false);parser.reset();
        laserRequestedOn=false;rawAngle.clear();lastFeedback.clear();motorState.clear();motorSpeed.clear();motorAngle.clear();motorFault.clear();angleTime.clear();stateTime.clear();enableTime.clear();speedTime.clear();
        refreshServoButtons();
        latestFeedbackText="暂无本次连接的电机反馈";readoutsDirty=true;
        for(QWidget *w:QList<QWidget*>{mode,host,port,serial,baud,protocol,xId,yId,open,hostPicker,refreshIps,loadOld})w->setEnabled(!link.active());
        record(s);
    });
    connect(&link,&Link::message,this,[this](const QString &message){record(message);});
    connect(&link,&Link::transmitted,this,&MainWindow::recordTraffic);
    connect(&link,&Link::received,this,&MainWindow::receive);
    connect(&link,&Link::trafficChanged,this,[this]{readoutsDirty=true;});
    connect(servoEnable,&QPushButton::clicked,this,[this]{action(0x88);});
    connect(servoDisable,&QPushButton::clicked,this,[this]{action(0x80);armed->setChecked(false);});
    connect(stop,&QPushButton::clicked,this,&MainWindow::stopMotion);
    connect(center,&QPushButton::clicked,this,&MainWindow::stopMotion);
    connect(globalStop,&QPushButton::clicked,this,[this,stop]{cameraZoom->stop();stopTracking();stop->click();});
    connect(state,&QPushButton::clicked,this,&MainWindow::requestMotorStatus);connect(clear,&QPushButton::clicked,this,[this]{action(0x9b);});
    connect(go,&QPushButton::clicked,this,&MainWindow::move);
    connect(xm,&QPushButton::pressed,this,[this]{direction(-1,0);});connect(xp,&QPushButton::pressed,this,[this]{direction(1,0);});
    connect(ym,&QPushButton::pressed,this,[this]{direction(0,-1);});connect(yp,&QPushButton::pressed,this,[this]{direction(0,1);});
    for(auto b:{xm,xp,ym,yp})connect(b,&QPushButton::released,this,&MainWindow::releaseJog);
    connect(motionMode,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this,go](int mode){
        stopMotion();go->setEnabled(mode==1);motionHint->setText(mode==0?"按住方向键移动，松开减速并保持":"点击走一步；中心回到标定正前方");
    });go->setEnabled(false);
    connect(pages,&QStackedWidget::currentChanged,this,[this](int){cameraZoom->stop();stopJog();});
    connect(armed,&QCheckBox::toggled,this,[this](bool on){if(!on){clearStepTargets();if(autoFollow)autoFollow->setChecked(false);stopJog();}});
    connect(qApp,&QGuiApplication::applicationStateChanged,this,[this](Qt::ApplicationState s){if(s!=Qt::ApplicationActive){if(autoFollow)autoFollow->setChecked(false);stopJog();}});
    connect(protocol,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this]{stopMotion();armed->setChecked(false);});
    jogTimer.setTimerType(Qt::PreciseTimer);jogTimer.setInterval(jogTickMs);
    connect(&jogTimer,&QTimer::timeout,this,&MainWindow::advanceJogStop);
    telemetryTimer.setObjectName("TelemetryTimer");telemetryTimer.setParent(this);telemetryTimer.setInterval(100);
    connect(&telemetryTimer,&QTimer::timeout,this,[this]{
        if(followDriving||shutdownPending||!link.online()||link.busy()||!statusQueries.isEmpty()||motorPi->busy()||jogStop!=JogStop::Idle)return;
        const quint8 commands[]={0x92,0x9c,0x92,0x9a};const int index=pollIndex++%8;
        sendAxis(index%2,Motor::unicast(index%2?yId->value():xId->value(),commands[index/2]),false,true);
    });telemetryTimer.start();
    readoutTimer.setInterval(100);
    connect(&readoutTimer,&QTimer::timeout,this,[this]{
        flushLogBatch();
        if(readoutsDirty||clock.elapsed()-readoutsRefreshedAt>=1000)refreshTelemetry();
    });readoutTimer.start();
    statusQueryTimer.setParent(this);statusQueryTimer.setInterval(50);statusQueryTimer.setTimerType(Qt::PreciseTimer);
    connect(&statusQueryTimer,&QTimer::timeout,this,&MainWindow::pumpStatusQueries);
    qApp->installEventFilter(this);
    auto dockBody=new QWidget;dockBody->setObjectName("DockBody");auto dockLayout=new QVBoxLayout(dockBody);dockLayout->setContentsMargins(0,0,0,0);dockLayout->setSpacing(8);
    auto dock=new QScrollArea;dock->setObjectName("ControlDock");dock->setFrameShape(QFrame::NoFrame);dock->setWidgetResizable(true);dock->setFixedWidth(278);dock->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);dock->setWidget(dockBody);
    dock->viewport()->setAutoFillBackground(false);dockBody->setAutoFillBackground(false);
    overviewLayout->setSpacing(0);for(int i=overviewLayout->count()-1;i>=0;--i)if(overviewLayout->itemAt(i)->spacerItem())delete overviewLayout->takeAt(i);
    axes->setFixedWidth(260);axes->setTitle("转台控制");
    auto divider=new QFrame;divider->setObjectName("TopToolsDivider");divider->setFixedSize(1,16);header->addWidget(divider,0,Qt::AlignVCenter);
    auto infoToggle=new QPushButton("信息显示");infoToggle->setObjectName("ToggleInformation");infoToggle->setCheckable(true);infoToggle->setChecked(true);header->addWidget(infoToggle);
    connect(infoToggle,&QPushButton::toggled,this,[this,info](bool on){stopJog();info->setVisible(on);});
    auto dockToggle=new QPushButton("隐藏控制栏");dockToggle->setObjectName("ToggleControlDock");dockToggle->setCheckable(true);dockToggle->setChecked(true);header->addWidget(dockToggle);
    connect(dockToggle,&QPushButton::toggled,this,[this,dock,dockToggle](bool on){cameraZoom->stop();stopJog();dock->setVisible(on);dockToggle->setText(on?"隐藏控制栏":"显示控制栏");});
    auto fullScreen=new QPushButton("全屏 F11");fullScreen->setObjectName("FullScreen");fullScreenButton=fullScreen;header->addWidget(fullScreen);fullScreen->setShortcut(QKeySequence(Qt::Key_F11));
    connect(fullScreen,&QPushButton::clicked,this,[this]{if(isFullScreen())showNormal();else showFullScreen();});
    auto rememberUi=[this](QAbstractButton *btn,const QString &key){
        btn->setChecked(QSettings().value(key,btn->isChecked()).toBool());
        connect(btn,&QAbstractButton::toggled,this,[key](bool checked){QSettings s;s.setValue(key,checked);hardenSettingsPermissions(s);});
    };
    rememberUi(infoToggle,"ui/showInfo");
    rememberUi(dockToggle,"ui/showDock");
    rememberUi(filterPollingLog,"ui/hidePolling");
    header->addStretch();header->addWidget(status,0,Qt::AlignVCenter);header->addWidget(globalStop);
    ol->setContentsMargins(10,8,10,8);ol->setColumnStretch(0,1);
    ol->addWidget(dock,0,1);dockLayout->addWidget(axes);dockLayout->addStretch();
    motionMode->hide();addressNote->hide();f->setSpacing(6);f->setContentsMargins(10,22,10,10);
    auto modeButtons=new QHBoxLayout;auto posMode=new QPushButton("位置模式");auto velMode=new QPushButton("速度模式");posMode->setCheckable(true);velMode->setCheckable(true);auto modeGroup=new QButtonGroup(this);modeGroup->addButton(posMode);modeGroup->addButton(velMode);velMode->setChecked(true);
    modeButtons->addWidget(posMode);modeButtons->addWidget(velMode);f->insertLayout(1,modeButtons);
    connect(posMode,&QPushButton::clicked,this,[this]{motionMode->setCurrentIndex(1);});connect(velMode,&QPushButton::clicked,this,[this]{motionMode->setCurrentIndex(0);});
    connect(motionMode,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[posMode,velMode](int i){posMode->setChecked(i==1);velMode->setChecked(i==0);});
    auto adjustButtons=new QHBoxLayout;auto fine=new QPushButton("精调模式");auto coarse=new QPushButton("粗调模式");fine->setCheckable(true);coarse->setCheckable(true);auto adjustGroup=new QButtonGroup(this);adjustGroup->addButton(fine);adjustGroup->addButton(coarse);coarse->setChecked(true);adjustButtons->addWidget(fine);adjustButtons->addWidget(coarse);f->insertLayout(2,adjustButtons);
    fine->setObjectName("MotionFine");
    auto sliderTitle=new QLabel;auto slider=new QSlider(Qt::Horizontal);slider->setObjectName("MotionAdjustment");auto sliderValue=new QLabel;sliderValue->setObjectName("MotionAdjustmentReadout");
    f->insertWidget(3,sliderTitle);f->insertWidget(4,slider);f->insertWidget(5,sliderValue);
    const auto sliderScale=[this,fine]{return fine->isChecked()?.01:(motionMode->currentIndex()==0?1.:.1);};
    const auto applyAdjustment=[this,sliderScale,sliderValue](int value){
        if(motionMode->currentIndex()==0){
            jogSpeedControl->setValue(value*sliderScale());
            sliderValue->setText(QString("点动速度：%1°/s").arg(jogSpeedControl->value(),0,'f',2));
        }else{
            step->setValue(value*sliderScale());
            sliderValue->setText(QString("步距：%1°  位置走速：%2°/s").arg(step->value(),0,'f',2).arg(positionSpeedDps,0,'f',2));
        }
    };
    const auto syncSlider=[this,fine,slider,sliderTitle,sliderScale,applyAdjustment]{
        QSignalBlocker block(slider);
        const bool velocity=motionMode->currentIndex()==0;
        slider->setRange(1,velocity?(fine->isChecked()?100:20):10);
        slider->setValue(qRound((velocity?jogSpeedControl:step)->value()/sliderScale()));
        sliderTitle->setText(velocity?"点动速度调节":"步距调节");
        applyAdjustment(slider->value());
    };
    connect(slider,&QSlider::valueChanged,this,applyAdjustment);
    connect(fine,&QPushButton::clicked,this,syncSlider);connect(coarse,&QPushButton::clicked,this,syncSlider);
    connect(motionMode,QOverload<int>::of(&QComboBox::currentIndexChanged),this,syncSlider);syncSlider();
    for(auto b:{xm,xp,ym,yp,center,servoEnable,servoDisable})grid->removeWidget(b);f->removeItem(grid);delete grid;
    auto servoButtons=new QHBoxLayout;auto reset=new QPushButton("转台复位");servoButtons->addWidget(servoEnable);servoButtons->addWidget(servoDisable);servoButtons->addWidget(reset);f->insertLayout(1,servoButtons);
    auto pad=new QWidget;pad->setObjectName("JoystickPad");pad->setFixedSize(126,126);auto padGrid=new QGridLayout(pad);padGrid->setContentsMargins(6,6,6,6);padGrid->setSpacing(0);
    padGrid->addWidget(yp,0,1);padGrid->addWidget(xm,1,0);padGrid->addWidget(center,1,1);padGrid->addWidget(xp,1,2);padGrid->addWidget(ym,2,1);
    const QList<QPushButton*> arrows={yp,ym,xm,xp};const QStringList iconNames={"Up","Down","Left","Right"};
    for(int i=0;i<arrows.size();++i){auto b=arrows[i];b->setToolTip(b->text());b->setText("");QPixmap arrow(":/assets/joystick/"+iconNames[i]+".png");if(i>=2)arrow=arrow.transformed(QTransform().scale(-1,1));b->setIcon(QIcon(arrow));b->setIconSize(QSize(20,20));b->setFixedSize(36,36);b->setProperty("joystick",true);}
    center->setObjectName("DirectionReset");center->setText("");center->setToolTip("复位：回到已标定的正前方/水平位置（需先标定及取得角度反馈）");center->setFixedSize(36,36);center->setStyleSheet("border:1px solid #b4dfff;border-radius:18px;background:rgba(100,175,240,90);");
    QPixmap centerIcon(24,24);centerIcon.fill(Qt::transparent);{QPainter painter(&centerIcon);painter.setRenderHint(QPainter::Antialiasing);painter.setPen(QPen(QColor("#d8efff"),1));painter.drawEllipse(QRectF(2,2,20,20));painter.setBrush(Qt::white);painter.drawEllipse(QRectF(8,8,8,8));}center->setIcon(QIcon(centerIcon));
    QObject::disconnect(center,nullptr,this,nullptr);
    reset->setObjectName("ServoReset");reset->setToolTip(center->toolTip());
    connect(center,&QPushButton::clicked,this,&MainWindow::resetAxes);
    connect(reset,&QPushButton::clicked,this,&MainWindow::resetAxes);
    f->insertWidget(7,pad,0,Qt::AlignHCenter);stop->setObjectName("StopBoth");
    video->setObjectName("CameraCanvas");
    info->setFixedWidth(310);info->setTitle("");
    ol->addWidget(info,0,0,Qt::AlignTop|Qt::AlignLeft);
    while(il->count()){auto item=il->takeAt(0);if(item->widget())item->widget()->hide();if(item->layout()){while(item->layout()->count()){auto child=item->layout()->takeAt(0);if(child->widget())child->widget()->hide();delete child;}}delete item;}
    informationReadout=new QLabel;informationReadout->setObjectName("StatusReadout");informationReadout->setTextFormat(Qt::RichText);informationReadout->setWordWrap(true);informationReadout->setTextInteractionFlags(Qt::TextSelectableByMouse);
    QFont readoutFont=pickReadoutFont();informationReadout->setFont(readoutFont);
    il->setContentsMargins(9,8,9,8);il->addWidget(informationReadout);
    // Camera actions stay in the right control bar while the information panel is hidden.
    auto liveButtons=new QHBoxLayout;liveButtons->addWidget(play);liveButtons->addWidget(pause);f->addLayout(liveButtons);play->show();pause->show();
    auto zoomPanel=new QGroupBox("相机光学变倍");zoomPanel->setObjectName("CameraZoomPanel");
    auto zl=new QVBoxLayout(zoomPanel);zl->setContentsMargins(10,20,10,10);zl->setSpacing(6);
    auto zoomButtons=new QHBoxLayout;auto zoomOut=new QPushButton("－ 拉远");auto zoomStop=new QPushButton("停止");auto zoomIn=new QPushButton("＋ 拉近");
    zoomOut->setObjectName("CameraZoomOut");zoomStop->setObjectName("CameraZoomStop");zoomIn->setObjectName("CameraZoomIn");
    for(auto b:{zoomOut,zoomStop,zoomIn}){b->setFocusPolicy(Qt::NoFocus);b->setAutoRepeat(false);zoomButtons->addWidget(b);}zl->addLayout(zoomButtons);
    auto zoomPresetRow=new QHBoxLayout;auto zoomPreset=integer(1,30,10);zoomPreset->setObjectName("CameraZoomPreset");zoomPreset->setSuffix(" X");
    auto zoomApply=new QPushButton("应用倍率");zoomApply->setObjectName("CameraZoomApply");zoomPresetRow->addWidget(new QLabel("预置"));zoomPresetRow->addWidget(zoomPreset);zoomPresetRow->addWidget(zoomApply);zl->addLayout(zoomPresetRow);
    auto zoomSlider=new QSlider(Qt::Horizontal);zoomSlider->setObjectName("CameraZoomSlider");zoomSlider->setRange(1,30);zoomSlider->setValue(10);zl->addWidget(zoomSlider);
    auto zoomHint=new QLabel("按住拉近/拉远，松开停止\n拖动倍率条后松开，或点击应用");zoomHint->setWordWrap(true);zl->addWidget(zoomHint);
    auto zoomStatus=new QLabel("使用当前相机连接信息 · 待操作");zoomStatus->setObjectName("CameraZoomStatus");zoomStatus->setWordWrap(true);zl->addWidget(zoomStatus);
    zoomPreset->setToolTip("目标倍率预置，不是镜头实测倍率；沿用 TrackAim-dev 的1–30档。变倍后请重新框选跟踪目标，视场角需按当前镜头校准。");
    dockLayout->insertWidget(0,zoomPanel);
    auto calibrationPanel=new QGroupBox("相机中心 / 激光标定点");calibrationPanel->setObjectName("CameraCalibrationPanel");
    auto cl=new QVBoxLayout(calibrationPanel);cl->setContentsMargins(10,20,10,10);cl->setSpacing(5);
    auto coordinates=new QHBoxLayout;calibrationX=number(0,1920,1065,2);calibrationY=number(0,1080,540,2);
    calibrationX->setObjectName("CalibrationX");calibrationY->setObjectName("CalibrationY");
    for(auto value:{calibrationX,calibrationY}){value->setKeyboardTracking(false);value->setSingleStep(1);value->setMinimumWidth(75);}
    coordinates->addWidget(new QLabel("X"));coordinates->addWidget(calibrationX);coordinates->addWidget(new QLabel("Y"));coordinates->addWidget(calibrationY);cl->addLayout(coordinates);
    auto calibrationButtons=new QGridLayout;calibrationPick=new QPushButton("手动标定点");calibrationPick->setObjectName("PickCalibration");calibrationPick->setCheckable(true);
    auto calibrationSave=new QPushButton("保存标定点");calibrationSave->setObjectName("SaveCalibration");
    auto calibrationCenter=new QPushButton("恢复画面中心");calibrationCenter->setObjectName("CenterCalibration");
    auto calibrationShow=new QCheckBox("显示标定点");calibrationShow->setObjectName("ShowCalibration");calibrationShow->setChecked(true);
    calibrationButtons->addWidget(calibrationPick,0,0);calibrationButtons->addWidget(calibrationSave,0,1);calibrationButtons->addWidget(calibrationCenter,1,0);calibrationButtons->addWidget(calibrationShow,1,1);cl->addLayout(calibrationButtons);
    auto calibrationNote=new QLabel("本设备同轴基准：1065、540，镜头10X。\n请勿随意改点或恢复画面中心。\n坐标参考1920×1080；其他倍率需重新复核。");calibrationNote->setWordWrap(true);cl->addWidget(calibrationNote);
    calibrationStatus=new QLabel;calibrationStatus->setObjectName("CalibrationStatus");calibrationStatus->setWordWrap(true);cl->addWidget(calibrationStatus);dockLayout->insertWidget(1,calibrationPanel);
    QSettings aimSettings;const double factoryX=1065./1920.;const double savedX=aimSettings.value("camera/aimX",factoryX).toDouble(),savedY=aimSettings.value("camera/aimY",.5).toDouble();
    savedCalibration=QPointF(std::isfinite(savedX)?qBound(0.,savedX,1.):factoryX,std::isfinite(savedY)?qBound(0.,savedY,1.):.5);
    {QSignalBlocker bx(calibrationX),by(calibrationY);calibrationX->setValue(savedCalibration.x()*1920);calibrationY->setValue(savedCalibration.y()*1080);}
    video->setCalibrationPoint(savedCalibration);follow.setReferencePoint(savedCalibration);calibrationStatus->setText(aimSettings.contains("camera/aimX")?"已载入保存的标定点，请核对1065、540":"已载入设备同轴基准1065、540（10X）");
    auto editCalibration=[this]{applyCalibration(QPointF(calibrationX->value()/1920,calibrationY->value()/1080));};
    for(auto value:{calibrationX,calibrationY})connect(value,QOverload<double>::of(&QDoubleSpinBox::valueChanged),this,editCalibration);
    connect(calibrationShow,&QCheckBox::toggled,video,&VideoCanvas::showCalibration);
    connect(calibrationPick,&QPushButton::toggled,this,[this,overlay,calibrationShow](bool enabled){
        if(enabled){
            if(shutdownPending||video->frame().isNull()||clock.elapsed()-lastVideoFrameAt>350){QSignalBlocker b(calibrationPick);calibrationPick->setChecked(false);record("请先打开实时画面，再手动标定。");return;}
            stopMotion();stopTracking();calibrationShow->setChecked(true);overlay->setFocus();
        }
        video->pickCalibration(enabled);
    });
    connect(video,&VideoCanvas::calibrationPicked,this,[this,calibrationShow](const QPointF &point){
        if(clock.elapsed()-lastVideoFrameAt>350){record("画面已过期，未更新标定点。");return;}
        calibrationShow->setChecked(true);applyCalibration(point);
    });
    connect(calibrationCenter,&QPushButton::clicked,this,[this]{applyCalibration(QPointF(.5,.5));});
    connect(calibrationSave,&QPushButton::clicked,this,[this]{
        savedCalibration=video->calibrationPoint();QSettings settings;settings.setValue("camera/aimX",savedCalibration.x());settings.setValue("camera/aimY",savedCalibration.y());settings.sync();
        if(settings.status()!=QSettings::NoError){calibrationStatus->setText("保存失败，请检查配置写入权限");return;}
        calibrationPick->setChecked(false);calibrationStatus->setText("标定点已保存，下次启动自动载入");record(QString("相机标定点已保存：参考X=%1 Y=%2").arg(savedCalibration.x()*1920,0,'f',2).arg(savedCalibration.y()*1080,0,'f',2));
    });
    auto prepareZoom=[this]{calibrationPick->setChecked(false);configureCameraZoom();stopTracking();};
    connect(zoomIn,&QPushButton::pressed,this,[this,prepareZoom]{if(shutdownPending)return;prepareZoom();cameraZoom->startZoom(1);});
    connect(zoomOut,&QPushButton::pressed,this,[this,prepareZoom]{if(shutdownPending)return;prepareZoom();cameraZoom->startZoom(-1);});
    for(auto b:{zoomOut,zoomIn})connect(b,&QPushButton::released,cameraZoom,&CameraZoomController::stop);
    connect(zoomStop,&QPushButton::clicked,cameraZoom,&CameraZoomController::stop);
    connect(zoomPreset,QOverload<int>::of(&QSpinBox::valueChanged),zoomSlider,&QSlider::setValue);
    connect(zoomSlider,&QSlider::valueChanged,zoomPreset,&QSpinBox::setValue);
    auto applyZoom=[this,prepareZoom,zoomPreset]{if(shutdownPending)return;prepareZoom();cameraZoom->setPreset(zoomPreset->value());};
    connect(zoomApply,&QPushButton::clicked,this,applyZoom);connect(zoomSlider,&QSlider::sliderReleased,this,applyZoom);
    connect(cameraZoom,&CameraZoomController::message,this,[this,zoomStatus](const QString &message){zoomStatus->setText(message);record("相机变倍："+message);});
    auto trackingPanel=new QGroupBox("框选跟踪 / 自动跟瞄");trackingPanel->setObjectName("TrackingPanel");auto trackLayout=new QVBoxLayout(trackingPanel);
    auto trackButtons=new QHBoxLayout;selectTracking=new QPushButton("框选目标");selectTracking->setObjectName("SelectTrackingTarget");auto cancelTracking=new QPushButton("停止跟踪");cancelTracking->setObjectName("StopTracking");trackButtons->addWidget(selectTracking);trackButtons->addWidget(cancelTracking);trackLayout->addLayout(trackButtons);
    autoFollow=new QCheckBox("自动跟瞄");autoFollow->setObjectName("AutoFollow");trackLayout->addWidget(autoFollow);
#ifdef MHF_HAS_RKNN
    trackingStatus=new QLabel("MixFormerV2 · RK3588 NPU (RKNN)\n打开画面后，拖动框选目标");
#else
    trackingStatus=new QLabel("MixFormerV2 · 待接入 RKNN 后端\n转台控制、相机与通信均已就绪");
#endif
    trackingStatus->setObjectName("TrackingStatus");trackingStatus->setWordWrap(true);trackLayout->addWidget(trackingStatus);dockLayout->insertWidget(3,trackingPanel);
    pidDialog=new QDialog(this,Qt::Tool|Qt::WindowCloseButtonHint);
    pidDialog->setObjectName("VisualPidDialog");pidDialog->setWindowTitle("视觉像素 PID 调试");
    auto dialogLayout=new QVBoxLayout(pidDialog);dialogLayout->setContentsMargins(14,12,14,12);
    auto pidPanel=new QGroupBox;pidPanel->setObjectName("VisualPidPanel");dialogLayout->addWidget(pidPanel);
    auto pidLayout=new QVBoxLayout(pidPanel);pidLayout->setContentsMargins(0,0,0,0);pidLayout->setSpacing(8);
    connect(pidToggle,&QPushButton::toggled,pidDialog,[this,pidToggle,info](bool on){
        if(!on){pidDialog->hide();return;}
        if(!pidDialog->testAttribute(Qt::WA_Moved)){
            const auto anchor=info->isVisible()?info->mapToGlobal(QPoint(info->width()+12,0)):
                pidToggle->mapToGlobal(QPoint(0,pidToggle->height()+8));
            pidDialog->move(anchor);
        }
        pidDialog->adjustSize();
        if(auto scr=windowHandle()?windowHandle()->screen():QGuiApplication::primaryScreen()){
            const QRect avail=scr->availableGeometry();
            QPoint pos=pidDialog->pos();
            pos.setX(qBound(avail.left(),pos.x(),qMax(avail.left(),avail.right()-pidDialog->width())));
            pos.setY(qBound(avail.top(),pos.y(),qMax(avail.top(),avail.bottom()-pidDialog->height())));
            pidDialog->move(pos);
        }
        pidDialog->show();pidDialog->raise();pidDialog->activateWindow();
    });
    connect(pidDialog,&QDialog::finished,pidToggle,[pidToggle]{pidToggle->setChecked(false);});
    connect(qApp,&QGuiApplication::focusWindowChanged,this,[this](QWindow *focused){
        if(!focused)return; // Application deactivation is handled separately.
        if(focused->type()==Qt::Popup&&focused->transientParent())focused=focused->transientParent();
        if(focused==windowHandle()||focused==pidDialog->windowHandle())return;
        autoFollow->setChecked(false);stopJog();
    });
    auto gainGrid=new QGridLayout;gainGrid->setSpacing(6);pidLayout->addLayout(gainGrid);
    const QStringList gainNames={"Kp","Ki","Kd"};const double gainDefaults[]={.08,.005,.008};
    for(int col=0;col<3;++col){auto title=new QLabel(gainNames[col]);title->setAlignment(Qt::AlignCenter);gainGrid->addWidget(title,0,col+1);}
    for(int axis=0;axis<2;++axis){
        gainGrid->addWidget(new QLabel(axis?"俯仰":"水平"),axis+1,0);
        for(int col=0;col<3;++col){
            auto value=number(0,col?1:2,trackingSettings.value(QString("pid/%1/%2").arg(axis?"pitch":"yaw",gainNames[col]),gainDefaults[col]).toDouble(),4);
            value->setObjectName(QString("Pid%1%2").arg(axis?"Pitch":"Yaw",gainNames[col]));value->setSingleStep(col?.001:.005);value->setKeyboardTracking(false);value->setFixedWidth(76);
            value->setToolTip(QString("%1轴 %2；误差按1920×1080参考像素计算。回车/离开输入框后实时生效。").arg(axis?"俯仰":"水平",gainNames[col]));
            if(col==0)value->setToolTip(value->toolTip()+" 速度跟瞄接近标定点时自动降低有效 Kp。");
            pidGains[axis][col]=value;gainGrid->addWidget(value,axis+1,col+1);
        }
    }
    pidDeadband=number(0,100,trackingSettings.value("pid/deadband",2.).toDouble(),1);pidDeadband->setObjectName("PidDeadband");pidDeadband->setSingleStep(.5);
    pidFilter=number(0,500,trackingSettings.value("pid/filterMs",60.).toDouble(),0);pidFilter->setObjectName("PidFilterMs");pidFilter->setSingleStep(10);
    pidIntegralLimit=number(0,visualPidSpeedCeiling,trackingSettings.value("pid/integralLimit",3.).toDouble(),1);pidIntegralLimit->setObjectName("PidIntegralLimit");pidIntegralLimit->setSingleStep(.5);
    auto commonGrid=new QGridLayout;commonGrid->setSpacing(6);pidLayout->addLayout(commonGrid);
    const QStringList commonNames={"限速°/s","死区px","滤波ms","I限幅"};
    const QList<QDoubleSpinBox*> commonValues={trackingSpeed,pidDeadband,pidFilter,pidIntegralLimit};
    pidIntegralLimit->setToolTip("积分项最大输出，单位°/s；积分饱和时不继续累积。");pidDeadband->setToolTip("1920×1080 参考像素死区。速度跟瞄在死区内抑制 P/D，保留匀速巡航的积分；目标停稳或反向时，积分自动回落。位置跟瞄进入死区时清除积分并输出零。");
    for(int i=0;i<4;++i){commonValues[i]->setKeyboardTracking(false);commonValues[i]->setFixedWidth(76);commonGrid->addWidget(new QLabel(commonNames[i]),i/2,(i%2)*2);commonGrid->addWidget(commonValues[i],i/2,(i%2)*2+1);}
    auto pidNote=new QLabel("参考像素：1920×1080\n回车实时应用，自动保存");pidNote->setWordWrap(true);pidLayout->addWidget(pidNote);
    auto pidButtons=new QHBoxLayout;auto clearIntegral=new QPushButton("清除积分");clearIntegral->setObjectName("ClearVisualIntegral");auto defaults=new QPushButton("恢复默认");defaults->setObjectName("ResetVisualPid");
    for(auto button:{clearIntegral,defaults}){button->setAutoDefault(false);pidButtons->addWidget(button);}pidLayout->addLayout(pidButtons);
    pidReadout=new QLabel;pidReadout->setObjectName("VisualPidReadout");pidReadout->setFont(readoutFont);pidReadout->setMinimumHeight(94);pidReadout->setWordWrap(true);pidLayout->addWidget(pidReadout);
    connect(clearIntegral,&QPushButton::clicked,this,[this]{follow.clearIntegral();link.clearRealtime();refreshPidReadout();});
    connect(defaults,&QPushButton::clicked,this,[this]{
        for(int axis=0;axis<2;++axis)for(int col=0;col<3;++col){QSignalBlocker b(pidGains[axis][col]);pidGains[axis][col]->setValue(col==0?.08:col==1?.005:.008);}
        const QList<QDoubleSpinBox*> controls={trackingSpeed,pidDeadband,pidFilter,pidIntegralLimit};const double values[]={15,2,60,3};
        for(int i=0;i<4;++i){QSignalBlocker b(controls[i]);controls[i]->setValue(values[i]);}applyVisualPid();
    });
    for(auto value:commonValues)connect(value,QOverload<double>::of(&QDoubleSpinBox::valueChanged),this,[this]{applyVisualPid();});
    for(int axis=0;axis<2;++axis)for(int col=0;col<3;++col)connect(pidGains[axis][col],QOverload<double>::of(&QDoubleSpinBox::valueChanged),this,[this]{applyVisualPid();});
    applyVisualPid();
    connect(selectTracking,&QPushButton::clicked,this,&MainWindow::selectTarget);connect(cancelTracking,&QPushButton::clicked,this,&MainWindow::stopTracking);
    connect(autoFollow,&QCheckBox::toggled,this,[this](bool on){
        if(!on){pauseFollow();return;}
        if(!trackingActive||!ready(true)){record("自动跟瞄未开启：请先框选目标、连接主控并勾选允许运动。");autoFollow->setChecked(false);return;}
        stopJog();if(!autoFollow->isChecked())return;clearStepTargets();follow.reset();lastFollowTick=-1;
        if(tracked.usable)follow.observe(tracked.box,tracked.frameSize,0);
        record("自动跟瞄已开启；低置信度或画面过期时停止两轴。");
    });
    connect(video,&VideoCanvas::targetSelected,this,[this](const QImage &image,const QRectF &box){
        if(clock.elapsed()-lastVideoFrameAt>350){record("画面已过期，请等待实时画面后重新框选。");return;}
        trackingActive=true;tracked=TrackingResult();previousDetectionAt=-1;trackingFps=0;follow.reset();video->setTarget(box,0,false);
        trackingStatus->setText("正在初始化框选目标…");trackingGeneration=tracker->begin(image,box,lastVideoFrameAt);
        record(QString("已框选目标 x=%1 y=%2 w=%3 h=%4").arg(box.x()).arg(box.y()).arg(box.width()).arg(box.height()));
    });
    connect(tracker,&TrackingWorker::resultReady,this,&MainWindow::trackingResult);
    connect(tracker,&TrackingWorker::message,this,[this](quint64 generation,const QString &text){if(trackingActive&&generation==trackingGeneration){trackingStatus->setText(text);record(text);}});
    connect(tracker,&TrackingWorker::failed,this,[this](quint64 generation,const QString &text){if(trackingActive&&generation==trackingGeneration){stopTracking();trackingStatus->setText("跟踪启动/运行失败："+text);record("跟踪："+text);}});
    followTimer.setParent(this);followTimer.setObjectName("FollowTimer");followTimer.setTimerType(Qt::PreciseTimer);followTimer.setInterval(25);
    connect(&followTimer,&QTimer::timeout,this,[this]{
        const auto now=clock.elapsed();
        if(lastFollowTick<0||now-lastFollowTick>=followKeepaliveMs||now-tracked.capturedAt>=trackingFreshMs()||now-latestVideoAt()>=followFreshMs)followTick();
    });followTimer.start();
    QSettings s;
    const int savedMode=1; // This project is always the TCP server, regardless of old settings.
    {QSignalBlocker blocker(mode);mode->setCurrentIndex(savedMode);}
    mode->setProperty("profileMode",savedMode);
    const auto prefix=savedMode==1?"server/":"client/";
    host->setText(s.value(QString(prefix)+"host",savedMode==1?"0.0.0.0":"192.168.1.134").toString());
    port->setValue(s.value(QString(prefix)+"port",9999).toInt());serial->setText(s.value("serial",defaultSerial).toString());
    serialRows(savedMode);connectionLabels(savedMode);
    protocol->setCurrentIndex(1);baud->setCurrentText("115200");xId->setValue(s.value("channel/actualXId",1).toInt());yId->setValue(s.value("channel/actualYId",1).toInt());
    limit->setValue(s.value("limit",180).toDouble());
    record("控制台已就绪。请在连接与设置填写电脑IP和端口，点击连接转台，等待主控接入。");
    record(QString("视觉像素 PID 已载入，跟瞄限速 %1°/s。点击左上角「视觉 PID」，修改后回车实时生效。默认限速 15°/s。").arg(trackingSpeed->value()));
    refreshInformation();
}
MainWindow::~MainWindow(){
    qApp->removeEventFilter(this);disconnect(qApp,nullptr,this,nullptr);
    tracker->shutdown();player->stop();player->wait();tracker->wait();save();link.close();
}
void MainWindow::openLocalVideo(const QString &path){
    if(path.trimmed().isEmpty())return;
    if(player->isRunning()){record("画面正在播放，请先关闭后再打开本地视频。");return;}
    localPlaybackFailed=false;
    if(!player->openFile(path))return;
    localVideoName=QFileInfo(path).fileName();
    if(auto pages=findChild<QStackedWidget*>("WorkspacePages"))pages->setCurrentIndex(0);
    record("正在打开本地视频（Ctrl+P 暂停/继续，Ctrl+W 关闭）："+localVideoName);
    readoutsDirty=true;
}
void MainWindow::changeEvent(QEvent *event){
    if(event->type()==QEvent::WindowStateChange && fullScreenButton){
        fullScreenButton->setText(isFullScreen()?"退出全屏":"全屏 F11");
    }
    QMainWindow::changeEvent(event);
}
void MainWindow::configureCameraZoom(){
    const QUrl rtsp(cameraUrl->text().trimmed());QUrl endpoint;endpoint.setScheme("http");endpoint.setHost(rtsp.host());endpoint.setPort(cameraHttpPort->value());
    cameraZoom->configure(rtsp,endpoint);
    QSettings().setValue("camera/httpPort",cameraHttpPort->value());
}
void MainWindow::applyCalibration(const QPointF &point){
    if(!std::isfinite(point.x())||!std::isfinite(point.y()))return;
    const QPointF bounded(qBound(0.,point.x(),1.),qBound(0.,point.y(),1.));
    if(video->calibrationPoint()!=bounded){stopMotion();stopTracking();}
    {QSignalBlocker bx(calibrationX),by(calibrationY);calibrationX->setValue(bounded.x()*1920);calibrationY->setValue(bounded.y()*1080);}
    video->setCalibrationPoint(bounded);follow.setReferencePoint(bounded);
    calibrationStatus->setText(bounded==savedCalibration?"当前位置与保存值一致":"标定已应用 · 请点击保存以便下次载入");
}
void MainWindow::save(){
    QSettings s;const auto prefix=mode->currentIndex()==1?"server/":"client/";
    if(mode->currentIndex()!=2){s.setValue(QString(prefix)+"host",host->text());s.setValue(QString(prefix)+"port",port->value());}
    const QString camText=cameraUrl->text().trimmed();
    if(!isTemporaryCameraUrl(camText))s.setValue("camera/url",camText);
    s.setValue("connectionProfileVersion",2);s.setValue("mode",mode->currentIndex());s.setValue("serial",serial->text());s.setValue("protocol",protocol->currentIndex());
    s.setValue("channel/actualXId",xId->value());s.setValue("channel/actualYId",yId->value());s.setValue("limit",limit->value());s.setValue("mapping/xPort",axisPort(0));s.setValue("mapping/reverseX",reverseX->isChecked());s.setValue("mapping/reverseY",reverseY->isChecked());
    s.setValue("zero/valid",zeroSet);s.setValue("zero/xRaw",zeroRaw[0]);s.setValue("zero/yRaw",zeroRaw[1]);
    if(trackingFovH){s.setValue("tracking/fovH",trackingFovH->value());s.setValue("tracking/fovV",trackingFovV->value());s.setValue("tracking/maxSpeed",trackingSpeed->value());}
    saveVisualPid();
    hardenSettingsPermissions(s);
}
void MainWindow::saveVisualPid(){
    if(!pidDeadband)return;QSettings s;const QStringList names={"Kp","Ki","Kd"};
    for(int axis=0;axis<2;++axis)for(int col=0;col<3;++col)s.setValue(QString("pid/%1/%2").arg(axis?"pitch":"yaw",names[col]),pidGains[axis][col]->value());
    s.setValue("pid/maxSpeed",trackingSpeed->value());s.setValue("pid/deadband",pidDeadband->value());s.setValue("pid/filterMs",pidFilter->value());s.setValue("pid/integralLimit",pidIntegralLimit->value());
}
void MainWindow::applyVisualPid(){
    VisualPidParameters parameters;
    parameters.yaw={pidGains[0][0]->value(),pidGains[0][1]->value(),pidGains[0][2]->value()};
    parameters.pitch={pidGains[1][0]->value(),pidGains[1][1]->value(),pidGains[1][2]->value()};
    parameters.deadband=pidDeadband->value();parameters.derivativeTau=pidFilter->value()/1000.;parameters.integralLimit=pidIntegralLimit->value();
    follow.maxSpeed=trackingSpeed->value();follow.setPidParameters(parameters);link.clearRealtime();saveVisualPid();refreshPidReadout();
}
void MainWindow::refreshPidReadout(){
    if(!pidReadout)return;const auto values=follow.terms();const bool fresh=trackingActive&&tracked.usable&&clock.elapsed()-tracked.capturedAt<trackingFreshMs();
    if(!fresh){pidReadout->setText("等待有效框选目标\n视觉PID无需电机角度回传");return;}
    const auto error=follow.pixelError();
    pidReadout->setText(QString("误差px X:%1 Y:%2\nPID°/s X:%3 Y:%4%5\nX P/I/D: %6 / %7 / %8\nY P/I/D: %9 / %10 / %11")
        .arg(error.x(),0,'f',1).arg(error.y(),0,'f',1).arg(values.velocity.x(),0,'f',2).arg(values.velocity.y(),0,'f',2)
        .arg(values.saturated?" [限速]":"").arg(values.p.x(),0,'f',2).arg(values.i.x(),0,'f',2).arg(values.d.x(),0,'f',2)
        .arg(values.p.y(),0,'f',2).arg(values.i.y(),0,'f',2).arg(values.d.y(),0,'f',2));
}
QString MainWindow::logText(bool hidePolling) const {
    QStringList lines;
    lines.reserve(logHistory.size());
    for(const auto &entry:logHistory)if(!hidePolling||!entry.periodicPoll)lines.append(entry.text);
    return lines.join('\n');
}
void MainWindow::refreshLog(){
    logDirty=true;
    if(pauseLog->isChecked())return;
    const QScopedValueRollback<bool> guard(updatingLog,true);
    log->setPlainText(logText(filterPollingLog->isChecked()));
    log->verticalScrollBar()->setValue(log->verticalScrollBar()->maximum());
    logBatch.clear();logDirty=false;
}
void MainWindow::flushLogBatch(){
    if(logBatch.isEmpty())return;
    if(pauseLog->isChecked()||log->verticalScrollBar()->value()<log->verticalScrollBar()->maximum()){
        logBatch.clear();logDirty=true;return;
    }
    if(logDirty){refreshLog();return;}
    const QScopedValueRollback<bool> guard(updatingLog,true);
    log->appendPlainText(logBatch.join('\n'));
    logBatch.clear();log->verticalScrollBar()->setValue(log->verticalScrollBar()->maximum());
}
void MainWindow::record(const QString &text,bool periodicPoll,bool deferView){
    if(logHistory.size()==logHistorySize)logHistory.dequeue();
    logHistory.enqueue(LogEntry{QTime::currentTime().toString("HH:mm:ss.zzz")+"  "+text,periodicPoll});
    if(pauseLog->isChecked()||log->verticalScrollBar()->value()<log->verticalScrollBar()->maximum()){
        logDirty=true;
        return;
    }
    if(logDirty){if(!deferView)refreshLog();return;}
    if(!periodicPoll||!filterPollingLog->isChecked()){
        if(logBatch.size()==logHistorySize){logBatch.clear();logDirty=true;}
        logBatch.append(logHistory.back().text);
        if(!deferView)flushLogBatch();
    }
}
void MainWindow::expireStatusReplies(){
    const auto now=clock.elapsed();
    while(!pendingStatusReplies.isEmpty()&&now-pendingStatusReplies.first().sentAt>=1500)
        pendingStatusReplies.removeFirst();
}
void MainWindow::recordTraffic(const QByteArray &bytes,bool periodicPoll){
    if(bytes.size()==10&&bytes.startsWith(QByteArray::fromHex("a55a"))&&quint8(bytes[3])==5&&
       quint8(bytes[4])==0x3e&&isStatusQuery(quint8(bytes[5]))){
        expireStatusReplies();
        pendingStatusReplies.append(PendingStatusReply{quint8(bytes[2]),quint8(bytes[6]),quint8(bytes[5]),periodicPoll,clock.elapsed()});
    }
    record("TX  "+bytes.toHex(' ').toUpper()+"  [已交本机传输层，非电机执行确认]",periodicPoll,true);
}
bool MainWindow::isPollingReply(const Motor::ChannelFrame &packet){
    const auto &frame=packet.motor;
    if(!isStatusQuery(frame.command))return false;
    int match=-1;
    for(int index=0;index<pendingStatusReplies.size();++index){
        const auto &request=pendingStatusReplies.at(index);
        if(request.port!=packet.port||request.id!=frame.id||request.command!=frame.command)continue;
        if(match<0)match=index;
        // Explicit diagnostics take precedence when both sources expect this reply.
        if(!request.periodicPoll){match=index;break;}
    }
    if(match<0)return false;
    const int axis=packet.port==axisPort(0)?0:1;
    const bool periodic=pendingStatusReplies.takeAt(match).periodicPoll;
    return periodic&&frame.id==(axis==0?xId->value():yId->value())&&
        frame.data.size()==(frame.command==0x92?8:7)&&(frame.command!=0x9a||frame.data.at(6)==0);
}
void MainWindow::refreshCommunication(){
    if(!communicationReadout)return;
    QString detail;
    if(link.receivedBytes()==0)detail="电脑尚未收到网络返回字节；串口1有TX不等于TCP已返回。";
    else if(validRxFrames==0)detail=QString("网络已有数据，尚无完整有效通道帧；缓存%1字节。").arg(parser.bufferedBytes());
    else detail=QString("已解析有效通道包；电机数据：水平X %1帧 / 俯仰Y %2帧。").arg(axisRxFrames[0]).arg(axisRxFrames[1]);
    communicationReadout->setText(QString("TCP TX %1 B  /  RX %2 B  · 接收%3块\n%4").arg(link.transmittedBytes()).arg(link.receivedBytes()).arg(link.receiveChunks()).arg(detail));
}
void MainWindow::pumpStatusQueries(){
    if(motorPi->busy()||jogStop!=JogStop::Idle)return;
    if(shutdownPending||!link.online()){statusQueryTimer.stop();statusQueries.clear();return;}
    if(statusQueries.isEmpty()){statusQueryTimer.stop();return;}
    if(link.busy())return;
    const auto query=statusQueries.dequeue();sendAxis(query.first,Motor::unicast(query.first?yId->value():xId->value(),query.second));
    if(statusQueries.isEmpty())statusQueryTimer.stop();
}
void MainWindow::requestMotorStatus(){
    if(motorPi->busy()){record("正在读取或验证电机 PI，请等待结果。");return;}
    if(!ready(false))return;
    const quint64 generation=++queryGeneration,bytesBefore=link.receivedBytes(),framesBefore=validRxFrames;
    const auto requestedAt=clock.elapsed();statusQueries.clear();
    for(quint8 command:{quint8(0x92),quint8(0x9c),quint8(0x9a)})for(int axis=0;axis<2;++axis)statusQueries.enqueue(qMakePair(axis,command));
    record("读取两轴状态：角度0x92、转速0x9C、使能/故障0x9A，共6条只读查询。无需勾选允许运动。");
    pumpStatusQueries();statusQueryTimer.start();
    QTimer::singleShot(2500,this,[this,generation,bytesBefore,framesBefore,requestedAt]{
        if(generation!=queryGeneration||!link.online())return;
        if(!statusQueries.isEmpty()){record("状态查询仍在排队，请查看网络发送是否繁忙。");return;}
        if(link.receivedBytes()==bytesBefore){record("状态读取超时：查询已发送，但TCP没有新增RX字节。请检查串口1 TX到网络模块RX，以及网络模块到当前TCP连接的回传。");return;}
        if(validRxFrames==framesBefore){record("状态读取：网络已有返回字节，但没有新增有效A5 5A通道帧，请检查原始RX和包长度/校验。");return;}
        const bool xFresh=angleTime.contains(1)&&angleTime[1]>=requestedAt,yFresh=angleTime.contains(2)&&angleTime[2]>=requestedAt;
        record(xFresh&&yFresh?"已取得本次两轴角度回复，水平/俯仰信息已更新。":QString("网络有有效回复，但本次角度尚未齐全：水平X %1，俯仰Y %2。需0x92的8字节角度数据。").arg(xFresh?"已返回":"未返回",yFresh?"已返回":"未返回"));
    });
}
void MainWindow::selectTarget(){
    if(video->frame().isNull()||clock.elapsed()-lastVideoFrameAt>350){record("请先打开实时相机画面，再框选目标。");return;}
    calibrationPick->setChecked(false);
    stopTracking();video->selectTarget(true);trackingStatus->setText("请在画面中拖动框选目标");
}
void MainWindow::stopTracking(){
    if(autoFollow)autoFollow->setChecked(false);pauseFollow();
    if(tracker)tracker->cancel();trackingActive=false;tracked=TrackingResult();trackingFps=0;previousDetectionAt=-1;
#ifdef MHF_HAS_RKNN
    if(video)video->clearTarget();if(trackingStatus)trackingStatus->setText("NanoTrack v2 · RK3588 NPU (RKNN)\n等待框选目标");
#else
    if(video)video->clearTarget();if(trackingStatus)trackingStatus->setText("NanoTrack v2 · 待接入 RKNN\n转台控制、相机与通信均已就绪");
#endif
    readoutsDirty=true;
}
void MainWindow::pauseFollow(){
    const bool wasDriving=followDriving;followDriving=false;lastFollowTick=-1;
    if(wasDriving){clearStepTargets();follow.reset();readoutsDirty=true;}
    if(wasDriving&&link.online()){
        sendAxis(0,Motor::unicast(xId->value(),0x81),true);sendAxis(1,Motor::unicast(yId->value(),0x81));
        record("跟瞄已暂停，停止两轴。");
    }
}
int MainWindow::trackingFreshMs(double inferenceMs) const {
    const double ms=inferenceMs>0?inferenceMs:tracked.inferenceMs;
    if(ms<=0)return qMax(followFreshMs,1000);
    return qBound(followFreshMs,int(std::ceil(ms*2.5+250.)),1800);
}
void MainWindow::trackingResult(const TrackingResult &result){
    tracker->acknowledge();
    if(!trackingActive||result.generation!=trackingGeneration)return;
    const qint64 now=clock.elapsed();const bool fresh=now-result.capturedAt<trackingFreshMs(result.inferenceMs);
    tracked=result;const double dt=previousDetectionAt<0?0:(result.capturedAt-previousDetectionAt)/1000.;
    previousDetectionAt=result.capturedAt;
    if(dt>0)trackingFps=trackingFps>0?.8*trackingFps+.2/dt:1/dt;
    if(!result.trackerName.isEmpty())video->setTrackerLabel(result.frozen?(result.trackerName+" [冻结]"):result.trackerName);
    video->setTarget(result.box,result.confidence,result.usable&&fresh);
    follow.fovH=trackingFovH->value();follow.fovV=trackingFovV->value();follow.maxSpeed=trackingSpeed->value();
    if(result.usable&&fresh){
        follow.observe(result.box,result.frameSize,dt);
        if(autoFollow->isChecked()){
            followTick();
            if(followTimer.isActive())followTimer.start();
        }
    }else pauseFollow();
    readoutsDirty=true;
}
qint64 MainWindow::latestVideoAt() const {return qMax(lastVideoFrameAt,lastDecodedVideoAt.load(std::memory_order_relaxed));}
void MainWindow::followTick(){
    const auto now=clock.elapsed();
    const bool stale=now-tracked.capturedAt>=trackingFreshMs()||now-latestVideoAt()>=followFreshMs;
    if(trackingActive&&tracked.usable&&stale){
        tracked.usable=false;video->setTarget(tracked.box,tracked.confidence,false);readoutsDirty=true;
    }
    if(!autoFollow||!autoFollow->isChecked()||!trackingActive||!tracked.usable||!link.online()||!armed->isChecked()||shutdownPending||
       stale){pauseFollow();return;}
    // Pixel PID uses elapsed seconds; gain does not depend on dividing P by the timer interval.
    const double dt=lastFollowTick<0?.025:qMax(.001,(now-lastFollowTick)/1000.);
    if(dt>.2){pauseFollow();return;}
    lastFollowTick=now;
    const bool positionMode=motionMode->currentIndex()==1;
    const auto output=follow.output(dt,positionMode);
    QByteArray commands;
    const auto awaitingAngleReply=[this,now](int axis){
        return lastFollowAngleQuery[axis]>=0&&now-lastFollowAngleQuery[axis]<followAngleReplyWindowMs;
    };
    int queryAxis=-1;
    // Start the reply window only when the realtime write can go out immediately.
    if((positionMode||zeroSet)&&!link.busy()&&!awaitingAngleReply(0)&&!awaitingAngleReply(1)){
        for(int axis=0;axis<2;++axis){
            const auto lastQuery=lastFollowAngleQuery[axis];
            if(!hasFreshAngle(axis,followAngleIntervalMs)&&(lastQuery<0||now-lastQuery>=followAngleIntervalMs)&&
               (queryAxis<0||lastQuery<lastFollowAngleQuery[queryAxis]))queryAxis=axis;
        }
    }
    for(int axis=0;axis<2;++axis){
        const int port=axisPort(axis),id=axis?yId->value():xId->value();
        if(axis==queryAxis){
            commands+=Motor::channel(port,Motor::unicast(id,0x92));
            continue;
        }
        // Another follow tick can arrive before the half-duplex motor has replied.
        if(awaitingAngleReply(axis))continue;
        const bool freshAngle=hasFreshAngle(axis,followAngleFreshMs);
        double logicalValue=axis?output.y():output.x();const int key=axis+1;
        if(zeroSet&&freshAngle){
            const double current=motorAngle.value(key).toDouble();
            if((logicalValue>0&&current>=limit->value())||(logicalValue<0&&current<=-limit->value())||
               (positionMode&&std::abs(current+logicalValue)>limit->value()))logicalValue=0;
        }
        const double value=logicalValue*axisSign(axis);
        if(positionMode){
            if(std::abs(value)<.01||!freshAngle)continue;
            const double next=rawAngle.value(key)+value;
            if(std::abs(next)<=1e9&&(!zeroSet||std::abs(next-zeroRaw[axis])<=limit->value()))
                commands+=Motor::channel(port,Motor::singlePosition(id,next,positionSpeedDps));
        }
        else commands+=Motor::channel(port,Motor::singleVelocity(id,value));
    }
    if(commands.isEmpty())link.clearRealtime();
    else if(link.sendRealtime(commands)&&queryAxis>=0&&link.online())lastFollowAngleQuery[queryAxis]=clock.elapsed();
    followDriving=true;readoutsDirty=true;
}
bool MainWindow::ready(bool motion){
    if(shutdownPending){record("正在关闭激光与停止两轴，请稍候");return false;}
    if(motion&&motorPi->busy()){record("电机 PI 参数操作中，请等待结果。");return false;}
    if(!link.online()){record("请先连接主控或串口");return false;}
    if(protocol->currentIndex()!=1){record("当前板卡仅支持115200常规单播，命令已拒绝");return false;}
    if(motion&&!armed->isChecked()){record("请先确认行程并勾选允许运动");return false;}return true;
}
bool MainWindow::sendAxis(int axis,const QByteArray &frame,bool urgent,bool periodicPoll){
    return link.send(Motor::channel(axisPort(axis),frame),urgent,periodicPoll);
}
void MainWindow::action(quint8 cmd){
    if(cmd==0x81){stopMotion();return;}
    if(!ready(cmd==0x88))return;
    if(cmd==0x80){clearStepTargets();clearJog();}
    if(cmd==0x88||cmd==0x80){enableTime.clear();refreshServoButtons();readoutsDirty=true;}
    try{const bool urgent=(cmd==0x81||cmd==0x80);
        sendAxis(0,Motor::unicast(xId->value(),cmd),urgent);sendAxis(1,Motor::unicast(yId->value(),cmd));
    }catch(const std::exception &e){record(e.what());}
}
void MainWindow::move(){
    stopJog();if(!ready(true))return;
    clearStepTargets();
    if(!zeroSet){record("绝对目标未发送：请先标定正前方/水平零点。");return;}
    if(std::abs(x->value())>limit->value()||std::abs(y->value())>limit->value()){record("目标超过当前软限位，未发送");return;}
    try{bool ok=false;
        ok=sendAxis(0,Motor::singlePosition(xId->value(),zeroRaw[0]+axisSign(0)*x->value(),positionSpeedDps));
        ok=sendAxis(1,Motor::singlePosition(yId->value(),zeroRaw[1]+axisSign(1)*y->value(),positionSpeedDps))&&ok;
        if(ok)target->setText(QString("已排队目标：X %1° / Y %2°（非实测位置）").arg(x->value()).arg(y->value()));
    }catch(const std::exception &e){record(e.what());}
}
void MainWindow::jog(int dx,int dy){
    if(!ready(true))return;
    clearStepTargets();
    if(holding||jogStop!=JogStop::Idle)stopMotion();
    jogAxis=dx?0:1;
    jogSpeed=axisSign(jogAxis)*(dx?dx:dy)*jogSpeedControl->value();
    holding=sendAxis(jogAxis,Motor::singleVelocity(jogAxis?yId->value():xId->value(),jogSpeed));
    if(holding)motionHint->setText("速度指令已发送 · 松开减速并保持");
}
void MainWindow::releaseJog(){
    if(!holding)return;
    holding=false;
    heldKey=0;
    jogStop=JogStop::Decelerating;
    jogStopStarted=clock.elapsed();
    jogTimer.start();
    motionHint->setText("正在减速，等待停稳角度");
    advanceJogStop();
}
void MainWindow::advanceJogStop(){
    if(jogStop==JogStop::Idle)return;
    if(!link.online()||!armed->isChecked()||shutdownPending){stopMotion();return;}
    const qint64 elapsed=clock.elapsed()-jogStopStarted;
    if(elapsed>=jogStopTimeoutMs){
        stopMotion();
        motionHint->setText("未收到停稳角度 · 已请求停止两轴");
        record("松键保持超时，已请求停止两轴。");
        return;
    }
    if(link.busy())return;
    const int id=jogAxis?yId->value():xId->value();
    if(jogStop==JogStop::Decelerating){
        // Reduce the original signed jog speed without crossing zero.
        const double fraction=qMax(0.,1.-double(elapsed+jogTickMs)/jogRampMs);
        if(sendAxis(jogAxis,Motor::singleVelocity(id,jogSpeed*fraction))&&fraction==0.)
            jogStop=JogStop::WaitingForZeroSpeed;
    }else if(jogStop==JogStop::WaitingForZeroSpeed){
        if(sendAxis(jogAxis,Motor::unicast(id,0x9c)))jogSpeedQuerySent=true;
    }
}
void MainWindow::finishJogStop(double measuredAngle){
    if(clock.elapsed()-jogStopStarted>=jogStopTimeoutMs){advanceJogStop();return;}
    const int id=jogAxis?yId->value():xId->value();
    if(!ready(true)||(zeroSet&&std::abs(measuredAngle-zeroRaw[jogAxis])>limit->value())||std::abs(measuredAngle)>1e9){
        stopMotion();
        motionHint->setText("当前角度无法用于保持 · 已请求停止两轴");
        return;
    }
    if(!sendAxis(jogAxis,Motor::singlePosition(id,measuredAngle,positionSpeedDps))){stopMotion();return;}
    clearJog();
    motionHint->setText("已请求保持当前角度");
}
void MainWindow::clearJog(){
    holding=false;heldKey=0;jogStop=JogStop::Idle;jogSpeedQuerySent=false;jogTimer.stop();
}
void MainWindow::stopJog(){if(holding||jogStop!=JogStop::Idle)stopMotion();}
void MainWindow::stopMotion(){
    clearStepTargets();
    clearJog();
    followDriving=false;follow.reset();if(autoFollow)autoFollow->setChecked(false);
    if(!link.online())return;
    // Drop queued moves, issue a stop immediately and the second stop on the next 20 ms tick.
    sendAxis(0,Motor::unicast(xId->value(),0x81),true);
    sendAxis(1,Motor::unicast(yId->value(),0x81));
    motionHint->setText("已发送停止请求 · 等待电机反馈");
}
void MainWindow::clearStepTargets(){stepTargetValid[0]=stepTargetValid[1]=false;}
bool MainWindow::hasFreshAngle(int axis,int maxAgeMs) const {
    const int key=axis+1;
    return rawAngle.contains(key)&&angleTime.contains(key)&&clock.elapsed()-angleTime.value(key)<maxAgeMs;
}
void MainWindow::direction(int dx,int dy){
    if(autoFollow&&autoFollow->isChecked())autoFollow->setChecked(false);
    if(motionMode->currentIndex()==0){jog(dx,dy);return;}
    if(!ready(true))return;
    const int axis=dx?0:1;
    if(!hasFreshAngle(axis,3000)){
        stepTargetValid[axis]=false;
        const QString message="步进等待该轴的实时角度。请点击读取状态，收到角度后再试。";
        motionHint->setText(message);record(message);
        return;
    }
    const double base=stepTargetValid[axis]?stepTargetRaw[axis]:rawAngle.value(axis+1);
    const double next=base+axisSign(axis)*(dx?dx:dy)*step->value();
    const double logical=axisSign(axis)*(next-(zeroSet?zeroRaw[axis]:0));
    if(std::abs(next)>1e9||std::abs(logical)>limit->value()){
        stepTargetValid[axis]=false;
        const QString message="步进目标超过位置限位，未发送";
        motionHint->setText(message);record(message);
        return;
    }
    if(!sendAxis(axis,Motor::singlePosition(axis==0?xId->value():yId->value(),next,positionSpeedDps)))return;
    stepTargetRaw[axis]=next;
    stepTargetValid[axis]=true;
    const auto message=QString("%1轴步进目标 %2°（命令值）").arg(dx?"X":"Y").arg(logical,0,'f',2);
    target->setText(message);motionHint->setText(message);
}
bool MainWindow::eventFilter(QObject *object,QEvent *event){
    if(cameraZoom && (event->type()==QEvent::ApplicationDeactivate || (object==this&&event->type()==QEvent::WindowDeactivate) ||
       (event->type()==QEvent::MouseButtonRelease&&cameraZoom->moving())))cameraZoom->stop();
    if(object->objectName()=="VideoOverlay"&&video&&(video->selecting()||video->calibrating())&&
       (event->type()==QEvent::MouseButtonPress||event->type()==QEvent::MouseMove||event->type()==QEvent::MouseButtonRelease)){
        auto mouse=static_cast<QMouseEvent*>(event);
        QMouseEvent forwarded(event->type(),video->mapFromGlobal(mouse->globalPos()),mouse->button(),mouse->buttons(),mouse->modifiers());
        QApplication::sendEvent(video,&forwarded);return forwarded.isAccepted();
    }
    if(event->type()==QEvent::ApplicationDeactivate&&autoFollow)autoFollow->setChecked(false);
    if(event->type()==QEvent::ApplicationDeactivate || (object==this&&event->type()==QEvent::WindowDeactivate))stopJog();
    if(event->type()==QEvent::MouseButtonRelease && holding && !heldKey &&
       static_cast<QMouseEvent*>(event)->button()==Qt::LeftButton)releaseJog();
    if(event->type()==QEvent::KeyPress||event->type()==QEvent::KeyRelease){
        auto key=static_cast<QKeyEvent*>(event);
        const bool mainFocused=QApplication::activeWindow()==this;
        if(video&&video->calibrating()&&mainFocused){
            if(key->key()==Qt::Key_Escape){if(event->type()==QEvent::KeyPress)calibrationPick->setChecked(false);return true;}
            if(key->key()>=Qt::Key_Left&&key->key()<=Qt::Key_Down){
                auto focus=QApplication::focusWidget();
                if(qobject_cast<QAbstractSpinBox*>(focus)||qobject_cast<QLineEdit*>(focus)||qobject_cast<QComboBox*>(focus))return false;
                if(event->type()==QEvent::KeyPress){const double delta=key->modifiers().testFlag(Qt::ShiftModifier)?10:1;
                    applyCalibration(video->calibrationPoint()+QPointF((key->key()==Qt::Key_Right?delta:key->key()==Qt::Key_Left?-delta:0)/1920,(key->key()==Qt::Key_Down?delta:key->key()==Qt::Key_Up?-delta:0)/1080));}
                return true;
            }
        }
        const bool directionKey=key->key()>=Qt::Key_Left&&key->key()<=Qt::Key_Down;
        if(directionKey && event->type()==QEvent::KeyRelease && heldKey==key->key()){
            if(!key->isAutoRepeat()){heldKey=0;releaseJog();}return true;
        }
        if(directionKey && mainFocused && findChild<QStackedWidget*>("WorkspacePages")->currentIndex()==0){
            auto focus=QApplication::focusWidget();
            if(qobject_cast<QAbstractSpinBox*>(focus)||qobject_cast<QLineEdit*>(focus)||qobject_cast<QComboBox*>(focus))return false;
            if(key->isAutoRepeat())return true;
            if(event->type()==QEvent::KeyPress){
                if(heldKey)return true;
                direction(key->key()==Qt::Key_Left?-1:key->key()==Qt::Key_Right?1:0,
                          key->key()==Qt::Key_Down?-1:key->key()==Qt::Key_Up?1:0);
                heldKey=key->key();return true;
            }
        }
    }
    return QMainWindow::eventFilter(object,event);
}
int MainWindow::axisPort(int axis) const {const int horizontal=xChannel->currentData().toInt();return axis==0?horizontal:(horizontal==4?5:4);}
int MainWindow::axisSign(int axis) const {return (axis==0?reverseX:reverseY)->isChecked()?-1:1;}
void MainWindow::captureZero(){
    if(!ready(false))return;
    if(holding||jogStop!=JogStop::Idle){record("请先松开方向键并等待转台停稳，再标定零点。");return;}
    for(int key=1;key<=2;++key)if(!rawAngle.contains(key)||!angleTime.contains(key)||clock.elapsed()-angleTime[key]>3000){record("标定失败：两轴均须有3秒内的实测角度反馈；只有TX不能标定。");return;}
    stopMotion();zeroRaw[0]=rawAngle[1];zeroRaw[1]=rawAngle[2];zeroSet=true;
    for(int key=1;key<=2;++key)motorAngle[key]="0.00";
    save();refreshTelemetry();record("正前方/水平零点已保存到上位机，未改写电机零点。");
}
void MainWindow::resetAxes(){
    if(!ready(true))return;
    if(!zeroSet){record("回零未发送：请先在连接设置中标定正前方/水平零点。");return;}
    for(int key=1;key<=2;++key)if(!angleTime.contains(key)||clock.elapsed()-angleTime[key]>3000){record("回零未发送：缺少两轴新鲜角度反馈。");return;}
    stopMotion(); // Cancel jogging, following and queued movement before commanding the saved zero.
    x->setValue(0);y->setValue(0);move();record("已请求回到标定零点，完成状态以实测角度为准。");
}
void MainWindow::beginShutdown(bool exit){
    exitAfterShutdown=exitAfterShutdown||exit;
    if(exit)pidDialog->close();
    if(shutdownPending)return;
    calibrationPick->setChecked(false);
    cameraZoom->stop();
    statusQueryTimer.stop();statusQueries.clear();++queryGeneration;
    stopTracking();
    shutdownPending=true;telemetryTimer.stop();laserRequestedOn=false;
    if(link.online()){link.send(QByteArray::fromHex("aaf3b300000050"),true);stopMotion();record("关闭激光并停止两轴，等待本机发送队列排空…");}
    finishShutdown(clock.elapsed()+(cameraZoom->busy()?3000:1500));
}
void MainWindow::finishShutdown(qint64 deadline){
    if(((link.online()&&link.busy())||cameraZoom->busy())&&clock.elapsed()<deadline){QTimer::singleShot(20,this,[this,deadline]{finishShutdown(deadline);});return;}
    if(link.online()&&link.busy())record("关闭发送超时，无法确认激光关闭；请检查设备。");
    link.close();shutdownPending=false;
    if(exitAfterShutdown){closing=true;close();}else telemetryTimer.start();
}
void MainWindow::closeEvent(QCloseEvent *event){
    if(!closing){event->ignore();beginShutdown(true);return;}
    QMainWindow::closeEvent(event);
}
void MainWindow::refreshTelemetry(){
    readoutsDirty=false;readoutsRefreshedAt=clock.elapsed();
    refreshCommunication();
    refreshServoButtons();
    QStringList lines;
    for(int axis=0;axis<2;++axis){
        int id=axis+1;
        auto recent=[this,id](const QMap<int,qint64>&times){return times.contains(id)&&clock.elapsed()-times[id]<3000;};
        const bool alive=lastFeedback.contains(id)&&clock.elapsed()-lastFeedback[id]<3000;
        lines<<QString("%1轴 · ID%2 · %3\n角度 %4°   速度 %5°/s   %6   %7")
            .arg(QString("%1 / 通道%2").arg(axis?"俯仰Y":"水平X").arg(axisPort(axis),2,16,QChar('0'))).arg(axis?yId->value():xId->value()).arg(alive?"反馈在线":"无近期反馈")
            .arg(recent(angleTime)?motorAngle.value(id):"—")
            .arg(recent(speedTime)?motorSpeed.value(id):"—")
            .arg(recent(enableTime)?motorState.value(id):"使能未知")
            .arg(recent(stateTime)?motorFault.value(id):"故障未知");
    }
    const auto telemetryText=lines.join("\n\n");
    if(telemetry->text()!=telemetryText)telemetry->setText(telemetryText);
    if(!latestFeedbackText.isEmpty()&&feedback->text()!=latestFeedbackText)feedback->setText(latestFeedbackText);
    refreshTrackingStatus();
    refreshInformation();
}
QString MainWindow::confirmedServoState() const{
    if(!link.online()||enableTime.size()!=2)return {};
    const auto now=clock.elapsed();
    if(now-enableTime.value(1)>=servoStateFreshMs||now-enableTime.value(2)>=servoStateFreshMs)return {};
    const auto first=motorState.value(1);
    return first==motorState.value(2)?first:QString();
}
void MainWindow::refreshServoButtons(){
    const auto state=confirmedServoState();
    const auto highlight=[](QPushButton *button,bool on){
        if(button->property("confirmed").toBool()==on)return;
        button->setProperty("confirmed",on);
        button->style()->unpolish(button);button->style()->polish(button);button->update();
    };
    highlight(servoEnable,state==servoEnabled);
    highlight(servoDisable,state==servoDisabled);
}
void MainWindow::refreshTrackingStatus(){
    if(!trackingActive||!tracked.generation)return;
    const auto now=clock.elapsed();
    const bool stale=now-tracked.capturedAt>=trackingFreshMs()||now-latestVideoAt()>=followFreshMs;
    const auto text=stale?QString("画面/跟踪结果过期，等待实时画面\n已暂停转台跟瞄"):
        QString("%1 · 置信度 %2%\n跟踪 %3 FPS · 推理 %4 ms\n%5")
            .arg(tracked.frozen?"目标遮挡/冻结，暂停跟瞄":tracked.lost?"目标丢失":tracked.usable?"框选跟踪中":"低置信度，暂停跟瞄")
            .arg(tracked.confidence*100,0,'f',1).arg(trackingFps,0,'f',1).arg(tracked.inferenceMs,0,'f',1)
            .arg(autoFollow->isChecked()?"自动跟瞄已开启":"仅画面跟踪 · 不驱动转台");
    if(trackingStatus->text()!=text)trackingStatus->setText(text);
}
void MainWindow::refreshInformation(){
    refreshPidReadout();
    if(!informationReadout)return;
    const QString blue="#91b7ce",gray="#b5bdc2",green="#4bd58a",yellow="#dfc358";
    auto colored=[](const QString &s,const QString &color){return "<span style='color:"+color+"'>"+s.toHtmlEscaped()+"</span>";};
    auto fresh=[this](const QMap<int,qint64>&m,int id){return m.contains(id)&&clock.elapsed()-m[id]<3000;};
    auto axis=[this,&fresh](int key){return QString("%1 °  @ %2 °/s").arg(fresh(angleTime,key)?motorAngle.value(key):"—（无角度回复）").arg(fresh(speedTime,key)?motorSpeed.value(key):"—");};
    const bool videoFresh=player->isRunning()&&clock.elapsed()-latestVideoAt()<2000;
    const bool motorFresh=lastFeedback.contains(1)&&lastFeedback.contains(2)&&clock.elapsed()-lastFeedback[1]<3000&&clock.elapsed()-lastFeedback[2]<3000;
    QString device= !link.online()?"● 未连接":!motorFresh?"● 主控已连 / 未收到有效电机回复":"● 反馈在线";
    if(motorFresh&&fresh(stateTime,1)&&fresh(stateTime,2)&&confirmedServoState()==servoEnabled&&motorFault[1]=="无故障"&&motorFault[2]=="无故障")device="● 就绪";
    QString html="<div style='line-height:118%;color:"+blue+"'>";
    const auto source=property("offlineTrackingPreview").toBool()?QString("离线录制回放验证 · 未连接实物"):
        (!localVideoName.isEmpty()&&player->localPlayback()?localVideoName:
        QUrl(cameraUrl->text().trimmed()).toDisplayString(QUrl::RemoveUserInfo|QUrl::RemoveQuery|QUrl::RemoveFragment));
    const QString playState=player->localPlayback()&&player->isRunning()?(player->paused()?"回放已暂停":"本地回放中"):
        (videoFresh?"播放中":player->isRunning()?"连接视频中":"未播放");
    html+=colored(source,gray)+"<br>"+colored(playState,videoFresh&&!player->paused()?green:yellow)+"<br>";
    html+="水平/俯仰："+colored(zeroSet?"已标定零点":"未标定 · 显示电机角度",zeroSet?green:yellow)+"<br>通道：X="+QString::number(axisPort(0))+" / Y="+QString::number(axisPort(1))+"<hr>";
    const bool targetFresh=trackingActive&&tracked.usable&&clock.elapsed()-tracked.capturedAt<trackingFreshMs();
    const QString trackerTag=tracked.trackerName.isEmpty()?QString("NanoTrack v2"):tracked.trackerName;
    html+=QString("识别置信度（%1）<br>Jb： ").arg(trackerTag.toHtmlEscaped())+colored(trackingActive&&tracked.generation?QString::number(tracked.confidence*100,'f',1)+"%":"—（未启用）",targetFresh?green:yellow)+"<hr>";
    html+="转台： "+colored(device,motorFresh?green:yellow)+"<br>WiFi设备： "+colored("● 未配置",yellow)+"<br>";
    html+="TCP RX： "+colored(QString::number(link.receivedBytes())+" B",link.receivedBytes()?green:yellow)+" · 有效帧 "+QString::number(validRxFrames)+"<br>";
    html+="俯仰： "+colored(axis(2),gray)+"<br>方位： "+colored(axis(1),gray)+"<hr>";
    html+="输入帧率： "+colored(videoFresh&&decodedFps>0?QString::number(decodedFps,'f',1)+" fps":"—",videoFresh?green:gray)+"<br>";
    html+="框选帧率： "+colored(targetFresh?QString::number(trackingFps,'f',1)+" fps":"—",green)+"<br>YOLO帧率： "+colored("—（未启用）",yellow)+"<hr>";
    html+=colored(QString("框选中心点（%1）").arg(trackerTag),yellow)+"<br>X： "+colored(targetFresh?QString::number(tracked.box.center().x(),'f',1):"—",gray)+"<br>Y： "+colored(targetFresh?QString::number(tracked.box.center().y(),'f',1):"—",gray)+"<hr>";
    const QString followState=followDriving?"● 云台跟瞄中":autoFollow&&autoFollow->isChecked()?"● 跟瞄等待有效目标":trackingActive?"● 仅画面跟踪":"● 云台跟踪未启用";
    html+=colored(followState,followDriving?green:gray)+"<br>视场角： "+colored(QString("%1° × %2°").arg(trackingFovH->value(),0,'f',1).arg(trackingFovV->value(),0,'f',1),gray);
    if(followDriving&&zeroSet&&motionMode->currentIndex()==0){
        QStringList uncheckedAxes;
        if(!hasFreshAngle(0,followAngleFreshMs))uncheckedAxes<<"水平";
        if(!hasFreshAngle(1,followAngleFreshMs))uncheckedAxes<<"俯仰";
        if(!uncheckedAxes.isEmpty())html+="<br>"+colored(uncheckedAxes.join(" / ")+"无新鲜角度回传，软限位暂未校验",yellow);
    }
    html+="<br>脱靶量： "+colored(targetFresh?QString("%1% / %2%").arg(follow.normalizedError().x()*100,0,'f',2).arg(follow.normalizedError().y()*100,0,'f',2):"— / —",green);
    html+="<br>角度差： "+colored(targetFresh?QString("Y:%1°  P:%2°").arg(follow.angleError().x(),0,'f',2).arg(follow.angleError().y(),0,'f',2):"Y:—°  P:—°",gray)+"</div>";
    html.replace("<hr>","<hr color='#6b7b81' size='1'>");
    if(informationReadout->text()!=html)informationReadout->setText(html);
}
void MainWindow::receive(const QByteArray &b){
    if(b.isEmpty())return;lastRawRxAt=clock.elapsed();
    readoutsDirty=true;
    const bool startsAtFrameBoundary=parser.bufferedBytes()==0;
    const auto frames=parser.feed(b);
    expireStatusReplies();
    QVector<bool> periodicReplies;
    periodicReplies.reserve(frames.size());
    bool purePolling=startsAtFrameBoundary&&!frames.isEmpty()&&parser.bufferedBytes()==0;
    QByteArray pollingBytes;
    for(const auto &packet:frames){
        const bool periodic=isPollingReply(packet);
        periodicReplies.append(periodic);
        purePolling=purePolling&&periodic;
        if(purePolling)pollingBytes+=Motor::channel(packet.port,Motor::unicast(packet.motor.id,packet.motor.command,packet.motor.data));
    }
    // Preserve the original bytes of mixed, incomplete, unsolicited, or malformed traffic.
    record("RX  "+b.toHex(' ').toUpper(),purePolling&&pollingBytes==b,true);
    if(frames.isEmpty()&&clock.elapsed()-lastParserNoticeAt>1000){
        lastParserNoticeAt=clock.elapsed();
        if(b.contains("A5 5A")||b.contains("a5 5a"))record("RX包含ASCII十六进制文本；当前协议要求直接发送二进制字节。");
        else if(!parser.bufferedBytes())record("RX已到达电脑，但当前字节未形成有效A5 5A通道包；原始数据见上一行。");
    }
    bool servoStateChanged=false;
    for(int index=0;index<frames.size();++index){
        const auto &routed=frames.at(index);
        ++validRxFrames;
        if(motorPi->receive(routed))continue;
        auto frame=routed.motor;const auto actualId=frame.id;
        const int axis=routed.port==axisPort(0)?0:1;
        if(actualId!=(axis==0?xId->value():yId->value())){record(QString("通道%1回复ID=%2，本轴设置ID=%3，未更新该轴遥测。").arg(routed.port).arg(actualId).arg(axis?yId->value():xId->value()));continue;}
        frame.id=axis+1; // Telemetry is indexed by physical axis.
        if(frame.data.isEmpty()&&frame.command!=0x80&&frame.command!=0x81&&frame.command!=0x88){record("无数据回显，未作为电机遥测");continue;}
        const auto now=clock.elapsed();lastFeedback[frame.id]=now;
        QString text=QString("%1轴 通道%2 电机ID=%3 CMD=0x%4").arg(axis==0?"水平X":"俯仰Y").arg(routed.port,2,16,QChar('0')).arg(actualId).arg(frame.command,2,16,QChar('0'));
        const auto d=reinterpret_cast<const uchar *>(frame.data.constData());
        if(frame.data.size()==7 && (frame.command==0x9c || (frame.command>=0xa1&&frame.command<=0xa8))){
            ++axisRxFrames[axis];
            const auto measuredSpeed=qFromLittleEndian<qint16>(d+3);
            motorSpeed[frame.id]=QString::number(axisSign(axis)*measuredSpeed);speedTime[frame.id]=now;
            text+=QString(" 温度=%1℃ iq=%2 速度=%3°/s 编码器原值=%4").arg(qint8(d[0]))
                .arg(qFromLittleEndian<qint16>(d+1)).arg(measuredSpeed).arg(qFromLittleEndian<quint16>(d+5));
            if(jogStop==JogStop::WaitingForZeroSpeed&&jogSpeedQuerySent&&axis==jogAxis&&frame.command==0x9c&&measuredSpeed==0){
                if(sendAxis(axis,Motor::unicast(actualId,0x92)))jogStop=JogStop::WaitingForAngle;
            }
        }else if(frame.command==0x92 && frame.data.size()==8){
            ++axisRxFrames[axis];
            if(!hasFreshAngle(axis,3000))stepTargetValid[axis]=false;
            rawAngle[frame.id]=qFromLittleEndian<qint64>(d)/100.0;motorAngle[frame.id]=QString::number(axisSign(axis)*(rawAngle[frame.id]-(zeroSet?zeroRaw[axis]:0)),'f',2);angleTime[frame.id]=now;
            text+=QString(" 多圈角度=%1°").arg(motorAngle[frame.id]);
            if(jogStop==JogStop::WaitingForAngle&&axis==jogAxis)finishJogStop(rawAngle[frame.id]);
        }else if((frame.command==0x9a||frame.command==0x9b)&&frame.data.size()==7){
            ++axisRxFrames[axis];
            const quint8 stateCode=d[5];
            if(stateCode==0x00||stateCode==0x30)motorState[frame.id]=servoEnabled;
            else if(stateCode==0x10||stateCode==0x20)motorState[frame.id]=servoDisabled;
            else motorState[frame.id]=QString("状态0x%1").arg(stateCode,2,16,QChar('0'));
            motorFault[frame.id]=d[6]?QString("故障0x%1").arg(d[6],2,16,QChar('0')):"无故障";
            stateTime[frame.id]=enableTime[frame.id]=now;
            servoStateChanged=true;
            text+=QString(" %1 %2 电压=%3V 温度=%4℃").arg(motorState[frame.id],motorFault[frame.id]).arg(qFromLittleEndian<qint16>(d+1)/100.0).arg(qint8(d[0]));
        }else if(frame.data.isEmpty()&&(frame.command==0x88||frame.command==0x80)){
            motorState[frame.id]=frame.command==0x88?servoEnabled:servoDisabled;
            enableTime[frame.id]=now;
            servoStateChanged=true;
            text+=" 确认"+motorState[frame.id];
        }
        latestFeedbackText=text;record(text,periodicReplies.at(index),true);
    }
    if(servoStateChanged)refreshServoButtons();
}
