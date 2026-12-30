#ifndef FRAMESTATS_H
#define FRAMESTATS_H

#include <QMetaType>
#include <QString>
#include <QtGlobal>

// Phase 1 · 2.4 的帧统计与重连退避（纯逻辑 + 单调时钟，宿主单测用假时间戳喂）。
//
// 时间口径：所有时间戳/间隔一律用**单调毫秒**（见 monotonicMs()），不用墙钟。
// 板上 RTC 没电时是 1970，NTP 对时后墙钟还会跳一下；用墙钟算 fps/无帧超时都会乱。
struct FrameStats
{
    QString dev;              // 当前真正打开的节点（重连后可能不是配置里那个）
    int width = 0;
    int height = 0;
    QString state;            // streaming | reconnecting | idle

    quint64 framesIn = 0;     // 驱动 DQBUF 到的有效帧
    quint64 framesOut = 0;    // 交给上层（emit frameReady）的帧
    quint64 framesDropped = 0;// 主动丢掉的帧：camera.fps 限帧 + 上层还没消费完（宁丢不卡）
    quint64 bytesTotal = 0;
    quint32 bytesLast = 0;
    quint64 reconnects = 0;   // 掉线后重新打开成功的次数（首次打开不算）
    int attempt = 0;          // 当前连续失败次数，成功打开后清 0

    double fps = 0.0;         // 最近一个统计窗口内的出帧速率
    qint64 lastFrameMs = -1;  // 最近一帧的单调毫秒；-1 = 还没有帧
    qint64 lastFrameAgeMs = -1; // 统计时刻距最后一帧多久；-1 = 还没有帧
};
Q_DECLARE_METATYPE(FrameStats)

// 进程内的单调时钟（毫秒）。QElapsedTimer 没有绝对纪元，这里用静态实例做偏移。
qint64 monotonicMs();

// 重连退避：1s → 2s → 5s → 10s → 20s → 30s，之后保持 30s 上限。
// attempt 是"已经连续失败了几次"（0 表示第一次失败，本该等 1s 再试）。
int backoffDelayMs(int attempt);

// 一行统计文本（不含时间戳/等级/模块前缀，由 LOGI("camera", ...) 加）：
//   stats: state=streaming fps=14.9 in=15 out=15 drop=0 last=69KB age=67ms dev=/dev/video1 reconnects=0 attempt=0
QString formatFrameStats(const FrameStats &s);

// 统计数据更新器：采集线程里用单调毫秒调用 onFrame()/tick()。
// 只在窗口到点时返回 true（由调用方决定发信号/打日志），平时不分配内存、不打日志。
class FrameStatsMeter
{
public:
    explicit FrameStatsMeter(int windowMs = 1000);

    void setDevice(const QString &dev, int width, int height);
    void setState(const QString &state);
    void setAttempt(int attempt);

    // STREAMON 成功后调用：标记 state=streaming，并把"无帧超时"的计时基准对齐到此刻
    void markStreaming(qint64 nowMs);
    // 掉线/打不开时调用：清空本次连接的 fps / lastFrame，保留累计计数
    void markReconnecting(qint64 nowMs);
    // 重新打开成功时调用：reconnects++ 且 attempt 清 0
    void markReconnect();

    // DQBUF 到一帧有效数据；emitted=false 表示因为上层没消费完被丢帧
    void onFrame(qint64 nowMs, quint32 bytes, bool emitted);

    // 每圈 poll / 每次退避切片调用；窗口到点返回 true（此时 snapshot() 里的 fps 已更新）
    bool tick(qint64 nowMs);

    // 无帧超时判定：距上一帧（还没有帧时从 STREAMON 起算）超过 stallMs 即为卡死
    bool stalled(qint64 nowMs, qint64 stallMs) const;

    FrameStats snapshot(qint64 nowMs) const;

private:
    int m_windowMs;
    FrameStats m_s;
    qint64 m_windowStartMs = -1; // -1 = 还没开始计时
    qint64 m_streamStartMs = -1; // STREAMON 时刻，用于"还没出过帧"时的无帧判定
    quint32 m_windowOut = 0;     // 本窗口内 emit 出去的帧数
};

#endif // FRAMESTATS_H
