#ifndef GPIOPOLLER_H
#define GPIOPOLLER_H

#include "core/gatewayconfig.h"
#include "io/gpiologic.h"

#include <QHash>
#include <QList>
#include <QMutex>
#include <QObject>
#include <QString>
#include <QThread>
#include <atomic>

// Phase 2 · GPIO 运行时（sysfs 轮询 + 消抖；见 docs/phase2_io.md §6）。
//
// 板上 4.9 内核 sysfs GPIO 没有边沿中断（edge 只有 none），输入只能轮询；输出按命令写。
// 分层（宿主单测只测中间那层，不需要 /sys）：
//   GpioBackend              sysfs 读写的抽象（单测用假实现，板上用 SysfsGpioBackend）
//   SysfsGpioBackend         直接读写 /sys/class/gpio（root 可换，单测可指向临时目录）
//   GpioWorker               prepare() 导出/定方向/写输出初值；pollOnce(nowMs) 读输入→消抖→事件；
//                            setOutput(name, level) 只登记期望值，由 pollOnce 落地
//                            （不在调用线程里碰 sysfs，避免多线程写同一个 sysfs 文件）
//   GpioPoller               主线程门面：起/停工作线程（QThread + 常驻 run()）、转发信号、状态快照

struct GpioPinState
{
    QString name;
    int pin = -1;
    bool activeLow = false;
    bool level = false;  // 逻辑值（activeLow 已换算）
    bool ok = false;     // 最近一次读/写是否成功
    QString error;       // ok=false 时的原因（ok=true 时为空）
};

struct GpioStatus
{
    bool running = false;
    bool prepared = false;      // 全部 pin 都导出/定方向成功
    qint64 pollCount = 0;
    quint64 events = 0;         // 输入稳定翻转次数（消抖后）
    QString lastError;          // 最近一次错误（成功后不清；当前状态看各 pin 的 ok）
    QList<GpioPinState> inputs;
    QList<GpioPinState> outputs;
};

class GpioBackend
{
public:
    virtual ~GpioBackend() {}

    // 导出并设为输入/输出。pin 已导出（内核返回 EBUSY）不算失败。
    virtual bool prepareInput(int pin, QString *error) = 0;
    virtual bool prepareOutput(int pin, QString *error) = 0;
    // raw 电平（0/1，未做 activeLow 换算）
    virtual bool writeRaw(int pin, int rawLevel, QString *error) = 0;
    // 读 raw 电平：返回 0/1；失败返回 -1 并写 error
    virtual int readRaw(int pin, QString *error) = 0;
    // 停止时把本进程 export 的 pin unexport；不是本进程导出的不动
    virtual void release(int pin) = 0;
};

class SysfsGpioBackend : public GpioBackend
{
public:
    explicit SysfsGpioBackend(const QString &root = QStringLiteral("/sys/class/gpio"));
    ~SysfsGpioBackend() override;

    bool prepareInput(int pin, QString *error) override;
    bool prepareOutput(int pin, QString *error) override;
    bool writeRaw(int pin, int rawLevel, QString *error) override;
    int readRaw(int pin, QString *error) override;
    void release(int pin) override;

private:
    bool exportPin(int pin, QString *error);
    bool writeText(const QString &path, const QByteArray &text, QString *error, bool *busy = nullptr);

    QString m_root;
    QList<int> m_exported;  // 本进程 export 成功的 pin（停止时只还这些）
};

class GpioWorker : public QObject
{
    Q_OBJECT
public:
    // backend 为空时自建 SysfsGpioBackend（随 worker 析构）；外部传入的由调用方持有
    explicit GpioWorker(const GatewayConfig::Gpio &cfg, GpioBackend *backend = nullptr);
    ~GpioWorker() override;

    void requestStop();

    // 导出 + 定方向 + 写输出初值。某个 pin 失败不会中断，其余 pin 照常工作；
    // 有任何 pin 失败返回 false（每个 pin 的 ok/error 在 status() 里）
    bool prepare();
    // 一个轮询周期：先落地待写输出，再读全部输入（nowMs 用单调毫秒，消抖按它算）
    void pollOnce(qint64 nowMs);
    // 登记输出期望值（线程安全）；返回 false = 配置里没有这个输出名
    bool setOutput(const QString &name, bool logical);
    GpioStatus status() const;

public slots:
    // 线程入口：prepare → 常驻轮询（20ms 切片等 pollIntervalMs，可被 requestStop 打断）→ release
    void run();

signals:
    void inputChanged(const QString &name, int pin, bool level);
    void outputChanged(const QString &name, int pin, bool level);

private:
    struct InputRt {
        GatewayConfig::Gpio::Input cfg;
        GpioDebouncer deb;
        bool prepared = false;
        bool ok = false;
        bool level = false;
        QString error;
        explicit InputRt(const GatewayConfig::Gpio::Input &c);
    };
    struct OutputRt {
        GatewayConfig::Gpio::Output cfg;
        bool prepared = false;
        bool ok = false;
        bool level = false;  // 当前逻辑值（已写入的）
        bool want = false;   // 期望逻辑值（setOutput / initial 设置）
        QString error;
        explicit OutputRt(const GatewayConfig::Gpio::Output &c);
    };

    void publishStatus();

    GatewayConfig::Gpio m_cfg;
    GpioBackend *m_backend = nullptr;
    bool m_ownBackend = false;
    QList<InputRt> m_inputs;
    QList<OutputRt> m_outputs;
    std::atomic<bool> m_stop{false};

    mutable QMutex m_mutex;       // 保护 m_pending 与 m_status
    QHash<QString, bool> m_pending;  // setOutput 登记、下次 pollOnce 落地
    GpioStatus m_status;
};

class GpioPoller : public QObject
{
    Q_OBJECT
public:
    explicit GpioPoller(const GatewayConfig::Gpio &cfg, QObject *parent = nullptr);
    ~GpioPoller() override;

    bool start();
    void stop();
    bool isRunning() const { return m_worker != nullptr; }

    // 线程安全：登记输出逻辑值（真值在 worker 的下一拍落地，成功与否看 lastStatus() 的 ok）
    bool setOutput(const QString &name, bool logical);
    // 线程安全：最近一次状态快照（给 /health / 排查用）
    GpioStatus lastStatus() const;

signals:
    void inputChanged(const QString &name, int pin, bool level);
    void outputChanged(const QString &name, int pin, bool level);

private:
    GatewayConfig::Gpio m_cfg;
    QThread m_thread;
    GpioWorker *m_worker = nullptr;
    mutable GpioStatus m_lastStatus;  // 停掉后 lastStatus() 还能看到最后一次快照
};

#endif // GPIOPOLLER_H
