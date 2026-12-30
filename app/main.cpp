#include <QCoreApplication>
#include <QScopedPointer>
#ifndef SMARTCAM_HEADLESS
#include <QApplication>
#include "ui/mainwindow.h"
#endif
#include "camera/v4l2framesource.h"
#include "io/gpiopoller.h"
#include "io/modbusmaster.h"
#include "net/mjpegserver.h"
#include "net/healthjson.h"
#include "core/logger.h"
#include "core/gatewayconfig.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHostAddress>
#include <QSocketNotifier>

#include <csignal>
#include <cstdio>
#include <unistd.h>

namespace {

// 信号处理函数只能调 async-signal-safe 的接口：write 一个字节到 self-pipe，
// 主线程的 QSocketNotifier 再醒来 quit()（见 main() 末尾）
int g_sigWriteFd = -1;

void onTermSignal(int signo)
{
    const char c = static_cast<char>(signo);
    if (g_sigWriteFd >= 0) {
        const ssize_t n = ::write(g_sigWriteFd, &c, 1);
        (void)n;
    }
}

void printUsage()
{
    std::fputs(
        "用法: smartcam [设备节点] [--config 配置文件] [--headless]\n"
        "  设备节点         当配置里的 camera.device 用，缺省取配置值\n"
        "  --config <path>  指定 JSON 配置；不指定时按下面顺序找第一个存在的：\n"
        "                     <exe目录>/config/gateway.json\n"
        "                     <exe目录>/gateway.json\n"
        "                     <exe目录>/../config/gateway.json\n"
        "                     <exe目录>/../gateway.json\n"
        "                   都没有就用内置默认值\n"
        "  --headless       不建 GUI（只用 QCoreApplication），即使配置里 camera.preview=true。\n"
        "                   开机自启/无 DISPLAY 的现场用它；也是 --headless 方式跑服务的默认模式\n"
        "  -h, --help       显示本帮助\n",
        stdout);
}

// 不依赖 QCoreApplication：要先读完配置才知道该建 QCoreApplication 还是 QApplication。
// 用 /proc/self/exe 取可执行文件目录（Linux 下稳定，不需要 Qt 应用对象）。
QString exeDirPath()
{
    char buf[4096];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0)
        return QString();
    buf[n] = '\0';
    return QFileInfo(QString::fromLocal8Bit(buf)).absolutePath();
}

// 不传 --config 时的默认配置文件查找：
// 装到板子上是 <exe>/config/gateway.json；在源码树里从 build 目录跑，
// <exe>/../config/gateway.json 正好命中 app/config/gateway.json。
QString findDefaultConfig()
{
    const QString exeDir = exeDirPath();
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

    // /health 里的 uptime 基准尽早取（配置加载/建对象的时间也算进去）
    const qint64 bootMs = monotonicMs();

    // 注意：这里还没有 QCoreApplication/QApplication。先读参数和配置，
    // 才知道该建 QCoreApplication（headless，不需要 DISPLAY/字体）还是 QApplication（预览窗口）。
    QStringList args;
    args.reserve(argc);
    for (int i = 0; i < argc; ++i)
        args << QString::fromLocal8Bit(argv[i]);

    QString dev;
    QString configPath;
    bool forceHeadless = false;
    for (int i = 1; i < args.size(); ++i) {
        const QString a = args.at(i);
        if (a == QLatin1String("--config")) {
            if (i + 1 >= args.size()) {
                LOGW("main", "--config 后面缺少配置文件路径");
                printUsage();
                return 2;
            }
            configPath = args.at(++i);
        } else if (a == QLatin1String("--headless")) {
            forceHeadless = true;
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
    // Qt 自己的告警也接到 Logger（模块 "qt"）：建 QCoreApplication/QApplication 之前装好，
    // 这样 Qt 初始化阶段的告警也能进同一个日志文件（headless 现场只有日志可看）
    Logger::installQtMessageHandler();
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

    // ---- GUI 可选：只有"配置开了预览"且"命令行没强制 --headless"才建窗口 ----
#ifdef SMARTCAM_HEADLESS
    // headless 构建（qmake CONFIG+=headless）：没链接 QtWidgets，只能无窗口跑
    Q_UNUSED(forceHeadless);
    if (config.camera.preview)
        LOGW("main", "headless 构建（未链接 QtWidgets）忽略 camera.preview=true");
    const bool wantPreview = false;
    QScopedPointer<QCoreApplication> app(new QCoreApplication(argc, argv));
#else
    const bool wantPreview = config.camera.preview && !forceHeadless;
    if (config.camera.preview && forceHeadless)
        LOGW("main", "命令行 --headless 覆盖了配置里的 camera.preview=true");

    // 运行期 headless 只建 QCoreApplication：不初始化 QtWidgets，不需要 DISPLAY/字体/输入设备
    QScopedPointer<QCoreApplication> app;
    if (wantPreview)
        app.reset(new QApplication(argc, argv));
    else
        app.reset(new QCoreApplication(argc, argv));

    QScopedPointer<MainWindow> win;
    if (wantPreview)
        win.reset(new MainWindow);
#endif

    LOGI("main", QString("mode: %1").arg(wantPreview ? "gui (全屏预览)" : "headless"));

    // camera.fps 在采集线程里做应用层限帧（C270 实出 30fps，UVC 的 S_PARM 不保证压得下来）
    V4l2FrameSource source(config.camera.device, config.camera.width, config.camera.height,
                            config.camera.statsIntervalSec * 1000, config.camera.fps);
    MjpegServer server;

    // Phase 2 · 运行时 I/O（GPIO / Modbus；配置里 enabled=true 才起线程，见 docs/phase2_io.md §6）
    GpioPoller gpioPoller(config.gpio);
    ModbusMaster modbusMaster(config.modbus);

    // ---- /health 的数据来源：只做只读快照 ----
    // /health 在事件循环里（主线程）处理，source.lastStats() 也由主线程槽更新，
    // 所以这里直接读取即可，不需要加锁；每次请求构造一次 ~1KB JSON，不占每帧路径开销。
    server.setHealthProvider([&source, &server, &config, configPath, configError, bootMs,
                              &gpioPoller, &modbusMaster]() {
        HealthInfo h;
        h.gatewayId = config.gateway.id;
        h.configPath = configPath;
        h.configError = configError;
        h.uptimeMs = monotonicMs() - bootMs;
        h.timeValid = Logger::systemTimeValid();
        if (h.timeValid)
            h.timeUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
        h.camera = source.lastStats();
        h.httpClients = server.streamingClients();
        h.httpMaxClients = server.maxClients();
        // Phase 2 · I/O 快照（线程安全；没启用的功能 enabled=false、status 全默认）
        h.gpioEnabled = config.gpio.enabled;
        h.gpio = gpioPoller.lastStatus();
        h.modbusEnabled = config.modbus.enabled;
        h.modbus = modbusMaster.lastStatus();
        return h;
    });

    // headless 下没有状态栏，状态串改由日志兜底（以前只进预览窗口的 QLabel，现场等于静默）
    auto reportStatus = [&](const QString &msg) {
#ifdef SMARTCAM_HEADLESS
        LOGI("main", msg);
#else
        if (win)
            win->onStatus(msg);
        else
            LOGI("main", msg);
#endif
    };

    QObject::connect(&source, &FrameSource::frameReady,
                     &server, &MjpegServer::broadcastFrame);
    QObject::connect(&source, &FrameSource::status, &logCameraStatus);
    // 帧统计每秒一行 info（camera.statsIntervalSec 可调，0 = 关）：
    // 现场没有预览窗口，fps/丢帧/无帧/重连次数只能从日志和 /health 看出来
    QObject::connect(&source, &V4l2FrameSource::statsUpdated, [&server](const FrameStats &s) {
        LOGI("camera", formatFrameStats(s));
        // 掉线期间缓存帧作废：/snapshot 返回 503，而不是一直发掉线前的旧图
        // （/health 同时报 camera-reconnecting，两个接口口径一致）
        if (s.state != QLatin1String("streaming"))
            server.clearLatestFrame();
    });
#ifndef SMARTCAM_HEADLESS
    if (win) {
        QObject::connect(&source, &FrameSource::frameReady,
                         win.data(), &MainWindow::onFrameReady);
        QObject::connect(&source, &FrameSource::status,
                         win.data(), &MainWindow::onStatus);
    }
#endif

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
        reportStatus(status);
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
            reportStatus(status);
#ifndef SMARTCAM_HEADLESS
        else if (win)
            win->onStatus(QString("http listen %1:%2 failed")
                              .arg(bindAddress.toString()).arg(config.http.port));
#endif
        // headless 下监听失败已经由 MjpegServer::listen() 打了 error 日志，不用重复
    }

    // camera.preview 打开时才在本地全屏显示预览窗口，否则只走 HTTP 输出
#ifndef SMARTCAM_HEADLESS
    if (win)
        win->showFullScreen();
#endif

    // gpio / modbus 的生效配置已在启动摘要（summarizeConfig）里各打过一行；
    // 这里只在"配了东西但开关没开"时补一句，免得现场以为已经在轮询
    if (config.gpio.enabled) {
        gpioPoller.start();
    } else if (!config.gpio.inputs.isEmpty() || !config.gpio.outputs.isEmpty()) {
        LOGI("main", "gpio: 配了 pin 但 gpio.enabled=false，不启动轮询");
    }
    if (config.modbus.enabled) {
        modbusMaster.start();
    } else if (!config.modbus.registers.isEmpty()) {
        LOGI("main", "modbus: 配了寄存器但 modbus.enabled=false，不启动轮询");
    }

    source.start();

    // ---- SIGTERM/SIGINT 优雅退出 ----
    // 板上没有 pkill，停进程都是 `kill $(pidof smartcam-headless)`（SIGTERM）。默认动作会立刻杀进程，
    // 局部对象的析构跑不到 → GPIO 本进程 export 的 pin 不会 unexport、串口也不 close。
    // 这里用 self-pipe + QSocketNotifier 把信号搬回主线程再 quit()：信号处理函数里只 write 一个字节
    // （async-signal-safe），事件循环退出后局部对象正常析构（GpioPoller::stop() 会 unexport）。
    static int sigPipe[2] = {-1, -1};
    if (::pipe(sigPipe) == 0) {
        g_sigWriteFd = sigPipe[1];
        auto *sigNotifier = new QSocketNotifier(sigPipe[0], QSocketNotifier::Read, app.data());
        QObject::connect(sigNotifier, &QSocketNotifier::activated, app.data(),
                         [sigNotifier](int) {
                             char b = 0;
                             const ssize_t n = ::read(sigPipe[0], &b, 1);
                             Q_UNUSED(n);
                             sigNotifier->setEnabled(false);  // 只处理第一次，后面的信号不再进事件循环
                             LOGI("main", "收到终止信号，正在停止线程并释放资源（GPIO unexport / 串口 close）");
                             QCoreApplication::quit();
                         });
        std::signal(SIGTERM, onTermSignal);
        std::signal(SIGINT, onTermSignal);
    } else {
        LOGW("main", "建信号 pipe 失败：kill 时不会优雅退出（GPIO pin 可能留在 /sys/class/gpio）");
    }

    return app->exec();
}


