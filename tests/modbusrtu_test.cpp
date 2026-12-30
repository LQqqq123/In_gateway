// Phase 2 Modbus RTU 编解码（modbusrtu）宿主（x86-64）单测：
// CRC16 已知向量 / 读请求构造 / 寄存器与线圈应答解析 / 异常应答 / 各类畸形帧 / 工程量解码。
// 用法：./tests/run.sh
#include "io/modbusrtu.h"

#include <QByteArray>
#include <QString>
#include <QVector>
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

QByteArray hex(const char *s)
{
    return QByteArray::fromHex(s);
}

QString hexOf(const QByteArray &b)
{
    return QString::fromLatin1(b.toHex(' ').toUpper());
}

bool nearly(double a, double b)
{
    return (a - b < 1e-9) && (b - a < 1e-9);
}

} // namespace

int main()
{
    // 1) CRC16 已知向量（标准 Modbus 示例帧）
    check(modbusCrc16(hex("010300000002")) == 0x0BC4, "CRC(01 03 00 00 00 02) = 0x0BC4");
    check(hexOf(modbusAppendCrc(hex("010300000002"))) == "01 03 00 00 00 02 C4 0B",
          "追加 CRC 后字节序为低字节在前");
    check(modbusCrcOk(hex("010300000002C40B")), "合法帧 CRC 校验通过");
    check(!modbusCrcOk(hex("010300000002C40C")), "CRC 末字节被改 → 校验失败");
    check(!modbusCrcOk(hex("010300000002")), "缺 CRC → 校验失败");
    check(!modbusCrcOk(hex("0103")), "过短帧 → 校验失败");
    check(!modbusCrcOk(QByteArray()), "空帧 → 校验失败");
    check(modbusCrc16(QByteArray()) == 0xFFFF, "空数据 CRC = 初值 0xFFFF");

    // 2) 读请求构造（满帧对比已知向量）
    check(hexOf(modbusBuildReadRequest(1, 3, 0, 2)) == "01 03 00 00 00 02 C4 0B",
          "unit1 fc3 addr0 count2");
    check(hexOf(modbusBuildReadRequest(1, 3, 0, 10)) == "01 03 00 00 00 0A C5 CD",
          "unit1 fc3 count10");
    check(hexOf(modbusBuildReadRequest(2, 4, 0x0010, 2)) == "02 04 00 10 00 02 70 3D",
          "unit2 fc4 addr0x10 count2");
    check(hexOf(modbusBuildReadRequest(1, 1, 0, 8)) == "01 01 00 00 00 08 3D CC",
          "unit1 fc1 addr0 count8");
    check(hexOf(modbusBuildReadRequest(0xF7, 3, 0xFFFF, 0x0001)) == "F7 03 FF FF 00 01 90 B8",
          "unit247 最大地址");

    // 3) 解析 fc3 正常应答（两个字 0x022B、0x0000）
    {
        QVector<quint16> v;
        QString err;
        const bool ok = modbusParseReadResponse(hex("010304022B00008B83"), 1, 3, 2, &v, &err);
        check(ok, "解析 fc3 两寄存器: " + err);
        check(err.isEmpty(), "成功时 error 为空");
        check(v.size() == 2 && v.at(0) == 0x022B && v.at(1) == 0x0000,
              QString("寄存器值 [0x022B, 0]（实际 size=%1）").arg(v.size()));
    }

    // 4) 解析 fc4：字节序（高字节在前）+ 用同一套 CRC 构造响应
    {
        QVector<quint16> v;
        QString err;
        const QByteArray rsp = modbusAppendCrc(hex("02040400010002")); // unit2 fc4 2 regs: 1, 2
        check(modbusParseReadResponse(rsp, 2, 4, 2, &v, &err), "解析 fc4 两寄存器: " + err);
        check(v.size() == 2 && v.at(0) == 0x0001 && v.at(1) == 0x0002, "fc4 值 [1, 2]");
        check(hexOf(rsp) == "02 04 04 00 01 00 02 18 85", "fc4 响应向量回归");
    }

    // 5) 解析 fc1 线圈：0x05 = 0b00000101 → 8 位 [1,0,1,0,0,0,0,0]
    {
        QVector<quint16> v;
        QString err;
        check(modbusParseReadResponse(hex("01010105918B"), 1, 1, 8, &v, &err), "解析 fc1 8 位: " + err);
        check(v.size() == 8, "fc1 位个数");
        check(v.at(0) == 1 && v.at(1) == 0 && v.at(2) == 1 && v.at(3) == 0, "fc1 低 4 位 [1,0,1,0]");
        check(v.at(4) == 0 && v.at(5) == 0 && v.at(6) == 0 && v.at(7) == 0, "fc1 高 4 位全 0");
    }

    // 6) 线圈只取前 N 位（expectedCount=3 → 只输出 3 位）
    {
        QVector<quint16> v;
        QString err;
        check(modbusParseReadResponse(hex("01010105918B"), 1, 1, 3, &v, &err), "fc1 只取 3 位: " + err);
        check(v.size() == 3 && v.at(0) == 1 && v.at(1) == 0 && v.at(2) == 1, "fc1 前 3 位 [1,0,1]");
    }

    // 7) 错误：长度不足 / CRC 错
    {
        QVector<quint16> v;
        QString err;
        check(!modbusParseReadResponse(hex("0103"), 1, 3, 1, &v, &err), "长度不足应失败");
        check(err.contains("响应长度不足"), "长度不足错误文案: " + err);
        QByteArray bad = hex("010304022B00008B83");
        bad[bad.size() - 1] = static_cast<char>(bad.at(bad.size() - 1) ^ 0x01);
        check(!modbusParseReadResponse(bad, 1, 3, 2, &v, &err), "CRC 错应失败");
        check(err.contains("CRC 校验失败"), "CRC 错错误文案: " + err);
    }

    // 8) 错误：unitId 不匹配 / 功能码不匹配
    {
        QVector<quint16> v;
        QString err;
        check(!modbusParseReadResponse(hex("010304022B00008B83"), 2, 3, 2, &v, &err),
              "unitId 不匹配应失败");
        check(err.contains("unitId 不匹配"), "unitId 错误文案: " + err);

        const QByteArray rspFc4 = modbusAppendCrc(hex("01040400010002"));
        check(!modbusParseReadResponse(rspFc4, 1, 3, 2, &v, &err), "功能码不匹配应失败");
        check(err.contains("功能码不匹配"), "功能码错误文案: " + err);
    }

    // 9) 异常应答：0x83 0x02 = 读保持寄存器 非法数据地址
    {
        QVector<quint16> v;
        QString err;
        check(!modbusParseReadResponse(hex("018302C0F1"), 1, 3, 1, &v, &err), "异常应答应失败");
        check(err.contains("异常响应 0x02"), "异常码出现在错误文案: " + err);
        check(err.contains("非法数据地址"), "异常码中文解释: " + err);
        check(v.isEmpty(), "失败时 values 清空");
    }

    // 10) 未知异常码 / 异常码文字表
    {
        QVector<quint16> v;
        QString err;
        const QByteArray ex = modbusAppendCrc(hex("01837F"));
        check(!modbusParseReadResponse(ex, 1, 3, 1, &v, &err), "未知异常码应失败");
        check(err.contains("异常响应 0x7f") && err.contains("未知异常码 0x7f"), "未知异常码文案: " + err);

        check(modbusExceptionText(0x01) == "非法功能码", "异常码 01");
        check(modbusExceptionText(0x02) == "非法数据地址", "异常码 02");
        check(modbusExceptionText(0x03) == "非法数据值", "异常码 03");
        check(modbusExceptionText(0x04) == "从站设备故障", "异常码 04");
        check(modbusExceptionText(0x06) == "从站设备忙", "异常码 06");
        check(modbusExceptionText(0x0A) == "不可用网关路径", "异常码 0A");
        check(modbusExceptionText(0x0B) == "网关目标设备响应失败", "异常码 0B");
        check(modbusExceptionText(0x09) == "未知异常码 0x09", "未知异常码 09");
    }

    // 11) 错误：字节数不符（寄存器 / 线圈）、expectedCount 非法、功能码不支持
    {
        QVector<quint16> v;
        QString err;
        // byteCount=6 但实际载荷 4 字节
        const QByteArray badBc = modbusAppendCrc(hex("010306022B0000"));
        check(!modbusParseReadResponse(badBc, 1, 3, 2, &v, &err), "byteCount 与实际载荷不符应失败");
        check(err.contains("字节数不匹配"), "byteCount 错误文案: " + err);

        // 设备回了 2 个寄存器，但我们要 1 个
        check(!modbusParseReadResponse(hex("010304022B00008B83"), 1, 3, 1, &v, &err),
              "寄存器数量不符应失败");
        check(err.contains("寄存器字节数不符"), "寄存器字节数错误文案: " + err);

        // 线圈：byteCount=2 但 8 位只需 1 字节
        const QByteArray badCoil = modbusAppendCrc(hex("0101020500"));
        check(!modbusParseReadResponse(badCoil, 1, 1, 8, &v, &err), "线圈字节数不符应失败");
        check(err.contains("位字节数不符"), "位字节数错误文案: " + err);

        check(!modbusParseReadResponse(hex("010304022B00008B83"), 1, 3, 0, &v, &err),
              "expectedCount=0 应失败");
        check(err.contains("expectedCount 必须 > 0"), "expectedCount 错误文案: " + err);

        // 功能码 5 的应答拿来当读响应解析
        const QByteArray fc5 = modbusAppendCrc(hex("01050100"));
        check(!modbusParseReadResponse(fc5, 1, 5, 1, &v, &err), "不支持的功能码应失败");
        check(err.contains("不支持的功能码"), "功能码不支持文案: " + err);
    }

    // 12) 解码：u16 / s16 / u32 / s32 + scale
    {
        double out = 0.0;
        QVector<quint16> w;
        w << 0x022B; // 555
        check(modbusDecodeRegister(w, 0, "u16", 0.1, &out) && nearly(out, 55.5),
              QString("u16 555 * 0.1 = 55.5（实际 %1）").arg(out, 0, 'f', 3));
        check(modbusDecodeRegister(w, 0, "u16", 1.0, &out) && nearly(out, 555.0), "u16 scale=1");

        w.clear();
        w << 0xFFFE;
        check(modbusDecodeRegister(w, 0, "s16", 1.0, &out) && nearly(out, -2.0), "s16 0xFFFE = -2");
        check(modbusDecodeRegister(w, 0, "u16", 1.0, &out) && nearly(out, 65534.0), "u16 0xFFFE = 65534");

        w.clear();
        w << 0x0001 << 0x0002;
        check(modbusDecodeRegister(w, 0, "u32", 1.0, &out) && nearly(out, 65538.0),
              "u32 高字在前 = 0x00010002");
        check(modbusDecodeRegister(w, 0, "u32", 0.5, &out) && nearly(out, 32769.0), "u32 scale=0.5");

        w.clear();
        w << 0xFFFF << 0xFFFE;
        check(modbusDecodeRegister(w, 0, "s32", 1.0, &out) && nearly(out, -2.0), "s32 0xFFFFFFFE = -2");
        check(modbusDecodeRegister(w, 0, "u32", 1.0, &out) && nearly(out, 4294967294.0), "u32 最大附近");

        w.clear();
        w << 0x8000 << 0x0000;
        check(modbusDecodeRegister(w, 0, "s32", 1.0, &out) && nearly(out, -2147483648.0),
              "s32 0x80000000 = INT32_MIN");

        // index 偏移：从第二个字开始读 u32
        w.clear();
        w << 0x0000 << 0x0001 << 0x0002;
        check(modbusDecodeRegister(w, 1, "u32", 1.0, &out) && nearly(out, 65538.0), "u32 index=1");

        // 失败场景
        check(!modbusDecodeRegister(w, 2, "u32", 1.0, &out), "u32 只剩一个字应失败");
        check(!modbusDecodeRegister(w, 3, "u16", 1.0, &out), "index 越界应失败");
        check(!modbusDecodeRegister(w, -1, "u16", 1.0, &out), "index 负数应失败");
        check(!modbusDecodeRegister(w, 0, "f32", 1.0, &out), "不支持的 type 应失败");
        check(!modbusDecodeRegister(w, 0, "u16", 1.0, nullptr), "out 为空应失败");

        w.clear();
        w << 10;
        check(modbusDecodeRegister(w, 0, "u16", -1.0, &out) && nearly(out, -10.0), "负 scale 允许");
    }

    std::printf("%s (%d passed, %d failed)\n", g_fail == 0 ? "ALL PASSED" : "FAILED", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
