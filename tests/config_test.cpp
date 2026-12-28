// 配置加载/校验逻辑的宿主（x86-64）单测：不交叉，直接 g++ 跑。
// 用法：./tests/run.sh
#include "core/gatewayconfig.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QString>
#include <cstdio>
#include <cstdlib>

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

// 每个用例写一个独立临时文件，避免互相干扰
QString writeTmp(const QByteArray &json, const char *tag)
{
    const QString path = QDir::tempPath() + QString("/smartcam_cfgtest_%1.json").arg(tag);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        std::printf("FATAL: 无法写入 %s\n", qPrintable(path));
        std::exit(2);
    }
    f.write(json);
    f.close();
    return path;
}

ConfigLoadResult load(const QByteArray &json, const char *tag)
{
    return loadGatewayConfig(writeTmp(json, tag));
}

void expectOk(const QByteArray &json, const char *tag, const QString &what)
{
    const ConfigLoadResult r = load(json, tag);
    check(r.ok && r.error.isEmpty(), what + QString(" [ok=%1 err=%2]").arg(r.ok).arg(r.error));
}

// needle 为空时只要求"失败"，不检查文案
void expectErr(const QByteArray &json, const char *tag, const QString &needle, const QString &what)
{
    const ConfigLoadResult r = load(json, tag);
    const bool ok = !r.ok && (needle.isEmpty() || r.error.contains(needle));
    check(ok, what + QString(" [ok=%1 err=%2]").arg(r.ok).arg(r.error));
}

const QByteArray kBase = "{\"gateway\":{\"id\":\"gw-01\"},";

// kBase + camera 段
QByteArray withCamera(const char *cameraBody)
{
    return kBase + "\"camera\":" + cameraBody + "}";
}

} // namespace

int main()
{
    // ---------- 1. 最小可运行配置 + 默认值 ----------
    {
        const ConfigLoadResult r = load("{\"gateway\":{\"id\":\"gw-01\"}}", "defaults");
        check(r.ok, "最小配置应通过: " + r.error);
        const GatewayConfig &c = r.config;
        check(c.camera.device == "/dev/video1", "默认 camera.device");
        check(c.camera.width == 1280 && c.camera.height == 720, "默认 1280x720");
        check(c.camera.fps == 15, "默认 fps");
        check(c.camera.statsIntervalSec == 1, "默认 statsIntervalSec=1");
        check(c.camera.ring.slotCount == 8, "默认 ring.slotCount");
        check(c.camera.ring.slotSizeBytes == 131072, "默认 ring.slotSizeBytes");
        check(!c.camera.preview, "默认 preview=false");
        check(c.camera.exposure.autoMode, "默认 exposure.auto=true");
        check(c.http.enabled && c.http.port == 8080, "默认 http");
        check(c.http.bindAddress == "0.0.0.0", "默认 bindAddress");
        check(c.logging.level == "info", "默认 logging.level");
        check(c.logging.maxBytes == 5 * 1024 * 1024, "默认 logging.maxBytes");
        check(c.logging.rotateCount == 3, "默认 logging.rotateCount");
        check(c.storage.root == "/var/lib/smartcam", "默认 storage.root");
        check(c.storage.maxSpoolBytes == 128LL * 1024 * 1024, "默认 maxSpoolBytes=128MB");
        check(c.storage.fsyncEvents, "默认 fsyncEvents=true");
        check(c.watchdog.enabled && c.watchdog.timeoutSec == 30, "默认 watchdog");
        check(c.recording.maxDurationSec == 60, "默认 recording.maxDurationSec");
    }

    // ---------- 2. gateway 段 ----------
    expectErr("{}", "g_noid", "gateway.id", "缺 gateway.id");
    expectErr("{\"gateway\":{\"id\":\"\"}}", "g_emptyid", "gateway.id", "gateway.id 为空");
    expectErr("{\"gateway\":5}", "g_type", "gateway 必须是对象", "gateway 类型错误");
    expectErr("{\"gateway\":{\"id\":1}}", "g_idtype", "gateway.id 必须为字符串", "gateway.id 类型错误");
    expectOk("{\"gateway\":{\"id\":\"g\",\"location\":\"line-A\"}}", "g_loc", "带 location");

    // ---------- 3. camera 段 ----------
    expectErr("{\"gateway\":{\"id\":\"g\"},\"camera\":{\"device\":\"\"}}", "cam_dev_empty",
              "camera.device 不能为空", "camera.device 为空");
    expectErr("{\"gateway\":{\"id\":\"g\"},\"camera\":{\"device\":1}}", "cam_dev_type",
              "camera.device 必须为字符串", "camera.device 类型错误");
    expectErr(withCamera("{\"width\":0}"), "cam_w0", "camera.width/height 必须 > 0", "width=0");
    expectErr(withCamera("{\"height\":-1}"), "cam_hneg", "camera.width/height 必须 > 0", "height=-1");
    expectErr(withCamera("{\"width\":1280.5}"), "cam_wfrac", "camera.width 必须为整数", "width 带小数");
    expectErr(withCamera("{\"width\":\"1280\"}"), "cam_wstr", "camera.width 必须为整数", "width 是字符串");
    expectErr(withCamera("{\"fps\":0}"), "cam_fps0", "camera.fps 必须在 1..60", "fps=0");
    expectErr(withCamera("{\"fps\":61}"), "cam_fps61", "camera.fps 必须在 1..60", "fps=61");
    expectOk(withCamera("{\"fps\":1}"), "cam_fps1", "fps=1");
    expectOk(withCamera("{\"fps\":60}"), "cam_fps60", "fps=60");
    expectOk(withCamera("{\"statsIntervalSec\":0}"), "cam_stats0", "statsIntervalSec=0（关统计）");
    expectOk(withCamera("{\"statsIntervalSec\":30}"), "cam_stats30", "statsIntervalSec=30");
    expectOk(withCamera("{\"statsIntervalSec\":3600}"), "cam_stats3600", "statsIntervalSec=3600（上限）");
    expectErr(withCamera("{\"statsIntervalSec\":-1}"), "cam_stats_neg",
              "camera.statsIntervalSec 必须在 0..3600（0=关）", "statsIntervalSec=-1");
    expectErr(withCamera("{\"statsIntervalSec\":3601}"), "cam_stats_over",
              "camera.statsIntervalSec 必须在 0..3600（0=关）", "statsIntervalSec=3601");
    expectErr(withCamera("{\"statsIntervalSec\":\"1\"}"), "cam_stats_str",
              "camera.statsIntervalSec 必须为整数", "statsIntervalSec 是字符串");
    expectErr(withCamera("{\"preview\":1}"), "cam_pv", "camera.preview 必须为布尔值", "preview 类型错误");
    expectErr(withCamera("{\"ring\":3}"), "cam_ring_t", "camera.ring 必须是对象", "ring 类型错误");
    expectErr(withCamera("{\"ring\":{\"slots\":3}}"), "cam_slots3",
              "camera.ring.slots 必须 >= 4", "ring.slots=3");
    expectOk(withCamera("{\"ring\":{\"slots\":4}}"), "cam_slots4", "ring.slots=4");
    expectErr(withCamera("{\"ring\":{\"slots\":8.5}}"), "cam_slotsfrac",
              "camera.ring.slots 必须为整数", "ring.slots 带小数");
    expectErr(withCamera("{\"ring\":{\"slotSizeBytes\":16383}}"), "cam_slot_sz",
              "camera.ring.slotSizeBytes 至少 16KB", "slotSizeBytes=16383");
    expectOk(withCamera("{\"ring\":{\"slotSizeBytes\":16384}}"), "cam_slot_sz_ok", "slotSizeBytes=16384");
    expectErr(withCamera("{\"exposure\":[]}"), "cam_exp_t", "camera.exposure 必须是对象", "exposure 类型错误");
    expectErr(withCamera("{\"exposure\":{\"auto\":\"yes\"}}"), "cam_exp_auto",
              "camera.exposure.auto 必须为布尔值", "exposure.auto 类型错误");

    // ---------- 4. http 段 ----------
    expectErr("{\"gateway\":{\"id\":\"g\"},\"http\":{\"port\":0}}", "http_p0",
              "http.port 必须在 1..65535", "port=0");
    expectErr("{\"gateway\":{\"id\":\"g\"},\"http\":{\"port\":65536}}", "http_p65536",
              "http.port 必须在 1..65535", "port=65536");
    expectOk("{\"gateway\":{\"id\":\"g\"},\"http\":{\"port\":65535}}", "http_p65535", "port=65535");
    expectErr("{\"gateway\":{\"id\":\"g\"},\"http\":{\"port\":8080.5}}", "http_pfrac",
              "http.port 必须为整数", "port 带小数");
    expectErr("{\"gateway\":{\"id\":\"g\"},\"http\":{\"enabled\":1}}", "http_en",
              "http.enabled 必须为布尔值", "enabled 类型错误");
    expectErr("{\"gateway\":{\"id\":\"g\"},\"http\":7}", "http_t", "http 必须是对象", "http 类型错误");
    expectOk("{\"gateway\":{\"id\":\"g\"},\"http\":{\"bindAddress\":\"127.0.0.1\",\"enabled\":false}}",
             "http_bind", "bindAddress + enabled=false");

    // ---------- 5. logging 段 ----------
    expectErr("{\"gateway\":{\"id\":\"g\"},\"logging\":{\"level\":\"trace\"}}", "log_lvl",
              "logging.level 必须是", "level=trace");
    expectErr("{\"gateway\":{\"id\":\"g\"},\"logging\":{\"maxBytes\":1023}}", "log_max",
              "logging.maxBytes 至少 1024", "maxBytes=1023");
    expectErr("{\"gateway\":{\"id\":\"g\"},\"logging\":{\"rotateCount\":21}}", "log_rot21",
              "logging.rotateCount 必须在 0..20", "rotateCount=21");
    expectErr("{\"gateway\":{\"id\":\"g\"},\"logging\":{\"rotateCount\":-1}}", "log_rotneg",
              "logging.rotateCount 必须在 0..20", "rotateCount=-1");
    expectErr("{\"gateway\":{\"id\":\"g\"},\"logging\":{\"file\":\"smartcam.log\"}}", "log_rel",
              "logging.file 必须是绝对路径", "logging.file 相对路径");
    expectOk("{\"gateway\":{\"id\":\"g\"},\"logging\":{\"file\":\"\"}}", "log_empty", "logging.file 留空");
    expectOk("{\"gateway\":{\"id\":\"g\"},\"logging\":{\"file\":\"/tmp/a.log\",\"level\":\"debug\"}}",
             "log_abs", "logging.file 绝对路径");

    // ---------- 6. storage 段 ----------
    expectErr("{\"gateway\":{\"id\":\"g\"},\"storage\":{\"root\":\"var/lib/smartcam\"}}", "sto_rel",
              "storage.root 必须是绝对路径", "storage.root 相对路径");
    expectErr("{\"gateway\":{\"id\":\"g\"},\"storage\":{\"retentionDays\":-1}}", "sto_ret",
              "storage.retentionDays 不能为负", "retentionDays=-1");
    expectOk("{\"gateway\":{\"id\":\"g\"},\"storage\":{\"retentionDays\":0}}", "sto_ret0", "retentionDays=0");
    expectErr("{\"gateway\":{\"id\":\"g\"},\"storage\":{\"maxSpoolBytes\":0}}", "sto_max0",
              "storage.maxSpoolBytes 必须 > 0", "maxSpoolBytes=0");
    expectErr("{\"gateway\":{\"id\":\"g\"},\"storage\":{\"maxSpoolBytes\":1.5}}", "sto_maxfrac",
              "storage.maxSpoolBytes 必须为整数", "maxSpoolBytes 带小数");
    expectOk("{\"gateway\":{\"id\":\"g\"},\"storage\":{\"root\":\"/mnt/sd/smartcam\",\"fsyncEvents\":false}}",
             "sto_sd", "storage.root 指向 SD 卡");

    // ---------- 7. watchdog / recording 段 ----------
    expectErr("{\"gateway\":{\"id\":\"g\"},\"watchdog\":{\"timeoutSec\":4}}", "wd_4",
              "watchdog.timeoutSec 必须 >= 5", "timeoutSec=4");
    expectOk("{\"gateway\":{\"id\":\"g\"},\"watchdog\":{\"timeoutSec\":5}}", "wd_5", "timeoutSec=5");
    expectOk("{\"gateway\":{\"id\":\"g\"},\"watchdog\":{\"enabled\":false,\"timeoutSec\":1}}", "wd_off",
             "watchdog 关闭时 timeoutSec 不校验");
    expectOk("{\"gateway\":{\"id\":\"g\"},\"watchdog\":{\"enabled\":true}}", "wd_default",
             "watchdog 默认 30s 通过");
    expectErr("{\"gateway\":{\"id\":\"g\"},\"recording\":{\"fps\":0}}", "rec_fps0",
              "recording.fps 必须 > 0", "recording.fps=0");
    expectErr("{\"gateway\":{\"id\":\"g\"},\"recording\":{\"maxDurationSec\":0}}", "rec_dur0",
              "recording.maxDurationSec 必须 > 0", "maxDurationSec=0");

    // ---------- 8. 文件级错误 ----------
    {
        const ConfigLoadResult r = loadGatewayConfig("/tmp/definitely_not_exists_xyz.json");
        check(!r.ok && r.error.contains("配置文件不存在"), "不存在的文件: " + r.error);
    }
    expectErr("{ this is not json", "badjson", "JSON 解析失败", "JSON 语法错误");
    expectErr("[1,2,3]", "toplevel_arr", "配置文件顶层必须是 JSON 对象", "顶层是数组");

    // ---------- 9. 示例配置 app/config/gateway.json 能直接加载 ----------
    {
        const ConfigLoadResult r = loadGatewayConfig(QStringLiteral(SMARTCAM_EXAMPLE_CONFIG));
        check(r.ok, "示例配置应可加载: " + r.error);
        if (r.ok) {
            check(r.config.gateway.id == "gw-imx6ull-01", "示例 gateway.id");
            check(r.config.camera.width == 1280 && r.config.camera.height == 720, "示例 1280x720");
            check(r.config.storage.maxSpoolBytes == 128LL * 1024 * 1024, "示例 maxSpoolBytes=128MB");
        }
    }

    // ---------- 10. summarizeConfig 格式 ----------
    {
        const ConfigLoadResult r = loadGatewayConfig(QStringLiteral(SMARTCAM_EXAMPLE_CONFIG));
        const QString s = summarizeConfig(r.config);
        check(s.contains("gateway.id=gw-imx6ull-01 location=line-A"), "摘要 gateway 行");
        check(s.contains("camera: /dev/video1 1280x720 fps=15 ring=8x128KB preview=off"), "摘要 camera 行");
        check(s.contains("stats=1s"), "摘要 camera 行带 stats 周期");
        check(s.contains("http: on bind=0.0.0.0 :8080"), "摘要 http 行");
        check(s.contains("logging: info -> /var/log/smartcam.log max=5120KB rot=3"), "摘要 logging 行");
        check(s.contains("storage: /var/lib/smartcam retention=7d max=128MB fsync=on"), "摘要 storage 行");
        check(s.contains("watchdog: on /dev/watchdog timeout=30s"), "摘要 watchdog 行");
        check(s.contains("recording: fps=15 max=60s trigger=5s"), "摘要 recording 行");
        check(s.split('\n').size() == 7, "摘要应为 7 行");
    }

    std::printf("%s (%d passed, %d failed)\n", g_fail == 0 ? "ALL PASSED" : "FAILED", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}



