// camera.fps 限帧门控（FrameRateGate）宿主（x86-64）单测：
// 间隔取整 / 不限帧 / 首帧必出 / 边界 / 拒绝不刷新时间戳 / reset / 30fps→15fps 稳态节奏。
// 用法：./tests/run.sh
#include "camera/framegate.h"

#include <QString>
#include <cstdio>

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool ok, const QString &what)
{
    if (ok) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("FAIL: %s\n", qPrintable(what));
    }
}

} // namespace

int main()
{
    // 1) 间隔：向下取整（15 -> 66 才能对 33ms 的源做到隔一帧放一帧）
    {
        check(FrameRateGate(15).intervalMs() == 66, "15fps -> 66ms");
        check(FrameRateGate(30).intervalMs() == 33, "30fps -> 33ms");
        check(FrameRateGate(60).intervalMs() == 16, "60fps -> 16ms");
        check(FrameRateGate(7).intervalMs() == 142, "7fps -> 142ms");
        check(FrameRateGate(1).intervalMs() == 1000, "1fps -> 1000ms");
        check(FrameRateGate(1001).intervalMs() == 1, "超高频也至少 1ms（不会除出 0）");
        check(FrameRateGate(15).fps() == 15, "fps() 回读");
    }

    // 2) 不限帧：fps <= 0 全放行，间隔 0
    {
        FrameRateGate g0(0);
        check(g0.intervalMs() == 0, "fps=0 间隔为 0");
        check(g0.fps() == 0, "fps=0 回读 0");
        check(g0.allow(0) && g0.allow(0) && g0.allow(0), "fps=0 同一时刻连放 3 帧");

        FrameRateGate gn(-5);
        check(gn.fps() == 0 && gn.intervalMs() == 0, "负 fps 当作不限帧");
        check(gn.allow(12345), "负 fps 放行");
    }

    // 3) 首帧必出（不管时间戳是几）
    {
        FrameRateGate g(15);
        check(g.allow(0), "首帧 t=0 放行");
        FrameRateGate g2(15);
        check(g2.allow(999999), "首帧 t=999999 放行");
    }

    // 4) 边界：刚好到间隔才放行
    {
        FrameRateGate g(15); // 66ms
        check(g.allow(1000), "t=1000 首帧");
        check(!g.allow(1033), "t=1033（+33）拒绝");
        check(!g.allow(1065), "t=1065（+65）拒绝");
        check(g.allow(1066), "t=1066（+66）放行");
    }

    // 5) 被拒绝的帧不刷新上次放行时刻
    {
        FrameRateGate g(15);
        check(g.allow(0), "t=0 放行");
        check(!g.allow(50), "t=50 拒绝");
        check(!g.allow(60), "t=60 拒绝");
        check(g.allow(66), "t=66 仍以 t=0 为基准放行（不是 50+66=116）");
        check(!g.allow(100), "t=100（距 66 仅 34）拒绝");
        check(g.allow(132), "t=132 放行");
    }

    // 6) reset()：重连后下一帧必出，不跟上一次的旧时间戳比
    {
        FrameRateGate g(15);
        check(g.allow(0), "reset 前 t=0 放行");
        check(!g.allow(30), "reset 前 t=30 拒绝");
        g.reset();
        check(g.allow(30), "reset 后 t=30 立即放行");
        check(!g.allow(60), "reset 后仍按新基准限帧（+30 拒绝）");
        check(g.allow(96), "reset 后 t=96（+66）放行");
    }

    // 7) 稳态节奏：30fps 源（33ms 间隔）降到 15fps → 60 帧里放行 30 帧
    {
        FrameRateGate g(15);
        int allowed = 0;
        int denied = 0;
        for (int i = 0; i < 60; ++i) {
            if (g.allow(i * 33))
                ++allowed;
            else
                ++denied;
        }
        check(allowed == 30, QString("30fps->15fps 放行 30/60（实际 %1）").arg(allowed));
        check(denied == 30, QString("放弃 30/60（实际 %1）").arg(denied));
    }

    // 8) 不限帧时 30fps 源 60 帧全放行
    {
        FrameRateGate g(0);
        int allowed = 0;
        for (int i = 0; i < 60; ++i) {
            if (g.allow(i * 33))
                ++allowed;
        }
        check(allowed == 60, "不限帧 30fps 全放行");
    }

    // 9) 同帧率（30fps 源 + 30fps 目标，33ms 间隔）全部放行，不受取整影响
    {
        FrameRateGate g(30);
        int allowed = 0;
        for (int i = 0; i < 60; ++i) {
            if (g.allow(i * 33))
                ++allowed;
        }
        check(allowed == 60, QString("30fps 同率全放行（实际 %1）").arg(allowed));
    }

    // 10) 时间戳回退（理论上不会发生，防呆）：不崩、不给负间隔乱放行
    {
        FrameRateGate g(15);
        check(g.allow(1000), "t=1000 放行");
        check(!g.allow(500), "回退时间戳拒绝（差值为负 < 66）");
        check(g.allow(1066), "恢复正常时间轴后放行");
    }

    std::printf("%s (%d passed, %d failed)\n", g_fail == 0 ? "ALL PASSED" : "FAILED", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
