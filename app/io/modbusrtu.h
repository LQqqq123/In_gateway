#ifndef MODBUSRTU_H
#define MODBUSRTU_H

#include <QByteArray>
#include <QString>
#include <QVector>
#include <QtGlobal>

// Phase 2 · Modbus RTU 编解码（纯逻辑，见 docs/phase2_io.md）。
//
// 帧格式：unitId(1) + PDU + CRC16(2，低字节在前)；寄存器值大端（高字节/高字在前）。
// 串口收发（/dev/ttymxc2）在后续的 ModbusMaster 线程里用 QSerialPort 做，这里只做字节级编解码，
// 这样 CRC/异常码/字节数等最容易写错的地方都能在宿主单测覆盖。

// 标准 Modbus CRC16（多项式 0xA001，初值 0xFFFF），输入是不含 CRC 的字节
quint16 modbusCrc16(const QByteArray &data);

// 在帧尾追加 2 字节 CRC（低字节在前）
QByteArray modbusAppendCrc(const QByteArray &frame);

// 校验含末尾 2 字节 CRC 的完整帧
bool modbusCrcOk(const QByteArray &frame);

// 构造读请求（功能码 1..4）：unitId + fc + address(2 字节大端) + count(2 字节大端) + CRC
QByteArray modbusBuildReadRequest(quint8 unitId, quint8 function, quint16 address, quint16 count);

// 解析读响应（功能码 1..4 的正常应答或异常应答）。
// 成功返回 true，values 每项：
//   - 功能码 3/4：寄存器值（0..65535）
//   - 功能码 1/2：线圈/离散输入位（0 或 1）
// 失败返回 false，error 写明原因（长度/CRC/unitId/功能码/异常码/字节数不符）
bool modbusParseReadResponse(const QByteArray &frame, quint8 unitId, quint8 function,
                             int expectedCount, QVector<quint16> *values, QString *error);

// 异常码文字（Modbus Application Protocol 0x01..0x0B）；未知码返回 "未知异常码 0xNN"
QString modbusExceptionText(quint8 code);

// 把寄存器字解码成工程量：type = u16|s16|u32|s32（大端，高字在前），
// index 为 words 里的起始下标，out = 解码值 * scale。
// 返回 false 表示 type 不支持或 words 不够（u32/s32 需要两个连续字）
bool modbusDecodeRegister(const QVector<quint16> &words, int index, const QString &type,
                          double scale, double *out);

#endif // MODBUSRTU_H
