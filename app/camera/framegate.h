#ifndef FRAMEGATE_H
#define FRAMEGATE_H

#include <QtGlobal>

// camera.fps 限帧（Phase 1 收尾，设计见 docs/phase1_fps.md）。
//
// 背景：C270 实出 30fps，`VIDIOC_S_PARM` 不保证把 UVC 帧率压下来（板端实测配置 15 仍出 30），
// 所以在采集线程里按目标帧率门控：不到间隔的帧 DQBUF 后照样 QBUF 归还驱动，只是不 emit
// frameReady（计入 framesDropped），被放行的帧计入 framesOut，`stats.fps` 因此是"出帧速率"。
//
// 纯逻辑 + 单调毫秒（不碰墙钟、不依赖 Qt 定时器），宿主单测直接喂时间戳。
class FrameRateGate
{
public:
    // fps <= 0 表示不限帧（全部放行）
    explicit FrameRateGate(int fps = 0);

    int fps() const { return m_fps; }

    // 目标间隔（毫秒，向下取整，>= 1；见 .cpp 里为什么不能向上取整）；0 = 不限帧
    int intervalMs() const;

    // 这一帧（nowMs，单调毫秒）是否放行；放行时记下时间戳
    bool allow(qint64 nowMs);

    // 重新 STREAMON / 重连后调用：下一帧必出（不与上一次的旧时间戳比较）
    void reset();

private:
    int m_fps = 0;
    qint64 m_lastMs = -1; // 上次放行时刻；-1 = 还没有放行过
};

#endif // FRAMEGATE_H
