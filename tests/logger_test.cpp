// Logger 宿主（x86-64）单测：等级过滤、行格式（UTC 毫秒 + 等级 + 模块）、多行、文件轮转。
// 用法：./tests/run.sh
#include "core/logger.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QList>
#include <QRegularExpression>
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

QByteArray readAll(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QByteArray();
    return f.readAll();
}

QString freshDir()
{
    const QString d = QDir::tempPath() + QStringLiteral("/smartcam_loggertest");
    QDir(d).removeRecursively();
    QDir().mkpath(d);
    return d;
}

} // namespace

int main()
{
    // 1. 等级名解析（与 GatewayConfig 校验允许的取值一致）
    check(Logger::parseLevel("debug") == Logger::Debug, "parseLevel(debug)");
    check(Logger::parseLevel("INFO") == Logger::Info, "parseLevel(INFO) 大小写不敏感");
    check(Logger::parseLevel("warn") == Logger::Warn, "parseLevel(warn)");
    check(Logger::parseLevel("error") == Logger::Error, "parseLevel(error)");
    check(Logger::parseLevel("nonsense") == Logger::Info, "未知等级退回 info");

    const QString dir = freshDir();
    const QString f1 = dir + "/a.log";

    // 2. 等级过滤 + 行格式
    {
        Logger::instance().configure(Logger::Info, f1, 1024 * 1024, 3);
        LOGD("T", "debug-should-not-appear");
        LOGI("T", "info-line");
        LOGW("T", QString("warn-line %1").arg(42));
        LOGE("T", "error-line");
        Logger::instance().flush();

        const QByteArray c = readAll(f1);
        check(c.contains("info-line"), "info 写入文件");
        check(!c.contains("debug-should-not-appear"), "info 等级过滤掉 debug");
        check(c.contains("[INFO ] [T] info-line"), "info 行格式含等级+模块");
        check(c.contains("[WARN ] [T] warn-line 42"), "warn 行格式");
        check(c.contains("[ERROR] [T] error-line"), "error 行格式");
        check(c.count('\n') == 3, "3 条日志 = 3 行");

        // 每行都必须是 <UTC 毫秒> [等级] [模块] 消息
        const QRegularExpression re(
            QStringLiteral("^\\d{4}-\\d{2}-\\d{2}T\\d{2}:\\d{2}:\\d{2}\\.\\d{3}Z \\[(DEBUG|INFO |WARN |ERROR)\\] \\[T\\] "));
        bool allMatch = true;
        const QList<QByteArray> lines = c.split('\n');
        for (const QByteArray &line : lines) {
            if (line.isEmpty())
                continue;
            if (!re.match(QString::fromUtf8(line)).hasMatch())
                allMatch = false;
        }
        check(allMatch, "每行都是 '<UTC毫秒> [等级] [模块] 消息' 格式");

        // 系统时间无效（1970）时行首要有 [TIME?] 标记；宿主机时间正常时不应出现
        if (Logger::systemTimeValid())
            check(!c.contains("[TIME?]"), "时间有效时不带 [TIME?]");
        else
            check(c.contains("[TIME?]"), "时间无效时带 [TIME?]");
    }

    // 2.5 落盘及时性：不调 flush()，别的读取方也必须能立刻看到刚写的行。
    // 回归 Qt 5.12 的 QFileDevice 默认 16KB 用户态写缓冲（qfiledevice.cpp: buffered = !(openMode & Unbuffered)）：
    // 以前日志文件没带 Unbuffered，板上进程被 kill/断电后 /var/log/smartcam.log 一直是 0 字节。
    {
        const QString f = dir + "/immediate.log";
        Logger::instance().configure(Logger::Info, f, 1024 * 1024, 3);
        LOGI("IMM", "visible-without-flush");
        const QByteArray c = readAll(f); // 故意不 flush()
        check(c.contains("visible-without-flush"), "不 flush 也已在文件里（没被 Qt 写缓冲扣住）");
        check(Logger::instance().fileSize() == QFileInfo(f).size(), "不 flush 时 fileSize() 与实际大小一致");
    }

    // 3. 多行消息：每一行都要带前缀，末尾换行不能多出空行
    {
        const QString f = dir + "/multi.log";
        Logger::instance().configure(Logger::Info, f, 1024 * 1024, 3);
        LOGI("M", "first\nsecond\n");
        Logger::instance().flush();

        const QByteArray c = readAll(f);
        check(c.count('\n') == 2, "两行消息写 2 行");
        check(c.contains("[M] first\n"), "第一行带前缀");
        check(c.contains("[M] second\n"), "第二行带前缀");
    }

    // 4. 轮转：maxBytes 很小、rotateCount=2 → 只能有 .log / .1 / .2
    {
        const QString f = dir + "/r.log";
        Logger::instance().configure(Logger::Debug, f, 200, 2);
        for (int i = 0; i < 20; ++i)
            LOGI("R", QString("rotate-line-%1").arg(i, 3, 10, QLatin1Char('0')));
        Logger::instance().flush();

        check(QFile::exists(f), "轮转：当前文件存在");
        check(QFile::exists(f + ".1"), "轮转：生成 .1");
        check(QFile::exists(f + ".2"), "轮转：生成 .2");
        check(!QFile::exists(f + ".3"), "轮转：不超过 rotateCount（无 .3）");
        check(readAll(f).contains("rotate-line-019"), "轮转：当前文件是最新的");
        check(!readAll(f + ".2").contains("rotate-line-019"), "轮转：.2 是旧数据");
        check(!readAll(f + ".2").isEmpty(), "轮转：.2 非空");
        // 单行约 60 字节，200 字节阈值 → 当前文件不会超过阈值 + 一行
        check(readAll(f).size() <= 200 + 128, "轮转：当前文件大小受控");
        check(Logger::instance().fileSize() == QFileInfo(f).size(), "fileSize() 与实际大小一致");
    }

    // 5. rotateCount = 0：不留历史，清空重写
    {
        const QString f = dir + "/z.log";
        Logger::instance().configure(Logger::Debug, f, 200, 0);
        for (int i = 0; i < 20; ++i)
            LOGI("Z", QString("zero-line-%1").arg(i, 3, 10, QLatin1Char('0')));
        Logger::instance().flush();

        check(QFile::exists(f), "rotateCount=0：当前文件存在");
        check(!QFile::exists(f + ".1"), "rotateCount=0：不生成 .1");
        check(readAll(f).contains("zero-line-019"), "rotateCount=0：最新行保留");
        check(readAll(f).size() <= 200 + 128, "rotateCount=0：清空重写后文件不大");
    }

    // 6. logging.file 为空：只输出到控制台，不写文件
    {
        Logger::instance().configure(Logger::Info, QString(), 1024, 3);
        LOGW("C", "console-only-line");
        check(Logger::instance().filePath().isEmpty(), "file 为空：filePath() 为空");
        check(Logger::instance().fileSize() == 0, "file 为空：fileSize() 为 0");
    }

    // 7. 追加写：重新 configure 同一个文件不能把老内容截掉
    {
        const QString f = dir + "/append.log";
        Logger::instance().configure(Logger::Info, f, 1024 * 1024, 3);
        LOGI("A", "first-run");
        Logger::instance().flush();

        Logger::instance().configure(Logger::Info, f, 1024 * 1024, 3);
        LOGI("A", "second-run");
        Logger::instance().flush();

        const QByteArray c = readAll(f);
        check(c.contains("first-run") && c.contains("second-run"), "重新 configure 后是追加写");
        check(Logger::instance().fileSize() == c.size(), "追加后 fileSize() 等于文件大小");
    }

    // 8. Level::Off：任何等级都不输出
    {
        Logger::instance().configure(Logger::Off, QString(), 1024, 3);
        check(!Logger::instance().enabled(Logger::Error), "Off 时 error 也关掉");
        check(!Logger::instance().enabled(Logger::Debug), "Off 时 debug 关掉");
    }

    // 9. 日志目录不存在时自动创建（板子上第一次跑 /var/log 子目录）
    {
        const QString f = dir + "/sub/dir/new.log";
        Logger::instance().configure(Logger::Info, f, 1024 * 1024, 3);
        LOGI("D", "auto-mkdir");
        Logger::instance().flush();
        check(QFile::exists(f), "日志目录自动创建并写入");
    }

    // 10. Qt 自身告警接入 Logger（qInstallMessageHandler）
    {
        const QString f = dir + "/qt.log";
        Logger::instance().configure(Logger::Info, f, 1024 * 1024, 3);
        Logger::installQtMessageHandler();
        qDebug("qt-debug-filtered");
        qInfo("qt-info-line");
        qWarning("qt-warn %d", 7);
        qCritical("qt-critical-line");
        Logger::instance().flush();

        const QByteArray c = readAll(f);
        check(c.contains("[INFO ] [qt] qt-info-line"), "Qt qInfo -> [qt] INFO 行");
        check(!c.contains("qt-debug-filtered"), "Qt qDebug 被 info 等级过滤");
        check(c.contains("[WARN ] [qt] qt-warn 7"), "Qt qWarning -> [qt] WARN 行");
        check(c.contains("[ERROR] [qt] qt-critical-line"), "Qt qCritical -> [qt] ERROR 行");
        check(c.count("[qt] ") == 3, "只有 3 条 Qt 消息进日志");

        // debug 等级下 qDebug 也会落地
        Logger::instance().configure(Logger::Debug, f, 1024 * 1024, 3);
        qDebug("qt-debug-visible");
        Logger::instance().flush();
        check(readAll(f).contains("[DEBUG] [qt] qt-debug-visible"), "debug 等级下 qDebug 也记录");

        // Off：任何 Qt 消息都不写
        const qint64 before = QFileInfo(f).size();
        Logger::instance().configure(Logger::Off, f, 1024 * 1024, 3);
        qWarning("qt-warn-off");
        Logger::instance().flush();
        check(QFileInfo(f).size() == before, "Off 时 Qt 消息不写");

        // 卸载 handler，别影响后面的进程输出
        qInstallMessageHandler(nullptr);
    }

    Logger::instance().close();

    std::printf("%s (%d passed, %d failed)\n",
                g_fail == 0 ? "ALL PASSED" : "FAILED", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
