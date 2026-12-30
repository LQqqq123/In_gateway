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
    if (m_lastMs < 0 || (nowMs - m_lastMs) >= intervalMs()) {
        m_lastMs = nowMs;
        return true;
    }
    return false;
}

void FrameRateGate::reset()
{
    m_lastMs = -1;
}
