#include "mjpegserver.h"
#include <QHostAddress>
#include <QDebug>
#include <QAbstractSocket>

// 单核 A7 + 有限内存（128MB）：限制并发连接总数，含“已连上但还没发完请求”的连接
static const int kMaxClients = 8;

MjpegServer::MjpegServer(QObject *parent) : QObject(parent)
{
    qDebug() << "[HTTP] MjpegServer constructor";
    connect(&m_server, &QTcpServer::newConnection,
            this, &MjpegServer::onNewConnection);
}

bool MjpegServer::listen(quint16 port)
{
    return listen(QHostAddress::Any, port);
}

bool MjpegServer::listen(const QHostAddress &address, quint16 port)
{
    bool ok = m_server.listen(address, port);
    qDebug() << "[HTTP] listen" << address.toString() << ":" << port
             << "result:" << ok
             << "error:" << m_server.errorString();
    return ok;
}

void MjpegServer::onNewConnection()
{
    qDebug() << "[HTTP] newConnection triggered";
    while (m_server.hasPendingConnections()) {
        QTcpSocket *s = m_server.nextPendingConnection();

        qDebug() << "[HTTP] new connection from"
                 << s->peerAddress().toString()
                 << s->peerPort();

        // 连接数上限：m_reqBuf 里是还没发完请求的，m_clients 里是已经在推流的
        if (m_clients.size() + m_reqBuf.size() >= kMaxClients) {
            qDebug() << "[HTTP] too many clients, reject";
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
        qDebug() << "[HTTP] readyRead but sender is not QTcpSocket";
        return;
    }

    // 流式连接已经建立，后续数据不再按 HTTP 请求解析
    qDebug() << "[HTTP] readyRead bytes:"
             << s->bytesAvailable();
    if (m_clients.contains(s))
        return;

    QByteArray &buf = m_reqBuf[s];
    buf.append(s->readAll());

    qDebug() << "[HTTP] readyRead, buffer size:" << buf.size();

    if (buf.size() > 8192) {
        qDebug() << "[HTTP] request too large, close";
        s->disconnectFromHost();
        return;
    }

    // HTTP 请求头必须以 \r\n\r\n 结束
    if (!buf.contains("\r\n\r\n")) {
        qDebug() << "[HTTP] request incomplete";
        return;
    }

    int eol = buf.indexOf("\r\n");
    QByteArray first = (eol >= 0) ? buf.left(eol) : buf;
    QList<QByteArray> parts = first.split(' ');

    if (parts.size() < 2) {
        qDebug() << "[HTTP] bad request line:" << first;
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

    qDebug() << "[HTTP] method:" << method
             << "path:" << path;

    if (path == "/stream") {
        qDebug() << "[HTTP] start stream";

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
        qDebug() << "[HTTP] snapshot request";

        if (m_latestJpeg.isEmpty()) {
            qDebug() << "[HTTP] no jpeg yet";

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
    } else {
        qDebug() << "[HTTP] path not found:" << path;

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

    qDebug() << "[HTTP] disconnected";

    m_clients.removeAll(s);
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
            qDebug() << "[HTTP] slow client, disconnect";
            m_clients.removeAt(i);
            s->disconnectFromHost();
            continue;
        }

        qint64 written = s->write(chunk);
        if (written < 0) {
            qDebug() << "[HTTP] write failed:"
                     << s->errorString();
            m_clients.removeAt(i);
            s->disconnectFromHost();
        }
    }
}

