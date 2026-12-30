#include "modbusrtu.h"

namespace {

quint8 u8At(const QByteArray &b, int i)
{
    // QByteArray::at 返回 char（有符号），转 quint8 取低 8 位，正是我们要的
    return static_cast<quint8>(b.at(i));
}

quint16 be16(quint8 hi, quint8 lo)
{
    return static_cast<quint16>((static_cast<quint16>(hi) << 8) | lo);
}

} // namespace

quint16 modbusCrc16(const QByteArray &data)
{
    quint16 crc = 0xFFFF;
    for (int i = 0; i < data.size(); ++i) {
        crc = static_cast<quint16>(crc ^ u8At(data, i));
        for (int bit = 0; bit < 8; ++bit) {
            if (crc & 0x0001)
                crc = static_cast<quint16>((crc >> 1) ^ 0xA001);
            else
                crc = static_cast<quint16>(crc >> 1);
        }
    }
    return crc;
}

QByteArray modbusAppendCrc(const QByteArray &frame)
{
    const quint16 crc = modbusCrc16(frame);
    QByteArray out = frame;
    out.append(static_cast<char>(crc & 0xFF));
    out.append(static_cast<char>((crc >> 8) & 0xFF));
    return out;
}

bool modbusCrcOk(const QByteArray &frame)
{
    // 最短合法帧是异常应答：unit + fc(0x80|n) + code + CRC = 5 字节；这里只做通用校验
    if (frame.size() < 4)
        return false;
    const QByteArray body = frame.left(frame.size() - 2);
    const quint16 crc = modbusCrc16(body);
    const quint8 lo = u8At(frame, frame.size() - 2);
    const quint8 hi = u8At(frame, frame.size() - 1);
    return lo == (crc & 0xFF) && hi == ((crc >> 8) & 0xFF);
}

QByteArray modbusBuildReadRequest(quint8 unitId, quint8 function, quint16 address, quint16 count)
{
    QByteArray pdu;
    pdu.reserve(8);
    pdu.append(static_cast<char>(unitId));
    pdu.append(static_cast<char>(function));
    pdu.append(static_cast<char>((address >> 8) & 0xFF));
    pdu.append(static_cast<char>(address & 0xFF));
    pdu.append(static_cast<char>((count >> 8) & 0xFF));
    pdu.append(static_cast<char>(count & 0xFF));
    return modbusAppendCrc(pdu);
}

bool modbusParseReadResponse(const QByteArray &frame, quint8 unitId, quint8 function,
                             int expectedCount, QVector<quint16> *values, QString *error)
{
    if (values)
        values->clear();
    if (error)
        error->clear();

    if (!values)
        return false;
    if (frame.size() < 5) {
        if (error) *error = QString("响应长度不足: %1 字节").arg(frame.size());
        return false;
    }
    if (!modbusCrcOk(frame)) {
        if (error) *error = QStringLiteral("CRC 校验失败");
        return false;
    }
    const quint8 u = u8At(frame, 0);
    if (u != unitId) {
        if (error) *error = QString("unitId 不匹配: 期望 %1 实际 %2").arg(unitId).arg(u);
        return false;
    }

    const quint8 fc = u8At(frame, 1);
    // 异常应答：功能码最高位置 1，第三字节是异常码
    if (fc == static_cast<quint8>(function | 0x80)) {
        const quint8 code = u8At(frame, 2);
        if (error) {
            *error = QString("设备返回异常响应 0x%1 (%2)")
                         .arg(code, 2, 16, QLatin1Char('0'))
                         .arg(modbusExceptionText(code));
        }
        return false;
    }
    if (fc != function) {
        if (error) *error = QString("功能码不匹配: 期望 %1 实际 %2").arg(function).arg(fc);
        return false;
    }
    if (expectedCount <= 0) {
        if (error) *error = QStringLiteral("expectedCount 必须 > 0");
        return false;
    }

    const int byteCount = static_cast<int>(u8At(frame, 2));
    const int payloadLen = frame.size() - 5; // 去掉 unit(1)+fc(1)+byteCount(1)+CRC(2)
    if (byteCount != payloadLen) {
        if (error) *error = QString("字节数不匹配: byteCount=%1 实际载荷 %2").arg(byteCount).arg(payloadLen);
        return false;
    }

    if (function == 3 || function == 4) {
        if (byteCount != expectedCount * 2) {
            if (error) *error = QString("寄存器字节数不符: 期望 %1 实际 %2")
                                    .arg(expectedCount * 2).arg(byteCount);
            return false;
        }
        values->reserve(expectedCount);
        for (int i = 0; i < expectedCount; ++i) {
            const int off = 3 + i * 2;
            values->append(be16(u8At(frame, off), u8At(frame, off + 1)));
        }
        return true;
    }

    if (function == 1 || function == 2) {
        const int needBytes = (expectedCount + 7) / 8;
        if (byteCount != needBytes) {
            if (error) *error = QString("位字节数不符: 期望 %1 实际 %2").arg(needBytes).arg(byteCount);
            return false;
        }
        values->reserve(expectedCount);
        for (int i = 0; i < expectedCount; ++i) {
            const quint8 b = u8At(frame, 3 + i / 8);
            values->append(static_cast<quint16>((b >> (i % 8)) & 0x01));
        }
        return true;
    }

    if (error) *error = QString("不支持的功能码: %1（只支持读 1..4）").arg(function);
    return false;
}

QString modbusExceptionText(quint8 code)
{
    switch (code) {
    case 0x01: return QStringLiteral("非法功能码");
    case 0x02: return QStringLiteral("非法数据地址");
    case 0x03: return QStringLiteral("非法数据值");
    case 0x04: return QStringLiteral("从站设备故障");
    case 0x05: return QStringLiteral("确认（请求已接受，处理中）");
    case 0x06: return QStringLiteral("从站设备忙");
    case 0x08: return QStringLiteral("存储奇偶性差错");
    case 0x0A: return QStringLiteral("不可用网关路径");
    case 0x0B: return QStringLiteral("网关目标设备响应失败");
    default:
        return QString("未知异常码 0x%1").arg(code, 2, 16, QLatin1Char('0'));
    }
}

bool modbusDecodeRegister(const QVector<quint16> &words, int index, const QString &type,
                          double scale, double *out)
{
    if (!out)
        return false;
    if (index < 0 || index >= words.size())
        return false;

    const quint16 w0 = words.at(index);
    if (type == QLatin1String("u16")) {
        *out = static_cast<double>(w0) * scale;
        return true;
    }
    if (type == QLatin1String("s16")) {
        *out = static_cast<double>(static_cast<qint16>(w0)) * scale;
        return true;
    }
    if (type == QLatin1String("u32") || type == QLatin1String("s32")) {
        if (index + 1 >= words.size())
            return false;
        const quint32 u32 = (static_cast<quint32>(w0) << 16)
                            | static_cast<quint32>(words.at(index + 1));
        if (type == QLatin1String("u32"))
            *out = static_cast<double>(u32) * scale;
        else
            *out = static_cast<double>(static_cast<qint32>(u32)) * scale;
        return true;
    }
    return false;
}
