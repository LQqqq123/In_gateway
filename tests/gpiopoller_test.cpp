// Phase 2 GPIO 运行时（gpiopoller）宿主（x86-64）单测：
// GpioWorker 的导出/定方向/输出初值、activeLow 换算、消抖+边沿事件、输出命令落地、
// 读写失败不误报事件、失败 pin 不影响其它 pin；SysfsGpioBackend 用临时目录模拟 /sys；
// GpioPoller 线程起停生命周期（宿主没有 /sys/class/gpio，验证初始化失败也不崩）。
// 用法：./tests/run.sh（本测试需要 moc 生成的 moc_gpiopoller.cpp）
#include "io/gpiopoller.h"

#include "core/logger.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QPair>
#include <QStringList>
#include <QTemporaryDir>
#include <QThread>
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

QString readFile(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QString();
    return QString::fromLatin1(f.readAll());
}

bool writeFile(const QString &path, const QByteArray &data)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly))
        return false;
    return f.write(data) == data.size();
}

// sysfs 的假实现：pin -> raw 电平；可注入 prepare/read/write 失败
class FakeBackend : public GpioBackend
{
public:
    QStringList prepared;              // "in:32" / "out:33"（按调用顺序）
    QHash<int, int> raw;               // pin -> raw 电平
    QHash<int, QString> failPrepare;
    QHash<int, QString> failWrite;
    QHash<int, QString> failRead;
    QList<QPair<int, int>> writes;     // (pin, raw) 写记录
    QList<int> released;               // release 记录
    int readCount = 0;

    bool prepareInput(int pin, QString *error) override { return prepare(pin, "in", error); }
    bool prepareOutput(int pin, QString *error) override { return prepare(pin, "out", error); }

    bool writeRaw(int pin, int rawLevel, QString *error) override
    {
        if (failWrite.contains(pin)) {
            if (error) *error = failWrite.value(pin);
            return false;
        }
        raw.insert(pin, rawLevel);
        writes.append(qMakePair(pin, rawLevel));
        return true;
    }

    int readRaw(int pin, QString *error) override
    {
        ++readCount;
        if (failRead.contains(pin)) {
            if (error) *error = failRead.value(pin);
            return -1;
        }
        if (!raw.contains(pin)) {
            if (error) *error = QStringLiteral("pin 未配置");
            return -1;
        }
        return raw.value(pin);
    }

    void release(int pin) override { released.append(pin); }

private:
    bool prepare(int pin, const char *dir, QString *error)
    {
        if (failPrepare.contains(pin)) {
            if (error) *error = failPrepare.value(pin);
            return false;
        }
        prepared << QString("%1:%2").arg(dir).arg(pin);
        return true;
    }
};

GatewayConfig::Gpio::Input makeInput(const QString &name, int pin, bool activeLow, int debounceMs)
{
    GatewayConfig::Gpio::Input in;
    in.name = name;
    in.pin = pin;
    in.activeLow = activeLow;
    in.debounceMs = debounceMs;
    return in;
}

GatewayConfig::Gpio::Output makeOutput(const QString &name, int pin, bool activeLow, bool initial)
{
    GatewayConfig::Gpio::Output out;
    out.name = name;
    out.pin = pin;
    out.activeLow = activeLow;
    out.initial = initial;
    return out;
}

struct InputEvent { QString name; int pin; bool level; };
struct OutputEvent { QString name; int pin; bool level; };

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    // 单测里不关心日志正文（poller 启动/停止会打信息），静音
    Logger::instance().configure(Logger::Off, QString(), 0, 0);

    // 1) prepare：导出顺序 / 方向 / 输出初值（含 activeLow 反相）
    {
        FakeBackend fb;
        fb.raw.insert(32, 1);   // 输入空闲高（activeLow → 逻辑 0）
        fb.raw.insert(33, 0);
        fb.raw.insert(34, 0);

        GatewayConfig::Gpio cfg;
        cfg.pollIntervalMs = 100;
        cfg.inputs << makeInput("door", 32, true, 50);
        cfg.outputs << makeOutput("relay", 33, false, false);
        cfg.outputs << makeOutput("led", 34, true, true);   // activeLow + initial=true → raw 0

        GpioWorker w(cfg, &fb);
        check(w.prepare(), "prepare 全部成功");
        check(fb.prepared.size() == 3, "prepare 调了 3 个 pin");
        check(fb.prepared.at(0) == "in:32" && fb.prepared.at(1) == "out:33"
                  && fb.prepared.at(2) == "out:34", "prepare 顺序 in/out");
        check(fb.raw.value(33) == 0 && fb.raw.value(34) == 0, "输出初值 raw 正确（activeLow 反相）");
        check(fb.writes.size() == 2, "输出初值写了两笔");

        GpioStatus st = w.status();
        check(st.prepared && st.inputs.size() == 1 && st.outputs.size() == 2, "status 结构正确");
        check(st.outputs.at(0).ok && !st.outputs.at(0).level, "relay 初值逻辑 0");
        check(st.outputs.at(1).ok && st.outputs.at(1).level, "led 初值逻辑 1（activeLow）");
        check(st.inputs.at(0).name == "door" && st.inputs.at(0).pin == 32
                  && st.inputs.at(0).activeLow, "输入状态字段");
    }

    // 2) 输入：activeLow 换算 + 消抖 + 稳定翻转才发事件 + 毛刺不报
    {
        FakeBackend fb;
        fb.raw.insert(32, 1);
        GatewayConfig::Gpio cfg;
        cfg.inputs << makeInput("door", 32, true, 50);

        GpioWorker w(cfg, &fb);
        QList<InputEvent> evs;
        QObject::connect(&w, &GpioWorker::inputChanged,
                         [&evs](const QString &n, int p, bool l) { evs.append(InputEvent{n, p, l}); });

        check(w.prepare(), "输入 prepare 成功");
        check(evs.isEmpty(), "prepare 不发事件");

        w.pollOnce(0);                 // 首次采样建初值（raw 1 → 逻辑 0）
        check(evs.isEmpty(), "首次采样不产生事件");
        check(!w.status().inputs.at(0).level, "初值逻辑 0");

        fb.raw.insert(32, 0);          // 触发（raw 0 → 逻辑 1）
        w.pollOnce(100);
        check(evs.isEmpty(), "翻转后未到消抖窗口不发事件");
        w.pollOnce(149);
        check(evs.isEmpty(), "差 49ms 仍不发事件");
        w.pollOnce(150);
        check(evs.size() == 1 && evs.at(0).name == "door" && evs.at(0).pin == 32 && evs.at(0).level,
              "满 50ms 发一次事件 level=1");
        check(w.status().inputs.at(0).level && w.status().events == 1, "状态同步为 1");
        w.pollOnce(300);
        check(evs.size() == 1, "电平不变不重复发事件");

        // 毛刺：raw 回 1 只保持 10ms 又回 0，不能产生事件
        fb.raw.insert(32, 1);
        w.pollOnce(400);
        fb.raw.insert(32, 0);
        w.pollOnce(410);
        w.pollOnce(500);
        check(evs.size() == 1, "短毛刺不产生事件");

        // 稳定回到空闲：raw 1 持续 50ms → 逻辑 0 事件
        fb.raw.insert(32, 1);
        w.pollOnce(600);
        w.pollOnce(650);
        check(evs.size() == 2 && !evs.at(1).level, "恢复事件 level=0");
    }

    // 3) 输出：setOutput 登记，pollOnce 落地；未知名字返回 false
    {
        FakeBackend fb;
        fb.raw.insert(33, 0);
        fb.raw.insert(34, 0);
        GatewayConfig::Gpio cfg;
        cfg.outputs << makeOutput("relay", 33, false, false);
        cfg.outputs << makeOutput("led", 34, true, true);

        GpioWorker w(cfg, &fb);
        QList<OutputEvent> outs;
        QObject::connect(&w, &GpioWorker::outputChanged,
                         [&outs](const QString &n, int p, bool l) { outs.append(OutputEvent{n, p, l}); });

        check(w.prepare(), "输出 prepare 成功");
        check(!w.setOutput("nope", true), "未知输出名返回 false");
        check(w.setOutput("relay", true), "relay 登记成功");
        check(w.setOutput("led", false), "led 登记成功");

        w.pollOnce(0);
        check(fb.raw.value(33) == 1, "relay 写入 raw 1");
        check(fb.raw.value(34) == 1, "led 写 raw 1（逻辑 0，activeLow）");
        check(outs.size() == 2, "两个输出各发一次事件");
        check(outs.at(0).name == "relay" && outs.at(0).level, "relay 事件 level=1");
        check(outs.at(1).name == "led" && !outs.at(1).level, "led 事件 level=0");

        const int before = fb.writes.size();
        w.pollOnce(100);
        check(fb.writes.size() == before, "期望值没变不重复写");
        check(outs.size() == 2, "不重复发事件");

        // 写失败：保持 ok=false + error，不误发事件；恢复后落一次
        fb.failWrite.insert(33, "EIO");
        check(w.setOutput("relay", false), "relay 登记 false");
        w.pollOnce(200);
        GpioStatus st = w.status();
        check(!st.outputs.at(0).ok && st.outputs.at(0).error == "EIO", "写失败状态 ok=false");
        check(st.outputs.at(0).level, "写失败后 level 仍是旧值");
        check(st.lastError.contains("relay"), "lastError 带输出名");
        check(outs.size() == 2, "写失败不发事件");

        fb.failWrite.remove(33);
        w.pollOnce(300);
        st = w.status();
        check(st.outputs.at(0).ok && st.outputs.at(0).error.isEmpty(), "恢复后 ok=true");
        check(!st.outputs.at(0).level && fb.raw.value(33) == 0, "恢复后落到 raw 0");
        check(outs.size() == 3 && !outs.at(2).level, "恢复后发一次事件");
    }

    // 4) 读失败：本次采样作废（不误报事件），恢复后按当前电平报一次
    {
        FakeBackend fb;
        fb.raw.insert(32, 1);
        GatewayConfig::Gpio cfg;
        cfg.inputs << makeInput("door", 32, true, 0);   // debounce=0：翻转即刻上报

        GpioWorker w(cfg, &fb);
        QList<InputEvent> evs;
        QObject::connect(&w, &GpioWorker::inputChanged,
                         [&evs](const QString &n, int p, bool l) { evs.append(InputEvent{n, p, l}); });

        check(w.prepare(), "输入 prepare 成功");
        w.pollOnce(0);                 // 建初值：raw 1 → 逻辑 0
        check(evs.isEmpty(), "建初值不报事件");

        fb.failRead.insert(32, "EIO");
        w.pollOnce(100);
        GpioStatus st = w.status();
        check(!st.inputs.at(0).ok && st.inputs.at(0).error == "EIO", "读失败状态 ok=false");
        check(st.lastError.contains("door"), "lastError 带输入名");
        check(evs.isEmpty(), "读失败不产生事件");

        // 读失败期间 raw 变了也不能报事件（那次采样作废，不喂消抖器）
        fb.raw.insert(32, 0);
        w.pollOnce(200);
        check(evs.isEmpty(), "读失败期间不采样");

        fb.failRead.remove(32);
        w.pollOnce(300);               // 恢复后读到逻辑 1，与旧稳定值 0 不同 → 报一次
        st = w.status();
        check(st.inputs.at(0).ok && st.inputs.at(0).error.isEmpty(), "恢复后 ok=true");
        check(evs.size() == 1 && evs.at(0).level, "恢复后按当前电平补报一次 level=1");
        check(st.inputs.at(0).level, "状态同步为 1");
    }

    // 5) 单 pin 初始化失败：不影响其它 pin，该 pin 不读不写
    {
        FakeBackend fb;
        fb.failPrepare.insert(99, "export 99 失败: Invalid argument");
        fb.raw.insert(33, 0);

        GatewayConfig::Gpio cfg;
        cfg.inputs << makeInput("bad", 99, false, 0);
        cfg.outputs << makeOutput("relay", 33, false, true);

        GpioWorker w(cfg, &fb);
        check(!w.prepare(), "有 pin 失败 prepare 返回 false");
        GpioStatus st = w.status();
        check(!st.prepared, "status.prepared=false");
        check(!st.inputs.at(0).ok && !st.inputs.at(0).error.isEmpty(), "失败输入带 error");
        check(st.outputs.at(0).ok && st.outputs.at(0).level, "其它 pin 照样工作");

        w.pollOnce(0);
        check(fb.readCount == 0, "失败的输入不读");
        check(fb.raw.value(33) == 1, "输出初值已写");
    }

    // 6) SysfsGpioBackend：用临时目录模拟 /sys/class/gpio
    {
        QTemporaryDir dir;
        check(dir.isValid(), "临时目录创建成功");
        QDir d(dir.path());
        d.mkdir("gpio32");
        d.mkdir("gpio33");
        const QString root = dir.path();
        writeFile(root + "/export", "");
        writeFile(root + "/unexport", "");
        writeFile(root + "/gpio32/direction", "");
        writeFile(root + "/gpio32/value", "1\n");
        writeFile(root + "/gpio33/direction", "");
        writeFile(root + "/gpio33/value", "0\n");

        SysfsGpioBackend b(root);
        QString err;

        check(b.prepareInput(32, &err), "sysfs prepareInput");
        check(readFile(root + "/export") == "32", "export 写入 pin 号");
        check(readFile(root + "/gpio32/direction") == "in", "direction=in");

        check(b.prepareOutput(33, &err), "sysfs prepareOutput");
        check(readFile(root + "/gpio33/direction") == "out", "direction=out");
        check(readFile(root + "/export") == "33", "export 写了第二个 pin");

        check(b.readRaw(32, &err) == 1, "readRaw 读回 1");
        check(b.writeRaw(32, 0, &err), "writeRaw 0");
        check(readFile(root + "/gpio32/value").trimmed() == "0", "value 文件内容 0");
        check(b.readRaw(32, &err) == 0, "writeRaw 后读回 0");

        check(!b.writeRaw(32, 2, &err) && !err.isEmpty(), "非法 raw 电平被拒");
        check(b.readRaw(99, &err) == -1 && !err.isEmpty(), "不存在的 pin 读失败");
        writeFile(root + "/gpio32/value", "2\n");
        check(b.readRaw(32, &err) == -1 && !err.isEmpty(), "value 内容非法读失败");

        b.release(32);
        check(readFile(root + "/unexport") == "32", "release 写 unexport");
        writeFile(root + "/unexport", "");
        b.release(32);
        check(readFile(root + "/unexport").isEmpty(), "非本进程 export 的 pin 不 unexport");

        SysfsGpioBackend bad("/nonexistent-gpio-root-xyz");
        check(!bad.prepareInput(32, &err) && !err.isEmpty(), "无 root 时 prepare 失败带原因");
        check(bad.readRaw(32, &err) == -1 && !err.isEmpty(), "无 root 时 readRaw 失败带原因");
    }

    // 7) GpioPoller 门面：线程起停（宿主没有 /sys/class/gpio 也没关系，初始化失败照常轮询）
    {
        GatewayConfig::Gpio cfg;
        cfg.enabled = true;
        cfg.pollIntervalMs = 50;
        cfg.inputs << makeInput("door", 999, false, 0);

        GpioPoller poller(cfg);
        check(!poller.isRunning(), "初始未运行");
        check(!poller.setOutput("x", true), "未启动时 setOutput 返回 false");
        check(poller.start(), "start 返回 true");
        check(poller.start(), "重复 start 幂等");
        check(poller.isRunning(), "start 后 isRunning");

        // 等 worker 至少跑过几拍（每拍 50ms）
        for (int i = 0; i < 40; ++i) {
            QCoreApplication::processEvents();
            if (poller.lastStatus().pollCount >= 2)
                break;
            QThread::msleep(25);
        }
        const GpioStatus st = poller.lastStatus();
        check(st.running, "运行中快照 running=true");
        check(st.pollCount >= 2, "轮询在跑（pollCount>=2）");
        check(!st.prepared, "无效 pin 初始化失败");
        check(st.inputs.size() == 1 && !st.inputs.at(0).ok, "失败 pin 状态 ok=false");

        poller.stop();
        check(!poller.isRunning(), "stop 后 isRunning=false");
        const GpioStatus after = poller.lastStatus();
        check(!after.running, "停止后快照 running=false");
        check(after.pollCount >= 2, "停止后仍保留最后一次快照");

        check(poller.start(), "可以再次 start");
        poller.stop();
        check(!poller.isRunning(), "再次 stop");
    }

    std::printf("%s (%d passed, %d failed)\n", g_fail == 0 ? "ALL PASSED" : "FAILED", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

