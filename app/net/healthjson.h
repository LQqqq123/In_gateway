#ifndef HEALTHJSON_H
#define HEALTHJSON_H

#include "camera/framestats.h"
#include "io/gpiopoller.h"
#include "io/modbusmaster.h"

#include <QByteArray>
#include <QString>
#include <QtGlobal>

// Phase 1 · 2.5：GET /health 的正文构造（纯逻辑，只用 QtCore，宿主单测直接喂 HealthInfo）。
//
// 判定口径（ok / reasons）：
//   - camera.state != "streaming"          → "camera-<state>"（reconnecting / idle / unknown）
//   - streaming 但还没出过帧（age < 0）     → "no-frame-yet"
//   - streaming 且 age > kNoFrameDegradeMs → "no-frame"
//   - configError 非空（配置坏、已退回默认）→ "config-error"
// 只要有一条 reason，ok=false。HTTP 状态码始终 200，正文自带 ok/reasons：
// 现场 `curl -s http://ip:8080/health` 一定拿得到可读正文，监控侧 grep '"ok":true' 即可；
// 用 503 区分的话 `curl -f` 会直接报错，反而看不到原因。
static const int kNoFrameDegradeMs = 3000;

struct HealthInfo
{
    QString gatewayId;
    QString configPath;     // 空串 = 用的是内置默认配置
    QString configError;    // 非空 = 配置加载失败、已退回默认值继续跑
    qint64 uptimeMs = 0;    // 进程启动至今（单调时钟；墙钟跳到 1970 不影响它）
    bool timeValid = false; // 系统墙钟是否有效（Logger::systemTimeValid()）
    QString timeUtc;        // timeValid=false 时为空，JSON 里给 null
    FrameStats camera;      // V4l2FrameSource::lastStats()（主线程快照）
    int httpClients = 0;    // 正在推流的客户端数
    int httpMaxClients = 0; // 并发上限
    // Phase 2 · 运行时 I/O 快照（GpioPoller::lastStatus() / ModbusMaster::lastStatus()）。
    // enabled=false 时线程不会起，status 保持默认（全 0/false），正文里也照实给出
    bool gpioEnabled = false;
    GpioStatus gpio;
    bool modbusEnabled = false;
    ModbusStatus modbus;
};

// 写成紧凑单行 JSON（无空格/换行，板上 curl | grep 好使）。
QByteArray buildHealthJson(const HealthInfo &info);

#endif // HEALTHJSON_H
