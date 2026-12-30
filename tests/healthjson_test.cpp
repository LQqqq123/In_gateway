// /health 正文构造（buildHealthJson）宿主（x86-64）单测：
// 正常/降级判定、reasons 顺序、边界值（age=3000/3001/0/-1）、时间字段、大数、JSON 转义与可解析性。
// 用法：./tests/run.sh
#include "net/healthjson.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QStringList>

#include <cmath>
#include <cstdio>

namespace {

int g_pass = 0;
int g_fail = 0;

void check(bool ok, const QString &what)
{
    if (ok) {
        ++g_pass;
    } else {
        ++g_fail;
        std::printf("FAIL: %s\n", qPrintable(what));
    }
}

bool nearly(double a, double b, double eps = 1e-9)
{
    return (a - b < eps) && (b - a < eps);
}

struct Parsed
{
    bool ok = false;
    QJsonObject o;
};

Parsed parse(const QByteArray &body)
{
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(body, &err);
    Parsed p;
    p.ok = (err.error == QJsonParseError::NoError) && doc.isObject();
    p.o = doc.object();
    return p;
}

QStringList reasonsOf(const QJsonObject &o)
{
    QStringList out;
    const QJsonArray a = o.value("reasons").toArray();
    for (int i = 0; i < a.size(); ++i)
        out << a.at(i).toString();
    return out;
}

QJsonObject cameraOf(const QJsonObject &o) { return o.value("camera").toObject(); }

// 一份“一切正常”的输入：15fps streaming、刚出过帧、配置正常、时钟无效（板上 1970）
HealthInfo healthyInfo()
{
    HealthInfo h;
    h.gatewayId = QStringLiteral("gw-imx6ull-01");
    h.configPath = QStringLiteral("/root/config/gateway.json");
    h.uptimeMs = 3521000;
    h.timeValid = false;
    h.camera.state = QStringLiteral("streaming");
    h.camera.dev = QStringLiteral("/dev/video1");
    h.camera.width = 1280;
    h.camera.height = 720;
    h.camera.fps = 14.925373134328358;
    h.camera.framesIn = 52781;
    h.camera.framesOut = 52781;
    h.camera.framesDropped = 0;
    h.camera.bytesLast = 69213;
    h.camera.bytesTotal = 3652113240ULL;
    h.camera.lastFrameAgeMs = 67;
    h.camera.reconnects = 0;
    h.camera.attempt = 0;
    h.httpClients = 1;
    h.httpMaxClients = 8;
    return h;
}

} // namespace

int main()
{
    // 1. 正常状态：ok=true、reasons 空、各字段逐项核对
    {
        const QByteArray body = buildHealthJson(healthyInfo());
        check(!body.isEmpty(), "正文非空");
        check(!body.contains('\n'), "紧凑单行（无换行）");
        check(body.startsWith('{') && body.endsWith('}'), "以 { 开头 } 结尾");

        const Parsed p = parse(body);
        check(p.ok, "正文是可解析的 JSON 对象");
        const QJsonObject &o = p.o;

        check(o.value("ok").toBool(), "ok=true");
        check(reasonsOf(o).isEmpty(), "reasons 为空");
        check(o.value("reasons").isArray(), "reasons 是数组");
        check(o.value("gatewayId").toString() == "gw-imx6ull-01", "gatewayId 透传");
        check(o.value("uptimeSec").toDouble() == 3521.0, "uptimeSec=3521（3521000ms）");
        check(o.value("timeValid").toBool() == false, "timeValid=false");
        check(o.value("time").isNull(), "timeValid=false 时 time 为 null");

        const QJsonObject cfg = o.value("config").toObject();
        check(cfg.value("path").toString() == "/root/config/gateway.json", "config.path 透传");
        check(cfg.value("error").toString().isEmpty(), "config.error 为空串（不是 null）");

        const QJsonObject cam = cameraOf(o);
        check(cam.value("state").toString() == "streaming", "camera.state=streaming");
        check(cam.value("dev").toString() == "/dev/video1", "camera.dev");
        check(cam.value("width").toInt() == 1280 && cam.value("height").toInt() == 720, "camera 宽高");
        check(nearly(cam.value("fps").toDouble(), 14.9), "fps 保留 1 位小数（14.92537 → 14.9）");
        check(cam.value("framesIn").toDouble() == 52781.0, "framesIn");
        check(cam.value("framesOut").toDouble() == 52781.0, "framesOut");
        check(cam.value("framesDropped").toDouble() == 0.0, "framesDropped");
        check(cam.value("bytesLast").toDouble() == 69213.0, "bytesLast");
        check(cam.value("bytesTotal").toDouble() == 3652113240.0, "bytesTotal");
        check(cam.value("lastFrameAgeMs").toDouble() == 67.0, "lastFrameAgeMs");
        check(cam.value("reconnects").toDouble() == 0.0, "reconnects");
        check(cam.value("attempt").toDouble() == 0.0, "attempt");

        const QJsonObject http = o.value("http").toObject();
        check(http.value("clients").toInt() == 1, "http.clients");
        check(http.value("maxClients").toInt() == 8, "http.maxClients");
    }

    // 2. 掉线重连中：ok=false + camera-reconnecting；reconnects/attempt 透传，age=-1 原样输出
    {
        HealthInfo h = healthyInfo();
        h.camera.state = QStringLiteral("reconnecting");
        h.camera.fps = 0.0;
        h.camera.lastFrameAgeMs = -1;
        h.camera.reconnects = 2;
        h.camera.attempt = 3;
        const Parsed p = parse(buildHealthJson(h));
        check(!p.o.value("ok").toBool(), "reconnecting → ok=false");
        check(reasonsOf(p.o) == QStringList({"camera-reconnecting"}), "reasons=[camera-reconnecting]");
        check(p.o.value("reasons").toArray().at(0).isString(), "reason 是字符串");
        const QJsonObject cam = cameraOf(p.o);
        check(cam.value("reconnects").toDouble() == 2.0, "reconnects=2 透传");
        check(cam.value("attempt").toDouble() == 3.0, "attempt=3 透传");
        check(cam.value("lastFrameAgeMs").toDouble() == -1.0, "-1 原样透传，不写成 null");
    }

    // 3. idle / 空 state（还没开始跑或没收到统计）→ camera-idle / camera-unknown
    {
        HealthInfo h = healthyInfo();
        h.camera.state = QStringLiteral("idle");
        Parsed p = parse(buildHealthJson(h));
        check(reasonsOf(p.o) == QStringList({"camera-idle"}), "idle → camera-idle");
        check(cameraOf(p.o).value("state").toString() == "idle", "state 原样透传");

        h.camera.state = QString();
        p = parse(buildHealthJson(h));
        check(reasonsOf(p.o) == QStringList({"camera-unknown"}), "空 state → camera-unknown");
        check(cameraOf(p.o).value("state").toString() == "unknown", "空 state 写成 unknown");

        h.camera.state = QStringLiteral("weird");
        p = parse(buildHealthJson(h));
        check(reasonsOf(p.o) == QStringList({"camera-weird"}), "未知 state → camera-<state>");
    }

    // 4. streaming 但无帧：age<0 = 还没出过帧；超过阈值 = 卡死；3000 是边界
    {
        HealthInfo h = healthyInfo();
        h.camera.lastFrameAgeMs = -1;
        Parsed p = parse(buildHealthJson(h));
        check(!p.o.value("ok").toBool(), "age=-1 → ok=false");
        check(reasonsOf(p.o) == QStringList({"no-frame-yet"}), "age=-1 → no-frame-yet");

        h.camera.lastFrameAgeMs = -500;
        check(reasonsOf(parse(buildHealthJson(h)).o) == QStringList({"no-frame-yet"}),
              "age=-500 也按 no-frame-yet");

        h.camera.lastFrameAgeMs = 0;
        check(parse(buildHealthJson(h)).o.value("ok").toBool(), "age=0 → ok");
        h.camera.lastFrameAgeMs = kNoFrameDegradeMs;
        check(parse(buildHealthJson(h)).o.value("ok").toBool(), "age=3000（阈值本身）→ ok");
        h.camera.lastFrameAgeMs = kNoFrameDegradeMs + 1;
        p = parse(buildHealthJson(h));
        check(!p.o.value("ok").toBool(), "age=3001 → ok=false");
        check(reasonsOf(p.o) == QStringList({"no-frame"}), "age=3001 → no-frame");
    }

    // 5. 配置错误：单独一条 / 与相机问题并存（顺序固定：相机在前）
    {
        HealthInfo h = healthyInfo();
        h.configError = QStringLiteral("bad json at line 3");
        Parsed p = parse(buildHealthJson(h));
        check(!p.o.value("ok").toBool(), "配置错 → ok=false");
        check(reasonsOf(p.o) == QStringList({"config-error"}), "reasons=[config-error]");
        check(p.o.value("config").toObject().value("error").toString() == "bad json at line 3",
              "config.error 原文透传");

        h.camera.state = QStringLiteral("reconnecting");
        p = parse(buildHealthJson(h));
        check(reasonsOf(p.o) == QStringList({"camera-reconnecting", "config-error"}),
              "两条 reason 顺序固定：相机在前、配置在后");
    }

    // 6. 时间字段：时钟有效给 ISO8601 字符串；无效给 null（不喂假的 1970 时间戳）
    {
        HealthInfo h = healthyInfo();
        h.timeValid = true;
        h.timeUtc = QStringLiteral("2026-12-28T09:52:47.123Z");
        Parsed p = parse(buildHealthJson(h));
        check(p.o.value("timeValid").toBool() == true, "timeValid=true");
        check(p.o.value("time").toString() == "2026-12-28T09:52:47.123Z", "time 字符串透传");
        check(!p.o.value("time").isNull(), "timeValid=true 时 time 不是 null");

        h.timeValid = false;
        h.timeUtc.clear();
        p = parse(buildHealthJson(h));
        check(p.o.value("time").isNull(), "timeValid=false 时即使 timeUtc 为空也是 null");
    }

    // 7. uptimeSec：整除取秒；0/负数按下限 0（单调时钟理论上不会负，防脏数据）
    {
        HealthInfo h = healthyInfo();
        h.uptimeMs = 999;
        check(parse(buildHealthJson(h)).o.value("uptimeSec").toDouble() == 0.0, "999ms → 0s");
        h.uptimeMs = 1000;
        check(parse(buildHealthJson(h)).o.value("uptimeSec").toDouble() == 1.0, "1000ms → 1s");
        h.uptimeMs = 0;
        check(parse(buildHealthJson(h)).o.value("uptimeSec").toDouble() == 0.0, "0ms → 0s");
        h.uptimeMs = -5000;
        check(parse(buildHealthJson(h)).o.value("uptimeSec").toDouble() == 0.0, "负 uptime 按下限 0");
    }

    // 8. 字符串转义：gatewayId 带引号/反斜杠/中文，往返解析后必须一致
    {
        HealthInfo h = healthyInfo();
        const QString tricky = QStringLiteral("gw-\"01\"\\线体-A");
        h.gatewayId = tricky;
        const QByteArray body = buildHealthJson(h);
        const Parsed p = parse(body);
        check(p.ok, "带特殊字符的正文仍可解析");
        check(p.o.value("gatewayId").toString() == tricky, "gatewayId 转义往返一致");
        check(!body.contains('\n'), "转义后仍是单行");
    }

    // 9. 大数：2^40 级别计数在 double 下精确透传（JSON 数字无整数类型，2^53 以内精确）
    {
        HealthInfo h = healthyInfo();
        const quint64 big = 1ULL << 40;
        h.camera.framesIn = big;
        h.camera.framesOut = big - 1;
        h.camera.bytesTotal = big * 3ULL;
        h.camera.reconnects = 1ULL << 33;
        const QJsonObject cam = cameraOf(parse(buildHealthJson(h)).o);
        check(cam.value("framesIn").toDouble() == 1099511627776.0, "framesIn=2^40 精确");
        check(cam.value("framesOut").toDouble() == 1099511627775.0, "framesOut=2^40-1 精确");
        check(cam.value("bytesTotal").toDouble() == 3.0 * 1099511627776.0, "bytesTotal=3*2^40 精确");
        check(cam.value("reconnects").toDouble() == 8589934592.0, "reconnects=2^33 精确");
    }

    // 10. fps 四舍五入到 1 位小数；0 和整数也不变形
    {
        HealthInfo h = healthyInfo();
        h.camera.fps = 15.0;
        check(nearly(cameraOf(parse(buildHealthJson(h)).o).value("fps").toDouble(), 15.0), "fps=15.0");
        h.camera.fps = 0.0;
        check(nearly(cameraOf(parse(buildHealthJson(h)).o).value("fps").toDouble(), 0.0), "fps=0.0");
        h.camera.fps = 14.96;
        check(nearly(cameraOf(parse(buildHealthJson(h)).o).value("fps").toDouble(), 15.0),
              "fps=14.96 四舍五入到 15.0");
        h.camera.fps = 14.94;
        check(nearly(cameraOf(parse(buildHealthJson(h)).o).value("fps").toDouble(), 14.9),
              "fps=14.94 四舍五入到 14.9");
    }

    // 11. 默认/空输入：默认 configPath（内置默认配置）给空串；0 客户端；空 state 不崩
    {
        HealthInfo h;
        const Parsed p = parse(buildHealthJson(h));
        check(p.ok, "默认构造的 HealthInfo 也能产出合法 JSON");
        check(p.o.value("config").toObject().value("path").toString().isEmpty(), "默认 configPath 为空串");
        check(p.o.value("http").toObject().value("clients").toInt() == 0, "默认 0 客户端");
        check(p.o.value("http").toObject().value("maxClients").toInt() == 0, "默认 0 上限");
        check(!p.o.value("ok").toBool(), "默认 state 为空 → ok=false");
        check(reasonsOf(p.o) == QStringList({"camera-unknown"}), "默认 reasons=[camera-unknown]");
    }

    // 12. Phase 2 · 运行时 I/O 快照：gpio / modbus 对象（只看现状，不进 ok/reasons）
    {
        HealthInfo h = healthyInfo();
        h.gpioEnabled = true;
        h.gpio.running = true;
        h.gpio.prepared = true;
        h.gpio.pollCount = 1234;
        h.gpio.events = 2;
        GpioPinState in;
        in.name = QStringLiteral("door");
        in.pin = 32;
        in.activeLow = true;
        in.level = true;
        in.ok = true;
        h.gpio.inputs << in;
        GpioPinState out;
        out.name = QStringLiteral("relay");
        out.pin = 33;
        out.ok = false;
        out.error = QStringLiteral("EIO");
        h.gpio.outputs << out;

        h.modbusEnabled = true;
        h.modbus.running = true;
        h.modbus.connected = false;
        h.modbus.polls = 7;
        h.modbus.consecutiveErrors = 3;
        h.modbus.lastError = QStringLiteral("current: 响应超时（无数据）");
        ModbusValue mv;
        mv.name = QStringLiteral("bus_v");
        mv.unit = QStringLiteral("V");
        mv.value = 23.500000000000004;   // 0.1*235 的浮点长尾
        mv.ok = true;
        h.modbus.values << mv;
        ModbusValue bad;
        bad.name = QStringLiteral("current");
        bad.unit = QStringLiteral("A");
        bad.ok = false;
        bad.error = QStringLiteral("响应超时（无数据）");
        h.modbus.values << bad;

        const Parsed p = parse(buildHealthJson(h));
        check(p.ok, "带 gpio/modbus 的正文仍是合法 JSON");
        const QJsonObject g = p.o.value("gpio").toObject();
        check(g.value("enabled").toBool() && g.value("running").toBool() && g.value("prepared").toBool(),
              "gpio 布尔字段");
        check(g.value("polls").toDouble() == 1234.0 && g.value("events").toDouble() == 2.0, "gpio 计数");
        check(g.value("inputs").toArray().size() == 1 && g.value("outputs").toArray().size() == 1,
              "gpio 输入/输出各一条");
        const QJsonObject gin = g.value("inputs").toArray().at(0).toObject();
        check(gin.value("name").toString() == "door" && gin.value("pin").toInt() == 32
                  && gin.value("activeLow").toBool() && gin.value("level").toBool()
                  && gin.value("ok").toBool(),
              "gpio 输入字段");
        const QJsonObject gout = g.value("outputs").toArray().at(0).toObject();
        check(!gout.value("ok").toBool() && gout.value("error").toString() == "EIO",
              "gpio 输出失败带原因");

        const QJsonObject m = p.o.value("modbus").toObject();
        check(m.value("enabled").toBool() && m.value("running").toBool()
                  && !m.value("connected").toBool(),
              "modbus 布尔字段");
        check(m.value("polls").toDouble() == 7.0 && m.value("consecutiveErrors").toInt() == 3,
              "modbus 计数");
        check(m.value("lastError").toString().contains("超时"), "modbus lastError 透传");
        const QJsonArray vals = m.value("values").toArray();
        check(vals.size() == 2, "modbus 两个读数");
        const QJsonObject v0 = vals.at(0).toObject();
        check(v0.value("name").toString() == "bus_v" && v0.value("unit").toString() == "V"
                  && v0.value("ok").toBool(),
              "modbus 读数元数据");
        check(nearly(v0.value("value").toDouble(), 23.5), "浮点长尾收敛到 23.5");
        check(!vals.at(1).toObject().value("ok").toBool()
                  && vals.at(1).toObject().value("error").toString().contains("超时"),
              "失败读数带原因");

        // 没配 I/O（默认）：两个对象照样在，字段恒定，不影响 ok
        const Parsed d = parse(buildHealthJson(healthyInfo()));
        const QJsonObject dg = d.o.value("gpio").toObject();
        const QJsonObject dm = d.o.value("modbus").toObject();
        check(!dg.value("enabled").toBool() && !dg.value("running").toBool()
                  && dg.value("inputs").toArray().isEmpty(),
              "默认 gpio enabled=false、空数组");
        check(!dm.value("enabled").toBool() && dm.value("values").toArray().isEmpty(),
              "默认 modbus enabled=false、空数组");
        check(d.o.value("ok").toBool(), "gpio/modbus 状态不影响 ok");
    }

    std::printf("%s (%d passed, %d failed)   # healthjson\n",
                g_fail == 0 ? "ALL PASSED" : "FAILED", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
