#include "gatewayconfig.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonArray>
#include <QSet>
#include <QStringList>

#include <climits>

namespace {

// double 能精确表示的最大整数是 2^53，超出这个范围谈“是不是整数”没有意义
const double kMaxExactInt = 9007199254740992.0;

// 判断小数部分是否为 0：用“减掉取整后的整数部分”的差来判，而不是 d != floor(d)。
// 原因：double 之间直接用 ==/!= 会被 -Wfloat-equal 判为不安全，而且 libstdc++ 7.5 的
// <cmath> 里 std::floor 有三个重载，cpptools(EDG) 会误报“重载二义”。
bool hasFraction(double d, double whole)
{
    const double frac = d - whole;
    return frac > 0.0 || frac < 0.0;
}

bool readInt(const QJsonValue &v, int &out, const QString &path, QString &err)
{
    if (!v.isDouble()) { err = path + " 必须为整数"; return false; }
    const double d = v.toDouble();
    if (d < INT_MIN || d > INT_MAX) { err = path + " 必须为整数"; return false; }
    const int iv = static_cast<int>(d);
    if (hasFraction(d, static_cast<double>(iv))) { err = path + " 必须为整数"; return false; }
    out = iv;
    return true;
}

bool readI64(const QJsonValue &v, qint64 &out, const QString &path, QString &err)
{
    if (!v.isDouble()) { err = path + " 必须为整数"; return false; }
    const double d = v.toDouble();
    if (d < -kMaxExactInt || d > kMaxExactInt) { err = path + " 必须为整数"; return false; }
    const qint64 iv = static_cast<qint64>(d);
    if (hasFraction(d, static_cast<double>(iv))) { err = path + " 必须为整数"; return false; }
    out = iv;
    return true;
}

bool readString(const QJsonValue &v, QString &out, const QString &path, QString &err)
{
    if (!v.isString()) { err = path + " 必须为字符串"; return false; }
    out = v.toString();
    return true;
}

bool readBool(const QJsonValue &v, bool &out, const QString &path, QString &err)
{
    if (!v.isBool()) { err = path + " 必须为布尔值"; return false; }
    out = v.toBool();
    return true;
}

bool readDouble(const QJsonValue &v, double &out, const QString &path, QString &err)
{
    if (!v.isDouble()) { err = path + " 必须为数字"; return false; }
    out = v.toDouble();
    return true;
}

} // namespace

ConfigLoadResult loadGatewayConfig(const QString &path)
{
    ConfigLoadResult res;

    QFile f(path);
    if (!f.exists()) {
        res.error = QString("配置文件不存在: %1").arg(path);
        return res;
    }
    if (!f.open(QIODevice::ReadOnly)) {
        res.error = QString("配置文件无法打开: %1 (%2)").arg(path, f.errorString());
        return res;
    }
    const QByteArray raw = f.readAll();
    f.close();

    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
    if (doc.isNull()) {
        res.error = QString("JSON 解析失败: %1 (offset=%2)")
                        .arg(pe.errorString()).arg(pe.offset);
        return res;
    }
    if (!doc.isObject()) {
        res.error = "配置文件顶层必须是 JSON 对象";
        return res;
    }

    const QJsonObject root = doc.object();
    GatewayConfig &c = res.config;
    QString err;

    // ---- gateway ----
    if (root.contains("gateway")) {
        const QJsonValue gv = root.value("gateway");
        if (!gv.isObject()) { res.error = "gateway 必须是对象"; return res; }
        const QJsonObject g = gv.toObject();
        if (g.contains("id") && !readString(g.value("id"), c.gateway.id, "gateway.id", err))
            { res.error = err; return res; }
        if (g.contains("location") && !readString(g.value("location"), c.gateway.location, "gateway.location", err))
            { res.error = err; return res; }
    }
    if (c.gateway.id.isEmpty()) {
        res.error = "gateway.id 不能为空（用于 eventId 前缀和 MQTT clientId）";
        return res;
    }

    // ---- camera ----
    if (root.contains("camera")) {
        const QJsonValue cv = root.value("camera");
        if (!cv.isObject()) { res.error = "camera 必须是对象"; return res; }
        const QJsonObject o = cv.toObject();
        if (o.contains("device")  && !readString(o.value("device"), c.camera.device, "camera.device", err))
            { res.error = err; return res; }
        if (o.contains("width")   && !readInt(o.value("width"), c.camera.width, "camera.width", err))
            { res.error = err; return res; }
        if (o.contains("height")  && !readInt(o.value("height"), c.camera.height, "camera.height", err))
            { res.error = err; return res; }
        if (o.contains("fps")     && !readInt(o.value("fps"), c.camera.fps, "camera.fps", err))
            { res.error = err; return res; }
        if (o.contains("statsIntervalSec") &&
            !readInt(o.value("statsIntervalSec"), c.camera.statsIntervalSec, "camera.statsIntervalSec", err))
            { res.error = err; return res; }
        if (o.contains("preview") && !readBool(o.value("preview"), c.camera.preview, "camera.preview", err))
            { res.error = err; return res; }
        if (o.contains("ring")) {
            const QJsonValue rv = o.value("ring");
            if (!rv.isObject()) { res.error = "camera.ring 必须是对象"; return res; }
            const QJsonObject r = rv.toObject();
            if (r.contains("slots") && !readInt(r.value("slots"), c.camera.ring.slotCount, "camera.ring.slots", err))
                { res.error = err; return res; }
            if (r.contains("slotSizeBytes") &&
                !readI64(r.value("slotSizeBytes"), c.camera.ring.slotSizeBytes, "camera.ring.slotSizeBytes", err))
                { res.error = err; return res; }
        }
        if (o.contains("exposure")) {
            const QJsonValue ev = o.value("exposure");
            if (!ev.isObject()) { res.error = "camera.exposure 必须是对象"; return res; }
            const QJsonObject e = ev.toObject();
            if (e.contains("auto")  && !readBool(e.value("auto"), c.camera.exposure.autoMode, "camera.exposure.auto", err))
                { res.error = err; return res; }
            if (e.contains("value") && !readInt(e.value("value"), c.camera.exposure.value, "camera.exposure.value", err))
                { res.error = err; return res; }
            if (e.contains("gain")  && !readInt(e.value("gain"), c.camera.exposure.gain, "camera.exposure.gain", err))
                { res.error = err; return res; }
        }
    }
    if (c.camera.device.isEmpty())                   { res.error = "camera.device 不能为空（如 /dev/video1）"; return res; }
    if (c.camera.width <= 0 || c.camera.height <= 0) { res.error = "camera.width/height 必须 > 0"; return res; }
    if (c.camera.fps <= 0 || c.camera.fps > 60)      { res.error = "camera.fps 必须在 1..60"; return res; }
    if (c.camera.statsIntervalSec < 0 || c.camera.statsIntervalSec > 3600)
        { res.error = "camera.statsIntervalSec 必须在 0..3600（0=关）"; return res; }
    if (c.camera.ring.slotCount < 4)                 { res.error = "camera.ring.slots 必须 >= 4（latest 常驻占 1 槽）"; return res; }
    if (c.camera.ring.slotSizeBytes < 16 * 1024)     { res.error = "camera.ring.slotSizeBytes 至少 16KB"; return res; }

    // ---- http ----
    if (root.contains("http")) {
        const QJsonValue hv = root.value("http");
        if (!hv.isObject()) { res.error = "http 必须是对象"; return res; }
        const QJsonObject o = hv.toObject();
        if (o.contains("enabled") && !readBool(o.value("enabled"), c.http.enabled, "http.enabled", err))
            { res.error = err; return res; }
        if (o.contains("bindAddress") && !readString(o.value("bindAddress"), c.http.bindAddress, "http.bindAddress", err))
            { res.error = err; return res; }
        if (o.contains("port")) {
            int port = c.http.port;
            if (!readInt(o.value("port"), port, "http.port", err)) { res.error = err; return res; }
            if (port <= 0 || port > 65535) { res.error = "http.port 必须在 1..65535"; return res; }
            c.http.port = static_cast<quint16>(port);
        }
    }

    // ---- logging ----
    if (root.contains("logging")) {
        const QJsonValue lv = root.value("logging");
        if (!lv.isObject()) { res.error = "logging 必须是对象"; return res; }
        const QJsonObject o = lv.toObject();
        if (o.contains("level") && !readString(o.value("level"), c.logging.level, "logging.level", err))
            { res.error = err; return res; }
        if (o.contains("file")  && !readString(o.value("file"), c.logging.file, "logging.file", err))
            { res.error = err; return res; }
        if (o.contains("maxBytes") && !readI64(o.value("maxBytes"), c.logging.maxBytes, "logging.maxBytes", err))
            { res.error = err; return res; }
        if (o.contains("rotateCount") && !readInt(o.value("rotateCount"), c.logging.rotateCount, "logging.rotateCount", err))
            { res.error = err; return res; }
    }
    if (c.logging.level != "debug" && c.logging.level != "info" &&
        c.logging.level != "warn"  && c.logging.level != "error") {
        res.error = QString("logging.level 必须是 debug/info/warn/error，当前: %1").arg(c.logging.level);
        return res;
    }
    if (c.logging.maxBytes < 1024) { res.error = "logging.maxBytes 至少 1024"; return res; }
    if (c.logging.rotateCount < 0 || c.logging.rotateCount > 20) { res.error = "logging.rotateCount 必须在 0..20"; return res; }
    // 和 storage.root 一样要求绝对路径：相对路径会落在进程当前目录（可能是 / 或 /tmp），
    // 现场根本找不到日志。留空表示只打标准输出。
    if (!c.logging.file.isEmpty() && !QDir::isAbsolutePath(c.logging.file)) {
        res.error = "logging.file 必须是绝对路径（留空表示只输出到控制台）";
        return res;
    }

    // ---- storage ----
    if (root.contains("storage")) {
        const QJsonValue sv = root.value("storage");
        if (!sv.isObject()) { res.error = "storage 必须是对象"; return res; }
        const QJsonObject o = sv.toObject();
        if (o.contains("root") && !readString(o.value("root"), c.storage.root, "storage.root", err))
            { res.error = err; return res; }
        if (o.contains("retentionDays") && !readInt(o.value("retentionDays"), c.storage.retentionDays, "storage.retentionDays", err))
            { res.error = err; return res; }
        if (o.contains("maxSpoolBytes") && !readI64(o.value("maxSpoolBytes"), c.storage.maxSpoolBytes, "storage.maxSpoolBytes", err))
            { res.error = err; return res; }
        if (o.contains("fsyncEvents") && !readBool(o.value("fsyncEvents"), c.storage.fsyncEvents, "storage.fsyncEvents", err))
            { res.error = err; return res; }
    }
    if (!QDir::isAbsolutePath(c.storage.root)) {
        res.error = "storage.root 必须是绝对路径（板子 /tmp 是 tmpfs 掉电丢，绝不能指向 tmpfs）";
        return res;
    }
    if (c.storage.retentionDays < 0)  { res.error = "storage.retentionDays 不能为负"; return res; }
    if (c.storage.maxSpoolBytes <= 0) { res.error = "storage.maxSpoolBytes 必须 > 0"; return res; }

    // ---- watchdog ----
    if (root.contains("watchdog")) {
        const QJsonValue wv = root.value("watchdog");
        if (!wv.isObject()) { res.error = "watchdog 必须是对象"; return res; }
        const QJsonObject o = wv.toObject();
        if (o.contains("enabled")    && !readBool(o.value("enabled"), c.watchdog.enabled, "watchdog.enabled", err))
            { res.error = err; return res; }
        if (o.contains("device")     && !readString(o.value("device"), c.watchdog.device, "watchdog.device", err))
            { res.error = err; return res; }
        if (o.contains("timeoutSec") && !readInt(o.value("timeoutSec"), c.watchdog.timeoutSec, "watchdog.timeoutSec", err))
            { res.error = err; return res; }
    }
    if (c.watchdog.enabled && c.watchdog.timeoutSec < 5) {
        res.error = "watchdog.timeoutSec 必须 >= 5"; return res;
    }

    // ---- recording ----
    if (root.contains("recording")) {
        const QJsonValue rv = root.value("recording");
        if (!rv.isObject()) { res.error = "recording 必须是对象"; return res; }
        const QJsonObject o = rv.toObject();
        if (o.contains("fps") && !readInt(o.value("fps"), c.recording.fps, "recording.fps", err))
            { res.error = err; return res; }
        if (o.contains("maxDurationSec") && !readInt(o.value("maxDurationSec"), c.recording.maxDurationSec, "recording.maxDurationSec", err))
            { res.error = err; return res; }
        if (o.contains("triggerRecordSec") && !readInt(o.value("triggerRecordSec"), c.recording.triggerRecordSec, "recording.triggerRecordSec", err))
            { res.error = err; return res; }
    }
    if (c.recording.fps <= 0)             { res.error = "recording.fps 必须 > 0"; return res; }
    if (c.recording.maxDurationSec <= 0)  { res.error = "recording.maxDurationSec 必须 > 0"; return res; }

    // ---- gpio（Phase 2，见 docs/phase2_io.md）----
    if (root.contains("gpio")) {
        const QJsonValue gv = root.value("gpio");
        if (!gv.isObject()) { res.error = "gpio 必须是对象"; return res; }
        const QJsonObject o = gv.toObject();
        if (o.contains("enabled") && !readBool(o.value("enabled"), c.gpio.enabled, "gpio.enabled", err))
            { res.error = err; return res; }
        if (o.contains("pollIntervalMs") &&
            !readInt(o.value("pollIntervalMs"), c.gpio.pollIntervalMs, "gpio.pollIntervalMs", err))
            { res.error = err; return res; }
        if (o.contains("inputs")) {
            const QJsonValue iv = o.value("inputs");
            if (!iv.isArray()) { res.error = "gpio.inputs 必须是数组"; return res; }
            const QJsonArray arr = iv.toArray();
            for (int i = 0; i < arr.size(); ++i) {
                const QString base = QString("gpio.inputs[%1]").arg(i);
                if (!arr.at(i).isObject()) { res.error = base + " 必须是对象"; return res; }
                const QJsonObject e = arr.at(i).toObject();
                GatewayConfig::Gpio::Input in;
                if (e.contains("name") && !readString(e.value("name"), in.name, base + ".name", err))
                    { res.error = err; return res; }
                if (e.contains("pin") && !readInt(e.value("pin"), in.pin, base + ".pin", err))
                    { res.error = err; return res; }
                if (e.contains("activeLow") && !readBool(e.value("activeLow"), in.activeLow, base + ".activeLow", err))
                    { res.error = err; return res; }
                if (e.contains("debounceMs") && !readInt(e.value("debounceMs"), in.debounceMs, base + ".debounceMs", err))
                    { res.error = err; return res; }
                c.gpio.inputs.append(in);
            }
        }
        if (o.contains("outputs")) {
            const QJsonValue ov = o.value("outputs");
            if (!ov.isArray()) { res.error = "gpio.outputs 必须是数组"; return res; }
            const QJsonArray arr = ov.toArray();
            for (int i = 0; i < arr.size(); ++i) {
                const QString base = QString("gpio.outputs[%1]").arg(i);
                if (!arr.at(i).isObject()) { res.error = base + " 必须是对象"; return res; }
                const QJsonObject e = arr.at(i).toObject();
                GatewayConfig::Gpio::Output out;
                if (e.contains("name") && !readString(e.value("name"), out.name, base + ".name", err))
                    { res.error = err; return res; }
                if (e.contains("pin") && !readInt(e.value("pin"), out.pin, base + ".pin", err))
                    { res.error = err; return res; }
                if (e.contains("activeLow") && !readBool(e.value("activeLow"), out.activeLow, base + ".activeLow", err))
                    { res.error = err; return res; }
                if (e.contains("initial") && !readBool(e.value("initial"), out.initial, base + ".initial", err))
                    { res.error = err; return res; }
                c.gpio.outputs.append(out);
            }
        }
    }
    if (c.gpio.pollIntervalMs < 50 || c.gpio.pollIntervalMs > 10000) {
        res.error = "gpio.pollIntervalMs 必须在 50..10000"; return res;
    }
    {
        // 名称和 pin 在 inputs/outputs 之间也必须唯一：日志/事件里靠 name 认线，pin 重复会互相打架
        QSet<QString> names;
        QSet<int> pins;
        for (int i = 0; i < c.gpio.inputs.size(); ++i) {
            const GatewayConfig::Gpio::Input &in = c.gpio.inputs.at(i);
            const QString base = QString("gpio.inputs[%1]").arg(i);
            if (in.name.trimmed().isEmpty()) { res.error = base + ".name 不能为空"; return res; }
            if (in.pin < 0 || in.pin > 511) {
                res.error = base + ".pin 必须在 0..511（sysfs 全局编号，chip1 = 32..63）"; return res;
            }
            if (in.debounceMs < 0 || in.debounceMs > 5000) {
                res.error = base + ".debounceMs 必须在 0..5000"; return res;
            }
            if (names.contains(in.name)) { res.error = QString("gpio 名称重复: %1").arg(in.name); return res; }
            if (pins.contains(in.pin))    { res.error = QString("gpio pin %1 被重复配置").arg(in.pin); return res; }
            names.insert(in.name);
            pins.insert(in.pin);
        }
        for (int i = 0; i < c.gpio.outputs.size(); ++i) {
            const GatewayConfig::Gpio::Output &out = c.gpio.outputs.at(i);
            const QString base = QString("gpio.outputs[%1]").arg(i);
            if (out.name.trimmed().isEmpty()) { res.error = base + ".name 不能为空"; return res; }
            if (out.pin < 0 || out.pin > 511) {
                res.error = base + ".pin 必须在 0..511（sysfs 全局编号，chip1 = 32..63）"; return res;
            }
            if (names.contains(out.name)) { res.error = QString("gpio 名称重复: %1").arg(out.name); return res; }
            if (pins.contains(out.pin))    { res.error = QString("gpio pin %1 被重复配置").arg(out.pin); return res; }
            names.insert(out.name);
            pins.insert(out.pin);
        }
        if (c.gpio.enabled && c.gpio.inputs.isEmpty() && c.gpio.outputs.isEmpty()) {
            res.error = "gpio.enabled=true 但 inputs/outputs 都为空"; return res;
        }
    }

    // ---- modbus（Phase 2，见 docs/phase2_io.md）----
    if (root.contains("modbus")) {
        const QJsonValue mv = root.value("modbus");
        if (!mv.isObject()) { res.error = "modbus 必须是对象"; return res; }
        const QJsonObject o = mv.toObject();
        if (o.contains("enabled") && !readBool(o.value("enabled"), c.modbus.enabled, "modbus.enabled", err))
            { res.error = err; return res; }
        if (o.contains("device") && !readString(o.value("device"), c.modbus.device, "modbus.device", err))
            { res.error = err; return res; }
        if (o.contains("baud") && !readInt(o.value("baud"), c.modbus.baud, "modbus.baud", err))
            { res.error = err; return res; }
        if (o.contains("parity") && !readString(o.value("parity"), c.modbus.parity, "modbus.parity", err))
            { res.error = err; return res; }
        if (o.contains("dataBits") && !readInt(o.value("dataBits"), c.modbus.dataBits, "modbus.dataBits", err))
            { res.error = err; return res; }
        if (o.contains("stopBits") && !readInt(o.value("stopBits"), c.modbus.stopBits, "modbus.stopBits", err))
            { res.error = err; return res; }
        if (o.contains("unitId") && !readInt(o.value("unitId"), c.modbus.unitId, "modbus.unitId", err))
            { res.error = err; return res; }
        if (o.contains("timeoutMs") && !readInt(o.value("timeoutMs"), c.modbus.timeoutMs, "modbus.timeoutMs", err))
            { res.error = err; return res; }
        if (o.contains("pollIntervalMs") &&
            !readInt(o.value("pollIntervalMs"), c.modbus.pollIntervalMs, "modbus.pollIntervalMs", err))
            { res.error = err; return res; }
        if (o.contains("registers")) {
            const QJsonValue rv = o.value("registers");
            if (!rv.isArray()) { res.error = "modbus.registers 必须是数组"; return res; }
            const QJsonArray arr = rv.toArray();
            for (int i = 0; i < arr.size(); ++i) {
                const QString base = QString("modbus.registers[%1]").arg(i);
                if (!arr.at(i).isObject()) { res.error = base + " 必须是对象"; return res; }
                const QJsonObject e = arr.at(i).toObject();
                GatewayConfig::Modbus::Register rg;
                if (e.contains("name") && !readString(e.value("name"), rg.name, base + ".name", err))
                    { res.error = err; return res; }
                if (e.contains("function") && !readInt(e.value("function"), rg.function, base + ".function", err))
                    { res.error = err; return res; }
                if (e.contains("address") && !readInt(e.value("address"), rg.address, base + ".address", err))
                    { res.error = err; return res; }
                if (e.contains("count") && !readInt(e.value("count"), rg.count, base + ".count", err))
                    { res.error = err; return res; }
                if (e.contains("type") && !readString(e.value("type"), rg.type, base + ".type", err))
                    { res.error = err; return res; }
                if (e.contains("scale") && !readDouble(e.value("scale"), rg.scale, base + ".scale", err))
                    { res.error = err; return res; }
                if (e.contains("unit") && !readString(e.value("unit"), rg.unit, base + ".unit", err))
                    { res.error = err; return res; }
                c.modbus.registers.append(rg);
            }
        }
    }
    if (!QDir::isAbsolutePath(c.modbus.device)) {
        res.error = "modbus.device 必须是绝对路径（如 /dev/ttymxc2）"; return res;
    }
    {
        static const int kBauds[] = { 1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200 };
        bool baudOk = false;
        for (int b : kBauds) {
            if (c.modbus.baud == b) { baudOk = true; break; }
        }
        if (!baudOk) {
            res.error = "modbus.baud 必须是 1200/2400/4800/9600/19200/38400/57600/115200"; return res;
        }
    }
    if (c.modbus.parity != "N" && c.modbus.parity != "E" && c.modbus.parity != "O") {
        res.error = "modbus.parity 必须是 N/E/O"; return res;
    }
    if (c.modbus.dataBits != 7 && c.modbus.dataBits != 8) {
        res.error = "modbus.dataBits 必须是 7/8"; return res;
    }
    if (c.modbus.stopBits != 1 && c.modbus.stopBits != 2) {
        res.error = "modbus.stopBits 必须是 1/2"; return res;
    }
    if (c.modbus.unitId < 1 || c.modbus.unitId > 247) { res.error = "modbus.unitId 必须在 1..247"; return res; }
    if (c.modbus.timeoutMs < 50 || c.modbus.timeoutMs > 5000) {
        res.error = "modbus.timeoutMs 必须在 50..5000"; return res;
    }
    if (c.modbus.pollIntervalMs < 100 || c.modbus.pollIntervalMs > 60000) {
        res.error = "modbus.pollIntervalMs 必须在 100..60000"; return res;
    }
    {
        QSet<QString> names;
        for (int i = 0; i < c.modbus.registers.size(); ++i) {
            const GatewayConfig::Modbus::Register &rg = c.modbus.registers.at(i);
            const QString base = QString("modbus.registers[%1]").arg(i);
            if (rg.name.trimmed().isEmpty()) { res.error = base + ".name 不能为空"; return res; }
            if (rg.function < 1 || rg.function > 4) { res.error = base + ".function 必须是 1..4"; return res; }
            if (rg.address < 0 || rg.address > 65535) { res.error = base + ".address 必须在 0..65535"; return res; }
            // 协议规定：读线圈/离散输入最多 2000 位，读寄存器最多 125 个
            const int maxCount = (rg.function <= 2) ? 2000 : 125;
            if (rg.count < 1 || rg.count > maxCount) {
                res.error = QString("%1.count 必须在 1..%2（function=%3）").arg(base).arg(maxCount).arg(rg.function);
                return res;
            }
            if (rg.type != "u16" && rg.type != "s16" && rg.type != "u32" && rg.type != "s32") {
                res.error = base + ".type 必须是 u16/s16/u32/s32"; return res;
            }
            if ((rg.type == "u32" || rg.type == "s32") && rg.count < 2) {
                res.error = base + ".type=" + rg.type + " 需要 count >= 2"; return res;
            }
            if (names.contains(rg.name)) { res.error = QString("modbus 寄存器名称重复: %1").arg(rg.name); return res; }
            names.insert(rg.name);
        }
        if (c.modbus.enabled && c.modbus.registers.isEmpty()) {
            res.error = "modbus.enabled=true 但 registers 为空"; return res;
        }
    }

    res.ok = true;
    return res;
}

QString summarizeConfig(const GatewayConfig &c)
{
    QStringList s;
    s << QString("gateway.id=%1 location=%2").arg(c.gateway.id, c.gateway.location);
    s << QString("camera: %1 %2x%3 fps=%4 ring=%5x%6KB preview=%7 stats=%8s")
         .arg(c.camera.device).arg(c.camera.width).arg(c.camera.height)
         .arg(c.camera.fps).arg(c.camera.ring.slotCount)
         .arg(c.camera.ring.slotSizeBytes / 1024)
         .arg(c.camera.preview ? "on" : "off")
         .arg(c.camera.statsIntervalSec);
    s << QString("http: %1 bind=%2 :%3")
         .arg(c.http.enabled ? "on" : "off").arg(c.http.bindAddress).arg(c.http.port);
    s << QString("logging: %1 -> %2 max=%3KB rot=%4")
         .arg(c.logging.level, c.logging.file)
         .arg(c.logging.maxBytes / 1024).arg(c.logging.rotateCount);
    s << QString("storage: %1 retention=%2d max=%3MB fsync=%4")
         .arg(c.storage.root).arg(c.storage.retentionDays)
         .arg(c.storage.maxSpoolBytes / (1024 * 1024))
         .arg(c.storage.fsyncEvents ? "on" : "off");
    s << QString("watchdog: %1 %2 timeout=%3s")
         .arg(c.watchdog.enabled ? "on" : "off").arg(c.watchdog.device).arg(c.watchdog.timeoutSec);
    s << QString("recording: fps=%1 max=%2s trigger=%3s")
         .arg(c.recording.fps).arg(c.recording.maxDurationSec).arg(c.recording.triggerRecordSec);
    s << QString("gpio: %1 poll=%2ms in=%3 out=%4")
         .arg(c.gpio.enabled ? "on" : "off").arg(c.gpio.pollIntervalMs)
         .arg(c.gpio.inputs.size()).arg(c.gpio.outputs.size());
    s << QString("modbus: %1 %2 %3 %4%5%6 unit=%7 timeout=%8ms poll=%9ms regs=%10")
         .arg(c.modbus.enabled ? "on" : "off").arg(c.modbus.device)
         .arg(c.modbus.baud).arg(c.modbus.dataBits)
         .arg(c.modbus.parity).arg(c.modbus.stopBits)
         .arg(c.modbus.unitId).arg(c.modbus.timeoutMs).arg(c.modbus.pollIntervalMs)
         .arg(c.modbus.registers.size());
    return s.join("\n");
}
