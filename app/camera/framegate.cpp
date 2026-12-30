#include "framegate.h"

FrameRateGate::FrameRateGate(int fps)
    : m_fps(fps > 0 ? fps : 0)
{
}

int FrameRateGate::intervalMs() const
{
    if (m_fps <= 0)
        return 0;
    // 向下取整：15fps -> 66ms，30fps -> 33ms，60fps -> 16ms。
    // 取整必须向下：30fps 的源（帧间隔 33ms）降到 15fps 时，66ms 才能刚好"隔一帧放一帧"；
    // 若向上取整成 67ms，33ms 的均匀帧会变成每 3 帧才放 1 帧（实际只有 10fps）。
    // 代价是实际速率略高于配置值（15.15 而不是 15.0），可接受。
    return 1000 / m_fps > 0 ? 1000 / m_fps : 1;
}

bool FrameRateGate::allow(qint64 nowMs)
{
    if (m_fps <= 0)
        return true;

    const qint64 iv = intervalMs();
    if (m_nextMs < 0) {
        // 首帧必出，并据此排下第一拍
        m_nextMs = nowMs + iv;
        return true;
    }

    if (nowMs < m_nextMs)
        return false;

    // 按理想节拍推进 m_nextMs（而不是记"上次放行时刻 + 间隔"）：
    // 板上实测 C270 帧间隔 32/32/36ms 抖动。若按"距上次放行 >= 66"判断：0 放行后 32/64 拒、100 放、
    // 132/164 拒、200 放……每 3 帧放 1 帧（10fps）。按时刻表：0 放（下一拍 66）、32/64 拒、100 放并把
    // 下一拍排到 132（= 66+66，不是 100+66），于是 132 也在拍点上被放 → 之后稳定每 2 帧放 1 帧（15fps）。
    // 只有落后达到 2 个间隔（长时间无帧/卡顿后）才把下一拍对齐到 now，避免把积压节拍补发成连帧。
    if (nowMs - m_nextMs >= 2 * iv)
        m_nextMs = nowMs + iv;
    else
        m_nextMs += iv;
    return true;
}

void FrameRateGate::reset()
{
    m_nextMs = -1;
}
