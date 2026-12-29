#ifndef MJPEGSERVER_H
#define MJPEGSERVER_H

#include "healthjson.h"

#include <QObject>
#include <QByteArray>
#include <QList>
#include <QHash>
#include <QTcpServer>
#include <QTcpSocket>
#include <QHostAddress>

#include <functional>

class MjpegServer : public QObject
{
    Q_OBJECT
public:
    // /health 的数据提供者：main 里注入，返回一次运行状态快照（由 buildHealthJson 转成 JSON 正文）。
    // 只在主线程被调用（/health 请求在事件循环里，lastStats() 也由主线程槽更新），不需要加锁。
    // 没注入时 /health 返回 ok=false + reasons=["no-health-provider"]（不 404，方便排查接线）。
    using HealthProvider = std::function<HealthInfo()>;
    void setHealthProvider(HealthProvider provider) { m_healthProvider = provider; }

    explicit MjpegServer(QObject *parent = nullptr);
    bool listen(quint16 port);
    // 支持指定监听地址（对应配置里的 http.bindAddress）
    bool listen(const QHostAddress &address, quint16 port);

    // /health 用的计数：正在推流的客户端数 / 并发上限
    int streamingClients() const { return m_clients.size(); }
    int maxClients() const { return kMaxClients; }

    // 相机掉线（state != streaming）时由 main 调用：丢掉缓存的最后一帧，
    // /snapshot 随后返回 503（而不是一直拿掉线前的旧图），和 /health 的 camera-<state> 口径一致。
    // /stream 的长连接不受影响（继续挂着等重连后的新帧）。
    void clearLatestFrame() { m_latestJpeg.clear(); }

public slots:
    void broadcastFrame(const QByteArray &jpeg);

private slots:
    void onNewConnection();
    void onReadyRead();
    void onDisconnected();

private:
    // 单核 A7 + 有限内存（128MB）：限制并发连接总数，含“已连上但还没发完请求”的连接。
    // 用 enum 而不是 static const int：C++11 下后者被 odr-use 时还要在 .cpp 里再定义一次。
    enum { kMaxClients = 8 };

    QTcpServer m_server;
    QList<QTcpSocket *> m_clients;
    QHash<QTcpSocket *, QByteArray> m_reqBuf;
    QByteArray m_latestJpeg;
    HealthProvider m_healthProvider;
};

#endif
