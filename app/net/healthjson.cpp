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

    // Phase 2 · 运行时 I/O：GPIO / Modbus 只是"现在什么样"的快照，不进 ok/reasons
    // （它们是可选功能；没启用时 enabled=false，正文里照样有这两个对象，字段恒定好 grep）
    auto pinJson = [](const GpioPinState &p) {
        QJsonObject o;
        o.insert("name", p.name);
        o.insert("pin", p.pin);
        o.insert("activeLow", p.activeLow);
        o.insert("level", p.level);
        o.insert("ok", p.ok);
        o.insert("error", p.error);
        return o;
    };
    QJsonArray gpioInputs;
    for (int i = 0; i < info.gpio.inputs.size(); ++i)
        gpioInputs.append(pinJson(info.gpio.inputs.at(i)));
    QJsonArray gpioOutputs;
    for (int i = 0; i < info.gpio.outputs.size(); ++i)
        gpioOutputs.append(pinJson(info.gpio.outputs.at(i)));
    QJsonObject gpio;
    gpio.insert("enabled", info.gpioEnabled);
    gpio.insert("running", info.gpio.running);
    gpio.insert("prepared", info.gpio.prepared);
    gpio.insert("polls", static_cast<double>(info.gpio.pollCount));
    gpio.insert("events", static_cast<double>(info.gpio.events));
    gpio.insert("lastError", info.gpio.lastError);
    gpio.insert("inputs", gpioInputs);
    gpio.insert("outputs", gpioOutputs);

    QJsonArray modbusValues;
    for (int i = 0; i < info.modbus.values.size(); ++i) {
        const ModbusValue &v = info.modbus.values.at(i);
        QJsonObject o;
        o.insert("name", v.name);
        o.insert("unit", v.unit);
        // 工程量保留 6 位小数：scale=0.1 之类会算出 23.500000000000004 这种长尾，
        // 给现场 curl 看的正文没必要暴露浮点噪声
        o.insert("value", static_cast<double>(qRound(v.value * 1000000.0)) / 1000000.0);
        o.insert("ok", v.ok);
        o.insert("error", v.error);
        modbusValues.append(o);
    }
    QJsonObject modbus;
    modbus.insert("enabled", info.modbusEnabled);
    modbus.insert("running", info.modbus.running);
    modbus.insert("connected", info.modbus.connected);
    modbus.insert("polls", static_cast<double>(info.modbus.polls));
    modbus.insert("consecutiveErrors", info.modbus.consecutiveErrors);
    modbus.insert("lastError", info.modbus.lastError);
    modbus.insert("values", modbusValues);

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
    root.insert("gpio", gpio);
    root.insert("modbus", modbus);

    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

