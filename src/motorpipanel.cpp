#include "motorpipanel.h"
#include "link.h"

#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QtEndian>
#include <algorithm>
#include <utility>

MotorPiPanel::MotorPiPanel(Link &link, std::function<QString(int)> writeRestriction,
                           std::function<void(const QString &)> logMessage, QWidget *parent)
    : QGroupBox("电机内环 PI 调试", parent), link_(link),
      writeRestriction_(std::move(writeRestriction)), logMessage_(std::move(logMessage)) {
    auto form = new QFormLayout(this);
    auto note = new QLabel("选轴和环路后先读取电机原值。停稳并取消允许运动后，可写入 RAM 试调。"
                           "RAM 值断电丢失。支持 ROM 的驱动可在试调稳定后保存。", this);
    note->setWordWrap(true);
    form->addRow(note);
    axis_ = new QComboBox(this);
    axis_->setObjectName("MotorPiAxis");
    axis_->addItems({"水平 X", "俯仰 Y"});
    loop_ = new QComboBox(this);
    loop_->setObjectName("MotorPiLoop");
    loop_->addItem("速度环", int(Motor::PiLoop::Speed));
    loop_->addItem("位置环", int(Motor::PiLoop::Angle));
    loop_->addItem("电流环", int(Motor::PiLoop::Current));
    target_ = new QLabel(this);
    readback_ = new QLabel(this);
    readback_->setObjectName("MotorPiReadback");
    kp_ = new QSpinBox(this);
    ki_ = new QSpinBox(this);
    kp_->setObjectName("MotorPiKp");
    ki_->setObjectName("MotorPiKi");
    for (auto input : {kp_, ki_}) {
        input->setRange(0, 65535);
        input->setKeyboardTracking(false);
        connect(input, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] { refreshControls(); });
    }
    form->addRow("轴", axis_);
    form->addRow("环路", loop_);
    form->addRow("实际目标", target_);
    form->addRow("电机读回", readback_);
    form->addRow("Kp（原始整数）", kp_);
    form->addRow("Ki（原始整数）", ki_);
    auto buttons = new QHBoxLayout;
    read_ = new QPushButton("读取参数", this);
    write_ = new QPushButton("写入 RAM 试调", this);
    save_ = new QPushButton("保存到电机 ROM", this);
    read_->setObjectName("MotorPiRead");
    write_->setObjectName("MotorPiWriteRam");
    save_->setObjectName("MotorPiWriteRom");
    for (auto button : {read_, write_, save_}) buttons->addWidget(button);
    form->addRow(buttons);
    auto presetButtons = new QHBoxLayout;
    savePreset_ = new QPushButton("保存当前轴/环到上位机配置", this);
    savePreset_->setObjectName("MotorPiSavePreset");
    applyPreset_ = new QPushButton("一键应用已保存参数到 RAM", this);
    applyPreset_->setObjectName("MotorPiApplyPreset");
    presetButtons->addWidget(savePreset_);
    presetButtons->addWidget(applyPreset_);
    form->addRow(presetButtons);
    presetStatus_ = new QLabel(this);
    presetStatus_->setWordWrap(true);
    form->addRow(presetStatus_);
    feedback_ = new QLabel(this);
    feedback_->setObjectName("MotorPiStatus");
    feedback_->setWordWrap(true);
    form->addRow(feedback_);

    deadline_.setSingleShot(true);
    deadline_.setInterval(1400);
    connect(&deadline_, &QTimer::timeout, this, &MotorPiPanel::handleTimeout);
    for (auto selector : {axis_, loop_}) {
        connect(selector, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
            invalidate("请先读取所选轴及环路的参数。");
        });
    }
    connect(read_, &QPushButton::clicked, this, [this] { startRead(); });
    connect(write_, &QPushButton::clicked, this, [this] { startWrite(false); });
    connect(save_, &QPushButton::clicked, this, [this] { startWrite(true); });
    connect(savePreset_, &QPushButton::clicked, this, [this] { savePresetEntry(); });
    connect(applyPreset_, &QPushButton::clicked, this, [this] { applyPreset(); });
    resetConnection();
}

bool MotorPiPanel::busy() const { return operation_ != Operation::Idle || !preset_.isEmpty(); }

Motor::PiLoop MotorPiPanel::selectedLoop() const {
    return Motor::PiLoop(loop_->currentData().toInt());
}

QString MotorPiPanel::targetDescription() const {
    const int axis = axis_->currentIndex();
    return QString("%1  通道 %2  ID %3").arg(axis_->currentText())
        .arg(ports_[axis], 2, 10, QChar('0')).arg(ids_[axis]);
}

void MotorPiPanel::setAxisChannels(int horizontal, int vertical, int horizontalId, int verticalId) {
    if (ports_[0] == horizontal && ports_[1] == vertical && ids_[0] == horizontalId && ids_[1] == verticalId) return;
    ports_[0] = horizontal;
    ports_[1] = vertical;
    ids_[0] = horizontalId;
    ids_[1] = verticalId;
    resetConnection();
}

void MotorPiPanel::resetConnection() {
    if(!preset_.isEmpty())fail("连接或电机映射发生变化。");
    else invalidate(link_.online() ? "请先读取所选轴及环路的参数。" : "连接转台后可读取参数。");
}

void MotorPiPanel::report(const QString &message) {
    feedback_->setText(message);
    logMessage_(QString("电机 PI [%1 / %2] %3").arg(targetDescription(), loop_->currentText(), message));
}

void MotorPiPanel::invalidate(const QString &message) {
    ++targetRevision_;
    deadline_.stop();
    operation_ = Operation::Idle;
    preset_.clear();presetIndex_=0;presetStopAxis_=-1;
    hasRead_ = verifiedRam_ = false;
    feedback_->setText(message);
    refreshControls();
}

void MotorPiPanel::fail(const QString &message) {
    const auto detail=preset_.isEmpty()?message:QString("批量应用中止，已确认 %1/%2 项。%3 此前的写入可能仍在 RAM 中。")
        .arg(presetIndex_).arg(preset_.size()).arg(message);
    invalidate(detail);
    report(detail);
}

void MotorPiPanel::refreshControls() {
    const bool idle = !busy();
    const bool editable = idle && link_.online() && hasRead_;
    const bool edited = kp_->value() != lastRead_.kp || ki_->value() != lastRead_.ki;
    target_->setText(targetDescription());
    readback_->setText(hasRead_ ? QString("Kp %1   Ki %2   Kd %3（保留）").arg(lastRead_.kp).arg(lastRead_.ki).arg(lastRead_.kd)
                                : QString("待读取"));
    axis_->setEnabled(idle);
    loop_->setEnabled(idle);
    read_->setEnabled(idle && link_.online());
    kp_->setEnabled(editable);
    ki_->setEnabled(editable);
    write_->setEnabled(editable && edited);
    save_->setEnabled(editable && verifiedRam_ && !edited && Motor::piWriteCommand(protocol_, true));
    savePreset_->setEnabled(editable && !edited);
    const auto saved=loadPreset();
    int required=0;
    for(const auto &entry:saved)if(entry.loop!=Motor::PiLoop::Current)++required;
    applyPreset_->setEnabled(idle&&link_.online()&&required==4);
    presetStatus_->setText(QString("已保存速度/位置环 %1/4 项，电流环 %2/2 项。逐轴逐环读回后可保存，预设仅在手动应用时写入 RAM。")
        .arg(required).arg(saved.size()-required));
}

void MotorPiPanel::send(Operation next, const QByteArray &frame, int axis) {
    operation_ = next;
    refreshControls();
    if (!link_.send(Motor::channel(ports_[axis<0?axis_->currentIndex():axis], frame))) {
        fail("命令未加入发送队列。请检查连接后重新读取。");
        return;
    }
    deadline_.start();
}

void MotorPiPanel::startRead() {
    if (busy() || !link_.online()) return;
    hasRead_ = verifiedRam_ = false;
    readParameters(Motor::PiProtocol::V235);
}

void MotorPiPanel::readParameters(Motor::PiProtocol protocol) {
    protocol_ = protocol;
    report(protocol == Motor::PiProtocol::V235 ? "正在读取 V2.35 参数（0x40）…"
                                              : "0x40 未收到有效参数，改用 V2.36（0xC0）读取…");
    send(Operation::Read, Motor::readPi(quint8(ids_[axis_->currentIndex()]), selectedLoop(), protocol));
}

void MotorPiPanel::handleTimeout() {
    if (operation_ == Operation::Read) {
        if (protocol_ == Motor::PiProtocol::V235) {
            readParameters(Motor::PiProtocol::V236);
        } else {
            report("两种参数读取均未收到有效回复，正在查询同轴状态（0x9C）…");
            send(Operation::ProbeStatus, Motor::unicast(quint8(ids_[axis_->currentIndex()]), 0x9c));
        }
    } else if (operation_ == Operation::ProbeStatus) {
        fail("参数和同轴状态均超时。请核对该轴通道、电机 ID 及 RS485 回传。");
    } else if (operation_ == Operation::CheckPresetStop) {
        fail("没有收到两轴停稳反馈，请读取状态后重试。");
    } else if (operation_ == Operation::WriteRam || operation_ == Operation::WriteRom) {
        const int axis=axis_->currentIndex();
        const bool queued=link_.send(Motor::channel(ports_[axis],Motor::unicast(quint8(ids_[axis]),0x9c)));
        fail(queued?"写入超时，已排队同轴 0x9C 尝试覆盖主控缓冲。请重新读取确认。"
                   :"写入超时，同轴 0x9C 无法排队。请检查连接并重新读取确认。");
    } else {
        fail("写入或读回超时，当前值未知。请重新读取确认。");
    }
}

void MotorPiPanel::startWrite(bool saveToRom) {
    if (busy() || !link_.online() || !hasRead_) return;
    const int axis = axis_->currentIndex();
    const bool edited = kp_->value() != lastRead_.kp || ki_->value() != lastRead_.ki;
    if (saveToRom ? (!Motor::piWriteCommand(protocol_, true) || !verifiedRam_ || edited) : !edited) return;
    const QString restriction = writeRestriction_(axis);
    if (!restriction.isEmpty()) { report(restriction); return; }
    const Motor::PiGains values{quint16(kp_->value()), quint16(ki_->value()), lastRead_.kd};
    const unsigned revision = targetRevision_;
    const QString operation = saveToRom ? "永久保存到电机 ROM" : "临时写入电机 RAM";
    const QString prompt = QString("%1 · %2\n%3\nKp %4，Ki %5。\n确认该轴已停稳，并已支撑可能下落的负载。")
        .arg(targetDescription(), loop_->currentText(), operation).arg(values.kp).arg(values.ki);
    if (QMessageBox::question(this, operation, prompt, QMessageBox::Yes | QMessageBox::Cancel,
                              QMessageBox::Cancel) != QMessageBox::Yes) return;
    if (revision != targetRevision_ || busy() || !link_.online()) return;
    const QString currentRestriction = writeRestriction_(axis);
    if (!currentRestriction.isEmpty()) { report(currentRestriction); return; }
    desired_ = values;
    verifiedRam_ = false;
    report("正在" + operation + "，等待电机回执…");
    send(saveToRom ? Operation::WriteRom : Operation::WriteRam,
         Motor::writePi(quint8(ids_[axis]), selectedLoop(), values, protocol_, saveToRom));
}

QString MotorPiPanel::presetKey(int axis, Motor::PiLoop loop) const {
    return QString("motorPi/presets/x%1-id%2-y%3-id%4/%5/%6")
        .arg(ports_[0]).arg(ids_[0]).arg(ports_[1]).arg(ids_[1]).arg(axis).arg(int(loop));
}

QVector<MotorPiPanel::PresetEntry> MotorPiPanel::loadPreset() const {
    QSettings settings;
    QVector<PresetEntry> entries;
    for(const auto loop:{Motor::PiLoop::Current,Motor::PiLoop::Speed,Motor::PiLoop::Angle}){
        for(int axis=0;axis<2;++axis){
            const auto values=settings.value(presetKey(axis,loop)).toList();
            if(values.size()!=2)continue;
            bool kpOk=false,kiOk=false;
            const int kp=values[0].toInt(&kpOk),ki=values[1].toInt(&kiOk);
            if(kpOk&&kiOk&&kp>=0&&kp<=65535&&ki>=0&&ki<=65535)entries.append(PresetEntry{axis,loop,quint16(kp),quint16(ki)});
        }
    }
    return entries;
}

void MotorPiPanel::savePresetEntry() {
    if(!savePreset_->isEnabled())return;
    QSettings settings;
    settings.setValue(presetKey(axis_->currentIndex(),selectedLoop()),QVariantList{int(lastRead_.kp),int(lastRead_.ki)});
    settings.sync();
    if(settings.status()!=QSettings::NoError){report("上位机配置保存失败。");return;}
    refreshControls();
    report(QString("已保存电机读回的 Kp %1 / Ki %2 到上位机配置。").arg(lastRead_.kp).arg(lastRead_.ki));
}

QString MotorPiPanel::presetRestriction() const {
    for(int axis=0;axis<2;++axis){
        const QString restriction=writeRestriction_(axis);
        if(!restriction.isEmpty())return axis_->itemText(axis)+"："+restriction;
    }
    return {};
}

void MotorPiPanel::applyPreset() {
    if(!applyPreset_->isEnabled())return;
    const auto entries=loadPreset();
    if(std::count_if(entries.cbegin(),entries.cend(),[](const PresetEntry &entry){return entry.loop!=Motor::PiLoop::Current;})!=4){
        refreshControls();report("请先保存两轴的速度环和位置环。");return;
    }
    const QString restriction=presetRestriction();
    if(!restriction.isEmpty()){report(restriction);return;}
    QStringList summary;
    for(const auto &entry:entries){
        summary.append(QString("%1 通道 %2 ID %3 · %4 · Kp %5 / Ki %6").arg(axis_->itemText(entry.axis))
            .arg(ports_[entry.axis],2,10,QChar('0')).arg(ids_[entry.axis])
            .arg(loop_->itemText(loop_->findData(int(entry.loop)))).arg(entry.kp).arg(entry.ki));
    }
    const unsigned revision=targetRevision_;
    if(QMessageBox::question(this,"一键应用已保存参数到 RAM",
        "确认两轴已停稳，并已支撑可能下落的负载。以下参数将逐项写入 RAM 并读回校验。\n\n"+summary.join('\n'),
        QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes)return;
    if(revision!=targetRevision_||busy()||!link_.online())return;
    const QString currentRestriction=presetRestriction();
    if(!currentRestriction.isEmpty()){report(currentRestriction);return;}
    preset_=entries;
    presetIndex_=0;
    readNextPresetEntry();
}

void MotorPiPanel::readNextPresetEntry() {
    if(presetIndex_==preset_.size()){
        const int count=preset_.size();
        preset_.clear();presetIndex_=0;
        refreshControls();
        report(QString("已应用 %1 项，两轴 RAM 写入及读回全部一致。").arg(count));
        return;
    }
    const auto &entry=preset_.at(presetIndex_);
    const QSignalBlocker blockAxis(axis_),blockLoop(loop_);
    axis_->setCurrentIndex(entry.axis);
    loop_->setCurrentIndex(loop_->findData(int(entry.loop)));
    hasRead_=verifiedRam_=false;
    readParameters(Motor::PiProtocol::V235);
}

void MotorPiPanel::queryPresetStop(int axis) {
    presetStopAxis_=axis;
    send(Operation::CheckPresetStop,Motor::unicast(quint8(ids_[axis]),0x9c),axis);
}

void MotorPiPanel::writePresetEntry() {
    const QString restriction=presetRestriction();
    if(!restriction.isEmpty()){fail(restriction);return;}
    const auto &entry=preset_.at(presetIndex_);
    desired_={entry.kp,entry.ki,lastRead_.kd};
    report(QString("正在应用预设 %1/%2，等待写入回执及读回。").arg(presetIndex_+1).arg(preset_.size()));
    send(Operation::WriteRam,Motor::writePi(quint8(ids_[entry.axis]),entry.loop,desired_,protocol_,false));
}

bool MotorPiPanel::receive(const Motor::ChannelFrame &packet) {
    const auto &frame = packet.motor;
    const int axis = axis_->currentIndex();
    const bool targetMatches = packet.port == ports_[axis] && frame.id == ids_[axis];
    if(frame.command==0x9c&&operation_==Operation::CheckPresetStop&&presetStopAxis_>=0&&
       packet.port==ports_[presetStopAxis_]&&frame.id==ids_[presetStopAxis_]&&frame.data.size()==7){
        const auto speed=qFromLittleEndian<qint16>(reinterpret_cast<const uchar *>(frame.data.constData())+3);
        if(speed!=0){fail(axis_->itemText(presetStopAxis_)+"仍有转速，请停稳后重新读取。");return false;}
        if(presetStopAxis_==0)queryPresetStop(1);
        else{
            presetStopAxis_=-1;
            deadline_.stop();
            const auto revision=targetRevision_;
            // MainWindow records this sample before the next write safety check.
            QTimer::singleShot(0,this,[this,revision]{
                if(targetRevision_==revision&&operation_==Operation::CheckPresetStop)writePresetEntry();
            });
        }
        return false;
    }
    if (frame.command == 0x9c && operation_ == Operation::ProbeStatus && targetMatches && frame.data.size() == 7) {
        fail("同轴状态有回传，参数读取 0x40 和 0xC0 均未收到有效回复。请核对驱动固件版本及参数帧转发。");
        return false;
    }
    if (frame.command != 0x40 && frame.command != 0x42 && frame.command != 0x44 &&
        frame.command != 0xc0 && frame.command != 0xc1) return false;
    const auto loop = selectedLoop();
    if (!busy() || !targetMatches || frame.data.isEmpty() ||
        frame.data.at(0) != char(Motor::piParameter(loop, protocol_))) return true;

    Motor::PiGains actual;
    if (operation_ == Operation::WriteRam || operation_ == Operation::WriteRom) {
        const bool rom = operation_ == Operation::WriteRom;
        if (frame.command != Motor::piWriteCommand(protocol_, rom)) return true;
        if (protocol_ == Motor::PiProtocol::V235) {
            if (frame.data.size() != 2) return true;
            if (frame.data.at(1) != 0) {
                fail(QString("电机拒绝写入，状态 %1。请重新读取参数。").arg(int(quint8(frame.data.at(1)))));
                return true;
            }
        } else if (!Motor::decodePi(frame.data, loop, protocol_, actual)) {
            return true;
        }
        send(rom ? Operation::VerifyRom : Operation::VerifyRam, Motor::readPi(frame.id, loop, protocol_));
        return true;
    }

    if (operation_ == Operation::ProbeStatus || operation_ == Operation::CheckPresetStop || frame.command != Motor::piReadCommand(protocol_) ||
        !Motor::decodePi(frame.data, loop, protocol_, actual)) return true;
    deadline_.stop();
    const Operation completed = operation_;
    operation_ = Operation::Idle;
    lastRead_ = actual;
    hasRead_ = true;
    const bool matches = actual.kp == desired_.kp && actual.ki == desired_.ki && actual.kd == desired_.kd;
    verifiedRam_ = completed == Operation::VerifyRam && matches;
    kp_->setValue(actual.kp);
    ki_->setValue(actual.ki);
    refreshControls();
    if(!preset_.isEmpty()){
        if(completed==Operation::Read)queryPresetStop(0);
        else if(!verifiedRam_)fail("电机读回与请求不一致，请读取实际参数。");
        else{++presetIndex_;readNextPresetEntry();}
        return true;
    }
    if (completed == Operation::Read) {
        const bool isV235 = protocol_ == Motor::PiProtocol::V235;
        report(QString("读取成功（%1）。Kp %2，Ki %3，Kd %4。%5").arg(isV235 ? "V2.35 / 0x40" : "V2.36 / 0xC0")
            .arg(actual.kp).arg(actual.ki).arg(actual.kd).arg(isV235 ? "" : "此协议支持 RAM 试调。"));
    } else if (!matches) {
        report("电机回执成功，但读回参数与请求不同。界面已显示实际读回值。");
    } else if (verifiedRam_) {
        report(protocol_ == Motor::PiProtocol::V235 ? "RAM 写入及读回一致。可返回控制画面做低速试调。"
                                                     : "RAM 写入及读回一致。V2.36 的 RAM 值断电丢失。");
    } else {
        report("电机已确认 ROM 写入，当前读回一致。重新上电后请再读取确认。");
    }
    return true;
}
