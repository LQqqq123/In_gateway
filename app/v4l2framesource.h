#ifndef V4L2FRAMESOURCE_H
#define V4L2FRAMESOURCE_H

#include "framesource.h"
#include <QThread>
#include <atomic>

class V4l2Worker : public QObject
{
    Q_OBJECT
public:
    explicit V4l2Worker(const QString &dev, int width, int height);
    ~V4l2Worker() override;

    void requestStop();
    // 由帧源（主线程）共享的“待消费”标志：主线程来不及处理时丢帧，防止事件队列无限堆积
    void setFramePending(std::atomic<bool> *pending) { m_framePending = pending; }

public slots:
    void run();

signals:
    void frameReady(const QByteArray &jpeg);
    void status(const QString &msg);

private:
    struct Buffer {
        void *start = nullptr;
        size_t length = 0;
    };

    bool openDevice();
    bool setFormat();
    bool initMmap();
    void cleanup();

    QString m_dev;
    int m_width;
    int m_height;
    int m_fd = -1;
    Buffer *m_buffers = nullptr;
    unsigned int m_bufCount = 0;
    std::atomic<bool> m_stop{false};
    std::atomic<bool> *m_framePending = nullptr;
};

class V4l2FrameSource : public FrameSource
{
    Q_OBJECT
public:
    explicit V4l2FrameSource(const QString &dev,
                             int width = 1280,
                             int height = 720,
                             QObject *parent = nullptr);
    ~V4l2FrameSource() override;

    bool start() override;
    void stop() override;

private slots:
    void onWorkerFrame(const QByteArray &frame);

private:
    QString m_dev;
    int m_width;
    int m_height;
    QThread m_thread;
    V4l2Worker *m_worker = nullptr;
    std::atomic<bool> m_framePending{false};
};

#endif
