#ifndef GATEWAYCONFIG_H
#define GATEWAYCONFIG_H

#include <QString>
#include <QtGlobal>

struct GatewayConfig
{
    struct Gateway {
        QString id;
        QString location;
    } gateway;

    struct Camera {
        QString device = "/dev/video1";
        int width  = 1280;
        int height = 720;
        int fps    = 15;
        struct Ring {
            // 注意：不能叫 slots！slots 是 Qt 的关键字宏（qobjectdefs.h 里 #define slots），
            // 写成 int slots = 8; 会被宏展开成 int = 8; 直接语法错误。JSON 里的键名仍然是 "slots"。
            int slotCount = 8;
            qint64 slotSizeBytes = 131072; // 128KB，69KB MJPEG 的 1.9 倍
        } ring;
        bool preview = false;
        struct Exposure {
            bool autoMode = true;
            int value = 300;
            int gain  = 0;
        } exposure;
    } camera;

    struct Http {
        bool enabled = true;
        quint16 port = 8080;
        QString bindAddress = "0.0.0.0";
    } http;

    struct Logging {
        QString level = "info";  // debug|info|warn|error
        QString file  = "/var/log/smartcam.log";
        qint64 maxBytes = 5 * 1024 * 1024;
        int rotateCount = 3;
    } logging;

    struct Storage {
        QString root = "/var/lib/smartcam";
        int retentionDays = 7;
        qint64 maxSpoolBytes = 350LL * 1024 * 1024; // 贴合 eMMC p3 500MB
        bool fsyncEvents = true;
    } storage;

    struct Watchdog {
        bool enabled = true;
        QString device = "/dev/watchdog";
        int timeoutSec = 30;
    } watchdog;

    struct Recording {
        int fps = 15;
        int maxDurationSec = 60;
        int triggerRecordSec = 5;
    } recording;
};

struct ConfigLoadResult {
    bool ok = false;
    QString error;
    GatewayConfig config;
};

// 加载 + 校验。失败时 ok=false，error 非空，程序应立即退出。
ConfigLoadResult loadGatewayConfig(const QString &path);

// 把生效配置写成多行摘要，便于启动时打日志/确认现场配置
QString summarizeConfig(const GatewayConfig &c);

#endif // GATEWAYCONFIG_H
