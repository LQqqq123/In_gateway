#include "gpiopoller.h"

#include "core/logger.h"

#include <QMutexLocker>
#include <QStringList>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

namespace {

// 线程内的单调时钟（只用差值；不依赖墙钟，板上 RTC 是 1970 也不受影响）
qint64 nowMs()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<qint64>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

QString errnoText(int e)
{
    return QString::fromLocal8Bit(strerror(e));
}

// 周期等待：20ms 一片，可被 requestStop() 及时打断（pollIntervalMs 最小 50ms）
void waitInterruptible(int totalMs, const std::atomic<bool> &stop)
{
    for (int waited = 0; waited < totalMs && !stop.load(); waited += 20)
        ::usleep(static_cast<useconds_t>(qMin(20, totalMs - waited) * 1000));
}

// 逻辑有效 → 引脚电平：activeLow 时反相（见 gpiologic.h）
int rawLevelFor(bool logical, bool activeLow)
{
    return activeLow ? (logical ? 0 : 1) : (logical ? 1 : 0);
}

} // namespace

// ---- SysfsGpioBackend ----

SysfsGpioBackend::SysfsGpioBackend(const QString &root)
    : m_root(root)
{
}

SysfsGpioBackend::~SysfsGpioBackend()
{
    // 析构不自动 unexport：线程正常停止时 run() 按 pin 调 release()
}

bool SysfsGpioBackend::writeText(const QString &path, const QByteArray &text, QString *error, bool *busy)
{
    const QByteArray p = path.toLocal8Bit();
    const int fd = ::open(p.constData(), O_WRONLY);
    if (fd < 0) {
        if (error) *error = QString("%1: %2").arg(path, errnoText(errno));
        return false;
    }
    ssize_t n;
    do {
        n = ::write(fd, text.constData(), static_cast<size_t>(text.size()));
    } while (n < 0 && errno == EINTR);
    const int e = (n < 0) ? errno : 0;
    ::close(fd);
    if (n != static_cast<ssize_t>(text.size())) {
        // 已导出的 pin 再写 export 会返回 EBUSY（"Device or resource busy"），不算失败
        if (busy)
            *busy = (e == EBUSY);
        if (error) *error = QString("%1: %2").arg(path, e ? errnoText(e) : QStringLiteral("写入长度不足"));
        return false;
    }
    return true;
}

bool SysfsGpioBackend::exportPin(int pin, QString *error)
{
    bool busy = false;
    QString err;
    if (writeText(m_root + QLatin1String("/export"), QByteArray::number(pin), &err, &busy)) {
        m_exported.append(pin);
        return true;
    }
    if (busy)
        return true;   // 已被导出（可能是别的进程/驱动），写 direction 时再判能否用
    if (error) *error = QString("export %1 失败: %2").arg(pin).arg(err);
    return false;
}

bool SysfsGpioBackend::prepareInput(int pin, QString *error)
{
    if (!exportPin(pin, error))
        return false;
    const QString dir = QString("%1/gpio%2/direction").arg(m_root).arg(pin);
    return writeText(dir, QByteArrayLiteral("in"), error);
}

bool SysfsGpioBackend::prepareOutput(int pin, QString *error)
{
    if (!exportPin(pin, error))
        return false;
    const QString dir = QString("%1/gpio%2/direction").arg(m_root).arg(pin);
    return writeText(dir, QByteArrayLiteral("out"), error);
}

bool SysfsGpioBackend::writeRaw(int pin, int rawLevel, QString *error)
{
    if (rawLevel != 0 && rawLevel != 1) {
        if (error) *error = QString("非法 raw 电平: %1").arg(rawLevel);
        return false;
    }
    const QString valuePath = QString("%1/gpio%2/value").arg(m_root).arg(pin);
    return writeText(valuePath, QByteArray::number(rawLevel), error);
}

int SysfsGpioBackend::readRaw(int pin, QString *error)
{
    const QString valuePath = QString("%1/gpio%2/value").arg(m_root).arg(pin);
    const QByteArray p = valuePath.toLocal8Bit();
    const int fd = ::open(p.constData(), O_RDONLY);
    if (fd < 0) {
        if (error) *error = QString("%1: %2").arg(valuePath, errnoText(errno));
        return -1;
    }
    char buf[16];
    ssize_t n;
    do {
        n = ::read(fd, buf, sizeof(buf));
    } while (n < 0 && errno == EINTR);
    const int e = (n < 0) ? errno : 0;
    ::close(fd);
    if (n < 0) {
        if (error) *error = QString("%1: %2").arg(valuePath, errnoText(e));
        return -1;
    }
    const int level = parseGpioValue(QByteArray(buf, static_cast<int>(n)));
    if (level < 0) {
        if (error) *error = QString("%1: 内容非法").arg(valuePath);
        return -1;
    }
    return level;
}

void SysfsGpioBackend::release(int pin)
{
    if (!m_exported.contains(pin))
        return;
    QString err;
    writeText(m_root + QLatin1String("/unexport"), QByteArray::number(pin), &err);
    m_exported.removeAll(pin);
}

// ---- GpioWorker ----

GpioWorker::InputRt::InputRt(const GatewayConfig::Gpio::Input &c)
    : cfg(c), deb(c.debounceMs)
{
}

GpioWorker::OutputRt::OutputRt(const GatewayConfig::Gpio::Output &c)
    : cfg(c), want(c.initial)
{
}

GpioWorker::GpioWorker(const GatewayConfig::Gpio &cfg, GpioBackend *backend)
    : m_cfg(cfg)
{
    if (backend) {
        m_backend = backend;
    } else {
        m_backend = new SysfsGpioBackend();
        m_ownBackend = true;
    }
    m_inputs.reserve(cfg.inputs.size());
    for (int i = 0; i < cfg.inputs.size(); ++i)
        m_inputs.append(InputRt(cfg.inputs.at(i)));
    m_outputs.reserve(cfg.outputs.size());
    for (int i = 0; i < cfg.outputs.size(); ++i)
        m_outputs.append(OutputRt(cfg.outputs.at(i)));

    m_status.inputs.reserve(m_inputs.size());
    for (int i = 0; i < m_inputs.size(); ++i) {
        GpioPinState s;
        s.name = m_inputs.at(i).cfg.name;
        s.pin = m_inputs.at(i).cfg.pin;
        s.activeLow = m_inputs.at(i).cfg.activeLow;
        m_status.inputs.append(s);
    }
    m_status.outputs.reserve(m_outputs.size());
    for (int i = 0; i < m_outputs.size(); ++i) {
        GpioPinState s;
        s.name = m_outputs.at(i).cfg.name;
        s.pin = m_outputs.at(i).cfg.pin;
        s.activeLow = m_outputs.at(i).cfg.activeLow;
        s.level = m_outputs.at(i).want;
        m_status.outputs.append(s);
    }
}

GpioWorker::~GpioWorker()
{
    if (m_ownBackend)
        delete m_backend;
}

void GpioWorker::requestStop()
{
    m_stop = true;
}

bool GpioWorker::prepare()
{
    bool allOk = true;

    for (int i = 0; i < m_inputs.size(); ++i) {
        InputRt &rt = m_inputs[i];
        QString err;
        rt.prepared = m_backend->prepareInput(rt.cfg.pin, &err);
        rt.ok = false;
        rt.error = rt.prepared ? QString() : err;
        if (!rt.prepared) {
            allOk = false;
            LOGW("gpio", QString("初始化输入 %1 pin=%2 失败: %3")
                             .arg(rt.cfg.name).arg(rt.cfg.pin).arg(err));
        }
    }

    for (int i = 0; i < m_outputs.size(); ++i) {
        OutputRt &rt = m_outputs[i];
        QString err;
        rt.prepared = m_backend->prepareOutput(rt.cfg.pin, &err);
        rt.ok = false;
        rt.error.clear();
        if (!rt.prepared) {
            allOk = false;
            rt.error = err;
            LOGW("gpio", QString("初始化输出 %1 pin=%2 失败: %3")
                             .arg(rt.cfg.name).arg(rt.cfg.pin).arg(err));
            continue;
        }
        // 输出初值：按 initial 写一次（activeLow 反相）
        rt.want = rt.cfg.initial;
        if (m_backend->writeRaw(rt.cfg.pin, rawLevelFor(rt.want, rt.cfg.activeLow), &err)) {
            rt.ok = true;
            rt.level = rt.want;
        } else {
            allOk = false;
            rt.error = err;
            LOGW("gpio", QString("写输出初值 %1 pin=%2 失败: %3")
                             .arg(rt.cfg.name).arg(rt.cfg.pin).arg(err));
        }
    }

    {
        QMutexLocker lock(&m_mutex);
        m_status.prepared = allOk;
        if (!allOk)
            m_status.lastError = QStringLiteral("部分 pin 初始化失败");
    }
    publishStatus();
    return allOk;
}

void GpioWorker::pollOnce(qint64 nowMs)
{
    quint64 newEvents = 0;
    QHash<QString, bool> pending;
    {
        QMutexLocker lock(&m_mutex);
        pending.swap(m_pending);
    }

    // 1) 输出：先落地其他线程登记的期望值
    for (int i = 0; i < m_outputs.size(); ++i) {
        OutputRt &rt = m_outputs[i];
        if (!rt.prepared)
            continue;
        if (pending.contains(rt.cfg.name))
            rt.want = pending.value(rt.cfg.name);
        if (rt.want == rt.level && rt.ok)
            continue;

        const int raw = rawLevelFor(rt.want, rt.cfg.activeLow);
        QString err;
        if (m_backend->writeRaw(rt.cfg.pin, raw, &err)) {
            rt.ok = true;
            rt.error.clear();
            if (rt.level != rt.want) {
                rt.level = rt.want;
                LOGI("gpio", QString("输出 %1 pin=%2 level=%3 (raw=%4)")
                                 .arg(rt.cfg.name).arg(rt.cfg.pin)
                                 .arg(rt.level ? 1 : 0).arg(raw));
                emit outputChanged(rt.cfg.name, rt.cfg.pin, rt.level);
            }
        } else {
            if (rt.ok)
                LOGW("gpio", QString("写输出 %1 pin=%2 失败: %3")
                                 .arg(rt.cfg.name).arg(rt.cfg.pin).arg(err));
            rt.ok = false;
            rt.error = err;
            QMutexLocker lock(&m_mutex);
            m_status.lastError = QString("%1: %2").arg(rt.cfg.name, err);
        }
    }

    // 2) 输入：读 raw → 逻辑值 → 消抖 → 稳定翻转才发事件
    for (int i = 0; i < m_inputs.size(); ++i) {
        InputRt &rt = m_inputs[i];
        if (!rt.prepared)
            continue;

        QString err;
        const int raw = m_backend->readRaw(rt.cfg.pin, &err);
        bool logical = false;
        if (raw < 0 || !gpioLogicalLevel(raw, rt.cfg.activeLow, &logical)) {
            if (rt.ok)
                LOGW("gpio", QString("读输入 %1 pin=%2 失败: %3")
                                 .arg(rt.cfg.name).arg(rt.cfg.pin)
                                 .arg(err.isEmpty() ? QStringLiteral("电平非法") : err));
            rt.ok = false;
            rt.error = err.isEmpty() ? QStringLiteral("电平非法") : err;
            QMutexLocker lock(&m_mutex);
            m_status.lastError = QString("%1: %2").arg(rt.cfg.name, rt.error);
            continue;   // 本次采样作废，不喂消抖器（避免把读失败当成一次跳变）
        }
        if (!rt.ok) {
            rt.ok = true;
            // 只有之前真的失败过才打"恢复"（首次读到有效值是常态，不算恢复）
            if (!rt.error.isEmpty())
                LOGI("gpio", QString("输入 %1 pin=%2 读取恢复").arg(rt.cfg.name).arg(rt.cfg.pin));
            rt.error.clear();
        }

        const bool changed = rt.deb.sample(logical, nowMs);
        rt.level = rt.deb.stable();
        if (changed) {
            LOGI("gpio", QString("输入 %1 pin=%2 level=%3 (raw=%4)")
                             .arg(rt.cfg.name).arg(rt.cfg.pin)
                             .arg(rt.level ? 1 : 0).arg(raw));
            emit inputChanged(rt.cfg.name, rt.cfg.pin, rt.level);
            ++newEvents;
        }
    }

    {
        QMutexLocker lock(&m_mutex);
        ++m_status.pollCount;
        m_status.events += newEvents;
    }
    publishStatus();
}

bool GpioWorker::setOutput(const QString &name, bool logical)
{
    bool found = false;
    for (int i = 0; i < m_outputs.size(); ++i) {
        if (m_outputs.at(i).cfg.name == name) {
            found = true;
            break;
        }
    }
    if (!found)
        return false;
    QMutexLocker lock(&m_mutex);
    m_pending.insert(name, logical);
    return true;
}

GpioStatus GpioWorker::status() const
{
    QMutexLocker lock(&m_mutex);
    return m_status;
}

void GpioWorker::publishStatus()
{
    GpioStatus s;
    {
        QMutexLocker lock(&m_mutex);
        s.running = m_status.running;
        s.prepared = m_status.prepared;
        s.pollCount = m_status.pollCount;
        s.events = m_status.events;
        s.lastError = m_status.lastError;
    }
    s.inputs.reserve(m_inputs.size());
    for (int i = 0; i < m_inputs.size(); ++i) {
        const InputRt &rt = m_inputs.at(i);
        GpioPinState p;
        p.name = rt.cfg.name;
        p.pin = rt.cfg.pin;
        p.activeLow = rt.cfg.activeLow;
        p.level = rt.level;
        p.ok = rt.ok;
        p.error = rt.error;
        s.inputs.append(p);
    }
    s.outputs.reserve(m_outputs.size());
    for (int i = 0; i < m_outputs.size(); ++i) {
        const OutputRt &rt = m_outputs.at(i);
        GpioPinState p;
        p.name = rt.cfg.name;
        p.pin = rt.cfg.pin;
        p.activeLow = rt.cfg.activeLow;
        p.level = rt.level;
        p.ok = rt.ok;
        p.error = rt.error;
        s.outputs.append(p);
    }
    QMutexLocker lock(&m_mutex);
    m_status = s;
}

void GpioWorker::run()
{
    {
        QMutexLocker lock(&m_mutex);
        m_status.running = true;
    }
    LOGI("gpio", QString("poller 启动: poll=%1ms in=%2 out=%3")
                     .arg(m_cfg.pollIntervalMs).arg(m_inputs.size()).arg(m_outputs.size()));

    prepare();

    const int interval = m_cfg.pollIntervalMs > 0 ? m_cfg.pollIntervalMs : 100;
    while (!m_stop.load()) {
        pollOnce(nowMs());
        waitInterruptible(interval, m_stop);
    }

    // 退出时把本进程 export 的 pin 还回去（别人导出的 pin backend 自己会跳过）
    for (int i = 0; i < m_inputs.size(); ++i)
        m_backend->release(m_inputs.at(i).cfg.pin);
    for (int i = 0; i < m_outputs.size(); ++i)
        m_backend->release(m_outputs.at(i).cfg.pin);

    {
        QMutexLocker lock(&m_mutex);
        m_status.running = false;
    }
    LOGI("gpio", "poller 停止");
}

// ---- GpioPoller ----

GpioPoller::GpioPoller(const GatewayConfig::Gpio &cfg, QObject *parent)
    : QObject(parent), m_cfg(cfg)
{
}

GpioPoller::~GpioPoller()
{
    stop();
}

bool GpioPoller::start()
{
    if (m_worker)
        return true;

    m_worker = new GpioWorker(m_cfg);   // 自建 SysfsGpioBackend
    m_worker->moveToThread(&m_thread);

    connect(&m_thread, &QThread::started, m_worker, &GpioWorker::run);
    connect(m_worker, &GpioWorker::inputChanged,
            this, &GpioPoller::inputChanged, Qt::QueuedConnection);
    connect(m_worker, &GpioWorker::outputChanged,
            this, &GpioPoller::outputChanged, Qt::QueuedConnection);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);

    m_thread.start();
    return true;
}

void GpioPoller::stop()
{
    if (!m_worker)
        return;

    m_lastStatus = m_worker->status();
    m_worker->requestStop();
    m_thread.quit();
    if (!m_thread.wait(3000)) {
        // 轮询循环是 20ms 切片，正常不会超时；卡死在 sysfs 里才走 terminate 兜底
        LOGW("gpio", "poller 线程停止超时，强制结束");
        m_thread.terminate();
        m_thread.wait(1000);
    }
    m_worker = nullptr;
    // 最后一次快照：线程已经停了，running 要跟着落下去（其余字段保留，方便排查）
    m_lastStatus.running = false;
}

bool GpioPoller::setOutput(const QString &name, bool logical)
{
    if (!m_worker)
        return false;
    return m_worker->setOutput(name, logical);
}

GpioStatus GpioPoller::lastStatus() const
{
    if (!m_worker)
        return m_lastStatus;
    m_lastStatus = m_worker->status();
    return m_lastStatus;
}
