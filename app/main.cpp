#include <QApplication>
#include "mainwindow.h"
#include "v4l2framesource.h"
#include "mjpegserver.h"
#include "logger.h"
#include "app/gatewayconfig.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHostAddress>

#include <cstdio>

namespace {

void printUsage()
{
    std::fputs(
        "用法: smartcam [设备节点] [--config 配置文件]\n"
        "  设备节点         当配置里的 camera.device 用，缺省取配置值\n"
        "  --config <path>  指定 JSON 配置；不指定时按下面顺序找第一个存在的：\n"
        "                     <exe目录>/config/gateway.json\n"
        "                     <exe目录>/gateway.json\n"
        "                     <exe目录>/../config/gateway.json\n"
        "                     <exe目录>/../gateway.json\n"
        "                   都没有就用内置默认值\n"
        "  -h, --help       显示本帮助\n",
        stdout);
}

// 不传 --config 时的默认配置文件查找：
// 装到板子上是 <exe>/config/gateway.json；在源码树里从 build 目录跑，
// <exe>/../config/gateway.json 正好命中 app/config/gateway.json。
QString findDefaultConfig()
{
    const QString exeDir = QCoreApplication::applicationDirPath();
    const QString candidates[] = {
        exeDir + QLatin1String("/config/gateway.json"),
        exeDir + QLatin1String("/gateway.json"),
        exeDir + QLatin1String("/../config/gateway.json"),
        exeDir + QLatin1String("/../gateway.json"),
    };
    for (const QString &p : candidates) {
        if (QFileInfo::exists(p))
            return QDir::cleanPath(p);
    }
    return QString();
}

// 相机状态串（"video /dev/video1 1280x720 MJPG"、"open ... failed" ...）同时写日志：
// headless 现场没有预览窗口，摄像头打不开/掉线全靠日志排查。带错误字样的记 warn。
void logCameraStatus(const QString &msg)
{
    static const char *const kErrWords[] = {
        "failed", "error", "hangup", "timeout", "not a", "insufficient"
    };
    bool isError = false;
    for (const char *w : kErrWords) {
        if (msg.contains(QLatin1String(w))) {
            isError = true;
            break;
        }
    }
    if (isError)
        LOGW("camera", msg);
    else
        LOGI("camera", msg);
}

} // namespace

int main(int argc, char *argv[])
{
    // --help 必须在构造 QApplication 之前处理：板子上经常没有 DISPLAY/字体，
    // 建 QApplication 会直接 abort，那样连用法都看不到
    for (int i = 1; i < argc; ++i) {
        if (qstrcmp(argv[i], "-h") == 0 || qstrcmp(argv[i], "--help") == 0) {
            printUsage();
            return 0;
        }
    }

    QApplication app(argc, argv);

    QString dev;
    QString configPath;
    const QStringList args = QCoreApplication::arguments();
    for (int i = 1; i < args.size(); ++i) {
        const QString a = args.at(i);
        if (a == QLatin1String("--config")) {
            if (i + 1 >= args.size()) {
                LOGW("main", "--config 后面缺少配置文件路径");
                printUsage();
                return 2;
            }
            configPath = args.at(++i);
        } else if (a.startsWith(QLatin1Char('-'))) {
            // 以前这里把不认识的选项直接当空气，参数打错了也照跑，看不出原因
            LOGW("main", QString("未知选项: %1（--help 查看用法）").arg(a));
            return 2;
        } else {
            dev = a;
        }
    }

    if (configPath.isEmpty())
        configPath = findDefaultConfig();

    GatewayConfig config;
    QString configError;
    if (!configPath.isEmpty()) {
        const ConfigLoadResult loaded = loadGatewayConfig(configPath);
        if (loaded.ok) {
            config = loaded.config;
        } else {
            // 配置有问题时退回默认值继续跑，同时把原因显示到状态栏
            configError = loaded.error;
        }
    }
    if (!dev.isEmpty())
        config.camera.device = dev;

    // 日志先按配置生效，后面所有输出都走 Logger（等级过滤 / 文件轮转）
    Logger::instance().configure(config);
    if (!Logger::systemTimeValid()) {
        LOGW("main", QString("系统时间无效（UTC %1）：日志时间戳会带 [TIME?] 标记，请检查 NTP 对时")
                         .arg(QDateTime::currentDateTimeUtc().toString(Qt::ISODate)));
    }
    if (!configError.isEmpty())
        LOGW("main", QString("配置加载失败，已退回默认值继续运行: %1").arg(configError));

    // 把生效配置打成多行摘要，方便现场确认到底用了哪份配置
    LOGI("main", QString("config (%1):\n%2")
                     .arg(configPath.isEmpty() ? QStringLiteral("<default>") : configPath)
                     .arg(summarizeConfig(config)));

    MainWindow win;
    V4l2FrameSource source(config.camera.device, config.camera.width, config.camera.height);
    MjpegServer server;

    QObject::connect(&source, &FrameSource::frameReady,
                     &win, &MainWindow::onFrameReady);
    QObject::connect(&source, &FrameSource::frameReady,
                     &server, &MjpegServer::broadcastFrame);
    QObject::connect(&source, &FrameSource::status,
                     &win, &MainWindow::onStatus);
    QObject::connect(&source, &FrameSource::status, &logCameraStatus);

    const QString status = QString("video=%1 %2x%3 http=%4%5")
                               .arg(config.camera.device)
                               .arg(config.camera.width).arg(config.camera.height)
                               .arg(config.http.enabled
                                        ? QString(":%1").arg(config.http.port)
                                        : QStringLiteral("off"))
                               .arg(configError.isEmpty()
                                        ? QString()
                                        : QString(" cfg-error=%1").arg(configError));

    if (!config.http.enabled) {
        win.onStatus(status);
    } else {
        // bindAddress 解析不出来时退回 0.0.0.0，不让一个写错的地址把服务拉不起来；
        // 但必须把“回退了”这件事说出来，否则现场以为绑的就是配置里那个地址
        QHostAddress bindAddress(config.http.bindAddress);
        if (bindAddress.isNull()) {
            LOGW("http", QString("http.bindAddress 无效: \"%1\"，回退 0.0.0.0")
                             .arg(config.http.bindAddress));
            bindAddress = QHostAddress(QHostAddress::Any);
        }

        if (server.listen(bindAddress, config.http.port))
            win.onStatus(status);
        else
            win.onStatus(QString("http listen %1:%2 failed")
                             .arg(bindAddress.toString()).arg(config.http.port));
    }

    // camera.preview 打开时才在本地全屏显示预览窗口，否则只走 HTTP 输出
    if (config.camera.preview)
        win.showFullScreen();
    else
        win.hide();

    source.start();

    return app.exec();
}


