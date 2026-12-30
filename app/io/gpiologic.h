#ifndef GPIOLOGIC_H
#define GPIOLOGIC_H

#include <QByteArray>
#include <QString>
#include <QtGlobal>

// Phase 2 · GPIO 纯逻辑（sysfs 轮询；见 docs/stage0_probe.md §2 与 docs/phase2_io.md）。
//
// 说明：板上 4.9 内核的 sysfs GPIO 没有边沿中断（edge 只有 none），输入只能轮询 + 消抖；
// 真正的 export/read/write 在后续的 GpioPoller 线程里做，这里只放能宿主单测的部分。

// sysfs 路径（pin 一律是全局编号：gpiochip1 = 32..63；见 stage0_probe §2）
QString gpioExportPath();            // /sys/class/gpio/export
QString gpioUnexportPath();          // /sys/class/gpio/unexport
QString gpioValuePath(int pin);      // /sys/class/gpio/gpioN/value
QString gpioDirectionPath(int pin);  // /sys/class/gpio/gpioN/direction
QString gpioEdgePath(int pin);       // /sys/class/gpio/gpioN/edge（这版内核只有 none，仅用于探测）

// i.MX6ULL 共 6 组 GPIO：0..511（504..511 是 snvs 域）
bool isValidGpioPin(int pin);

// 解析 /sys/class/gpio/gpioN/value 的内容："0\n" -> 0，"1\n" -> 1；
// 其他文本/空串 → -1（读失败或内容不对），调用方按"本次采样作废"处理
int parseGpioValue(const QByteArray &raw);

// 电平 → 逻辑有效值：activeLow 时反转（rawLevel=0 → 逻辑 1）。
// rawLevel 不是 0/1 时返回 false，outLogical 不改。
bool gpioLogicalLevel(int rawLevel, bool activeLow, bool *outLogical);

// 输入消抖 + 边沿检测（纯逻辑 + 单调毫秒，宿主单测直接喂时间戳）。
// 用法：每次轮询 sample(逻辑电平, nowMs)；返回 true 表示稳定状态刚刚翻转（产生一次事件）。
// 第一次采样只建立初值、不产生事件（否则上电就会误报一次触发）。
class GpioDebouncer
{
public:
    explicit GpioDebouncer(int debounceMs = 0);

    bool sample(bool level, qint64 nowMs);
    bool stable() const { return m_stable; }
    bool initialized() const { return m_initialized; }
    void reset();

private:
    int m_debounceMs;
    bool m_stable = false;
    bool m_initialized = false;
    bool m_candidate = false;
    qint64 m_candidateSinceMs = -1; // -1 = 当前没有未决变化
};

#endif // GPIOLOGIC_H
