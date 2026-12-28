# 两种构建方式：
#   默认                   QT += widgets network，带全屏预览窗口（板上要能建窗口）
#   qmake CONFIG+=headless 不链接 QtWidgets，只能无窗口运行（无 DISPLAY/无屏幕的现场，
#                          运行期 --headless 就不必依赖 libQt5Widgets/字体）
contains(CONFIG, headless) {
    message("smartcam: headless build (QtWidgets excluded)")
    QT -= widgets
    QT += network
    DEFINES += SMARTCAM_HEADLESS
    SOURCES += main.cpp \
               v4l2framesource.cpp \
               v4l2devicepick.cpp \
               framestats.cpp \
               mjpegserver.cpp \
               logger.cpp \
               app/gatewayconfig.cpp
    HEADERS += framesource.h \
               v4l2framesource.h \
               v4l2devicepick.h \
               framestats.h \
               mjpegserver.h \
               logger.h \
               app/gatewayconfig.h
} else {
    QT += widgets network
    SOURCES += main.cpp \
               mainwindow.cpp \
               v4l2framesource.cpp \
               v4l2devicepick.cpp \
               framestats.cpp \
               mjpegserver.cpp \
               logger.cpp \
               app/gatewayconfig.cpp
    HEADERS += mainwindow.h \
               framesource.h \
               v4l2framesource.h \
               v4l2devicepick.h \
               framestats.h \
               mjpegserver.h \
               logger.h \
               app/gatewayconfig.h
}

CONFIG += c++11
TARGET = smartcam
TEMPLATE = app
