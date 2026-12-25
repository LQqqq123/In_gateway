QT += widgets network
CONFIG += c++11
TARGET = smartcam
TEMPLATE = app

SOURCES += main.cpp \
           mainwindow.cpp \
           v4l2framesource.cpp \
           mjpegserver.cpp \
           app/gatewayconfig.cpp

HEADERS += mainwindow.h \
           framesource.h \
           v4l2framesource.h \
           mjpegserver.h \
           app/gatewayconfig.h
