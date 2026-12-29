#ifndef LOGGER_H
#define LOGGER_H

#include <QFile>
#include <QMutex>
#include <QString>
#include <QtGlobal>

struct GatewayConfig;

// 统一日志器：等级过滤 + UTC 毫秒时间戳 + 模块名 + 文件轮转（maxBytes × rotateCount）。
//
// 行格式：
//   2026-12-25T02:10:33.123Z [INFO ] [HTTP] listen 0.0.0.0 :8080 result: true
// 系统时间无效（UTC 年份 < 2020，板子 RTC 没电且 NTP 未对时）时，行首多一个标记：
//   [TIME?] 1970-01-01T00:00:33.123Z [WARN ] [main] ...
// 多行消息（如启动时的配置摘要）每一行都会带时间戳前缀，方便 grep。
//
// 设计取舍：
// - 控制台（stderr）始终输出；logging.file 非空时再写文件（板子上 systemd/init 会收 stderr）。
// - 不做 fsync：日志丢最后几行无所谓，避免每行一次刷盘把 SD 卡拖死。
//   但日志文件必须用 QIODevice::Unbuffered 打开：Qt 5.12 的 QFileDevice 默认有 16KB 用户态写缓冲，
//   不带 Unbuffered 时进程被 kill/崩溃/断电会把缓冲里的日志整体丢掉（板端实测文件一直是 0 字节）。
// - 高频路径不要打 info 以上：默认 info 时每帧/每次轮询都不应产生日志。
class Logger
{
public:
    enum Level {
        Debug = 0,
        Info  = 1,
        Warn  = 2,
        Error = 3,
        Off   = 4  // 全关（配置文件目前不允许，留给测试/现场排查用）
    };

    static Logger &instance();

    // 按 GatewayConfig.logging 配置：level / file / maxBytes / rotateCount
    void configure(const GatewayConfig &cfg);
    // 直接配置（单测用）
    void configure(Level level, const QString &file, qint64 maxBytes, int rotateCount);

    Level level() const { return m_level; }
    static Level parseLevel(const QString &name);  // 未知值退回 Info（与配置校验一致）
    static const char *levelName(Level l);

    bool enabled(Level l) const { return m_level != Off && l >= m_level; }

    // 使用 LOGD/LOGI/LOGW/LOGE 宏调用，不要直接调
    void write(Level l, const char *module, const QString &msg);

    // 当前日志文件（未配置为空）与已写字节数（单测/排查用）
    QString filePath() const;
    qint64 fileSize() const;

    // 板子 RTC 没电且 NTP 没起来时系统时间是 1970：年份 < 2020 视为无效
    static bool systemTimeValid();

    // 把 Qt 自己的 qDebug/qInfo/qWarning/qCritical/qFatal 接到 Logger（模块名 "qt"），
    // 让 headless 现场 Qt 告警也进同一个日志文件/轮转、带统一时间戳；在建
    // QCoreApplication/QApplication 之前调用。仍受 logging.level 过滤（Off 时不写），
    // 非默认 category 的告警把 category 拼在消息前，便于区分 Qt 模块。
    static void installQtMessageHandler();

    void flush();
    void close();

private:
    Logger();
    ~Logger();
    Q_DISABLE_COPY(Logger)

    void openLocked();
    void rotateLocked();

    mutable QMutex m_mutex;
    Level m_level = Info;
    QString m_file;
    qint64 m_maxBytes = 5 * 1024 * 1024;
    int m_rotateCount = 3;
    QFile m_out;
    qint64 m_size = 0;
    bool m_fileErrorLogged = false;
};

// 宏里先判断 enabled()，关掉的等级连 QString 都不拼（轮询/每帧路径的开销就没了）
#define SMARTCAM_LOG(lvl, mod, msg)                              \
    do {                                                         \
        Logger &logger_ = Logger::instance();                    \
        if (logger_.enabled(lvl))                                \
            logger_.write(lvl, mod, msg);                        \
    } while (0)

#define LOGD(mod, msg) SMARTCAM_LOG(Logger::Debug, mod, (msg))
#define LOGI(mod, msg) SMARTCAM_LOG(Logger::Info, mod, (msg))
#define LOGW(mod, msg) SMARTCAM_LOG(Logger::Warn, mod, (msg))
#define LOGE(mod, msg) SMARTCAM_LOG(Logger::Error, mod, (msg))

#endif // LOGGER_H
