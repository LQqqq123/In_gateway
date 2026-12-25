#ifndef MJPEGSERVER_H
#define MJPEGSERVER_H

#include <QObject>
#include <QByteArray>
#include <QList>
#include <QHash>
#include <QTcpServer>
#include <QTcpSocket>
#include <QHostAddress>

class MjpegServer : public QObject
{
    Q_OBJECT
public:
    explicit MjpegServer(QObject *parent = nullptr);
    bool listen(quint16 port);
    // 支持指定监听地址（对应配置里的 http.bindAddress）
    bool listen(const QHostAddress &address, quint16 port);

public slots:
    void broadcastFrame(const QByteArray &jpeg);

private slots:
    void onNewConnection();
    void onReadyRead();
    void onDisconnected();

private:
    QTcpServer m_server;
    QList<QTcpSocket *> m_clients;
    QHash<QTcpSocket *, QByteArray> m_reqBuf;
    QByteArray m_latestJpeg;
};

#endif
