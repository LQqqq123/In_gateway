#include "healthjson.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QStringList>
#include <QtMath>

QByteArray buildHealthJson(const HealthInfo &info)
{
    const FrameStats &s = info.camera;
    const QString state = s.state.isEmpty() ? QStringLiteral("unknown") : s.state;

    // 判定顺序固定（同一组输入 reasons 顺序恒定，便于 grep/单测）：
    // 先相机状态，再配置错误。
    QStringList reasons;
    if (state != QLatin1String("streaming")) {
        reasons << QStringLiteral("camera-%1").arg(state);
    } else if (s.lastFrameAgeMs < 0) {
        reasons << QStringLiteral("no-frame-yet");
    } else if (s.lastFrameAgeMs > kNoFrameDegradeMs) {
        reasons << QStringLiteral("no-frame");
    }
    if (!info.configError.isEmpty())
        reasons << QStringLiteral("config-error");

    QJsonObject camera;
    camera.insert("state", state);
    camera.insert("dev", s.dev);
    camera.insert("width", s.width);
    camera.insert("height", s.height);
    // fps 保留 1 位小数：和 stats 日志行一致，避免 14.925373134328358 这种长尾
    camera.insert("fps", static_cast<double>(qRound(s.fps * 10.0)) / 10.0);
    // 计数类字段用 double 承载：JSON 数字本来就没有整数类型，2^53 以内的值精确
    camera.insert("framesIn", static_cast<double>(s.framesIn));
    camera.insert("framesOut", static_cast<double>(s.framesOut));
    camera.insert("framesDropped", static_cast<double>(s.framesDropped));
    camera.insert("bytesLast", static_cast<double>(s.bytesLast));
    camera.insert("bytesTotal", static_cast<double>(s.bytesTotal));
    camera.insert("lastFrameAgeMs", static_cast<double>(s.lastFrameAgeMs));
    camera.insert("reconnects", static_cast<double>(s.reconnects));
    camera.insert("attempt", s.attempt);

    QJsonObject config;
    config.insert("path", info.configPath);
    config.insert("error", info.configError);

    QJsonObject http;
    http.insert("clients", info.httpClients);
    http.insert("maxClients", info.httpMaxClients);

    QJsonObject root;
    root.insert("ok", reasons.isEmpty());
    root.insert("reasons", QJsonArray::fromStringList(reasons));
    root.insert("gatewayId", info.gatewayId);
    root.insert("uptimeSec", static_cast<double>(info.uptimeMs > 0 ? info.uptimeMs / 1000 : 0));
    root.insert("timeValid", info.timeValid);
    // 墙钟无效（板上 1970）时给 null，别把假的 1970 时间戳喂给监控侧
    root.insert("time", info.timeValid ? QJsonValue(info.timeUtc) : QJsonValue(QJsonValue::Null));
    root.insert("config", config);
    root.insert("camera", camera);
    root.insert("http", http);

    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}
