#ifndef V4L2DEVICEPICK_H
#define V4L2DEVICEPICK_H

#include <QString>
#include <QStringList>
#include <QtGlobal>

// Phase 1 · 2.4 相机掉线重连用到的两个纯逻辑函数（抽出来是为了能在宿主单测）。
// 真正"这个节点能不能用"必须 ioctl 才知道，那段在 v4l2framesource.cpp 的 tryDevice()。

// 采集节点候选顺序：配置里写的 camera.device 排第一，后面补 /dev/video0 ~ /dev/video9（跳过重复项）。
// 不写死 /dev/video1 的理由见 docs/stage0_probe.md 1.2：节点号取决于枚举顺序，
// 换 USB 口/接第二台相机都会变；拔掉时还会出现"video0 还在、video1 没了"的瞬时状态。
QStringList candidateCaptureDevices(const QString &preferred);

// 能力判定：必须同时支持 VIDEO_CAPTURE 与 STREAMING。
// UVC 相机的 metadata 节点（只有 META_CAPTURE）和纯输出节点都会在这里被挡掉，
// 免得 S_FMT 失败之后还得靠错误码猜。
bool isCaptureCaps(quint32 caps);

#endif // V4L2DEVICEPICK_H
