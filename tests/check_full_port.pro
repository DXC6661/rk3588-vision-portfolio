QT += core gui widgets network serialport
CONFIG += console c++14
TEMPLATE = app
TARGET = check_full_port
DEFINES += MHF_HAS_SERIALPORT
win32-msvc*: QMAKE_CXXFLAGS += /utf-8
unix: QMAKE_CXXFLAGS += -finput-charset=UTF-8 -fexec-charset=UTF-8
INCLUDEPATH += ../src ../src/tracking
SOURCES += \
    check_full_port.cpp \
    ../src/mainwindow.cpp \
    ../src/protocol.cpp \
    ../src/link.cpp \
    ../src/discovery.cpp \
    ../src/camerastream.cpp \
    ../src/videocanvas.cpp \
    ../src/camerazoomcontroller.cpp \
    ../src/motorpipanel.cpp \
    ../src/tracking/followcontroller.cpp \
    ../src/tracking/nanotrack_tracker.cpp \
    ../src/tracking/nanotrack_rknn_session.cpp \
    ../src/tracking/trackingworker.cpp \
    ../firmware_reference/discovery_protocol.c
HEADERS += \
    ../src/mainwindow.h \
    ../src/protocol.h \
    ../src/link.h \
    ../src/discovery.h \
    ../src/camerastream.h \
    ../src/videocanvas.h \
    ../src/camerazoomcontroller.h \
    ../src/motorpipanel.h \
    ../src/tracking/followcontroller.h \
    ../src/tracking/nanotrack_inference_engine.h \
    ../src/tracking/nanotrack_tracker.h \
    ../src/tracking/nanotrack_rknn_session.h \
    ../src/tracking/trackingworker.h \
    ../firmware_reference/discovery_protocol.h \
    ../firmware_reference/channel_delivery/mhf_channel.h
RESOURCES += ../theme.qrc
win32 {
    include(../ffmpeg.pri)
} else {
    CONFIG += link_pkgconfig
    PKGCONFIG += libavformat libavcodec libavutil libswscale
}
