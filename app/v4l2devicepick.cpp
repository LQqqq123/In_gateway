#include "v4l2devicepick.h"

#include <linux/videodev2.h>

namespace {
const int kScanFirstIndex = 0; // 扫描 /dev/video0 .. /dev/video9
const int kScanLastIndex  = 9;
} // namespace

QStringList candidateCaptureDevices(const QString &preferred)
{
    QStringList out;
    const QString p = preferred.trimmed();
    if (!p.isEmpty())
        out << p;

    for (int i = kScanFirstIndex; i <= kScanLastIndex; ++i) {
        const QString dev = QStringLiteral("/dev/video%1").arg(i);
        if (!out.contains(dev))
            out << dev;
    }
    return out;
}

bool isCaptureCaps(quint32 caps)
{
    return (caps & static_cast<quint32>(V4L2_CAP_VIDEO_CAPTURE)) != 0
        && (caps & static_cast<quint32>(V4L2_CAP_STREAMING)) != 0;
}
