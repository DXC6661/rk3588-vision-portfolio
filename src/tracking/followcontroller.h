#pragma once
#include <QPointF>
#include <QSize>
#include <QRectF>

constexpr double visualPidSpeedCeiling=60.;

struct VisualPidGains {double kp=.08,ki=.005,kd=.008;};
struct VisualPidParameters {
    VisualPidGains yaw,pitch;
    double deadband=2.,derivativeTau=.06,integralLimit=3.;
};
struct VisualPidTerms {
    QPointF p,i,d,velocity;
    bool saturated=false;
};
// Visual outer loop only. Logical +yaw=right, +pitch=up.
// Error is rescaled to reference pixels (1920x1080) so gains survive resolution changes.
// Kp: (deg/s)/px; Ki: (deg/s)/(px*s); Kd: (deg/s)/(px/s).
class FollowController {
public:
    double fovH=59.,fovV=33.6,maxSpeed=15.;
    void reset();
    void resetDynamics();
    void clearIntegral();
    void setPidParameters(const VisualPidParameters &parameters);
    void setReferencePoint(const QPointF &normalized);
    QPointF referencePoint() const {return reference_;}
    void observe(const QRectF &box,const QSize &frame,double measurementDt);
    QPointF output(double dt,bool positionMode);
    QPointF normalizedError() const {return error_;}
    QPointF angleError() const {return angle_;}
    QPointF pixelError() const {return pixels_;}
    VisualPidTerms terms() const {return terms_;}
private:
    struct AxisState {
        double imageError=0, derivative=0, integral=0;
        double positionDerivative=0, positionIntegral=0;
        double previousDelta=0, previousDt=0, motionLead=0;
        bool initialized=false, positionInitialized=false;
    };
    AxisState axis_[2];
    VisualPidParameters parameters_;
    VisualPidTerms terms_;
    QPointF error_,angle_,pixels_;
    QPointF reference_{.5,.5};
    bool measured_=false;
    double updateCruiseIntegral(AxisState &,const VisualPidGains &,double dt,double edgeScale,double pd,double limit);
    double updateAxis(AxisState &,const VisualPidGains &,double dt,int axis,bool positionMode);
};
