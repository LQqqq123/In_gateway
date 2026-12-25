#ifndef MAINWINDOW_H
#define MAINWINDOW_H

#include <QWidget>
#include <QByteArray>
#include <QImage>
#include <QSize>
#include <QString>

class QLabel;
class QThread;

// JPEG解码/缩放放在独立线程，避免阻塞GUI事件循环（单核A7上解码720p JPEG耗时数十到上百毫秒）
class PreviewDecoder : public QObject
{
    Q_OBJECT
public:
    explicit PreviewDecoder(QObject *parent = nullptr);

public slots:
    void decode(const QByteArray &jpeg, const QSize &target);

signals:
    void imageReady(const QImage &image);
};

class MainWindow : public QWidget
{
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

public slots:
    void onFrameReady(const QByteArray &jpeg);
    void onStatus(const QString &msg);

signals:
    void frameRequested(const QByteArray &jpeg, const QSize &target);

private slots:
    void onPreviewImage(const QImage &image);

private:
    void updateInfo();

    QLabel *m_view = nullptr;
    QLabel *m_info = nullptr;
    QString m_status;
    QSize m_frameSize;
    QThread *m_decodeThread = nullptr;
    PreviewDecoder *m_decoder = nullptr;
    qint64 m_lastDecodeMs = 0;
    qint64 m_lastFpsMs = 0;
    int m_decodeCount = 0;
    int m_fps = 0;
    int m_decodeFailCount = 0;
    bool m_decodeBusy = false;
};

#endif
