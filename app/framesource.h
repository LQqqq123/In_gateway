#ifndef FRAMESOURCE_H
#define FRAMESOURCE_H

#include <QObject>
#include <QByteArray>

class FrameSource : public QObject
{
    Q_OBJECT
public:
    explicit FrameSource(QObject *parent = nullptr) : QObject(parent) {}
    virtual ~FrameSource() = default;

    virtual bool start() = 0;
    virtual void stop() = 0;

signals:
    void frameReady(const QByteArray &jpeg);
    void status(const QString &msg);
};

#endif
