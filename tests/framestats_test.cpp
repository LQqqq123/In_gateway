// FrameStats / 重连退避 宿主（x86-64）单测：fps 窗口、丢帧计数、无帧判定、重连计数、行格式。
// 用假时间戳喂 FrameStatsMeter，不依赖真实摄像头/真实时钟。
// 用法：./tests/run.sh
#include "camera/framestats.h"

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

bool nearly(double a, double b, double eps = 1e-6)
{
    return (a - b < eps) && (b - a < eps);
}

} // namespace

int main()
{
    // 1. 重连退避表：1s → 2s → 5s → 10s → 20s → 30s，之后封顶 30s
    check(backoffDelayMs(0) == 1000, "backoff(0)=1s");
    check(backoffDelayMs(1) == 2000, "backoff(1)=2s");
    check(backoffDelayMs(2) == 5000, "backoff(2)=5s");
    check(backoffDelayMs(3) == 10000, "backoff(3)=10s");
    check(backoffDelayMs(4) == 20000, "backoff(4)=20s");
    check(backoffDelayMs(5) == 30000, "backoff(5)=30s");
    check(backoffDelayMs(6) == 30000, "backoff(6) 封顶 30s");
    check(backoffDelayMs(100000) == 30000, "backoff(很大) 也不溢出、仍 30s");
    check(backoffDelayMs(-5) == 1000, "backoff(负数) 按 0 处理");

    // 2. 单调时钟：只用于算差值，必须单调不回退
    {
        const qint64 a = monotonicMs();
        const qint64 b = monotonicMs();
        check(b >= a, "monotonicMs 单调不减");
        check(b - a < 5000, "monotonicMs 两次调用差值合理");
    }

    // 3. 正常 15fps：1s 窗口里 15 帧 → fps=15.0，字段都对
    {
        FrameStatsMeter m(1000);
        m.setDevice("/dev/video1", 1280, 720);
        m.markStreaming(0);
        for (int i = 0; i < 15; ++i)
            m.onFrame(i * 66, 70000, true);

        check(!m.tick(900), "窗口没到点（900ms）tick 返回 false");
        check(nearly(m.snapshot(900).fps, 0.0), "窗口没到点时 fps 还没更新");

        check(m.tick(1000), "窗口到点（1000ms）tick 返回 true");
        const FrameStats s = m.snapshot(1000);
        check(nearly(s.fps, 15.0), "fps=15.0");
        check(s.framesIn == 15, "framesIn=15");
        check(s.framesOut == 15, "framesOut=15");
        check(s.framesDropped == 0, "framesDropped=0");
        check(s.bytesLast == 70000, "bytesLast=70000");
        check(s.bytesTotal == 15ULL * 70000ULL, "bytesTotal 累加正确");
        check(s.lastFrameAgeMs == 1000 - 14 * 66, "lastFrameAgeMs 用的是最后一帧时刻");
        check(s.state == "streaming", "state=streaming");
        check(s.dev == "/dev/video1" && s.width == 1280 && s.height == 720, "设备/宽高记录正确");
        check(s.reconnects == 0 && s.attempt == 0, "首次打开不算重连");

        // 下一个窗口一帧都没有 → fps 归零
        check(m.tick(2000), "第二个窗口到点");
        check(nearly(m.snapshot(2000).fps, 0.0), "无帧窗口 fps=0");
    }

    // 4. 丢帧：emitted=false 计入 framesDropped，不计入 framesOut
    {
        FrameStatsMeter m(1000);
        m.markStreaming(0);
        m.onFrame(100, 1000, true);
        m.onFrame(200, 2000, false);
        m.onFrame(300, 3000, true);
        const FrameStats s = m.snapshot(400);
        check(s.framesIn == 3, "丢帧时 framesIn 仍计 3");
        check(s.framesOut == 2, "丢帧时 framesOut=2");
        check(s.framesDropped == 1, "framesDropped=1");
        check(s.bytesLast == 3000, "bytesLast 是最后一帧（含被丢的）");
        check(s.bytesTotal == 6000, "bytesTotal 含被丢的帧");
        m.tick(1000);
        check(nearly(m.snapshot(1000).fps, 2.0), "fps 只算 emit 出去的帧（2/1s）");
    }

    // 5. 窗口比实际间隔短：fps 按真实经过时间折算，不是简单计数
    {
        FrameStatsMeter m(1000);
        m.markStreaming(0);
        for (int i = 0; i < 16; ++i)
            m.onFrame(i * 100, 50000, true);
        check(m.tick(2000), "2000ms 时窗口到点");
        check(nearly(m.snapshot(2000).fps, 8.0), "16 帧 / 2s = 8.0fps");
    }
    // 6. 无帧超时：还没出过帧时从 STREAMON 起算，出过帧后从最后一帧起算
    {
        FrameStatsMeter m(1000);
        m.markStreaming(0);
        check(!m.stalled(4000, 5000), "STREAMON 后 4s 还没帧不算卡死");
        check(m.stalled(5001, 5000), "STREAMON 后 5s 还没帧算卡死");
        m.onFrame(1000, 1000, true);
        check(!m.stalled(5000, 5000), "有帧后 4s 不算卡死");
        check(m.stalled(6001, 5000), "有帧后 5s 无帧算卡死");
        m.markReconnecting(7000);
        check(!m.stalled(60000, 5000), "reconnecting 时不做无帧判定");
    }

    // 7. 重连：markReconnect 累加计数并清 attempt；markStreaming 重新开始算 age/fps
    {
        FrameStatsMeter m(1000);
        m.markStreaming(0);
        m.onFrame(100, 70000, true);
        m.setAttempt(3);
        check(m.snapshot(200).attempt == 3, "setAttempt 生效");

        m.markReconnecting(300);
        const FrameStats r = m.snapshot(400);
        check(r.state == "reconnecting", "掉线后 state=reconnecting");
        check(r.lastFrameAgeMs == -1, "掉线后 age=-1");
        check(nearly(r.fps, 0.0), "掉线后 fps=0");
        check(r.framesIn == 1, "掉线不清累计计数");

        m.markStreaming(1000);
        m.markReconnect();
        const FrameStats s = m.snapshot(1500);
        check(s.state == "streaming", "重新打开后 state=streaming");
        check(s.reconnects == 1, "reconnects=1（首次不算，第二次才算）");
        check(s.attempt == 0, "重连成功 attempt 清 0");
        check(s.lastFrameAgeMs == -1, "重连后先回到「还没有帧」");
        check(s.bytesLast == 0, "重连清掉上一段的 bytesLast");
        check(s.framesIn == 1, "重连不清累计计数");
    }

    // 8. windowMs=0（配置 camera.statsIntervalSec=0）：关统计，tick 永不触发但仍计数
    {
        FrameStatsMeter m(0);
        m.markStreaming(0);
        m.onFrame(100, 1000, true);
        check(!m.tick(5000), "windowMs=0 时 tick 永不返回 true");
        check(m.snapshot(5000).framesIn == 1, "windowMs=0 时计数仍在");
    }

    // 9. 行格式（日志与 /health 的字段口径）
    {
        FrameStatsMeter m(1000);
        m.setDevice("/dev/video1", 1280, 720);
        m.markStreaming(0);
        for (int i = 0; i < 15; ++i)
            m.onFrame(i * 66, 70000, true);
        m.tick(1000);
        const QString line = formatFrameStats(m.snapshot(1000));
        check(line.startsWith("stats: "), "行首 stats: ");
        check(line.contains("state=streaming"), "含 state");
        check(line.contains("fps=15.0"), "fps 保留 1 位小数");
        check(line.contains("in=15 out=15 drop=0"), "含 in/out/drop");
        check(line.contains("last=68KB"), "last 按 KB 取整（70000/1024=68）");
        check(line.contains("age=76ms"), "含 age");
        check(line.contains("dev=/dev/video1"), "含 dev");
        check(line.contains("reconnects=0 attempt=0"), "含 reconnects/attempt");

        FrameStats empty;
        const QString line2 = formatFrameStats(empty);
        check(line2.contains("age=- dev=-"), "空统计用 - 占位");
        check(line2.contains("state=unknown"), "state 为空显示 unknown");
    }

    std::printf("%s (%d passed, %d failed)\n",
                g_fail == 0 ? "ALL PASSED" : "FAILED", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

