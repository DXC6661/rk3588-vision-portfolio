#include "camerastream.h"
#include <QElapsedTimer>
#include <QUrl>
#include <QFileInfo>
#include <utility>
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/time.h>
#include <libavutil/error.h>
#include <libavutil/pixdesc.h>
#include <libavutil/hwcontext.h>
#include <libswscale/swscale.h>
}
namespace {
QString errorText(int code){char message[AV_ERROR_MAX_STRING_SIZE]={};av_strerror(code,message,sizeof(message));return QString::fromUtf8(message);}
struct Decoder {
    AVFormatContext *format=nullptr;
    AVCodecContext *codec=nullptr;
    AVPacket *packet=nullptr;
    AVFrame *frame=nullptr;
    AVFrame *swFrame=nullptr;
    SwsContext *scale=nullptr;
    ~Decoder(){sws_freeContext(scale);av_frame_free(&swFrame);av_frame_free(&frame);av_packet_free(&packet);avcodec_free_context(&codec);avformat_close_input(&format);}
};
inline uchar clampByte(int v){return uchar(v<0?0:(v>255?255:v));}
bool fallbackYuvToRgb888(const AVFrame *src,QImage &image){
    const auto fmt=static_cast<AVPixelFormat>(src->format);
    const bool isNv12=(fmt==AV_PIX_FMT_NV12);
    const bool isYuv420=(fmt==AV_PIX_FMT_YUV420P || fmt==AV_PIX_FMT_YUVJ420P);
    if(!isNv12 && !isYuv420)return false;
    if(!src->data[0] || !src->data[1] || (isYuv420 && !src->data[2]))return false;
    const int w=src->width,h=src->height;
    const uint8_t *yPlane=src->data[0];
    const uint8_t *uPlane=src->data[1];
    const uint8_t *vPlane=isYuv420?src->data[2]:nullptr;
    const int yStride=src->linesize[0],uStride=src->linesize[1],vStride=isYuv420?src->linesize[2]:0;
    for(int y=0;y<h;++y){
        const uint8_t *yRow=yPlane+y*yStride;
        const uint8_t *uRow=uPlane+(y>>1)*uStride;
        const uint8_t *vRow=isYuv420?(vPlane+(y>>1)*vStride):nullptr;
        uchar *dst=image.scanLine(y);
        for(int x=0;x<w;++x){
            const int Y=int(yRow[x]);
            const int U=int(isNv12?uRow[(x&~1)]:uRow[x>>1])-128;
            const int V=int(isNv12?uRow[(x&~1)+1]:vRow[x>>1])-128;
            const int c=Y-16;
            const int r=(298*c+409*V+128)>>8;
            const int g=(298*c-100*U-208*V+128)>>8;
            const int b=(298*c+516*U+128)>>8;
            dst[3*x]=clampByte(r);
            dst[3*x+1]=clampByte(g);
            dst[3*x+2]=clampByte(b);
        }
    }
    return true;
}
}
CameraStream::CameraStream(QObject *parent):QThread(parent){}
CameraStream::~CameraStream(){stop();wait();}
bool CameraStream::open(const QString &url){
    if(isRunning()){emit failed("相机正在播放或关闭，请关闭后再打开。");return false;}
    local=false;
    const QUrl parsed(url);
    if(!parsed.isValid() || parsed.scheme().toLower()!="rtsp" || parsed.host().isEmpty()){
        emit failed("请填写完整RTSP地址。");return false;
    }
    return beginPlayback(url,false);
}
bool CameraStream::openFile(const QString &path){
    if(isRunning()){emit failed("画面正在播放或关闭，请关闭后再打开本地视频。");return false;}
    local=true;
    const QFileInfo file(path);
    if(!file.isFile() || !file.isReadable()){
        emit failed("无法读取本地视频文件");return false;
    }
    return beginPlayback(file.absoluteFilePath(),true);
}
bool CameraStream::beginPlayback(const QString &url,bool file){
    local=file;
    pauseRequested=false;
    {QMutexLocker lock(&frameMutex);latestFrame=QImage();framePending=false;}
    source=url;stopRequested=false;deadlineUs=0;start();return true;
}
void CameraStream::stop(){stopRequested=true;}
QImage CameraStream::takeLatestFrame(qint64 &decodedAt){
    QMutexLocker lock(&frameMutex);
    decodedAt=latestFrameAt;
    framePending=false;
    return std::exchange(latestFrame,QImage());
}
void CameraStream::publishFrame(QImage image,qint64 decodedAt){
    // Tracking receives every frame without waiting for the GUI to take the latest image.
    emit frameDecoded(image,decodedAt);
    bool notify;
    {
        QMutexLocker lock(&frameMutex);
        latestFrame=std::move(image);latestFrameAt=decodedAt;
        notify=!framePending;framePending=true;
    }
    if(notify)emit frameReady();
}
int CameraStream::interrupt(void *context){
    auto self=static_cast<CameraStream*>(context);const auto deadline=self->deadlineUs.load();
    return self->stopRequested.load() || (deadline>0 && av_gettime_relative()>=deadline);
}
void CameraStream::run(){
    const bool isLocal=local.load();
    Decoder d;d.format=avformat_alloc_context();
    auto fail=[this](const QString &context,int code){if(!stopping())emit failed(context+"："+errorText(code));};
    if(!d.format){fail("无法创建视频解码器",AVERROR(ENOMEM));return;}
    d.format->interrupt_callback={&CameraStream::interrupt,this};
    AVDictionary *options=nullptr;
    if(isLocal){
        av_dict_set(&options,"protocol_whitelist","file",0);
        av_dict_set(&options,"format_whitelist","mov,mp4,m4a,3gp,3g2,mj2,matroska,webm,avi,mpegts",0);
    }else{
        av_dict_set(&options,"rtsp_transport","tcp",0);
#if LIBAVFORMAT_VERSION_MAJOR >= 59
        av_dict_set(&options,"timeout","5000000",0);
#else
        av_dict_set(&options,"stimeout","5000000",0);
#endif
        av_dict_set(&options,"rw_timeout","5000000",0);
        av_dict_set(&options,"fflags","nobuffer",0);
        av_dict_set(&options,"max_delay","0",0);
    }
    deadlineUs=av_gettime_relative()+5000000;
    int result=avformat_open_input(&d.format,source.toUtf8().constData(),nullptr,&options);
    av_dict_free(&options);
    if(result<0){fail(isLocal?"打开本地视频失败":"打开相机失败，请检查网络、账号和路径",result);return;}
    deadlineUs=av_gettime_relative()+5000000;
    result=avformat_find_stream_info(d.format,nullptr);
    if(result<0){fail("读取视频流信息失败",result);return;}
    const int video=av_find_best_stream(d.format,AVMEDIA_TYPE_VIDEO,-1,-1,nullptr,0);
    if(video<0){fail(isLocal?"本地文件没有可用视频流":"相机没有可用视频流",video);return;}
    const auto parameters=d.format->streams[video]->codecpar;
    const auto decoder=avcodec_find_decoder(parameters->codec_id);
    if(!decoder){fail("不支持该视频编码格式",AVERROR_DECODER_NOT_FOUND);return;}
    d.codec=avcodec_alloc_context3(decoder);
    if(!d.codec){fail("分配解码内存失败",AVERROR(ENOMEM));return;}
    result=avcodec_parameters_to_context(d.codec,parameters);
    if(result<0){fail("读取解码参数失败",result);return;}
    if(!isLocal)d.codec->flags|=AV_CODEC_FLAG_LOW_DELAY;
    d.codec->thread_count=1;
    result=avcodec_open2(d.codec,decoder,nullptr);
    if(result<0){fail("启动解码器失败",result);return;}
    d.packet=av_packet_alloc();d.frame=av_frame_alloc();d.swFrame=av_frame_alloc();
    if(!d.packet || !d.frame || !d.swFrame){fail("分配视频帧失败",AVERROR(ENOMEM));return;}
    bool first=true;qint64 rateStart=av_gettime_relative();int decodedCount=0;
    bool useSwFallback=false;
    const auto stream=d.format->streams[video];
    AVRational rate=stream->avg_frame_rate;
    if(rate.num<=0 || rate.den<=0)rate=stream->r_frame_rate;
    const qint64 interval=rate.num>0 && rate.den>0 ? av_rescale(1000000,rate.den,rate.num) : 40000;
    qint64 lastPts=AV_NOPTS_VALUE,nextFrame=0;
    bool draining=false;
    while(!stopping()){
        deadlineUs=av_gettime_relative()+5000000;
        result=av_read_frame(d.format,d.packet);
        if(isLocal && result==AVERROR_EOF){
            // Flush delayed frames once, including B frames at the end of the clip.
            draining=true;
            result=avcodec_send_packet(d.codec,nullptr);
        }else{
            if(result<0){fail("视频读取中断",result);return;}
            if(d.packet->stream_index!=video){av_packet_unref(d.packet);continue;}
            result=avcodec_send_packet(d.codec,d.packet);
            av_packet_unref(d.packet);
        }
        if(result<0){fail("提交视频帧失败",result);return;}
        while(!stopping()){
            result=avcodec_receive_frame(d.codec,d.frame);
            if(result==AVERROR(EAGAIN) || result==AVERROR_EOF)break;
            if(result<0){fail("解码视频失败",result);return;}
            AVFrame *srcFrame=d.frame;
            const auto *desc=av_pix_fmt_desc_get(static_cast<AVPixelFormat>(d.frame->format));
            if(desc && (desc->flags & AV_PIX_FMT_FLAG_HWACCEL)){
                av_frame_unref(d.swFrame);
                const int xfer=av_hwframe_transfer_data(d.swFrame,d.frame,0);
                if(xfer<0){fail("硬件解码帧读回失败",xfer);return;}
                srcFrame=d.swFrame;
            }
            const int width=srcFrame->width,height=srcFrame->height;
            if(width<1 || height<1 || width>8192 || height>8192 || qint64(width)*height>33554432){
                fail("视频分辨率异常",AVERROR_INVALIDDATA);return;
            }
            if(isLocal){
                const qint64 pts=d.frame->best_effort_timestamp;
                qint64 delay=interval;
                if(pts!=AV_NOPTS_VALUE && lastPts!=AV_NOPTS_VALUE && pts>lastPts)
                    delay=av_rescale_q(pts-lastPts,stream->time_base,AVRational{1,1000000});
                if(pts!=AV_NOPTS_VALUE)lastPts=pts;
                if(first)nextFrame=av_gettime_relative();
                else nextFrame+=qBound<qint64>(1000,delay,5000000);
                while(!stopping()){
                    const auto before=av_gettime_relative();
                    if(paused()){
                        msleep(15);
                        const auto elapsed=av_gettime_relative()-before;
                        nextFrame+=elapsed;
                        rateStart+=elapsed;
                    }else if(before<nextFrame){
                        av_usleep(unsigned(qMin<qint64>(15000,nextFrame-before)));
                    }else{
                        if(before-nextFrame>250000)nextFrame=before;
                        break;
                    }
                }
                if(stopping())return;
            }
            const auto now=av_gettime_relative();
            ++decodedCount;
            if(now-rateStart>=1000000){emit frameRate(decodedCount*1000000.0/(now-rateStart));decodedCount=0;rateStart=now;}
            QImage image(width,height,QImage::Format_RGB888);
            if(image.isNull()){fail("分配画面内存失败",AVERROR(ENOMEM));return;}
            const auto srcFmt=static_cast<AVPixelFormat>(srcFrame->format);
            bool converted=false;
            if(!useSwFallback){
                // Prefer RGB24 (matches original Windows pipeline & MixFormerV2 RGB888; avoids Rockchip RGA BGRA 1080p alignment bug).
                d.scale=sws_getCachedContext(d.scale,width,height,srcFmt,width,height,AV_PIX_FMT_RGB24,SWS_BILINEAR,nullptr,nullptr,nullptr);
                if(d.scale){
                    uint8_t *dest[4]={image.bits(),nullptr,nullptr,nullptr};int strides[4]={image.bytesPerLine(),0,0,0};
                    if(sws_scale(d.scale,srcFrame->data,srcFrame->linesize,0,height,dest,strides)==height)converted=true;
                }
                if(!converted && fallbackYuvToRgb888(srcFrame,image)){
                    useSwFallback=true;
                    converted=true;
                }
            }else{
                converted=fallbackYuvToRgb888(srcFrame,image);
            }
            if(!converted){
                const char *fmtName=av_get_pix_fmt_name(srcFmt);
                if(!stopping())emit failed(QString("视频颜色转换失败（%1 %2x%3 stride=%4）")
                    .arg(fmtName?QString::fromLatin1(fmtName):QString::number(int(srcFmt)))
                    .arg(width).arg(height).arg(srcFrame->linesize[0]));
                return;
            }
            av_frame_unref(d.swFrame);
            av_frame_unref(d.frame);
            QElapsedTimer frameClock;frameClock.start();
            const auto decodedAt=frameClock.msecsSinceReference();
            if(first){first=false;emit opened(QString("%1 · %2 × %3").arg(QString::fromLatin1(avcodec_get_name(parameters->codec_id))).arg(width).arg(height));}
            publishFrame(std::move(image),decodedAt);
        }
        if(draining){
            if(first)fail("本地视频没有可解码的画面",AVERROR_INVALIDDATA);
            else if(!stopping())msleep(unsigned(qBound<qint64>(1,interval/1000,100)));
            return;
        }
    }
}
