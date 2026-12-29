#include "mjpegserver.h"
#include "core/logger.h"
#include <QHostAddress>
#include <QAbstractSocket>

// 连接数上限 kMaxClients 已在 mjpegserver.h 的类内定义（/health 要把它报出去）

MjpegServer::MjpegServer(QObject *parent) : QObject(parent)
{
    LOGD("HTTP", "MjpegServer created");
    connect(&m_server, &QTcpServer::newConnection,
            this, &MjpegServer::onNewConnection);
}

bool MjpegServer::listen(quint16 port)
{
    return listen(QHostAddress::Any, port);
}

bool MjpegServer::listen(const QHostAddress &address, quint16 port)
{
    const bool ok = m_server.listen(address, port);
    if (ok) {
        LOGI("HTTP", QString("listen %1:%2 ok").arg(address.toString()).arg(port));
    } else {
        LOGE("HTTP", QString("listen %1:%2 failed: %3")
                         .arg(address.toString()).arg(port)
                         .arg(m_server.errorString()));
    }
    return ok;
}

void MjpegServer::onNewConnection()
{
    while (m_server.hasPendingConnections()) {
        QTcpSocket *s = m_server.nextPendingConnection();
        LOGD("HTTP", QString("new connection from %1:%2")
                         .arg(s->peerAddress().toString()).arg(s->peerPort()));

        // 连接数上限：m_reqBuf 里是还没发完请求的，m_clients 里是已经在推流的
        if (m_clients.size() + m_reqBuf.size() >= kMaxClients) {
            LOGW("HTTP", QString("too many clients (streaming=%1 pending=%2 max=%3), reject %4:%5")
                             .arg(m_clients.size()).arg(m_reqBuf.size()).arg(kMaxClients)
                             .arg(s->peerAddress().toString()).arg(s->peerPort()));
            s->write("HTTP/1.1 503 Service Unavailable\r\n"
                     "Content-Length: 0\r\n"
                     "Connection: close\r\n\r\n");
            s->flush();
            s->disconnectFromHost();
            if (s->state() == QAbstractSocket::UnconnectedState)
                s->deleteLater();
            continue;
        }

        // 关闭Nagle算法，避免小包（响应头/首帧）被延迟合并
        s->setSocketOption(QAbstractSocket::LowDelayOption, 1);

        connect(s, &QTcpSocket::readyRead,
                this, &MjpegServer::onReadyRead);

        connect(s, &QTcpSocket::disconnected,
                this, &MjpegServer::onDisconnected);

        m_reqBuf.insert(s, QByteArray());
    }
}


void MjpegServer::onReadyRead()
{
    QTcpSocket *s = qobject_cast<QTcpSocket *>(sender());
    if (!s) {
        LOGW("HTTP", "readyRead but sender is not QTcpSocket");
        return;
    }

    // 流式连接已经建立，后续数据不再按 HTTP 请求解析
    LOGD("HTTP", QString("readyRead %1 bytes").arg(s->bytesAvailable()));
    if (m_clients.contains(s))
        return;

    QByteArray &buf = m_reqBuf[s];
    buf.append(s->readAll());

    LOGD("HTTP", QString("request buffer size %1").arg(buf.size()));

    if (buf.size() > 8192) {
        LOGW("HTTP", QString("request too large (%1 bytes), close").arg(buf.size()));
        s->disconnectFromHost();
        return;
    }

    // HTTP 请求头必须以 \r\n\r\n 结束
    if (!buf.contains("\r\n\r\n")) {
        LOGD("HTTP", "request incomplete");
        return;
    }

    int eol = buf.indexOf("\r\n");
    QByteArray first = (eol >= 0) ? buf.left(eol) : buf;
    QList<QByteArray> parts = first.split(' ');

    if (parts.size() < 2) {
        LOGW("HTTP", QString("bad request line: %1").arg(QString::fromLatin1(first)));
        s->write("HTTP/1.1 400 Bad Request\r\n"
                 "Content-Length: 0\r\n"
                 "Connection: close\r\n\r\n");
        s->flush();
        // 先摘掉请求缓存再断开：disconnectFromHost() 可能同步触发 onDisconnected()
        m_reqBuf.remove(s);
        s->disconnectFromHost();
        return;
    }

    QByteArray method = parts.at(0);
    QByteArray path = parts.at(1);

    int q = path.indexOf('?');
    if (q >= 0)
        path = path.left(q);

    if (path == "/stream") {
        LOGI("HTTP", QString("stream start: %1 %2 from %3:%4")
                         .arg(QString::fromLatin1(method), QString::fromLatin1(path))
                         .arg(s->peerAddress().toString()).arg(s->peerPort()));

        const QByteArray header =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n"
            "Cache-Control: no-cache\r\n"
            "Pragma: no-cache\r\n"
            "Connection: close\r\n"
            "\r\n";

        s->write(header);
        s->flush();

        m_clients.append(s);
        m_reqBuf.remove(s);
    } else if (path == "/snapshot") {
        // 抓图是低频轮询接口，正常请求只打 debug：默认 info 时不能每次抓图都写一行 SD 日志
        LOGD("HTTP", QString("snapshot request from %1:%2")
                         .arg(s->peerAddress().toString()).arg(s->peerPort()));

        if (m_latestJpeg.isEmpty()) {
            LOGW("HTTP", "snapshot requested but no frame yet, 503");

            s->write("HTTP/1.1 503 Service Unavailable\r\n"
                     "Content-Length: 0\r\n"
                     "Connection: close\r\n\r\n");
        } else {
            QByteArray header =
                "HTTP/1.1 200 OK\r\n"
                "Content-Type: image/jpeg\r\n"
                "Content-Length: " +
                QByteArray::number(m_latestJpeg.size()) +
                "\r\nConnection: close\r\n\r\n";

            s->write(header);
            s->write(m_latestJpeg);
        }

        s->flush();
        m_reqBuf.remove(s);
        s->disconnectFromHost();
    } else if (path == "/health") {
        // 现场排查接口：能拿到 200 就说明主循环还活着（采集线程卡死/掉线由 JSON 里的 ok/reasons 反映）。
        // 轮询可能很勤，这里只打 debug：默认 info 等级不能因为一次探活就写一行 SD 日志。
        LOGD("HTTP", QString("health request from %1:%2")
                         .arg(s->peerAddress().toString()).arg(s->peerPort()));

        QByteArray body;
        if (m_healthProvider) {
            body = buildHealthJson(m_healthProvider());
        } else {
            // 没注入 provider（理论上只有接线漏了）也要给出可读正文，不 404
            body = QByteArrayLiteral("{\"ok\":false,\"reasons\":[\"no-health-provider\"]}");
            LOGW("HTTP", "health requested but no provider set");
        }

        // 状态码恒为 200，健康与否看正文 ok/reasons（curl -s 拿得到正文；curl -f 不会报错）
        s->write("HTTP/1.1 200 OK\r\n"
                 "Content-Type: application/json\r\n"
                 "Cache-Control: no-store\r\n"
                 "Content-Length: " + QByteArray::number(body.size()) + "\r\n"
                 "Connection: close\r\n\r\n");
        s->write(body);
        s->flush();
        m_reqBuf.remove(s);
        s->disconnectFromHost();
    } else {
        LOGW("HTTP", QString("404 %1 %2 from %3:%4")
                         .arg(QString::fromLatin1(method), QString::fromLatin1(path))
                         .arg(s->peerAddress().toString()).arg(s->peerPort()));

        s->write("HTTP/1.1 404 Not Found\r\n"
                 "Content-Length: 0\r\n"
                 "Connection: close\r\n\r\n");

        s->flush();
        m_reqBuf.remove(s);
        s->disconnectFromHost();
    }
}

void MjpegServer::onDisconnected()
{
    QTcpSocket *s = qobject_cast<QTcpSocket *>(sender());
    if (!s)
        return;

    // 推流客户端的断开是长期连接事件，记 info；还没开始推流就断开的（抓图、扫描）只记 debug
    const bool wasStreaming = m_clients.removeAll(s) > 0;
    if (wasStreaming) {
        LOGI("HTTP", QString("stream client disconnected: %1:%2")
                         .arg(s->peerAddress().toString()).arg(s->peerPort()));
    } else {
        LOGD("HTTP", "non-stream connection closed");
    }

    m_reqBuf.remove(s);
    s->deleteLater();
}

void MjpegServer::broadcastFrame(const QByteArray &jpeg)
{
    m_latestJpeg = jpeg;

    QByteArray chunk;
    chunk.append("--frame\r\n");
    chunk.append("Content-Type: image/jpeg\r\n");
    chunk.append("Content-Length: ");
    chunk.append(QByteArray::number(jpeg.size()));
    chunk.append("\r\n\r\n");
    chunk.append(jpeg);
    chunk.append("\r\n");

    for (int i = m_clients.size() - 1; i >= 0; --i) {
        QTcpSocket *s = m_clients.at(i);

        // 注意：必须先把它从 m_clients 里摘掉再调用 disconnectFromHost()。
        // 没有待发数据时 disconnectFromHost() 会同步发出 disconnected()，
        // onDisconnected() 里会再次操作 m_clients，导致下标 i 失效。
        if (!s || s->state() != QAbstractSocket::ConnectedState) {
            m_clients.removeAt(i);
            if (s) {
                s->disconnectFromHost();
                s->deleteLater();
            }
            continue;
        }

        // 发送缓冲区过大，说明客户端接收太慢，断开该客户端
        if (s->bytesToWrite() > 512 * 1024) {
            LOGW("HTTP", QString("slow client (bytesToWrite=%1), disconnect %2:%3")
                             .arg(s->bytesToWrite())
                             .arg(s->peerAddress().toString()).arg(s->peerPort()));
            m_clients.removeAt(i);
            s->disconnectFromHost();
            continue;
        }

        qint64 written = s->write(chunk);
        if (written < 0) {
            LOGW("HTTP", QString("write failed: %1").arg(s->errorString()));
            m_clients.removeAt(i);
            s->disconnectFromHost();
        }
    }
}

