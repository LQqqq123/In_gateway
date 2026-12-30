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
               camera/v4l2framesource.cpp \
               camera/v4l2devicepick.cpp \
               camera/framestats.cpp \
               camera/framegate.cpp \
               io/gpiologic.cpp \
               io/modbusrtu.cpp \
               io/gpiopoller.cpp \
               io/modbusmaster.cpp \
               net/mjpegserver.cpp \
               net/healthjson.cpp \
               core/logger.cpp \
               core/gatewayconfig.cpp
    HEADERS += camera/framesource.h \
               camera/v4l2framesource.h \
               camera/v4l2devicepick.h \
               camera/framestats.h \
               camera/framegate.h \
               io/gpiologic.h \
               io/modbusrtu.h \
               io/gpiopoller.h \
               io/modbusmaster.h \
               net/mjpegserver.h \
               net/healthjson.h \
               core/logger.h \
               core/gatewayconfig.h
} else {
    QT += widgets network
    SOURCES += main.cpp \
               ui/mainwindow.cpp \
               camera/v4l2framesource.cpp \
               camera/v4l2devicepick.cpp \
               camera/framestats.cpp \
               camera/framegate.cpp \
               io/gpiologic.cpp \
               io/modbusrtu.cpp \
               io/gpiopoller.cpp \
               io/modbusmaster.cpp \
               net/mjpegserver.cpp \
               net/healthjson.cpp \
               core/logger.cpp \
               core/gatewayconfig.cpp
    HEADERS += ui/mainwindow.h \
               camera/framesource.h \
               camera/v4l2framesource.h \
               camera/v4l2devicepick.h \
               camera/framestats.h \
               camera/framegate.h \
               io/gpiologic.h \
               io/modbusrtu.h \
               io/gpiopoller.h \
               io/modbusmaster.h \
               net/mjpegserver.h \
               net/healthjson.h \
               core/logger.h \
               core/gatewayconfig.h
}

CONFIG += c++11
TARGET = smartcam
TEMPLATE = app
