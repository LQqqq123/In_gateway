// 设备探测纯逻辑宿主单测：候选节点顺序 + QUERYCAP 能力判定。
// 真正的 ioctl 探测（S_FMT/G_FMT 回读 MJPG）在板子上才跑得到，见 docs/phase1_reconnect_stats.md。
// 用法：./tests/run.sh
#include "camera/v4l2devicepick.h"

#include <linux/videodev2.h>

#include <QString>
#include <QStringList>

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

int countOf(const QStringList &list, const QString &v)
{
    int n = 0;
    for (const QString &s : list)
        if (s == v)
            ++n;
    return n;
}

} // namespace

int main()
{
    // 1. 首选 /dev/video1：排第一，后面补齐 /dev/video0..9（不重复）
    {
        const QStringList c = candidateCaptureDevices("/dev/video1");
        check(c.size() == 10, "候选 10 个（首选 video1 + 去重后剩下的 9 个）");
        check(c.first() == "/dev/video1", "配置的节点排第一");
        check(c.at(1) == "/dev/video0", "紧跟其后的补扫从 video0 开始");
        check(c.at(2) == "/dev/video2", "重复的 video1 不再出现");
        check(c.last() == "/dev/video9", "扫到 video9 为止");
        check(countOf(c, "/dev/video1") == 1, "首选节点不重复");
        check(countOf(c, "/dev/video0") == 1 && countOf(c, "/dev/video9") == 1, "每个节点只出现一次");
    }

    // 2. 没配节点（空串）：就是 /dev/video0..9 十个
    {
        const QStringList c = candidateCaptureDevices(QString());
        check(c.size() == 10, "空首选 → 10 个候选");
        check(c.first() == "/dev/video0", "空首选时 video0 排第一");
        check(c.last() == "/dev/video9", "空首选时 video9 排最后");
    }

    // 3. 首选 /dev/video12（不在 0..9 里）：仍然排第一，扫描范围不变
    {
        const QStringList c = candidateCaptureDevices("/dev/video12");
        check(c.size() == 11, "video12 首选仍 11 个");
        check(c.first() == "/dev/video12", "video12 排第一");
        check(countOf(c, "/dev/video12") == 1, "video12 只出现一次");
        check(countOf(c, "/dev/video0") == 1, "扫描仍覆盖 video0");
    }

    // 4. 首尾空白要去掉（配置文件里手写容易带空格）
    {
        const QStringList c = candidateCaptureDevices("  /dev/video3 \t");
        check(c.first() == "/dev/video3", "首选去空白后匹配");
        check(c.size() == 10, "带空白的首选仍 10 个");
        check(countOf(c, "/dev/video3") == 1, "去空白后与扫描项去重");
    }

    // 5. 首选就是 video0：不重复
    {
        const QStringList c = candidateCaptureDevices("/dev/video0");
        check(c.size() == 10, "首选 video0 → 10 个候选");
        check(c.first() == "/dev/video0", "video0 排第一");
        check(countOf(c, "/dev/video0") == 1, "video0 不重复");
    }

    // 6. isCaptureCaps：必须同时有 VIDEO_CAPTURE 和 STREAMING（UVC 的 metadata 节点只有 META_CAPTURE）
    check(isCaptureCaps(V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING), "capture+streaming → 可用");
    check(!isCaptureCaps(V4L2_CAP_VIDEO_CAPTURE), "只有 capture（无 streaming）→ 不可用");
    check(!isCaptureCaps(V4L2_CAP_STREAMING), "只有 streaming → 不可用");
    check(!isCaptureCaps(0), "无能力位 → 不可用");
    check(!isCaptureCaps(V4L2_CAP_META_CAPTURE | V4L2_CAP_STREAMING), "metadata 节点 → 不可用");
    check(!isCaptureCaps(V4L2_CAP_VIDEO_OUTPUT | V4L2_CAP_STREAMING), "输出节点 → 不可用");
    check(isCaptureCaps(V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING | V4L2_CAP_DEVICE_CAPS),
          "带 DEVICE_CAPS 标志位不影响判定");
    check(isCaptureCaps(V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_VIDEO_OVERLAY | V4L2_CAP_STREAMING
                        | V4L2_CAP_EXT_PIX_FORMAT),
          "带其它附加能力位仍可用");

    std::printf("%s (%d passed, %d failed)\n",
                g_fail == 0 ? "ALL PASSED" : "FAILED", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
