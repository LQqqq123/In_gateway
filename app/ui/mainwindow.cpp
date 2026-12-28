#include "mainwindow.h"

#include <QDateTime>
#include <QImage>
#include <QLabel>
#include <QPixmap>
#include <QSizePolicy>
#include <QThread>
#include <QVBoxLayout>

// 单核A7上预览限速约5fps，把CPU时间留给采集和HTTP推流
static const qint64 kPreviewIntervalMs = 200;

PreviewDecoder::PreviewDecoder(QObject *parent) : QObject(parent)
{
}

void PreviewDecoder::decode(const QByteArray &jpeg, const QSize &target)
{
    QImage img;
    if (!img.loadFromData(jpeg) || img.isNull()) {
        emit imageReady(QImage());
        return;
    }
    emit imageReady(img.scaled(target, Qt::KeepAspectRatio, Qt::FastTransformation));
}

MainWindow::MainWindow(QWidget *parent) : QWidget(parent)
{
    setStyleSheet("background-color: black; color: white;");

    QVBoxLayout *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    m_info = new QLabel(this);
    m_info->setStyleSheet("background-color: #222; color: #0f0; padding: 4px;");
    m_info->setFixedHeight(28);

    m_view = new QLabel(this);
    m_view->setAlignment(Qt::AlignCenter);
    m_view->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    layout->addWidget(m_info);
    layout->addWidget(m_view, 1);

    m_lastFpsMs = QDateTime::currentMSecsSinceEpoch();

    m_decodeThread = new QThread(this);
    m_decoder = new PreviewDecoder;
    m_decoder->moveToThread(m_decodeThread);
    connect(this, &MainWindow::frameRequested,
            m_decoder, &PreviewDecoder::decode, Qt::QueuedConnection);
    connect(m_decoder, &PreviewDecoder::imageReady,
            this, &MainWindow::onPreviewImage, Qt::QueuedConnection);
    connect(m_decodeThread, &QThread::finished,
            m_decoder, &QObject::deleteLater);
    m_decodeThread->start();

    updateInfo();
}

MainWindow::~MainWindow()
{
    m_decodeThread->quit();
    if (!m_decodeThread->wait(3000)) {
        // 解码线程还在解大图时不能让 QThread 带着运行中的线程被析构（会 abort）
        m_decodeThread->terminate();
        m_decodeThread->wait(1000);
        // 线程是被强杀的，事件循环不会再跑，finished→deleteLater 永远送不到，
        // 这里断开连接并手工释放，否则 m_decoder 泄漏且变成野指针
        QObject::disconnect(m_decodeThread, nullptr, m_decoder, nullptr);
        delete m_decoder;
        m_decoder = nullptr;
    }
}

void MainWindow::onFrameReady(const QByteArray &jpeg)
{
    // 只负责把帧丢给解码线程：上一帧还没解完或未到预览间隔就直接丢弃，禁止在GUI线程做解码
    qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (m_decodeBusy)
        return;
    if (m_lastDecodeMs != 0 && (now - m_lastDecodeMs) < kPreviewIntervalMs)
        return;

    QSize target = m_view->size();
    if (!target.isValid() || target.width() < 16 || target.height() < 16)
        target = QSize(1024, 600);

    m_lastDecodeMs = now;
    m_decodeBusy = true;
    emit frameRequested(jpeg, target);
}

void MainWindow::onPreviewImage(const QImage &img)
{
    m_decodeBusy = false;

    if (img.isNull()) {
        m_decodeFailCount++;
        updateInfo();
        return;
    }

    m_frameSize = img.size();
    m_view->setPixmap(QPixmap::fromImage(img));

    m_decodeCount++;
    qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_lastFpsMs >= 1000) {
        m_fps = m_decodeCount;
        m_decodeCount = 0;
        m_lastFpsMs = now;
    }
    updateInfo();
}

void MainWindow::onStatus(const QString &msg)
{
    m_status = msg;
    updateInfo();
}

void MainWindow::updateInfo()
{
    QString sizeStr = m_frameSize.isValid()
        ? QString("%1x%2").arg(m_frameSize.width()).arg(m_frameSize.height())
        : QString("no-frame");

    m_info->setText(QString("V4L2 | %1 | preview=%2fps | fail=%3 | %4")
                    .arg(sizeStr).arg(m_fps).arg(m_decodeFailCount).arg(m_status));
}
