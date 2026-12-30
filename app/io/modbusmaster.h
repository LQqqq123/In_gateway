#ifndef MODBUSMASTER_H
#define MODBUSMASTER_H

#include "core/gatewayconfig.h"

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QMutex>
#include <QObject>
#include <QString>
#include <QThread>
#include <atomic>

// Phase 2 · Modbus RTU 主站运行时（/dev/ttymxc2；见 docs/phase2_io.md §6）。
//
// 串口用 termios（板上只有 libQt5SerialPort 运行库、.pro 也没链接它；termios 不引入新依赖）。
// RS485 收发器方向控制（RTS 还是 GPIO）还没照原理图确认：现在按全双工串口收发，
// 要加方向控制时改 TermiosSerialTransport::write()/read()（收发切换点集中在这两处）。
//
// 分层（宿主单测只测中间那层，不碰真串口）：
//   ModbusTransport            收发抽象（单测用假实现回放字节流，板上用 TermiosSerialTransport）
//   TermiosSerialTransport     open/tcsetattr 原始模式 + poll 超时读写
//   ModbusMasterWorker         组请求 → 发送 → 按功能码组帧读应答 → CRC/解析 → 解码工程量；
//                              轮询周期 pollIntervalMs，串口坏了关掉、下一拍重开
//   ModbusMaster               主线程门面：起/停工作线程、转发信号、状态快照

struct ModbusValue
{
    QString name;
    QString unit;
    double value = 0.0;
    bool ok = false;
    QString error;
};

struct ModbusStatus
{
    bool running = false;
    bool connected = false;
    qint64 polls = 0;
    int consecutiveErrors = 0;  // 连续失败的轮询次数（整轮有一个寄存器失败就算）
    QString lastError;          // 最近一次错误（不自动清；当前状态看 values 的 ok）
    QList<ModbusValue> values;
};

class ModbusTransport
{
public:
    virtual ~ModbusTransport() {}

    virtual bool open(const GatewayConfig::Modbus &cfg, QString *error) = 0;
    virtual void close() = 0;
    virtual bool isOpen() const = 0;
    virtual bool write(const QByteArray &data, QString *error) = 0;
    // 最多等 timeoutMs 读当前可用字节。超时返回空且 *error 为空；传输错误返回空并写 error
    virtual QByteArray read(int timeoutMs, QString *error) = 0;
    // 丢掉接收缓冲里的残留（上一帧尾巴 / 线路噪声）
    virtual void discardInput() = 0;
};

class TermiosSerialTransport : public ModbusTransport
{
public:
    TermiosSerialTransport();
    ~TermiosSerialTransport() override;

    bool open(const GatewayConfig::Modbus &cfg, QString *error) override;
    void close() override;
    bool isOpen() const override { return m_fd >= 0; }
    bool write(const QByteArray &data, QString *error) override;
    QByteArray read(int timeoutMs, QString *error) override;
    void discardInput() override;

private:
    int m_fd = -1;
};

class ModbusMasterWorker : public QObject
{
    Q_OBJECT
public:
    // transport 为空时自建 TermiosSerialTransport（随 worker 析构）；外部传入的由调用方持有
    explicit ModbusMasterWorker(const GatewayConfig::Modbus &cfg, ModbusTransport *transport = nullptr);
    ~ModbusMasterWorker() override;

    void requestStop();

    // 一次完整轮询：串口没开就开 → 逐条寄存器 发请求/收响应/解析/解码 → 更新状态 + 日志。
    // 整轮全成功返回 true；有寄存器失败返回 false 并写 *error（第一条失败原因）
    bool pollOnce(QString *error);
    ModbusStatus status() const;

    // 按功能码从通道收齐一帧应答（异常应答 5 字节；fc1..4 = 3 + byteCount）；
    // 收齐才交给 modbusParseReadResponse，超时/传输错误返回空并写 *error。
    // 公开给单测：直接喂假 transport 的字节流，验证分片/垃圾字节/超时边界。
    QByteArray readResponse(int timeoutMs, QString *error, bool *transportError = nullptr);

public slots:
    // 线程入口：循环 pollOnce，间隔 pollIntervalMs（20ms 切片，可被 requestStop 打断）
    void run();

signals:
    void valuesUpdated();

private:
    bool readRegister(const GatewayConfig::Modbus::Register &rg, double *out,
                      QString *error, bool *transportError);
    void logValueChanges(const QList<ModbusValue> &values);

    GatewayConfig::Modbus m_cfg;
    ModbusTransport *m_transport = nullptr;
    bool m_ownTransport = false;
    std::atomic<bool> m_stop{false};

    mutable QMutex m_statusMutex;
    ModbusStatus m_status;
    QList<ModbusValue> m_lastLogged;  // 上次打日志时的读数（只在变化时打一行 info）
};

class ModbusMaster : public QObject
{
    Q_OBJECT
public:
    explicit ModbusMaster(const GatewayConfig::Modbus &cfg, QObject *parent = nullptr);
    ~ModbusMaster() override;

    bool start();
    void stop();
    bool isRunning() const { return m_worker != nullptr; }

    // 线程安全：最近一次状态快照（给 /health / 排查用）
    ModbusStatus lastStatus() const;

signals:
    void valuesUpdated();

private:
    GatewayConfig::Modbus m_cfg;
    QThread m_thread;
    ModbusMasterWorker *m_worker = nullptr;
    mutable ModbusStatus m_lastStatus;  // 停掉后 lastStatus() 还能看到最后一次快照
};

#endif // MODBUSMASTER_H
