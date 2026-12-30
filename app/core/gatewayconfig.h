#ifndef GATEWAYCONFIG_H
#define GATEWAYCONFIG_H

#include <QList>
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
        // 帧统计（fps/丢帧/无帧/重连次数）写日志的周期，0 = 不打统计日志。
        // 默认 1 秒一条 info；嫌 SD 卡写得勤可改成 5~30（单条 ~90 字节）
        int statsIntervalSec = 1;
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
        // 128MB：板端实测 /dev/root(1.5G) 只剩 341MB 可用，/var/lib 就在这个分区上，
        // 配额必须留出系统余量，不能把 rootfs 写满（现场建议把 storage.root 挂到 SD/U 盘）
        qint64 maxSpoolBytes = 128LL * 1024 * 1024;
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

    // Phase 2 · GPIO（sysfs GPIO，4.9 内核没有边沿中断 → 轮询；见 docs/stage0_probe.md §2）。
    // pin 一律写 sysfs 全局编号：gpiochip1 = 32..63，chip1 在板上没被占用，触发输入优先在这里挑。
    struct Gpio {
        struct Input {
            QString name;
            int pin = -1;          // 0..511（i.MX6ULL sysfs 编号）
            bool activeLow = false; // 低电平有效（按下/触发时为 0）
            int debounceMs = 50;   // 消抖窗口：电平连续保持这么久才算稳定变化
        };
        struct Output {
            QString name;
            int pin = -1;
            bool activeLow = false;
            bool initial = false;  // 启动时先写这个逻辑值
        };
        bool enabled = false;
        int pollIntervalMs = 100;  // 轮询周期（100ms 够用，不空转 CPU）
        QList<Input> inputs;
        QList<Output> outputs;
    } gpio;

    // Phase 2 · Modbus RTU 主站（/dev/ttymxc2，RS485 方向控制待照原理图确认，见 stage0_probe §3）。
    struct Modbus {
        struct Register {
            QString name;
            int function = 3;      // 1=读线圈 2=读离散输入 3=读保持寄存器 4=读输入寄存器
            int address = 0;       // 0..65535（协议地址，从 0 起，不是 40001 那种写法）
            int count = 1;         // 读多少个（寄存器 1..125；线圈/离散输入 1..2000）
            QString type = "u16";  // u16 | s16 | u32 | s32（大端，高字在前；u32/s32 需要 count>=2）
            double scale = 1.0;    // 工程量换算：value * scale（如 0.1 → 0.1V 分辨率）
            QString unit;          // 单位，仅用于日志/事件展示
        };
        bool enabled = false;
        QString device = "/dev/ttymxc2";
        int baud = 9600;           // 1200..115200（常用档位白名单）
        QString parity = "N";      // N | E | O
        int dataBits = 8;          // 7 | 8
        int stopBits = 1;          // 1 | 2
        int unitId = 1;            // 1..247
        int timeoutMs = 300;       // 单次请求超时
        int pollIntervalMs = 1000; // 轮询周期
        QList<Register> registers;
    } modbus;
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
