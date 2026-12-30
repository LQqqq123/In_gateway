#include "modbusmaster.h"

#include "core/logger.h"
#include "io/modbusrtu.h"

#include <QMutexLocker>
#include <QStringList>

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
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

bool baudToSpeed(int baud, speed_t *out)
{
    switch (baud) {
    case 1200: *out = B1200; return true;
    case 2400: *out = B2400; return true;
    case 4800: *out = B4800; return true;
    case 9600: *out = B9600; return true;
    case 19200: *out = B19200; return true;
    case 38400: *out = B38400; return true;
    case 57600: *out = B57600; return true;
    case 115200: *out = B115200; return true;
    default: return false;
    }
}

// 按功能码判断应答帧总长：异常应答固定 5 字节；正常应答看第 3 字节的 byteCount。
// 返回 -1 = 已知功能码但长度非法；0 = 还不够判断（或未知功能码，交给解析层报错）
int expectedFrameLength(const QByteArray &buf)
{
    if (buf.size() < 2)
        return 0;
    const quint8 fc = static_cast<quint8>(buf.at(1));
    if (fc >= 0x81 && fc <= 0x84)       // 异常应答：unitId fc|0x80 excCode crcLo crcHi
        return 5;
    if (fc < 1 || fc > 4)
        return 0;                       // 未知功能码：等超时后整帧交解析层
    if (buf.size() < 3)
        return 0;
    const int byteCount = static_cast<quint8>(buf.at(2));
    if (byteCount < 1)
        return -1;
    return 3 + byteCount + 2;
}

} // namespace

// ---- TermiosSerialTransport ----

TermiosSerialTransport::TermiosSerialTransport()
{
}

TermiosSerialTransport::~TermiosSerialTransport()
{
    close();
}

bool TermiosSerialTransport::open(const GatewayConfig::Modbus &cfg, QString *error)
{
    close();

    const QByteArray dev = cfg.device.toLocal8Bit();
    const int fd = ::open(dev.constData(), O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) {
        if (error) *error = QString("open %1: %2").arg(cfg.device, errnoText(errno));
        return false;
    }

    struct termios tio;
    std::memset(&tio, 0, sizeof(tio));
    if (::tcgetattr(fd, &tio) != 0) {
        if (error) *error = QString("tcgetattr %1: %2").arg(cfg.device, errnoText(errno));
        ::close(fd);
        return false;
    }

    // 原始模式：字节原样收发（不做换行转换/流控/信号），超时由 poll() 控制
    ::cfmakeraw(&tio);
    tio.c_cflag |= (CLOCAL | CREAD);
    tio.c_cflag &= ~CRTSCTS;
    tio.c_cflag &= ~CSIZE;
    tio.c_cflag |= (cfg.dataBits == 7) ? CS7 : CS8;
    if (cfg.parity == QLatin1String("N") || cfg.parity.isEmpty()) {
        tio.c_cflag &= ~PARENB;
    } else {
        tio.c_cflag |= PARENB;
        if (cfg.parity == QLatin1String("O"))
            tio.c_cflag |= PARODD;
        else
            tio.c_cflag &= ~PARODD;
    }
    if (cfg.stopBits == 2)
        tio.c_cflag |= CSTOPB;
    else
        tio.c_cflag &= ~CSTOPB;

    speed_t speed = B9600;
    if (!baudToSpeed(cfg.baud, &speed)) {
        if (error) *error = QString("不支持的波特率: %1").arg(cfg.baud);
        ::close(fd);
        return false;
    }
    ::cfsetispeed(&tio, speed);
    ::cfsetospeed(&tio, speed);
    tio.c_cc[VMIN] = 0;    // 阻塞与否由 O_NONBLOCK + poll() 决定
    tio.c_cc[VTIME] = 0;

    if (::tcsetattr(fd, TCSANOW, &tio) != 0) {
        if (error) *error = QString("tcsetattr %1: %2").arg(cfg.device, errnoText(errno));
        ::close(fd);
        return false;
    }
    ::tcflush(fd, TCIOFLUSH);
    m_fd = fd;
    return true;
}

void TermiosSerialTransport::close()
{
    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
}

void TermiosSerialTransport::discardInput()
{
    if (m_fd < 0)
        return;
    ::tcflush(m_fd, TCIFLUSH);
    // 内核 tty 缓冲里可能还有没被 tcflush 掉的部分：把已到的字节读空丢掉
    char buf[256];
    while (::read(m_fd, buf, sizeof(buf)) > 0) {
    }
}

bool TermiosSerialTransport::write(const QByteArray &data, QString *error)
{
    if (m_fd < 0) {
        if (error) *error = QStringLiteral("串口未打开");
        return false;
    }
    int off = 0;
    while (off < data.size()) {
        const ssize_t n = ::write(m_fd, data.constData() + off, static_cast<size_t>(data.size() - off));
        if (n > 0) {
            off += static_cast<int>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd;
            pfd.fd = m_fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            const int r = ::poll(&pfd, 1, 100);
            if (r < 0 && errno != EINTR) {
                if (error) *error = QString("等待可写失败: %1").arg(errnoText(errno));
                return false;
            }
            if (r == 0) {
                if (error) *error = QStringLiteral("写超时（发送缓冲满）");
                return false;
            }
            continue;
        }
        if (error) *error = QString("write: %1").arg(errnoText(errno));
        return false;
    }
    return true;
}

QByteArray TermiosSerialTransport::read(int timeoutMs, QString *error)
{
    if (error) error->clear();
    if (m_fd < 0) {
        if (error) *error = QStringLiteral("串口未打开");
        return QByteArray();
    }

    struct pollfd pfd;
    pfd.fd = m_fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int r;
    do {
        r = ::poll(&pfd, 1, timeoutMs);
    } while (r < 0 && errno == EINTR);
    if (r < 0) {
        if (error) *error = QString("poll: %1").arg(errnoText(errno));
        return QByteArray();
    }
    if (r == 0)
        return QByteArray();   // 超时：*error 保持为空，调用方按"超时"处理
    if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
        if (error) *error = QStringLiteral("串口挂断/错误");
        return QByteArray();
    }

    // 把当前能读到的都读出来（O_NONBLOCK，读到 EAGAIN 即止）；分片由上层按功能码组帧
    QByteArray out;
    char buf[256];
    for (;;) {
        const ssize_t n = ::read(m_fd, buf, sizeof(buf));
        if (n > 0) {
            out.append(buf, static_cast<int>(n));
            if (out.size() >= 512)
                break;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            break;
        if (n == 0)
            break;
        if (error) *error = QString("read: %1").arg(errnoText(errno));
        return QByteArray();
    }
    return out;
}

// ---- ModbusMasterWorker ----

ModbusMasterWorker::ModbusMasterWorker(const GatewayConfig::Modbus &cfg, ModbusTransport *transport)
    : m_cfg(cfg)
{
    if (transport) {
        m_transport = transport;
    } else {
        m_transport = new TermiosSerialTransport();
        m_ownTransport = true;
    }
}

ModbusMasterWorker::~ModbusMasterWorker()
{
    if (m_transport) {
        m_transport->close();
        if (m_ownTransport)
            delete m_transport;
    }
}

void ModbusMasterWorker::requestStop()
{
    m_stop = true;
}

QByteArray ModbusMasterWorker::readResponse(int timeoutMs, QString *error, bool *transportError)
{
    if (error) error->clear();
    if (transportError) *transportError = false;

    QByteArray buf;
    const qint64 deadline = nowMs() + (timeoutMs > 0 ? timeoutMs : 1);
    for (;;) {
        const int need = expectedFrameLength(buf);
        if (need > 0 && buf.size() >= need)
            return buf.left(need);
        if (need < 0) {
            // 功能码对但 byteCount 非法：等到超时也没意义，直接整帧丢给解析层报错
            if (error) *error = QStringLiteral("应答帧长度非法");
            return buf;
        }

        const qint64 left = deadline - nowMs();
        if (left <= 0) {
            if (error) *error = buf.isEmpty()
                                    ? QStringLiteral("响应超时（无数据）")
                                    : QString("响应超时（收到 %1 字节，帧未收齐）").arg(buf.size());
            return QByteArray();
        }

        QString err;
        const QByteArray chunk = m_transport->read(static_cast<int>(left), &err);
        if (!err.isEmpty()) {
            if (error) *error = err;
            if (transportError) *transportError = true;
            return QByteArray();
        }
        buf.append(chunk);
    }
}

bool ModbusMasterWorker::readRegister(const GatewayConfig::Modbus::Register &rg, double *out,
                                      QString *error, bool *transportError)
{
    const quint8 fc = static_cast<quint8>(rg.function);
    const QByteArray req = modbusBuildReadRequest(static_cast<quint8>(m_cfg.unitId), fc,
                                                  static_cast<quint16>(rg.address),
                                                  static_cast<quint16>(rg.count));

    // 先清掉上一帧尾巴/线路噪声，再发请求（半双工从站可能把残帧当新请求）
    m_transport->discardInput();
    QString err;
    if (!m_transport->write(req, &err)) {
        if (error) *error = QString("发送失败: %1").arg(err);
        if (transportError) *transportError = true;
        return false;
    }

    const QByteArray resp = readResponse(m_cfg.timeoutMs, &err, transportError);
    if (resp.isEmpty()) {
        if (error) *error = err.isEmpty() ? QStringLiteral("无响应") : err;
        return false;
    }

    QVector<quint16> words;
    if (!modbusParseReadResponse(resp, static_cast<quint8>(m_cfg.unitId), fc, rg.count, &words, &err)) {
        if (error) *error = err;
        return false;
    }

    double value = 0.0;
    if (!modbusDecodeRegister(words, 0, rg.type, rg.scale, &value)) {
        if (error) *error = QString("解码失败: type=%1 count=%2").arg(rg.type).arg(rg.count);
        return false;
    }
    if (out) *out = value;
    return true;
}

bool ModbusMasterWorker::pollOnce(QString *error)
{
    if (error) error->clear();

    QString err;
    if (!m_transport->isOpen()) {
        if (!m_transport->open(m_cfg, &err)) {
            const QString msg = QString("打开串口失败: %1").arg(err);
            {
                QMutexLocker lock(&m_statusMutex);
                ++m_status.polls;
                ++m_status.consecutiveErrors;
                m_status.connected = false;
                m_status.lastError = msg;
            }
            if (error) *error = msg;
            return false;
        }
        LOGI("modbus", QString("串口已打开: %1 %2 %3%4%5 unit=%6 timeout=%7ms")
                         .arg(m_cfg.device).arg(m_cfg.baud).arg(m_cfg.dataBits)
                         .arg(m_cfg.parity).arg(m_cfg.stopBits).arg(m_cfg.unitId)
                         .arg(m_cfg.timeoutMs));
    }

    QList<ModbusValue> values;
    values.reserve(m_cfg.registers.size());
    QString firstError;
    bool transportErr = false;
    int failed = 0;

    for (int i = 0; i < m_cfg.registers.size(); ++i) {
        if (m_stop.load())
            break;
        const GatewayConfig::Modbus::Register &rg = m_cfg.registers.at(i);
        ModbusValue mv;
        mv.name = rg.name;
        mv.unit = rg.unit;
        QString e;
        if (readRegister(rg, &mv.value, &e, &transportErr)) {
            mv.ok = true;
        } else {
            mv.ok = false;
            mv.error = e;
            ++failed;
            if (firstError.isEmpty())
                firstError = QString("%1: %2").arg(rg.name, e);
        }
        values.append(mv);
        if (transportErr)
            break;   // 串口坏了：本轮剩下的寄存器不再白等超时，下一拍重开串口再来
    }

    {
        QMutexLocker lock(&m_statusMutex);
        ++m_status.polls;
        m_status.connected = m_transport->isOpen();
        m_status.consecutiveErrors = (failed > 0) ? m_status.consecutiveErrors + 1 : 0;
        if (!firstError.isEmpty())
            m_status.lastError = firstError;
        m_status.values = values;
    }

    if (!values.isEmpty() && failed < values.size())
        logValueChanges(values);
    emit valuesUpdated();

    if (transportErr)
        m_transport->close();
    if (failed > 0) {
        if (error) *error = firstError.isEmpty() ? QStringLiteral("轮询被中断") : firstError;
        return false;
    }
    return true;
}

void ModbusMasterWorker::logValueChanges(const QList<ModbusValue> &values)
{
    bool changed = values.size() != m_lastLogged.size();
    if (!changed) {
        for (int i = 0; i < values.size(); ++i) {
            const ModbusValue &a = values.at(i);
            const ModbusValue &b = m_lastLogged.at(i);
            if (a.name != b.name || a.unit != b.unit || a.ok != b.ok
                || (a.ok && qAbs(a.value - b.value) > 1e-9)) {
                changed = true;
                break;
            }
        }
    }
    if (!changed)
        return;
    m_lastLogged = values;

    QStringList parts;
    for (int i = 0; i < values.size(); ++i) {
        const ModbusValue &v = values.at(i);
        if (v.ok)
            parts << QString("%1=%2%3").arg(v.name).arg(v.value, 0, 'g', 10).arg(v.unit);
        else
            parts << QString("%1=<?>").arg(v.name);
    }
    LOGI("modbus", QString("values: %1").arg(parts.join(' ')));
}

ModbusStatus ModbusMasterWorker::status() const
{
    QMutexLocker lock(&m_statusMutex);
    return m_status;
}

void ModbusMasterWorker::run()
{
    {
        QMutexLocker lock(&m_statusMutex);
        m_status.running = true;
    }
    LOGI("modbus", QString("master 启动: %1 %2 %3%4%5 unit=%6 timeout=%7ms poll=%8ms regs=%9")
                     .arg(m_cfg.device).arg(m_cfg.baud).arg(m_cfg.dataBits)
                     .arg(m_cfg.parity).arg(m_cfg.stopBits).arg(m_cfg.unitId)
                     .arg(m_cfg.timeoutMs).arg(m_cfg.pollIntervalMs).arg(m_cfg.registers.size()));

    bool errorLogged = false;
    QString lastLoggedError;
    const int interval = m_cfg.pollIntervalMs > 0 ? m_cfg.pollIntervalMs : 1000;

    while (!m_stop.load()) {
        const qint64 cycleStart = nowMs();
        QString err;
        const bool ok = pollOnce(&err);
        if (ok) {
            if (errorLogged) {
                LOGI("modbus", "轮询恢复正常");
                errorLogged = false;
                lastLoggedError.clear();
            }
        } else if (!errorLogged || lastLoggedError != err) {
            // 同一条错误只打一次（从站掉线时不能每拍刷一行）
            LOGW("modbus", QString("轮询失败: %1").arg(err));
            errorLogged = true;
            lastLoggedError = err;
        }

        const int spent = static_cast<int>(nowMs() - cycleStart);
        int remain = interval - spent;
        if (remain < 0)
            remain = 0;
        for (int waited = 0; waited < remain && !m_stop.load(); waited += 20)
            ::usleep(static_cast<useconds_t>(qMin(20, remain - waited) * 1000));
    }

    m_transport->close();
    {
        QMutexLocker lock(&m_statusMutex);
        m_status.running = false;
        m_status.connected = false;
    }
    LOGI("modbus", "master 停止");
}

// ---- ModbusMaster ----

ModbusMaster::ModbusMaster(const GatewayConfig::Modbus &cfg, QObject *parent)
    : QObject(parent), m_cfg(cfg)
{
}

ModbusMaster::~ModbusMaster()
{
    stop();
}

bool ModbusMaster::start()
{
    if (m_worker)
        return true;

    m_worker = new ModbusMasterWorker(m_cfg);   // 自建 TermiosSerialTransport
    m_worker->moveToThread(&m_thread);

    connect(&m_thread, &QThread::started, m_worker, &ModbusMasterWorker::run);
    connect(m_worker, &ModbusMasterWorker::valuesUpdated,
            this, &ModbusMaster::valuesUpdated, Qt::QueuedConnection);
    connect(&m_thread, &QThread::finished, m_worker, &QObject::deleteLater);

    m_thread.start();
    return true;
}

void ModbusMaster::stop()
{
    if (!m_worker)
        return;

    m_lastStatus = m_worker->status();
    m_worker->requestStop();
    m_thread.quit();
    if (!m_thread.wait(3000)) {
        LOGW("modbus", "master 线程停止超时，强制结束");
        m_thread.terminate();
        m_thread.wait(1000);
    }
    m_worker = nullptr;
    // 最后一次快照：线程已经停了，running/connected 跟着落下去（其余字段保留，方便排查）
    m_lastStatus.running = false;
    m_lastStatus.connected = false;
}

ModbusStatus ModbusMaster::lastStatus() const
{
    if (!m_worker)
        return m_lastStatus;
    m_lastStatus = m_worker->status();
    return m_lastStatus;
}
