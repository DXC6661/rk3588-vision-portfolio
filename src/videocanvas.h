#pragma once
#include <QWidget>
#include <QImage>
#include <QRectF>

// Coordinates exposed to the tracker are always in source-image pixels.
class VideoCanvas : public QWidget {
    Q_OBJECT
public:
    explicit VideoCanvas(QWidget *parent=nullptr);
    void setFrame(const QImage &image);
    const QImage &frame() const {return image_;}
    void selectTarget(bool enabled);
    void setTarget(const QRectF &box,float confidence,bool valid);
    void setTrackerLabel(const QString &label){trackerLabel_=label;update();}
    void clearTarget();
    QRectF imageRect() const;
    QPointF toImage(const QPointF &point) const;
    QRectF toCanvas(const QRectF &box) const;
    bool selecting() const {return selecting_;}
    void pickCalibration(bool enabled);
    bool calibrating() const {return calibrating_;}
    void setCalibrationPoint(const QPointF &normalized);
    QPointF calibrationPoint() const {return calibration_;}
    void showCalibration(bool visible){showCalibration_=visible;update();}
signals:
    void targetSelected(const QImage &frame,const QRectF &box);
    void calibrationPicked(const QPointF &normalized);
protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
private:
    QImage image_;
    QRectF target_;
    QPointF anchor_,cursor_;
    float confidence_=0;
    bool selecting_=false,dragging_=false,valid_=false;
    QPointF calibration_{.5,.5};
    bool calibrating_=false,showCalibration_=true;
    QString trackerLabel_{"NanoTrack v2"};
};
