#include "videocanvas.h"
#include <QPainter>
#include <QMouseEvent>
#include <algorithm>
#include <cmath>

VideoCanvas::VideoCanvas(QWidget *parent):QWidget(parent){
    setObjectName("CameraCanvas");setMinimumSize(1,1);setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);setMouseTracking(true);
}
void VideoCanvas::setFrame(const QImage &image){image_=image;update();}
void VideoCanvas::selectTarget(bool enabled){selecting_=enabled;if(enabled)calibrating_=false;dragging_=false;setCursor(enabled||calibrating_?Qt::CrossCursor:Qt::ArrowCursor);update();}
void VideoCanvas::pickCalibration(bool enabled){calibrating_=enabled;if(enabled)selecting_=false;dragging_=false;setCursor(enabled||selecting_?Qt::CrossCursor:Qt::ArrowCursor);update();}
void VideoCanvas::setCalibrationPoint(const QPointF &p){
    if(!std::isfinite(p.x())||!std::isfinite(p.y()))return;
    calibration_=QPointF(qBound(0.,p.x(),1.),qBound(0.,p.y(),1.));update();
}
void VideoCanvas::setTarget(const QRectF &box,float confidence,bool valid){target_=box;confidence_=confidence;valid_=valid;update();}
void VideoCanvas::clearTarget(){target_=QRectF();selectTarget(false);}
QRectF VideoCanvas::imageRect() const {
    if(image_.isNull())return {};
    const double scale=std::max(double(width())/image_.width(),double(height())/image_.height());
    QSizeF size(image_.width()*scale,image_.height()*scale);
    return QRectF(QPointF((width()-size.width())/2,(height()-size.height())/2),size);
}
QPointF VideoCanvas::toImage(const QPointF &p) const {
    const auto r=imageRect();if(r.isEmpty())return {};
    return QPointF(qBound(0.,(p.x()-r.x())*image_.width()/r.width(),double(image_.width())),qBound(0.,(p.y()-r.y())*image_.height()/r.height(),double(image_.height())));
}
QRectF VideoCanvas::toCanvas(const QRectF &b) const {
    const auto r=imageRect();if(r.isEmpty())return {};
    const auto s=r.width()/image_.width();return QRectF(r.topLeft()+b.topLeft()*s,b.size()*s);
}
void VideoCanvas::paintEvent(QPaintEvent *){
    QPainter p(this);p.fillRect(rect(),QColor("#171d20"));if(image_.isNull())return;
    p.drawImage(imageRect(),image_);
    p.setRenderHint(QPainter::Antialiasing);
    if(showCalibration_){
        const auto r=imageRect();const QPointF dot(r.x()+calibration_.x()*r.width(),r.y()+calibration_.y()*r.height());
        p.setPen(QPen(QColor("#ff2222"),2));p.setBrush(Qt::NoBrush);p.drawEllipse(dot,7,7);
    }
    if(!target_.isEmpty()){
        auto box=toCanvas(target_);const QColor color=valid_?QColor("#4be39c"):QColor("#e9b95c");
        p.setPen(QPen(color,2,valid_?Qt::SolidLine:Qt::DashLine));p.drawRect(box);
        p.setPen(color);p.drawText(QPointF(box.left(),qMax(18.,box.top()-6)),QString("%1  %2%").arg(trackerLabel_).arg(confidence_*100,0,'f',1));
    }
    if(selecting_){p.setPen(Qt::white);p.drawText(QRect(0,50,width(),32),Qt::AlignCenter,"拖动鼠标框选目标 · Esc 停止跟踪");}
    if(calibrating_){p.setPen(QColor("#ffcc00"));p.drawText(QRect(0,50,width(),32),Qt::AlignCenter,"点击激光对准位置设置标定点 · 方向键微调 · Esc 退出");}
    if(dragging_){p.setPen(QPen(QColor("#71bcff"),2));p.fillRect(QRectF(anchor_,cursor_).normalized(),QColor(90,175,240,40));p.drawRect(QRectF(anchor_,cursor_).normalized());}
}
void VideoCanvas::mousePressEvent(QMouseEvent *e){
    if(calibrating_&&!image_.isNull()&&e->button()==Qt::LeftButton){
        const auto point=toImage(e->localPos());emit calibrationPicked(QPointF(point.x()/image_.width(),point.y()/image_.height()));e->accept();return;
    }
    if(!selecting_||image_.isNull()||e->button()!=Qt::LeftButton){e->ignore();return;}
    anchor_=cursor_=e->localPos();dragging_=true;update();e->accept();
}
void VideoCanvas::mouseMoveEvent(QMouseEvent *e){if(dragging_){cursor_=e->localPos();update();e->accept();}else e->ignore();}
void VideoCanvas::mouseReleaseEvent(QMouseEvent *e){
    if(!dragging_||e->button()!=Qt::LeftButton){e->ignore();return;}
    cursor_=e->localPos();dragging_=false;
    auto box=QRectF(toImage(anchor_),toImage(cursor_)).normalized();
    if(box.width()>=8&&box.height()>=8){selectTarget(false);emit targetSelected(image_,box);}else update();
    e->accept();
}
