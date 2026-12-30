#ifndef V4L2FRAMESOURCE_H
#define V4L2FRAMESOURCE_H

#include "framesource.h"
#include "framestats.h"
#include "framegate.h"
#include <QThread>
#include <atomic>

class V4l2Worker : public QObject
{
    Q_OBJECT
public:
    // fps > 0 时按目标帧率门控出帧（应用层限帧，见 docs/phase1_fps.md）；0 = 不限帧
    explicit V4l2Worker(const QString &dev, int width, int height,
                        int statsIntervalMs = 1000, int fps = 0);
    ~V4l2Worker() override;

    void requestStop();
    // 由帧源（主线程）共享的“待消费”标志：主线程来不及处理时丢帧，防止事件队列无限堆积
    void setFramePending(std::atomic<bool> *pending) { m_framePending = pending; }

public slots:
    // 线程入口：常驻循环（打开 → 采集 → 掉线后按退避重连），直到 requestStop() 才退出。
    // 以前一次失败就直接 return，线程结束、采集永久停掉；现在掉线必须自己恢复。
    void run();

signals:
    void frameReady(const QByteArray &jpeg);
    void status(const QString &msg);
    void statsUpdated(const FrameStats &stats);

private:
    struct Buffer {
        void *start = nullptr;
        size_t length = 0;
    };

    // 探测并打开一个可用节点：先试配置里的 camera.device，失败再扫 /dev/video0..9
    bool openOnce(QString *why);
    // 在指定节点上：open → QUERYCAP 能力 → S_FMT(MJPG) → G_FMT 回读；成功记下 m_activeDev/宽高
    bool tryDevice(const QString &dev, QString *why);
    bool initMmap(QString *why);
    bool startStreaming(QString *why);
    // 采集循环：返回空串 = 正常停止（m_stop），否则是掉线原因
    QString captureLoop();
    void cleanup();
    // 退避等待：100ms 切片，可被 requestStop() 打断；期间照常按窗口发统计
    void backoffWait(int delayMs);
    void emitStatsIfDue(qint64 nowMs);

    QString m_dev;
    int m_width;
    int m_height;
    int m_statsIntervalMs;
    int m_fd = -1;
    Buffer *m_buffers = nullptr;
    unsigned int m_bufCount = 0;
    QString m_activeDev;   // 实际打开的节点（重连后可能不是配置里那个）
    int m_activeWidth = 0;
    int m_activeHeight = 0;
    std::atomic<bool> m_stop{false};
    std::atomic<bool> *m_framePending = nullptr;
    FrameStatsMeter m_meter;
    FrameRateGate m_gate;
};

class V4l2FrameSource : public FrameSource
{
    Q_OBJECT
public:
    // fps > 0 时按目标帧率门控出帧（对应配置 camera.fps）；0 = 不限帧
    explicit V4l2FrameSource(const QString &dev,
                             int width = 1280,
                             int height = 720,
                             int statsIntervalMs = 1000,
                             int fps = 0,
                             QObject *parent = nullptr);
    ~V4l2FrameSource() override;

    bool start() override;
    void stop() override;

    // 最近一次统计快照（/health 用；statsIntervalMs=0 时只更新计数，不按窗口刷新 fps）
    FrameStats lastStats() const { return m_lastStats; }

signals:
    void statsUpdated(const FrameStats &stats);

private slots:
    void onWorkerFrame(const QByteArray &frame);
    void onWorkerStats(const FrameStats &stats);

private:
    QString m_dev;
    int m_width;
    int m_height;
    int m_statsIntervalMs;
    int m_fps;
    QThread m_thread;
    V4l2Worker *m_worker = nullptr;
    std::atomic<bool> m_framePending{false};
    FrameStats m_lastStats;
};

#endif // V4L2FRAMESOURCE_H
