#include "logger.h"
#include "gatewayconfig.h"

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QList>
#include <QMutexLocker>
#include <QStringList>

#include <cstdio>

Logger &Logger::instance()
{
    static Logger inst;
    return inst;
}

Logger::Logger()
{
}

Logger::~Logger()
{
    close();
}

Logger::Level Logger::parseLevel(const QString &name)
{
    const QString n = name.trimmed().toLower();
    if (n == QLatin1String("debug"))
        return Debug;
    if (n == QLatin1String("info"))
        return Info;
    if (n == QLatin1String("warn") || n == QLatin1String("warning"))
        return Warn;
    if (n == QLatin1String("error"))
        return Error;
    if (n == QLatin1String("off"))
        return Off;
    return Info;
}

const char *Logger::levelName(Level l)
{
    switch (l) {
    case Debug: return "DEBUG";
    case Info:  return "INFO ";
    case Warn:  return "WARN ";
    case Error: return "ERROR";
    case Off:   return "OFF  ";
    }
    return "?????";
}

void Logger::configure(const GatewayConfig &cfg)
{
    configure(parseLevel(cfg.logging.level), cfg.logging.file,
              cfg.logging.maxBytes, cfg.logging.rotateCount);
}

void Logger::configure(Level level, const QString &file, qint64 maxBytes, int rotateCount)
{
    QMutexLocker lock(&m_mutex);
    m_out.close();
    m_size = 0;
    m_level = level;
    m_file = file;
    m_maxBytes = (maxBytes > 0) ? maxBytes : (5 * 1024 * 1024);
    m_rotateCount = (rotateCount < 0) ? 0 : rotateCount;
    if (!m_file.isEmpty())
        openLocked();
}

void Logger::openLocked()
{
    const QFileInfo fi(m_file);
    if (!QDir().mkpath(fi.absolutePath())) {
        std::fprintf(stderr, "logger: 无法创建日志目录 %s，改为只输出到控制台\n",
                     qPrintable(fi.absolutePath()));
        m_file.clear();
        return;
    }

    m_out.setFileName(m_file);
    // 必须带 Unbuffered：Qt 5.12 的 QFileDevice 默认把写攒在 16KB 用户态缓冲里
    // （qtbase/src/corelib/io/qfiledevice.cpp：buffered = !(openMode & Unbuffered)，
    // 小包一律 writeBuffer.append()，直到 flush()/close() 才真正 write(2)）。
    // 板子上进程被 kill/崩溃/断电时缓冲没落盘，实测 /var/log/smartcam.log 一直是 0 字节。
    // 这里不是 fsync：每条日志只是立刻 write(2) 进内核页缓存，开销很小，掉电仍可能丢最后几行。
    if (!m_out.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Unbuffered)) {
        std::fprintf(stderr, "logger: 无法打开日志文件 %s: %s，改为只输出到控制台\n",
                     qPrintable(m_file), qPrintable(m_out.errorString()));
        m_file.clear();
        return;
    }
    m_size = m_out.size();
}

// 调用前必须已持有 m_mutex
void Logger::rotateLocked()
{
    // 必须先关掉旧句柄：不关的话 rename 之后写操作还会落到改名后的旧 inode 上，
    // 而且下面 openLocked() 里的 setFileName() 会报 "File is already opened"
    m_out.close();

    if (m_rotateCount <= 0) {
        // rotateCount = 0：不留历史，清空重写
        QFile::remove(m_file);
    } else {
        QFile::remove(m_file + QLatin1Char('.') + QString::number(m_rotateCount));
        for (int i = m_rotateCount - 1; i >= 1; --i) {
            const QString from = m_file + QLatin1Char('.') + QString::number(i);
            const QString to   = m_file + QLatin1Char('.') + QString::number(i + 1);
            if (QFile::exists(from))
                QFile::rename(from, to);
        }
        if (QFile::exists(m_file))
            QFile::rename(m_file, m_file + QLatin1String(".1"));
    }
    m_size = 0;
    openLocked();
}

void Logger::write(Level l, const char *module, const QString &msg)
{
    const QDateTime now = QDateTime::currentDateTimeUtc();
    const bool timeOk = now.date().year() >= 2020;
    const QString stamp = now.toString(QLatin1String("yyyy-MM-dd'T'HH:mm:ss.zzz'Z'"));

    // 多行消息（如启动时的配置摘要）每一行都带完整前缀，方便 grep / 现场看
    QString text = msg;
    while (text.endsWith(QLatin1Char('\n')))
        text.chop(1);
    const QStringList lines = text.split(QLatin1Char('\n'));

    const QByteArray mod(module ? module : "app");
    QByteArray block;
    block.reserve(128 + text.toUtf8().size() * 2);
    for (const QString &line : lines) {
        if (!timeOk)
            block += "[TIME?] ";
        block += stamp.toLatin1();
        block += " [";
        block += levelName(l);
        block += "] [";
        block += mod;
        block += "] ";
        block += line.toUtf8();
        block += '\n';
    }

    QMutexLocker lock(&m_mutex);

    std::fwrite(block.constData(), 1, static_cast<size_t>(block.size()), stderr);
    std::fflush(stderr);

    if (m_file.isEmpty() || !m_out.isOpen())
        return;

    // 写之前先看放不放得下：放不下就轮转。这样当前文件永远含最新日志、且不超过 maxBytes。
    // m_size > 0 的判断是为了防止单条日志本身就大于 maxBytes 时每行都轮转。
    if (m_size > 0 && m_size + block.size() > m_maxBytes)
        rotateLocked();
    if (!m_out.isOpen())
        return;

    const qint64 n = m_out.write(block);
    if (n > 0)
        m_size += n;
}

QString Logger::filePath() const
{
    QMutexLocker lock(&m_mutex);
    return m_file;
}

qint64 Logger::fileSize() const
{
    QMutexLocker lock(&m_mutex);
    return m_size;
}

bool Logger::systemTimeValid()
{
    return QDateTime::currentDateTimeUtc().date().year() >= 2020;
}

namespace {

// 递归保护：handler 里如果又触发了 Qt 的日志（不太可能，但 write() 里用了 QString/QDateTime），
// 直接丢弃这一条，避免无限递归把栈打爆。
thread_local bool t_inQtHandler = false;

void qtMessageHandler(QtMsgType type, const QMessageLogContext &ctx, const QString &msg)
{
    if (t_inQtHandler)
        return;
    t_inQtHandler = true;

    Logger::Level lvl = Logger::Info;
    switch (type) {
    case QtDebugMsg:    lvl = Logger::Debug; break;
    case QtInfoMsg:     lvl = Logger::Info;  break;
    case QtWarningMsg:  lvl = Logger::Warn;  break;
    case QtCriticalMsg: lvl = Logger::Error; break;
    case QtFatalMsg:    lvl = Logger::Error; break;   // 记完返回后 Qt 自己 abort
    }

    // 仍按 logging.level 过滤：默认 info 时 qDebug 不落地（轮询/每帧路径上 Qt 内部调试信息不刷日志）
    if (Logger::instance().enabled(lvl)) {
        QString text = msg;
        // 非 default 的 category（如 qt.network、qt.qpa.*）拼在前面，排查时一眼看出是哪个 Qt 模块
        if (ctx.category && qstrcmp(ctx.category, "default") != 0)
            text = QStringLiteral("[%1] %2").arg(QString::fromLatin1(ctx.category), text);
        Logger::instance().write(lvl, "qt", text);
    }
    t_inQtHandler = false;
}

} // namespace

void Logger::installQtMessageHandler()
{
    qInstallMessageHandler(qtMessageHandler);
}


void Logger::flush()
{
    QMutexLocker lock(&m_mutex);
    std::fflush(stderr);
    if (m_out.isOpen())
        m_out.flush();
}

void Logger::close()
{
    QMutexLocker lock(&m_mutex);
    if (m_out.isOpen())
        m_out.close();
    m_size = 0;
}
