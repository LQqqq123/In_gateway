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

    // 11) 板上实测抖动：C270 的 DQBUF 间隔是 32/32/36ms 三帧一组（均值仍 30fps），
    //     降到 15fps 时 180 帧（6s）应放行 91 帧（平均 15.1fps），最大放行间隔不超过 100ms。
    //     （旧的"距上次放行 >= 66ms"门控在这里只有 10fps：0→100→200→…每 3 帧 1 帧）
    {
        FrameRateGate g(15);
        const int d[3] = {32, 32, 36};
        qint64 t = 0;
        qint64 lastAllow = -1;
        qint64 maxGap = 0;
        int allowed = 0;
        for (int i = 0; i < 180; ++i) {
            if (i > 0)
                t += d[(i - 1) % 3];
            if (g.allow(t)) {
                ++allowed;
                if (lastAllow >= 0 && t - lastAllow > maxGap)
                    maxGap = t - lastAllow;
                lastAllow = t;
            }
        }
        check(allowed == 91, QString("抖动源 30fps->15fps 放行 91/180（实际 %1）").arg(allowed));
        check(maxGap <= 100, QString("抖动源限帧后最大放行间隔 <= 100ms（实际 %1）").arg(maxGap));
        check(lastAllow == 5964, QString("抖动源最后一帧放行时刻 5964（实际 %1）").arg(lastAllow));
    }

    // 12) 同抖动模式下目标 == 源（30fps）：不能因为 32ms < 33ms 就把源丢成 20fps（应放行 178/180）
    {
        FrameRateGate g(30);
        const int d[3] = {32, 32, 36};
        qint64 t = 0;
        int allowed = 0;
        for (int i = 0; i < 180; ++i) {
            if (i > 0)
                t += d[(i - 1) % 3];
            if (g.allow(t))
                ++allowed;
        }
        check(allowed == 178, QString("抖动源 30fps->30fps 放行 178/180（实际 %1）").arg(allowed));
    }

    // 13) 同抖动模式下目标 60fps（高于源）：源只有 30fps，全部放行，不能凭空变多也不能丢
    {
        FrameRateGate g(60);
        const int d[3] = {32, 32, 36};
        qint64 t = 0;
        int allowed = 0;
        for (int i = 0; i < 180; ++i) {
            if (i > 0)
                t += d[(i - 1) % 3];
            if (g.allow(t))
                ++allowed;
        }
        check(allowed == 180, QString("抖动源 30fps->60fps 全放行 180/180（实际 %1）").arg(allowed));
    }

    // 14) 同抖动模式下目标 10fps（= 源的 1/3）：180 帧放 60 帧，间隔恒 100ms
    {
        FrameRateGate g(10);
        const int d[3] = {32, 32, 36};
        qint64 t = 0;
        qint64 lastAllow = -1;
        qint64 minGap = 1 << 30;
        qint64 maxGap = 0;
        int allowed = 0;
        for (int i = 0; i < 180; ++i) {
            if (i > 0)
                t += d[(i - 1) % 3];
            if (g.allow(t)) {
                ++allowed;
                if (lastAllow >= 0) {
                    if (t - lastAllow < minGap)
                        minGap = t - lastAllow;
                    if (t - lastAllow > maxGap)
                        maxGap = t - lastAllow;
                }
                lastAllow = t;
            }
        }
        check(allowed == 60, QString("抖动源 30fps->10fps 放行 60/180（实际 %1）").arg(allowed));
        check(minGap == 100 && maxGap == 100,
              QString("30fps->10fps 放行间隔恒 100ms（实际 %1..%2）").arg(minGap).arg(maxGap));
    }

    // 15) 源比目标慢：33ms 源（30fps）+ 60fps 目标 → 全部放行
    {
        FrameRateGate g(60);
        int allowed = 0;
        for (int i = 0; i < 60; ++i) {
            if (g.allow(i * 33))
                ++allowed;
        }
        check(allowed == 60, QString("33ms 源 + 60fps 目标全放行（实际 %1）").arg(allowed));
    }

    // 16) 长期停顿（2s 无帧）后不补发连帧：0/66 放行 → 2s 后第一帧放行、下一帧（+33）拒绝、再下一帧（+66）放行
    {
        FrameRateGate g(15);
        const qint64 ts[] = {0, 33, 66, 2000, 2033, 2066, 2100, 2133, 2166, 2199};
        const int expect[] = {1, 0, 1, 1, 0, 1, 0, 1, 0, 1};
        int bad = 0;
        for (int i = 0; i < 10; ++i) {
            if ((g.allow(ts[i]) ? 1 : 0) != expect[i])
                ++bad;
        }
        check(bad == 0, QString("停顿后恢复不补发连帧（不符合的帧数 %1）").arg(bad));
    }

    std::printf("%s (%d passed, %d failed)\n", g_fail == 0 ? "ALL PASSED" : "FAILED", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
