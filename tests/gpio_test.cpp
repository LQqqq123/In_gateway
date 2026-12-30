// Phase 2 GPIO 纯逻辑（gpiologic）宿主（x86-64）单测：
// sysfs 路径 / pin 范围 / value 解析 / active-low 翻转 / 消抖+边沿。
// 用法：./tests/run.sh
#include "io/gpiologic.h"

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
    // 1) sysfs 路径（全局编号；chip1 = 32..63）
    check(gpioExportPath() == "/sys/class/gpio/export", "export 路径");
    check(gpioUnexportPath() == "/sys/class/gpio/unexport", "unexport 路径");
    check(gpioValuePath(32) == "/sys/class/gpio/gpio32/value", "gpio32 value 路径");
    check(gpioDirectionPath(63) == "/sys/class/gpio/gpio63/direction", "gpio63 direction 路径");
    check(gpioEdgePath(32) == "/sys/class/gpio/gpio32/edge", "gpio32 edge 路径");

    // 2) pin 范围：i.MX6ULL 0..511
    check(isValidGpioPin(0), "pin 0 合法");
    check(isValidGpioPin(32), "pin 32 合法（chip1 起点）");
    check(isValidGpioPin(63), "pin 63 合法（chip1 终点）");
    check(isValidGpioPin(511), "pin 511 合法（snvs 末尾）");
    check(!isValidGpioPin(-1), "pin -1 非法");
    check(!isValidGpioPin(512), "pin 512 非法");

    // 3) parseGpioValue：只认去空白后的 0/1
    check(parseGpioValue("0\n") == 0, "\"0\\n\" -> 0");
    check(parseGpioValue("1\n") == 1, "\"1\\n\" -> 1");
    check(parseGpioValue("1") == 1, "\"1\" -> 1");
    check(parseGpioValue(" 0 \r\n") == 0, "带空格/CRLF 的 0");
    check(parseGpioValue("2\n") == -1, "非法值 2");
    check(parseGpioValue("10\n") == -1, "非法值 10");
    check(parseGpioValue("") == -1, "空内容");
    check(parseGpioValue("\n") == -1, "只有换行");
    check(parseGpioValue("x") == -1, "乱码");

    // 4) gpioLogicalLevel：activeLow 翻转
    {
        bool v = false;
        check(gpioLogicalLevel(1, false, &v) && v, "高有效 1 -> 逻辑 1");
        check(gpioLogicalLevel(0, false, &v) && !v, "高有效 0 -> 逻辑 0");
        check(gpioLogicalLevel(0, true, &v) && v, "低有效 0 -> 逻辑 1（按下/触发）");
        check(gpioLogicalLevel(1, true, &v) && !v, "低有效 1 -> 逻辑 0（释放）");
        v = true;
        check(!gpioLogicalLevel(2, false, &v) && v, "非法电平返回 false 且不改输出");
        check(!gpioLogicalLevel(-1, true, &v) && v, "负电平返回 false 且不改输出");
        check(gpioLogicalLevel(1, false, nullptr), "out 可为空");
    }

    // 5) 消抖器：第一次采样只建初值，不产生事件
    {
        GpioDebouncer d(50);
        check(!d.initialized(), "初始未初始化");
        check(!d.sample(false, 0), "首次采样不产生事件");
        check(d.initialized() && !d.stable(), "首次采样建立 stable=false");
        check(!d.sample(false, 1000), "稳定值不变不产生事件");
    }

    // 6) debounceMs=0：电平一变立刻上报
    {
        GpioDebouncer d(0);
        check(!d.sample(false, 0), "d=0 首次采样");
        check(d.sample(true, 0), "d=0 变化立刻上报（同一时刻）");
        check(d.stable(), "d=0 stable 已变 true");
        check(!d.sample(true, 1), "d=0 不变不重复上报");
        check(d.sample(false, 2), "d=0 变回也立刻上报");
    }

    // 7) 消抖窗口：连续保持 debounceMs 才算稳定变化，只上报一次
    {
        GpioDebouncer d(50);
        check(!d.sample(false, 0), "初始 low");
        check(!d.sample(true, 10), "t=10 候选开始，不上报");
        check(!d.sample(true, 59), "t=59（保持 49ms）仍不上报");
        check(d.sample(true, 60), "t=60（保持 50ms）上报一次");
        check(d.stable(), "上报后 stable=true");
        check(!d.sample(true, 200), "之后保持稳定不再上报");
    }

    // 8) 抖动（在消抖窗口内弹回）不产生事件，并重新计时
    {
        GpioDebouncer d(50);
        check(!d.sample(false, 0), "初始 low");
        check(!d.sample(true, 10), "t=10 候选 high");
        check(!d.sample(false, 30), "t=30 弹回 low，候选作废");
        check(!d.sample(true, 40), "t=40 重新候选 high（从 40 计时）");
        check(!d.sample(true, 89), "t=89（保持 49ms）不上报");
        check(d.sample(true, 90), "t=90（保持 50ms）上报");
        check(d.stable(), "抖动后最终稳定为 high");
    }

    // 9) 高电平保持很久再变化：同样走消抖
    {
        GpioDebouncer d(20);
        check(!d.sample(true, 0), "初始 high");
        check(!d.sample(false, 5), "t=5 候选 low");
        check(d.sample(false, 25), "t=25 上报下降沿");
        check(!d.stable(), "stable=false");
    }

    // 10) reset：清掉初值，重新采样又不产生事件
    {
        GpioDebouncer d(50);
        check(!d.sample(true, 0), "初始 high");
        d.reset();
        check(!d.initialized(), "reset 后回到未初始化");
        check(!d.sample(false, 1000), "reset 后首次采样不产生事件");
        check(!d.stable(), "reset 后用新电平建初值");
    }

    // 11) 负 debounceMs 当 0 处理；过大值不崩
    {
        GpioDebouncer d(-100);
        check(!d.sample(false, 0), "负 debounce 初始");
        check(d.sample(true, 1), "负 debounce 当 0（立刻上报）");
        GpioDebouncer big(5000);
        check(!big.sample(false, 0), "debounce=5000 初始");
        check(!big.sample(true, 1), "debounce=5000 未到不上报");
        check(!big.sample(true, 5000), "差 4999ms 不上报");
        check(big.sample(true, 5001), "差 5000ms 上报");
    }

    std::printf("%s (%d passed, %d failed)\n", g_fail == 0 ? "ALL PASSED" : "FAILED", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
