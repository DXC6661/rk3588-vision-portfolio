#include "followcontroller.h"
#include <cmath>

namespace {
constexpr double pi=3.14159265358979323846;
constexpr double approachKpScale=.85;
constexpr double approachStartPixels=48.; // Distance outside the deadband, in reference pixels.
constexpr double approachEndPixels=16.;
constexpr double deadbandTransitionPixels=2.;
constexpr double motionLookaheadSeconds=.12;
constexpr double motionLeadRiseSeconds=.018;
constexpr double motionLeadDecaySeconds=.18;
constexpr double motionLeadReturnSeconds=.055;
constexpr double maxMotionLeadPixels=12.;
constexpr double motionLeadFadePixels=24.;
constexpr double cruiseLeadFadeSpeed=.4;
constexpr double cruiseStopSpeed=.12;
constexpr double cruiseBrakingThreshold=-1.5;
constexpr double rapidReversalPixels=5.;
constexpr double closingTaperStart=.8;
constexpr double closingTaperEnd=3.2;
double bound(double x,double m){return qBound(-m,x,m);}
double valid(double x,double maximum){return std::isfinite(x)?qBound(0.,x,maximum):0.;}
bool windsUp(double proposed,double error,double speedLimit){
    return (proposed>speedLimit&&error>0)||(proposed<-speedLimit&&error<0);
}
double trimWithoutReversing(double previous,double candidate){return previous>0?qMax(0.,candidate):qMin(0.,candidate);}
void setComponent(QPointF &p,int axis,double value){if(axis)p.setY(value);else p.setX(value);}
}
void FollowController::reset(){measured_=false;error_=angle_=pixels_={};axis_[0]=AxisState();axis_[1]=AxisState();terms_={};}
void FollowController::resetDynamics(){
    for(auto &axis:axis_){
        axis.integral=axis.derivative=0;
        axis.positionIntegral=axis.positionDerivative=0;
        axis.previousDelta=axis.previousDt=axis.motionLead=0;
        axis.initialized=axis.positionInitialized=false;
    }
    terms_={};
}
void FollowController::clearIntegral(){for(auto &axis:axis_)axis.integral=axis.positionIntegral=0;terms_.i={};}
void FollowController::setPidParameters(const VisualPidParameters &p){
    parameters_=p;
    for(auto gains:{&parameters_.yaw,&parameters_.pitch}){
        gains->kp=valid(gains->kp,2);gains->ki=valid(gains->ki,1);gains->kd=valid(gains->kd,1);
    }
    parameters_.deadband=valid(p.deadband,100);parameters_.derivativeTau=valid(p.derivativeTau,.5);parameters_.integralLimit=valid(p.integralLimit,visualPidSpeedCeiling);
    resetDynamics(); // Retain current error; live gain changes cannot inject a D kick.
}
void FollowController::setReferencePoint(const QPointF &p){
    if(!std::isfinite(p.x())||!std::isfinite(p.y()))return;
    const QPointF point(qBound(0.,p.x(),1.),qBound(0.,p.y(),1.));
    if(reference_==point)return;reference_=point;reset();
}
void FollowController::observe(const QRectF &box,const QSize &frame,double dt){
    if(frame.isEmpty()||!std::isfinite(box.x())||!std::isfinite(box.y())||!std::isfinite(box.width())||!std::isfinite(box.height())||box.width()<=0||box.height()<=0){reset();return;}
    error_=QPointF(box.center().x()/frame.width()-reference_.x(),box.center().y()/frame.height()-reference_.y());
    pixels_=QPointF((box.center().x()-frame.width()*reference_.x())*1920/frame.width(),(box.center().y()-frame.height()*reference_.y())*1080/frame.height());
    const double fx=.5/std::tan(fovH*pi/360),fy=.5/std::tan(fovV*pi/360);
    angle_=QPointF(std::atan(error_.x()/fx)*180/pi,std::atan(error_.y()/fy)*180/pi);
    const double errors[]={pixels_.x(),-pixels_.y()};
    const bool validMeasurementDt=std::isfinite(dt)&&dt>=.005&&dt<=.85;
    const double alpha=validMeasurementDt?dt/(parameters_.derivativeTau+dt):0.;
    for(int i=0;i<2;++i){
        auto &axis=axis_[i];const double value=errors[i];
        const double delta=value-axis.imageError;
        if(measured_&&validMeasurementDt&&value!=0&&axis.imageError*value>=0){
            const bool outward=delta*value>0;
            double leadTarget=0;
            // Two outward observations suppress jitter. Small movements contribute smoothly.
            if(outward&&delta*axis.previousDelta>0){
                const double displacement=delta+axis.previousDelta;
                const double weight=qMin(1.,std::abs(displacement)/2.);
                leadTarget=bound(displacement*motionLookaheadSeconds/(dt+axis.previousDt),maxMotionLeadPixels)*weight;
            }
            const double release=delta*value<0?motionLeadReturnSeconds:motionLeadDecaySeconds;
            const double tau=std::abs(leadTarget)>std::abs(axis.motionLead)?motionLeadRiseSeconds:release;
            axis.motionLead+=-std::expm1(-dt/tau)*(leadTarget-axis.motionLead);
            axis.previousDelta=outward?delta:0;
            axis.previousDt=outward?dt:0;
        }else{
            axis.previousDelta=axis.previousDt=axis.motionLead=0;
        }
        const double measuredRate=validMeasurementDt?delta/dt:0.;
        axis.derivative=axis.initialized&&validMeasurementDt?axis.derivative+alpha*(measuredRate-axis.derivative):0.;
        axis.initialized=true;

        // Keep position-mode deadband resets separate from the continuous velocity estimate.
        const bool insideDeadband=std::abs(value)<=parameters_.deadband;
        if(insideDeadband||value*axis.imageError<0)axis.positionIntegral=0;
        axis.positionDerivative=!insideDeadband&&axis.positionInitialized&&validMeasurementDt?
            axis.positionDerivative+alpha*(measuredRate-axis.positionDerivative):0.;
        axis.positionInitialized=!insideDeadband;
        axis.imageError=value;
    }
    measured_=true;
}
double FollowController::updateCruiseIntegral(AxisState &state,const VisualPidGains &gains,double dt,double edgeScale,double pd,double limit){
    if(gains.ki==0||limit<=0){state.integral=0.;return 0.;}
    state.integral=bound(state.integral,limit);

    const double error=state.imageError;
    const double excess=std::abs(error)-parameters_.deadband;
    const double pRate=gains.kp*state.derivative;
    const bool opposing=error*state.integral<0;
    const bool braking=gains.kp>0&&pRate*state.integral<cruiseBrakingThreshold;
    const double step=gains.ki*error*dt;
    if(excess<=0){
        double candidate=braking?state.integral*std::exp(-5.*dt):state.integral;
        if(opposing)candidate=trimWithoutReversing(state.integral,candidate+step);
        state.integral=std::abs(candidate)<cruiseStopSpeed?0.:candidate;
        return state.integral;
    }

    // Gate charging in PID output units so equivalent pixel gain changes preserve the response.
    const double pMagnitude=std::abs(gains.kp*error);
    const double closingP=error>0?-pRate:pRate;
    const double sprintTaper=1.-qBound(0.,(pMagnitude-limit)/limit,1.);
    const double closingTaper=1.-qBound(0.,(closingP-closingTaperStart)/(closingTaperEnd-closingTaperStart),1.);
    const double gatedStep=step*edgeScale*sprintTaper*closingTaper;
    if(opposing){
        const bool outsideReversalBand=excess>=rapidReversalPixels;
        const double decay=outsideReversalBand||braking?15.:3.*excess/rapidReversalPixels;
        double candidate=trimWithoutReversing(state.integral,state.integral*std::exp(-decay*dt)+gatedStep);
        if(outsideReversalBand&&std::abs(candidate)<cruiseStopSpeed)candidate=0.;
        state.integral=candidate;
    }else{
        const double candidate=bound(state.integral+gatedStep,limit);
        if(!windsUp(pd+candidate,error,maxSpeed))state.integral=candidate;
    }
    return state.integral;
}
double FollowController::updateAxis(AxisState &state,const VisualPidGains &gains,double dt,int axis,bool positionMode){
    const double imageError=state.imageError;
    if(positionMode&&std::abs(imageError)<=parameters_.deadband){state.positionIntegral=0.;return 0.;}
    double correctionError=imageError;
    if(!positionMode&&parameters_.deadband>0&&state.motionLead!=0){
        const double distance=std::abs(imageError)-parameters_.deadband;
        const double weight=1.-qBound(0.,distance/motionLeadFadePixels,1.);
        const double centerWeight=qMin(1.,std::abs(imageError)/2.);
        const double cruiseLeadFade=1.-qMin(1.,std::abs(state.integral)/cruiseLeadFadeSpeed);
        correctionError+=state.motionLead*weight*centerWeight*cruiseLeadFade;
    }
    double kpScale=1.,edgeScale=1.;
    if(!positionMode){
        const double distance=std::abs(correctionError)-parameters_.deadband;
        const double blend=qBound(0.,(distance-approachEndPixels)/(approachStartPixels-approachEndPixels),1.);
        kpScale=approachKpScale+(1.-approachKpScale)*blend;
        if(parameters_.deadband>0){
            const double edge=qBound(0.,distance/deadbandTransitionPixels,1.);
            edgeScale=edge*edge*(3.-2.*edge);
        }
    }
    // Preserve an exact zero for P and D when the corrected error is inside the deadband.
    if(std::abs(correctionError)<=parameters_.deadband)edgeScale=0.;
    const double p=gains.kp*correctionError*kpScale*edgeScale;
    const double d=gains.kd*(positionMode?state.positionDerivative:state.derivative)*edgeScale;
    const double limit=qMin(maxSpeed,parameters_.integralLimit);
    double i;
    if(positionMode){
        const double candidate=bound(state.positionIntegral+gains.ki*imageError*dt,limit);
        if(!windsUp(p+d+candidate,imageError,maxSpeed))state.positionIntegral=candidate;
        i=state.positionIntegral=bound(state.positionIntegral,limit);
    }else{
        i=updateCruiseIntegral(state,gains,dt,edgeScale,p+d,limit);
    }
    const double raw=p+i+d;
    setComponent(terms_.p,axis,p);setComponent(terms_.i,axis,i);setComponent(terms_.d,axis,d);
    if(std::abs(raw)>maxSpeed)terms_.saturated=true;
    return bound(raw,maxSpeed);
}
QPointF FollowController::output(double dt,bool positionMode){
    terms_={};
    if(!measured_||!std::isfinite(dt)||dt<=0||dt>.2||!std::isfinite(maxSpeed)||maxSpeed<=0)return {};
    const double yaw=updateAxis(axis_[0],parameters_.yaw,dt,0,positionMode);
    const double pitch=updateAxis(axis_[1],parameters_.pitch,dt,1,positionMode);
    terms_.velocity=QPointF(yaw,pitch);
    return positionMode?terms_.velocity*dt:terms_.velocity;
}
