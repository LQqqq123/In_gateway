#include "v4l2framesource.h"
#include "v4l2devicepick.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QString>
#include <QStringList>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {

// 无帧超时：15fps 下 5s 连一帧都拿不到，基本可以断定驱动/相机挂了（UVC 偶发空档远小于这个值）。
// 只靠 poll 的 POLLERR/POLLHUP 不够：有的固件掉线后 fd 不报错，只是一直不给帧。
const qint64 kNoFrameStallMs = 5000;

// poll 超时：决定 stop() 与无帧判定的响应粒度（200ms 足够，不空转 CPU）
const int kPollTimeoutMs = 200;

int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

QString errnoText()
{
    return QString::fromLocal8Bit(strerror(errno));
}

// QString::arg 不支持 printf 的 %.4s，FourCC 要自己截 4 个字符
QString fourcc(quint32 fmt)
{
    return QString::fromLatin1(reinterpret_cast<const char *>(&fmt), 4);
}

} // namespace

V4l2Worker::V4l2Worker(const QString &dev, int width, int height,
                       int statsIntervalMs, int fps)
    : m_dev(dev), m_width(width), m_height(height),
      m_statsIntervalMs(statsIntervalMs), m_meter(statsIntervalMs), m_gate(fps)
{
}

V4l2Worker::~V4l2Worker()
{
    cleanup();
}

void V4l2Worker::requestStop()
{
    m_stop = true;
}

bool V4l2Worker::tryDevice(const QString &dev, QString *why)
{
    m_fd = ::open(dev.toLocal8Bit().constData(), O_RDWR | O_NONBLOCK, 0);
    if (m_fd < 0) {
        *why = QString("open %1 failed: %2").arg(dev, errnoText());
        return false;
    }

    v4l2_capability cap;
    memset(&cap, 0, sizeof(cap));
    if (xioctl(m_fd, VIDIOC_QUERYCAP, &cap) < 0) {
        *why = QString("%1: VIDIOC_QUERYCAP failed: %2").arg(dev, errnoText());
        cleanup();
        return false;
    }

    // 驱动声明了 V4L2_CAP_DEVICE_CAPS 时，capabilities 只表示“整个设备”的能力，
    // 当前这个节点能做什么必须看 device_caps，否则多节点设备（如 mxc_v4l2 + csi）
    // 会被误判成不支持采集/流式。
    const quint32 caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS)
                             ? cap.device_caps
                             : cap.capabilities;
    if (!isCaptureCaps(caps)) {
        *why = QString("%1: not a capture+streaming device (caps=0x%2)")
                   .arg(dev).arg(caps, 0, 16);
        cleanup();
        return false;
    }

    v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = static_cast<unsigned int>(m_width);
    fmt.fmt.pix.height = static_cast<unsigned int>(m_height);
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_MJPEG;
    fmt.fmt.pix.field = V4L2_FIELD_ANY;

    if (xioctl(m_fd, VIDIOC_S_FMT, &fmt) < 0) {
        *why = QString("%1: VIDIOC_S_FMT failed: %2").arg(dev, errnoText());
        cleanup();
        return false;
    }

    // S_FMT 之后必须 G_FMT 回读：驱动可能悄悄换成 YUYV 或别的分辨率，不能假定按请求的来
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(m_fd, VIDIOC_G_FMT, &fmt) < 0) {
        *why = QString("%1: VIDIOC_G_FMT failed: %2").arg(dev, errnoText());
        cleanup();
        return false;
    }
    if (fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_MJPEG) {
        *why = QString("%1: driver format is not MJPG: %2")
                   .arg(dev, fourcc(fmt.fmt.pix.pixelformat));
        cleanup();
        return false;
    }

    m_activeDev = dev;
    m_activeWidth = static_cast<int>(fmt.fmt.pix.width);
    m_activeHeight = static_cast<int>(fmt.fmt.pix.height);
    return true;
}

bool V4l2Worker::openOnce(QString *why)
{
    const QStringList candidates = candidateCaptureDevices(m_dev);
    QString firstErr;

    for (int i = 0; i < candidates.size(); ++i) {
        const QString dev = candidates.at(i);
        QString err;
        if (tryDevice(dev, &err))
            return true;
        // 第一个尝试的是配置里的节点，它的失败原因最有参考价值（比如权限、节点不存在）
        if (i == 0)
            firstErr = err;
    }

    *why = firstErr.isEmpty()
               ? QStringLiteral("no capture device found")
               : firstErr + QStringLiteral("; scan /dev/video0..9: no usable MJPG capture device");
    return false;
}

bool V4l2Worker::initMmap(QString *why)
{
    v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = 4;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;

    if (xioctl(m_fd, VIDIOC_REQBUFS, &req) < 0) {
        *why = QString("VIDIOC_REQBUFS failed: %1").arg(errnoText());
        return false;
    }
    if (req.count < 2) {
        *why = QString("insufficient buffers (%1)").arg(req.count);
        return false;
    }

    m_bufCount = req.count;
    m_buffers = new Buffer[m_bufCount];

    for (unsigned int i = 0; i < m_bufCount; ++i) {
        v4l2_buffer buf;
        memset(&buf, 0, sizeof(buf));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;

        if (xioctl(m_fd, VIDIOC_QUERYBUF, &buf) < 0) {
            *why = QString("VIDIOC_QUERYBUF failed: %1").arg(errnoText());
            return false;
        }

        m_buffers[i].length = buf.length;
        // buf.m.offset 是 __u32，mmap 的偏移量是 off_t(带符号)，必须显式转换
        m_buffers[i].start = mmap(nullptr, buf.length,
                                  PROT_READ | PROT_WRITE,
                                  MAP_SHARED, m_fd,
                                  static_cast<off_t>(buf.m.offset));
        if (m_buffers[i].start == MAP_FAILED) {
            *why = QString("mmap failed: %1").arg(errnoText());
            return false;
        }
    }

    for (unsigned int i = 0; i < m_bufCount; ++i) {
        v4l2_buffer buf;
        memset(&buf, 0, sizeof(buf));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;
        buf.index = i;
        if (xioctl(m_fd, VIDIOC_QBUF, &buf) < 0) {
            *why = QString("VIDIOC_QBUF failed: %1").arg(errnoText());
            return false;
        }
    }
    return true;
}

bool V4l2Worker::startStreaming(QString *why)
{
    v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(m_fd, VIDIOC_STREAMON, &type) < 0) {
        *why = QString("VIDIOC_STREAMON failed: %1").arg(errnoText());
        return false;
    }
    return true;
}

void V4l2Worker::cleanup()
{
    // 重连时每次失败都会走到这里，所以必须幂等：关完把状态全部清零，
    // 否则下一次 tryDevice 会复用旧 fd / 漏 munmap。
    if (m_fd >= 0) {
        v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        ioctl(m_fd, VIDIOC_STREAMOFF, &type);
    }

    if (m_buffers) {
        for (unsigned int i = 0; i < m_bufCount; ++i) {
            if (m_buffers[i].start && m_buffers[i].start != MAP_FAILED)
                munmap(m_buffers[i].start, m_buffers[i].length);
        }
        delete[] m_buffers;
        m_buffers = nullptr;
        m_bufCount = 0;
    }

    if (m_fd >= 0) {
        close(m_fd);
        m_fd = -1;
    }
}

void V4l2Worker::emitStatsIfDue(qint64 nowMs)
{
    if (m_meter.tick(nowMs))
        emit statsUpdated(m_meter.snapshot(nowMs));
}

void V4l2Worker::backoffWait(int delayMs)
{
    // 用 100ms 切片而不是一次睡满：stop() 最多等 100ms 就能退出重连等待，
    // 不会出现"拔了相机再停服务要卡 30 秒"的情况。
    QElapsedTimer waited;
    waited.start();
    while (!m_stop.load()) {
        const qint64 left = static_cast<qint64>(delayMs) - waited.elapsed();
        if (left <= 0)
            break;
        const unsigned int sliceMs = (left < 100) ? static_cast<unsigned int>(left) : 100u;
        ::usleep(static_cast<useconds_t>(sliceMs * 1000));
        // 退避期间照常按窗口发统计（state=reconnecting，fps=0）
        emitStatsIfDue(monotonicMs());
    }
}


QString V4l2Worker::captureLoop()
{
    pollfd pfd;
    pfd.fd = m_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    while (!m_stop.load()) {
        pfd.revents = 0; // 不清零会把上一轮的事件误当成本轮结果
        const int r = poll(&pfd, 1, kPollTimeoutMs);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return QString("poll failed: %1").arg(errnoText());
        }

        if (r > 0) {
            // 设备被拔掉/驱动出错：poll 会立刻返回且一直在 revents 里报错，
            // 不在这里返回就会空转刷 CPU（而且 DQBUF 的结果也不可信）
            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))
                return QStringLiteral("camera device error or hangup");

            v4l2_buffer buf;
            memset(&buf, 0, sizeof(buf));
            buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            buf.memory = V4L2_MEMORY_MMAP;

            if (xioctl(m_fd, VIDIOC_DQBUF, &buf) < 0) {
                if (errno != EAGAIN)
                    return QString("VIDIOC_DQBUF failed: %1").arg(errnoText());
            } else {
                const qint64 now = monotonicMs();
                if (buf.bytesused > 0 && buf.index < m_bufCount) {
                    // camera.fps 限帧：目标间隔内的帧不往上送（计入 drop），但驱动这边照样
                    // DQBUF/QBUF 归还，`in` 仍按摄像头真实帧率计。
                    // 注意：限帧被丢的帧不占 m_framePending，避免把"待消费"标志白占着。
                    const bool gateOpen = m_gate.allow(now);
                    const bool shouldEmit = gateOpen &&
                                            (!m_framePending || !m_framePending->exchange(true));
                    if (shouldEmit) {
                        QByteArray frame(static_cast<const char *>(m_buffers[buf.index].start),
                                         static_cast<int>(buf.bytesused));
                        emit frameReady(frame);
                    }
                    // 统计在 emit 之后记：emitted=false 就是"限帧丢掉 或 上层没消费完被丢掉"的那一帧
                    m_meter.onFrame(now, buf.bytesused, shouldEmit);
                }

                if (xioctl(m_fd, VIDIOC_QBUF, &buf) < 0)
                    return QString("VIDIOC_QBUF failed: %1").arg(errnoText());
            }
        }

        const qint64 now = monotonicMs();
        // 连续无帧也算掉线：相机被拔/驱动卡住但 fd 还没报错时，画面会一直停着
        if (m_meter.stalled(now, kNoFrameStallMs))
            return QString("no frame for %1s (capture timeout)").arg(kNoFrameStallMs / 1000);

        emitStatsIfDue(now);
    }
    return QString(); // m_stop：正常停止
}

void V4l2Worker::run()
{
    // 这里不能写 m_stop = false：start() 之后可能立刻调用 stop()，
    // 那样会把 requestStop() 置上的 true 覆盖掉，线程就一直退不出来。
    // Worker 每次 start() 都是新建对象，m_stop 的初值由成员初始化保证。
    int attempt = 0;         // 连续失败次数（决定退避），成功打开后清 0
    bool everOpened = false; // 之前成功打开过 → 之后的成功算"重连"

    while (!m_stop.load()) {
        QString why;
        bool opened = openOnce(&why);
        if (opened)
            opened = initMmap(&why) && startStreaming(&why);

        if (opened) {
            const qint64 now = monotonicMs();
            m_meter.setDevice(m_activeDev, m_activeWidth, m_activeHeight);
            m_meter.markStreaming(now);
            // 重连/重新 STREAMON 后重新起算限帧门控：下一帧必出，不拿上一次连接的旧时刻比较
            m_gate.reset();

            if (everOpened) {
                const int okAttempt = (attempt > 0) ? attempt : 1;
                m_meter.markReconnect(); // reconnects++、attempt 清 0
                emit status(QString("reconnected %1 %2x%3 MJPG (attempt %4)")
                                .arg(m_activeDev).arg(m_activeWidth).arg(m_activeHeight)
                                .arg(okAttempt));
            } else {
                emit status(QString("video %1 %2x%3 MJPG")
                                .arg(m_activeDev).arg(m_activeWidth).arg(m_activeHeight));
            }
            everOpened = true;
            attempt = 0;
            m_meter.setAttempt(0);

            // captureLoop 只有出错（或 m_stop）才返回
            why = captureLoop();
            cleanup();
            if (m_stop.load())
                break;
            if (why.isEmpty())
                why = QStringLiteral("capture loop ended");
        } else {
            cleanup();
        }

        if (m_stop.load())
            break;

        // 打不开/掉线：进入退避重试（1s → 2s → 5s → 10s → 20s → 30s 封顶）
        const int delay = backoffDelayMs(attempt);
        ++attempt;
        m_meter.markReconnecting(monotonicMs());
        m_meter.setAttempt(attempt);
        emit status(QString("%1; retry in %2s (attempt %3 failed)")
                        .arg(why).arg(delay / 1000).arg(attempt));
        backoffWait(delay);
    }

    cleanup();
    m_meter.setState(QStringLiteral("idle"));
}

V4l2FrameSource::V4l2FrameSource(const QString &dev, int width, int height,
                                 int statsIntervalMs, int fps, QObject *parent)
    : FrameSource(parent), m_dev(dev), m_width(width), m_height(height),
      m_statsIntervalMs(statsIntervalMs), m_fps(fps)
{
}

V4l2FrameSource::~V4l2FrameSource()
{
    stop();
}

bool V4l2FrameSource::start()
{
    if (m_worker)
        return true;

    // 跨线程（采集线程 → 主线程）传 FrameStats 需要元类型注册。
    // 放在这里而不是 main()：以后别的入口（测试/别的宿主）调 start() 也不会漏。
    static const int registered = qRegisterMetaType<FrameStats>("FrameStats");
    Q_UNUSED(registered);

    m_framePending = false;
    m_worker = new V4l2Worker(m_dev, m_width, m_height, m_statsIntervalMs, m_fps);
    m_worker->setFramePending(&m_framePending);
    m_worker->moveToThread(&m_thread);

    connect(&m_thread, &QThread::started, m_worker, &V4l2Worker::run);
    connect(m_worker, &V4l2Worker::frameReady,
            this, &V4l2FrameSource::onWorkerFrame, Qt::QueuedConnection);
    connect(m_worker, &V4l2Worker::statsUpdated,
            this, &V4l2FrameSource::onWorkerStats, Qt::QueuedConnection);
    connect(m_worker, &V4l2Worker::status, this, &FrameSource::status);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);

    m_thread.start();
    return true;
}

void V4l2FrameSource::onWorkerFrame(const QByteArray &frame)
{
    emit frameReady(frame);
    // 主线程分发完成（推流已写入socket、预览已投递）后允许采集线程投递下一帧
    m_framePending = false;
}

void V4l2FrameSource::onWorkerStats(const FrameStats &stats)
{
    m_lastStats = stats;
    emit statsUpdated(stats);
}

void V4l2FrameSource::stop()
{
    if (!m_worker)
        return;

    m_worker->requestStop();
    m_thread.quit();
    if (!m_thread.wait(3000)) {
        // 采集线程可能卡在驱动 ioctl 里退不出来：
        // 若此时 QThread 带着运行中的线程被析构会直接 abort，这里兜底强制结束
        emit status("v4l2 thread stop timeout, terminate");
        m_thread.terminate();
        m_thread.wait(1000);
    }
    m_worker = nullptr;
}

