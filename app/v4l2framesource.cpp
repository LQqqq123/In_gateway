#include "v4l2framesource.h"

#include <QByteArray>
#include <QString>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static int xioctl(int fd, unsigned long req, void *arg)
{
    int r;
    do {
        r = ioctl(fd, req, arg);
    } while (r == -1 && errno == EINTR);
    return r;
}

V4l2Worker::V4l2Worker(const QString &dev, int width, int height)
    : m_dev(dev), m_width(width), m_height(height)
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

bool V4l2Worker::openDevice()
{
    m_fd = open(m_dev.toLocal8Bit().constData(), O_RDWR | O_NONBLOCK, 0);
    if (m_fd < 0) {
        emit status(QString("open %1 failed: %2")
                    .arg(m_dev).arg(strerror(errno)));
        return false;
    }

    v4l2_capability cap;
    memset(&cap, 0, sizeof(cap));
    if (xioctl(m_fd, VIDIOC_QUERYCAP, &cap) < 0) {
        emit status("VIDIOC_QUERYCAP failed");
        return false;
    }

    // 驱动声明了 V4L2_CAP_DEVICE_CAPS 时，capabilities 只表示“整个设备”的能力，
    // 当前这个节点能做什么必须看 device_caps，否则多节点设备（如 mxc_v4l2 + csi）
    // 会被误判成不支持采集/流式。
    const quint32 caps = (cap.capabilities & V4L2_CAP_DEVICE_CAPS)
                             ? cap.device_caps
                             : cap.capabilities;
    if (!(caps & V4L2_CAP_VIDEO_CAPTURE)) {
        emit status("not a video capture device");
        return false;
    }
    if (!(caps & V4L2_CAP_STREAMING)) {
        emit status("device does not support streaming");
        return false;
    }
    return true;
}

bool V4l2Worker::setFormat()
{
    v4l2_format fmt;
    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = static_cast<unsigned int>(m_width);
    fmt.fmt.pix.height = static_cast<unsigned int>(m_height);
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_MJPEG;
    fmt.fmt.pix.field = V4L2_FIELD_ANY;

    if (xioctl(m_fd, VIDIOC_S_FMT, &fmt) < 0) {
        emit status("VIDIOC_S_FMT failed");
        return false;
    }

    memset(&fmt, 0, sizeof(fmt));
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(m_fd, VIDIOC_G_FMT, &fmt) < 0) {
        emit status("VIDIOC_G_FMT failed");
        return false;
    }

    if (fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_MJPEG) {
        // QString::arg 不支持 printf 的 %.4s，需要自己截出 FourCC 的 4 个字符
        emit status(QString("driver format is not MJPG: %1")
                    .arg(QString::fromLatin1(
                        reinterpret_cast<const char *>(&fmt.fmt.pix.pixelformat), 4)));
        return false;
    }

    emit status(QString("video %1 %2x%3 MJPG")
                .arg(m_dev).arg(fmt.fmt.pix.width).arg(fmt.fmt.pix.height));
    return true;
}

bool V4l2Worker::initMmap()
{
    v4l2_requestbuffers req;
    memset(&req, 0, sizeof(req));
    req.count = 4;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;

    if (xioctl(m_fd, VIDIOC_REQBUFS, &req) < 0) {
        emit status("VIDIOC_REQBUFS failed");
        return false;
    }
    if (req.count < 2) {
        emit status("insufficient buffers");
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
            emit status("VIDIOC_QUERYBUF failed");
            return false;
        }

        m_buffers[i].length = buf.length;
        // buf.m.offset 是 __u32，mmap 的偏移量是 off_t(带符号)，必须显式转换
        m_buffers[i].start = mmap(nullptr, buf.length,
                                  PROT_READ | PROT_WRITE,
                                  MAP_SHARED, m_fd,
                                  static_cast<off_t>(buf.m.offset));
        if (m_buffers[i].start == MAP_FAILED) {
            emit status("mmap failed");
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
            emit status("VIDIOC_QBUF failed");
            return false;
        }
    }
    return true;
}

void V4l2Worker::cleanup()
{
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

void V4l2Worker::run()
{
    // 这里不能写 m_stop = false：start() 之后可能立刻调用 stop()，
    // 那样会把 requestStop() 置上的 true 覆盖掉，线程就一直退不出来。
    // Worker 每次 start() 都是新建对象，m_stop 的初值由成员初始化保证。
    if (!openDevice() || !setFormat() || !initMmap()) {
        cleanup();
        return;
    }

    v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (xioctl(m_fd, VIDIOC_STREAMON, &type) < 0) {
        emit status("VIDIOC_STREAMON failed");
        cleanup();
        return;
    }

    pollfd pfd;
    pfd.fd = m_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;

    while (!m_stop.load()) {
        pfd.revents = 0; // 不清零会把上一轮的事件误当成本轮结果
        int r = poll(&pfd, 1, 200);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            emit status("poll failed");
            break;
        }
        if (r == 0)
            continue;

        // 设备被拔掉/驱动出错：poll 会立刻返回且一直在 revents 里报错，
        // 不在这里 break 就会空转刷 CPU（而且 DQBUF 的结果也不可信）
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            emit status("camera device error or hangup");
            break;
        }

        v4l2_buffer buf;
        memset(&buf, 0, sizeof(buf));
        buf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        buf.memory = V4L2_MEMORY_MMAP;

        if (xioctl(m_fd, VIDIOC_DQBUF, &buf) < 0) {
            if (errno == EAGAIN)
                continue;
            emit status("VIDIOC_DQBUF failed");
            break;
        }

        if (buf.bytesused > 0 && buf.index < m_bufCount) {
            bool shouldEmit = !m_framePending || !m_framePending->exchange(true);
            if (shouldEmit) {
                QByteArray frame(static_cast<const char *>(m_buffers[buf.index].start),
                                 static_cast<int>(buf.bytesused));
                emit frameReady(frame);
            }
        }

        if (xioctl(m_fd, VIDIOC_QBUF, &buf) < 0) {
            emit status("VIDIOC_QBUF failed");
            break;
        }
    }

    cleanup();
}

V4l2FrameSource::V4l2FrameSource(const QString &dev, int width, int height, QObject *parent)
    : FrameSource(parent), m_dev(dev), m_width(width), m_height(height)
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

    m_framePending = false;
    m_worker = new V4l2Worker(m_dev, m_width, m_height);
    m_worker->setFramePending(&m_framePending);
    m_worker->moveToThread(&m_thread);

    connect(&m_thread, &QThread::started, m_worker, &V4l2Worker::run);
    connect(m_worker, &V4l2Worker::frameReady,
            this, &V4l2FrameSource::onWorkerFrame, Qt::QueuedConnection);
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
