// Phase 2 Modbus 主站运行时（modbusmaster）宿主（x86-64）单测：
// 用假 transport 回放字节流，覆盖 组请求/收齐帧/CRC 与异常码/超时/分片/多余字节/
// 多个寄存器部分失败/串口打不开/写读传输出错后重开；TermiosSerialTransport 用 pty 或
// 不存在设备验证失败路径。不需要真串口，也不打真从站。
// 用法：./tests/run.sh（本测试需要 moc 生成的 moc_modbusmaster.cpp）
#include "io/modbusmaster.h"
#include "io/modbusrtu.h"

#include "core/logger.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QList>
#include <QString>
#include <QStringList>
#include <QThread>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>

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

// 从站应答帧：unit + fc + byteCount + 寄存器的字（大端）+ CRC
QByteArray regResponse(quint8 unit, quint8 fc, const QList<quint16> &words)
{
    QByteArray pdu;
    pdu.append(static_cast<char>(unit));
    pdu.append(static_cast<char>(fc));
    pdu.append(static_cast<char>(words.size() * 2));
    for (int i = 0; i < words.size(); ++i) {
        pdu.append(static_cast<char>((words.at(i) >> 8) & 0xFF));
        pdu.append(static_cast<char>(words.at(i) & 0xFF));
    }
    return modbusAppendCrc(pdu);
}

// 异常应答帧：unit + (fc|0x80) + excCode + CRC
QByteArray excResponse(quint8 unit, quint8 fc, quint8 code)
{
    QByteArray pdu;
    pdu.append(static_cast<char>(unit));
    pdu.append(static_cast<char>(fc | 0x80));
    pdu.append(static_cast<char>(code));
    return modbusAppendCrc(pdu);
}

// 假串口：按请求顺序回放应答分片；记录 write() 的请求
// replies[N] 是第 N 次 write() 之后 read() 依次吐出的分片；
// 列表为空 = 这次请求从站不应答（读超时）；列表多于一个 = 分片到达。
class FakeTransport : public ModbusTransport
{
public:
    bool openFails = false;
    bool opened = false;
    bool writeFails = false;
    bool readFails = false;
    int failWriteOnCall = -1;         // 第 N 次 write()（1 起）失败
    int failReadOnWriteCall = -1;     // 第 N 次 write() 之后的 read() 报传输错误
    QList<QList<QByteArray>> replies;
    QList<QByteArray> written;
    int readCalls = 0;
    int writeCalls = 0;
    int openCalls = 0;
    int discardCalls = 0;

    bool open(const GatewayConfig::Modbus &, QString *error) override
    {
        ++openCalls;
        if (openFails) {
            if (error) *error = QStringLiteral("open /dev/fake: No such file or directory");
            return false;
        }
        opened = true;
        return true;
    }

    void close() override { opened = false; }
    bool isOpen() const override { return opened; }

    bool write(const QByteArray &data, QString *error) override
    {
        ++writeCalls;
        if (writeFails || writeCalls == failWriteOnCall) {
            if (error) *error = QStringLiteral("EIO");
            return false;
        }
        written.append(data);
        m_cur = replies.isEmpty() ? QList<QByteArray>() : replies.takeFirst();
        return true;
    }

    QByteArray read(int, QString *error) override
    {
        ++readCalls;
        if (readFails || (failReadOnWriteCall > 0 && writeCalls == failReadOnWriteCall)) {
            if (error) *error = QStringLiteral("串口挂断/错误");
            return QByteArray();
        }
        if (!m_cur.isEmpty())
            return m_cur.takeFirst();
        QThread::msleep(2);    // 没数据：像 poll 等待一样稍停一下，别纯空转
        return QByteArray();
    }

    void discardInput() override { ++discardCalls; }

private:
    QList<QByteArray> m_cur;
};

QList<QByteArray> reply(const QByteArray &frame)
{
    QList<QByteArray> l;
    l << frame;
    return l;
}

GatewayConfig::Modbus::Register makeReg(const QString &name, int fc, int addr, int count,
                                        const QString &type, double scale, const QString &unit)
{
    GatewayConfig::Modbus::Register r;
    r.name = name;
    r.function = fc;
    r.address = addr;
    r.count = count;
    r.type = type;
    r.scale = scale;
    r.unit = unit;
    return r;
}

GatewayConfig::Modbus makeCfg()
{
    GatewayConfig::Modbus cfg;
    cfg.enabled = true;
    cfg.device = QStringLiteral("/dev/fake-tty");
    cfg.baud = 9600;
    cfg.unitId = 1;
    cfg.timeoutMs = 50;       // 单测里等短一点
    cfg.pollIntervalMs = 1000;
    return cfg;
}

bool nearly(double a, double b)
{
    return qAbs(a - b) < 1e-6;
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    // 单测里不关心日志正文（worker 会打启动/值变化），静音
    Logger::instance().configure(Logger::Off, QString(), 0, 0);

    // 1) fc3 读保持寄存器：请求字节 / 状态 / 工程量换算
    {
        FakeTransport ft;
        GatewayConfig::Modbus cfg = makeCfg();
        cfg.registers << makeReg("bus_v", 3, 0x0010, 1, "u16", 0.1, "V");
        ft.replies << reply(regResponse(1, 3, QList<quint16>() << 235));

        ModbusMasterWorker w(cfg, &ft);
        QString err;
        check(w.pollOnce(&err), "fc3 u16 轮询成功");
        check(err.isEmpty(), "成功时 error 为空");
        check(ft.opened, "第一次 pollOnce 打开了串口");
        check(ft.written.size() == 1, "发了一帧请求");
        check(ft.written.at(0) == modbusBuildReadRequest(1, 3, 0x0010, 1), "请求字节正确");
        check(ft.discardCalls == 1, "发请求前清过接收缓冲");

        const ModbusStatus st = w.status();
        check(st.polls == 1 && st.connected && st.consecutiveErrors == 0, "状态：已连接、0 连续错误");
        check(st.values.size() == 1 && st.values.at(0).ok, "一个值且 ok");
        check(nearly(st.values.at(0).value, 23.5), "235 * 0.1 = 23.5");
        check(st.values.at(0).name == "bus_v" && st.values.at(0).unit == "V", "值带名字/单位");

        // 第二次轮询复用已打开的串口，不再调 open()
        ft.replies << reply(regResponse(1, 3, QList<quint16>() << 236));
        check(w.pollOnce(&err), "第二次轮询成功");
        check(ft.openCalls == 1, "串口没重开");
        check(nearly(w.status().values.at(0).value, 23.6), "读数更新");
        check(w.status().polls == 2, "polls=2");
    }

    // 2) fc4 读输入寄存器 u32（两字，高字在前）
    {
        FakeTransport ft;
        GatewayConfig::Modbus cfg = makeCfg();
        cfg.registers << makeReg("energy", 4, 0x0000, 2, "u32", 1.0, "kWh");
        ft.replies << reply(regResponse(1, 4, QList<quint16>() << 0x0001 << 0x0002));

        ModbusMasterWorker w(cfg, &ft);
        QString err;
        check(w.pollOnce(&err), "fc4 u32 轮询成功");
        check(ft.written.at(0) == modbusBuildReadRequest(1, 4, 0, 2), "u32 请求 count=2");
        check(nearly(w.status().values.at(0).value, 65538.0), "0x00010002 = 65538");
    }

    // 3) 应答分片到达（先 2 字节后剩余）：读循环要拼齐再交解析
    {
        FakeTransport ft;
        GatewayConfig::Modbus cfg = makeCfg();
        cfg.registers << makeReg("bus_v", 3, 0, 1, "u16", 1.0, "V");
        const QByteArray full = regResponse(1, 3, QList<quint16>() << 1234);
        QList<QByteArray> chunks;
        chunks << full.left(2) << full.mid(2);
        ft.replies << chunks;

        ModbusMasterWorker w(cfg, &ft);
        QString err;
        check(w.pollOnce(&err), "分片应答解析成功");
        check(nearly(w.status().values.at(0).value, 1234.0), "分片拼出的值正确");
        check(ft.readCalls >= 2, "至少读了两次才拼齐");

        // 只到一半就断（后续读超时）：报超时，值不成立
        FakeTransport ft2;
        QList<QByteArray> partial;
        partial << full.left(3);
        ft2.replies << partial;
        ModbusMasterWorker w2(cfg, &ft2);
        check(!w2.pollOnce(&err), "半帧应失败");
        check(err.contains("超时"), "半帧报超时");
        check(err.contains("收到 3 字节"), "超时信息带已收字节数");
        check(!w2.status().values.at(0).ok, "半帧值 ok=false");
    }

    // 4) 应答后跟多余字节：按功能码截断，多余字节不参与解析
    {
        FakeTransport ft;
        GatewayConfig::Modbus cfg = makeCfg();
        cfg.registers << makeReg("bus_v", 3, 0, 1, "u16", 1.0, "V");
        const QByteArray good = regResponse(1, 3, QList<quint16>() << 77);
        ft.replies << reply(good + QByteArray("\x01\x02\x03", 3));

        ModbusMasterWorker w(cfg, &ft);
        QString err;
        check(w.pollOnce(&err), "带尾巴的应答解析成功");
        check(nearly(w.status().values.at(0).value, 77.0), "值正确");

        // CRC 错的帧
        FakeTransport ft2;
        QByteArray bad = good;
        bad[bad.size() - 1] = static_cast<char>(bad.at(bad.size() - 1) ^ 0xFF);
        ft2.replies << reply(bad);
        ModbusMasterWorker w2(cfg, &ft2);
        check(!w2.pollOnce(&err), "CRC 错应失败");
        check(err.contains("CRC"), "错误信息点出 CRC");
    }

    // 5) 异常应答（5 字节帧）：报异常码文字，不是传输错误（串口保持打开、连接状态不变）
    {
        FakeTransport ft;
        GatewayConfig::Modbus cfg = makeCfg();
        cfg.registers << makeReg("coil_x", 3, 0x1234, 1, "u16", 1.0, "");
        ft.replies << reply(excResponse(1, 3, 0x02));

        ModbusMasterWorker w(cfg, &ft);
        QString err;
        check(!w.pollOnce(&err), "异常应答 pollOnce 返回 false");
        check(err.contains("coil_x"), "error 带寄存器名");
        check(err.contains("异常响应") && err.contains("非法数据地址"), "错误信息含异常码文字");
        check(ft.opened, "异常应答不关串口");
        const ModbusStatus st = w.status();
        check(st.connected && st.consecutiveErrors == 1, "connected 保持 true，连续错误 +1");
        check(st.values.size() == 1 && !st.values.at(0).ok, "值 ok=false");
        check(st.values.at(0).error.contains("异常"), "值自己带错误原因");
        check(st.lastError.contains("异常响应"), "lastError 记下原因");
    }

    // 6) 多寄存器：中间一个超时，后面的照常读；整轮算失败但只失败那一个
    {
        FakeTransport ft;
        GatewayConfig::Modbus cfg = makeCfg();
        cfg.registers << makeReg("bus_v", 3, 0, 1, "u16", 0.1, "V")
                      << makeReg("current", 3, 1, 1, "u16", 0.01, "A")
                      << makeReg("power", 3, 2, 1, "u16", 1.0, "W");
        ft.replies << reply(regResponse(1, 3, QList<quint16>() << 230))
                   << QList<QByteArray>()   // current：从站不应答
                   << reply(regResponse(1, 3, QList<quint16>() << 42));

        ModbusMasterWorker w(cfg, &ft);
        QString err;
        check(!w.pollOnce(&err), "有一个超时 → 整轮 false");
        check(err.startsWith("current:"), "第一条失败原因带寄存器名");
        check(err.contains("超时"), "原因是超时");
        check(ft.written.size() == 3, "三个寄存器都发了请求");
        const ModbusStatus st = w.status();
        check(st.values.size() == 3, "三个值都在");
        check(st.values.at(0).ok && nearly(st.values.at(0).value, 23.0), "bus_v 正常");
        check(!st.values.at(1).ok && st.values.at(1).error.contains("超时"), "current 失败");
        check(st.values.at(2).ok && nearly(st.values.at(2).value, 42.0), "power 照常读到");
        check(st.connected, "超时循环后串口还开着");
        check(st.polls == 1 && st.consecutiveErrors == 1, "轮次/连续错误计数");
    }

    // 7) 串口打不开：connected=false、连续错误 +1；设备恢复后下一拍自动重开并恢复
    {
        FakeTransport ft;
        ft.openFails = true;
        GatewayConfig::Modbus cfg = makeCfg();
        cfg.registers << makeReg("bus_v", 3, 0, 1, "u16", 1.0, "V");

        ModbusMasterWorker w(cfg, &ft);
        QString err;
        check(!w.pollOnce(&err), "打不开串口 → false");
        check(err.contains("打开串口失败"), "错误信息点出打开失败");
        check(ft.written.isEmpty(), "没发任何请求");
        ModbusStatus st = w.status();
        check(!st.connected && st.polls == 1 && st.consecutiveErrors == 1, "状态：未连接、1 次错误");
        check(st.values.isEmpty(), "没有值");
        check(st.lastError.contains("No such file"), "lastError 保留底层原因");

        w.pollOnce(&err);
        st = w.status();
        check(ft.openCalls == 2 && st.consecutiveErrors == 2 && st.polls == 2, "连续失败累积");

        ft.openFails = false;
        ft.replies << reply(regResponse(1, 3, QList<quint16>() << 100));
        check(w.pollOnce(&err), "设备恢复后成功");
        st = w.status();
        check(st.connected && st.consecutiveErrors == 0 && st.polls == 3, "恢复后清零连续错误");
        check(st.values.size() == 1 && st.values.at(0).ok, "读到了值");
        check(ft.openCalls == 3, "第三次尝试打开成功");
    }

    // 8) 传输错误（写失败 / 读时挂断）：关串口、本轮剩下的寄存器不再等；下一拍重开
    {
        FakeTransport ft;
        GatewayConfig::Modbus cfg = makeCfg();
        cfg.registers << makeReg("bus_v", 3, 0, 1, "u16", 1.0, "V")
                      << makeReg("current", 3, 1, 1, "u16", 1.0, "A")
                      << makeReg("power", 3, 2, 1, "u16", 1.0, "W");
        ft.failWriteOnCall = 2;                       // 第二个寄存器的写失败
        ft.replies << reply(regResponse(1, 3, QList<quint16>() << 230));

        ModbusMasterWorker w(cfg, &ft);
        QString err;
        check(!w.pollOnce(&err), "写失败 → false");
        check(err.startsWith("current:") && err.contains("发送失败"), "错误点出写失败");
        check(!ft.opened, "传输错误后关掉串口");
        check(ft.written.size() == 1 && ft.writeCalls == 2, "只发了第一个寄存器，第二个写失败，第三个不再试");
        ModbusStatus st = w.status();
        check(st.values.size() == 2, "只记到失败的那个寄存器为止");
        check(st.values.at(0).ok && !st.values.at(1).ok, "第一个 ok，第二个失败");

        // 下一拍：串口已关 → 重新 open（第 2 次），这次传输正常
        ft.failWriteOnCall = -1;
        ft.replies << reply(regResponse(1, 3, QList<quint16>() << 231));
        ft.replies << reply(regResponse(1, 3, QList<quint16>() << 5));
        ft.replies << reply(regResponse(1, 3, QList<quint16>() << 77));
        check(w.pollOnce(&err), "重开串口后整轮成功");
        check(ft.openCalls == 2, "重开了一次");
        st = w.status();
        check(st.values.size() == 3 && st.values.at(1).ok && nearly(st.values.at(1).value, 5.0), "恢复后都读到了");
        check(st.consecutiveErrors == 0, "连续错误清零");

        // 读应答时挂断（下一次写之后）
        ft.failReadOnWriteCall = ft.writeCalls + 1;
        ft.replies << reply(regResponse(1, 3, QList<quint16>() << 232));
        check(!w.pollOnce(&err), "读时挂断 → false");
        check(err.contains("挂断"), "错误点出挂断");
        check(!ft.opened, "读错误同样关串口");
    }

    // 9) s16 负值 + fc1 位读取；valuesUpdated 每次轮询发一次
    {
        FakeTransport ft;
        GatewayConfig::Modbus cfg = makeCfg();
        cfg.registers << makeReg("temp", 3, 0, 1, "s16", 0.1, "C")
                      << makeReg("coil", 1, 0, 3, "u16", 1.0, "");
        ft.replies << reply(regResponse(1, 3, QList<quint16>() << 0xFF9C));   // -100 → -10.0
        QByteArray coilPdu;
        coilPdu.append(static_cast<char>(1));
        coilPdu.append(static_cast<char>(1));
        coilPdu.append(static_cast<char>(1));      // byteCount=1
        coilPdu.append(static_cast<char>(0x05));   // bit0=1 bit1=0 bit2=1
        ft.replies << reply(modbusAppendCrc(coilPdu));

        ModbusMasterWorker w(cfg, &ft);
        int updates = 0;
        QObject::connect(&w, &ModbusMasterWorker::valuesUpdated, [&updates]() { ++updates; });

        QString err;
        check(w.pollOnce(&err), "s16 + fc1 轮询成功");
        check(nearly(w.status().values.at(0).value, -10.0), "-100 * 0.1 = -10.0");
        check(nearly(w.status().values.at(1).value, 1.0), "fc1 第一位 = 1");
        check(updates == 1, "pollOnce 发一次 valuesUpdated");
    }

    // 10) ModbusMaster 门面 + 真 TermiosSerialTransport（设备不存在时的失败路径）
    {
        GatewayConfig::Modbus cfg = makeCfg();
        cfg.device = QStringLiteral("/dev/does-not-exist-modbus-xyz");
        cfg.pollIntervalMs = 50;
        cfg.timeoutMs = 20;
        cfg.registers << makeReg("bus_v", 3, 0, 1, "u16", 1.0, "V");

        ModbusMaster master(cfg);
        check(!master.isRunning(), "初始未运行");
        check(master.start(), "start 返回 true");
        check(master.start(), "重复 start 幂等");
        check(master.isRunning(), "start 后 isRunning");

        for (int i = 0; i < 60 && master.lastStatus().polls < 2; ++i) {
            QCoreApplication::processEvents();
            QThread::msleep(20);
        }
        ModbusStatus st = master.lastStatus();
        check(st.running, "快照 running=true");
        check(st.polls >= 2, "轮询在跑");
        check(!st.connected, "设备不存在 → connected=false");
        check(st.consecutiveErrors >= 2, "连续错误累积");
        check(st.lastError.contains("打开串口失败"), "lastError 带打开失败");

        master.stop();
        check(!master.isRunning(), "stop 后 isRunning=false");
        st = master.lastStatus();
        check(!st.running && st.polls >= 2, "停止后保留最后快照");
        check(master.start(), "可再次 start");
        master.stop();
        check(!master.isRunning(), "再次 stop");
    }

    // 11) TermiosSerialTransport 用 pty 冒充串口：原始模式打开 / 写请求 / 读应答 / 清残留
    {
        const int mfd = ::posix_openpt(O_RDWR | O_NOCTTY);
        if (mfd < 0 || ::grantpt(mfd) != 0 || ::unlockpt(mfd) != 0) {
            std::printf("SKIP: 拿不到 pty（/dev/ptmx 不可用），跳过 TermiosSerialTransport 真串口测试\n");
        } else {
            char *sn = ::ptsname(mfd);
            check(sn != nullptr, "拿到 pty 从端路径");

            GatewayConfig::Modbus cfg = makeCfg();
            cfg.device = QString::fromLocal8Bit(sn);
            cfg.baud = 115200;
            TermiosSerialTransport t;
            QString err;
            check(!t.isOpen(), "初始未打开");
            check(t.open(cfg, &err), "pty 打开成功");
            check(t.isOpen() && err.isEmpty(), "打开后 isOpen 且无错误");

            const QByteArray req = modbusBuildReadRequest(1, 3, 0, 1);
            check(t.write(req, &err), "写请求成功");
            QByteArray got;
            for (int i = 0; i < 50 && got.size() < req.size(); ++i) {
                char b[64];
                const ssize_t n = ::read(mfd, b, sizeof(b));
                if (n > 0)
                    got.append(b, static_cast<int>(n));
                else
                    QThread::msleep(5);
            }
            check(got == req, "对端收到原始字节（无换行转换/无回显污染）");

            const QByteArray resp = regResponse(1, 3, QList<quint16>() << 4321);
            check(::write(mfd, resp.constData(), static_cast<size_t>(resp.size())) == resp.size(),
                  "对端写回应答");
            const QByteArray back = t.read(200, &err);
            check(err.isEmpty() && back == resp, "read 读回整帧应答");

            err.clear();
            check(t.read(30, &err).isEmpty() && err.isEmpty(), "没数据：read 超时返回空且不报错");

            const QByteArray junk("\x01\x02\x03", 3);
            ::write(mfd, junk.constData(), static_cast<size_t>(junk.size()));
            QThread::msleep(20);
            t.discardInput();
            check(t.read(30, &err).isEmpty(), "discardInput 清掉残留字节");

            t.close();
            check(!t.isOpen(), "close 后 isOpen=false");
            check(!t.write(req, &err) && !err.isEmpty(), "未打开时写失败带原因");
            err.clear();
            check(t.read(10, &err).isEmpty() && !err.isEmpty(), "未打开时读失败带原因");

            GatewayConfig::Modbus badCfg = cfg;
            badCfg.baud = 123456;
            check(!t.open(badCfg, &err) && err.contains("波特率"), "非法波特率被拒");
            check(!t.isOpen(), "拒绝后没留下 fd");

            ::close(mfd);
        }
    }

    std::printf("%s (%d passed, %d failed)\n", g_fail == 0 ? "ALL PASSED" : "FAILED", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

