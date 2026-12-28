#include "framestats.h"

#include <QElapsedTimer>

namespace {

// 退避表（毫秒）：第一次失败等 1s，之后 2/5/10/20s，到 30s 封顶。
// 这么慢的起点是为了"拔掉相机再插回"的场景：几秒内插回很快恢复，又不会刷屏。
const int kBackoffMs[] = { 1000, 2000, 5000, 10000, 20000, 30000 };

} // namespace

qint64 monotonicMs()
{
    // 静态 QElapsedTimer 的起点是首次调用时刻，只用于算"差了多少"，不需要绝对纪元。
    static QElapsedTimer t;
    if (!t.isValid())
        t.start();
    return t.elapsed();
}

int backoffDelayMs(int attempt)
{
    if (attempt < 0)
        attempt = 0;
    const int n = static_cast<int>(sizeof(kBackoffMs) / sizeof(kBackoffMs[0]));
    return attempt < n ? kBackoffMs[attempt] : kBackoffMs[n - 1];
}

QString formatFrameStats(const FrameStats &s)
{
    const QString age = (s.lastFrameAgeMs < 0) ? QStringLiteral("-")
                                               : QStringLiteral("%1ms").arg(s.lastFrameAgeMs);
    return QStringLiteral("stats: state=%1 fps=%2 in=%3 out=%4 drop=%5 last=%6KB age=%7 dev=%8 reconnects=%9 attempt=%10")
        .arg(s.state.isEmpty() ? QStringLiteral("unknown") : s.state)
        .arg(s.fps, 0, 'f', 1)
        .arg(s.framesIn)
        .arg(s.framesOut)
        .arg(s.framesDropped)
        .arg(s.bytesLast / 1024)
        .arg(age)
        .arg(s.dev.isEmpty() ? QStringLiteral("-") : s.dev)
        .arg(s.reconnects)
        .arg(s.attempt);
}

FrameStatsMeter::FrameStatsMeter(int windowMs)
    : m_windowMs(windowMs)
{
    m_s.state = QStringLiteral("idle");
}

void FrameStatsMeter::setDevice(const QString &dev, int width, int height)
{
    m_s.dev = dev;
    m_s.width = width;
    m_s.height = height;
}

void FrameStatsMeter::setState(const QString &state)
{
    m_s.state = state;
}

void FrameStatsMeter::setAttempt(int attempt)
{
    m_s.attempt = attempt;
}

void FrameStatsMeter::markStreaming(qint64 nowMs)
{
    m_s.state = QStringLiteral("streaming");
    // 每次 STREAMON 后都从"还没有帧"重新开始算：否则重连后 age 会沿着上一次的旧帧一直涨
    m_s.lastFrameMs = -1;
    m_s.fps = 0.0;
    m_s.bytesLast = 0;
    m_windowOut = 0;
    m_windowStartMs = nowMs;
    m_streamStartMs = nowMs;
}

void FrameStatsMeter::markReconnecting(qint64 nowMs)
{
    m_s.state = QStringLiteral("reconnecting");
    m_s.lastFrameMs = -1;
    m_s.fps = 0.0;
    m_windowOut = 0;
    m_windowStartMs = nowMs;
    m_streamStartMs = -1;
}

void FrameStatsMeter::markReconnect()
{
    ++m_s.reconnects;
    m_s.attempt = 0;
}

void FrameStatsMeter::onFrame(qint64 nowMs, quint32 bytes, bool emitted)
{
    ++m_s.framesIn;
    m_s.bytesTotal += bytes;
    m_s.bytesLast = bytes;
    m_s.lastFrameMs = nowMs;
    if (emitted) {
        ++m_s.framesOut;
        ++m_windowOut;
    } else {
        ++m_s.framesDropped;
    }
    if (m_windowStartMs < 0)
        m_windowStartMs = nowMs;
}

bool FrameStatsMeter::tick(qint64 nowMs)
{
    if (m_windowMs <= 0)
        return false;
    if (m_windowStartMs < 0) {
        m_windowStartMs = nowMs;
        return false;
    }
    const qint64 elapsed = nowMs - m_windowStartMs;
    if (elapsed < m_windowMs)
        return false;

    m_s.fps = (elapsed > 0) ? (m_windowOut * 1000.0 / static_cast<double>(elapsed)) : 0.0;
    m_windowOut = 0;
    m_windowStartMs = nowMs;
    return true;
}

bool FrameStatsMeter::stalled(qint64 nowMs, qint64 stallMs) const
{
    // 还没有帧时从 STREAMON 起算：相机打开成功但驱动一帧都不给，同样算卡死
    const qint64 base = (m_s.lastFrameMs >= 0) ? m_s.lastFrameMs : m_streamStartMs;
    return base >= 0 && (nowMs - base) > stallMs;
}

FrameStats FrameStatsMeter::snapshot(qint64 nowMs) const
{
    FrameStats out = m_s;
    out.lastFrameAgeMs = (m_s.lastFrameMs >= 0) ? (nowMs - m_s.lastFrameMs) : -1;
    return out;
}
