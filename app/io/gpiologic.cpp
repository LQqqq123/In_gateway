#include "gpiologic.h"

QString gpioExportPath()
{
    return QStringLiteral("/sys/class/gpio/export");
}

QString gpioUnexportPath()
{
    return QStringLiteral("/sys/class/gpio/unexport");
}

QString gpioValuePath(int pin)
{
    return QStringLiteral("/sys/class/gpio/gpio%1/value").arg(pin);
}

QString gpioDirectionPath(int pin)
{
    return QStringLiteral("/sys/class/gpio/gpio%1/direction").arg(pin);
}

QString gpioEdgePath(int pin)
{
    return QStringLiteral("/sys/class/gpio/gpio%1/edge").arg(pin);
}

bool isValidGpioPin(int pin)
{
    return pin >= 0 && pin <= 511;
}

int parseGpioValue(const QByteArray &raw)
{
    // sysfs 读出来带换行（"0\n"），有些内核会多给空格；只接受去空白后恰好一个 0/1 的输入
    const QByteArray t = raw.trimmed();
    if (t == "0")
        return 0;
    if (t == "1")
        return 1;
    return -1;
}

bool gpioLogicalLevel(int rawLevel, bool activeLow, bool *outLogical)
{
    if (rawLevel != 0 && rawLevel != 1)
        return false;
    if (outLogical)
        *outLogical = activeLow ? (rawLevel == 0) : (rawLevel == 1);
    return true;
}

GpioDebouncer::GpioDebouncer(int debounceMs)
    : m_debounceMs(debounceMs > 0 ? debounceMs : 0)
{
}

void GpioDebouncer::reset()
{
    m_stable = false;
    m_initialized = false;
    m_candidate = false;
    m_candidateSinceMs = -1;
}

bool GpioDebouncer::sample(bool level, qint64 nowMs)
{
    // 第一次采样只建立初值：上电/刚重连时电平是什么就认什么，不当作一次触发
    if (!m_initialized) {
        m_initialized = true;
        m_stable = level;
        m_candidate = level;
        m_candidateSinceMs = -1;
        return false;
    }

    // 回到当前稳定值：之前的未决变化是抖动，作废
    if (level == m_stable) {
        m_candidate = level;
        m_candidateSinceMs = -1;
        return false;
    }

    // debounceMs=0：不做消抖，电平一变立刻算稳定变化
    if (m_debounceMs == 0) {
        m_stable = level;
        m_candidate = level;
        m_candidateSinceMs = -1;
        return true;
    }

    // 新的未决变化：从此刻重新计时（boolean 域里 candidate 必然是 !stable，换方向会先走上面的"回到稳定值"）
    if (m_candidateSinceMs < 0) {
        m_candidate = level;
        m_candidateSinceMs = nowMs;
        return false;
    }

    if (nowMs - m_candidateSinceMs >= m_debounceMs) {
        m_stable = level;
        m_candidateSinceMs = -1;
        return true;
    }
    return false;
}
