# Phase 1 · 2.5 `/health` 接口

对应设计方案「Phase 1 · 2.5 `/health` 接口」。目标：**不开预览窗口、不接调试串口也能一眼看出服务是否健康**——
HTTP 层能返回就说明事件循环还活着，相机状态/fps/无帧时长/重连次数/配置是否坏掉都写在 JSON 正文里。

改动前的事实：`MjpegServer::onReadyRead()` 只认 `/stream` 与 `/snapshot`，其它路径一律 404；
`FrameStats`（2.4 产出的 `V4l2FrameSource::lastStats()`）没人消费，只进日志不进网络。

## 1. 路由（`app/net/mjpegserver.cpp` · `onReadyRead()`）

| 方法/路径 | 行为 |
|---|---|
| `GET /stream` | MJPEG multipart 长连接（原样） |
| `GET /snapshot` | 单帧 JPEG；没有帧时 503（相机掉线时还会清掉缓存帧，见下） |
| `GET /health`（新） | `200 OK` + `Content-Type: application/json` + `Cache-Control: no-store` + `Connection: close`，正文见下 |

- **状态码恒为 200**，健康与否只看正文的 `ok` / `reasons`：现场 `curl -s http://ip:8080/health` 一定拿得到可读正文，
  监控侧 grep `"ok":true` 即可；若用 503 区分，`curl -f` 会直接报错、反而看不到原因（板上又没有 `jq`）。
- `Content-Length` 精确给出、`Connection: close` 后关闭连接：客户端（curl/脚本）不必等超时，也不占着 `m_clients`。
- 探活可能很勤（几秒一次），**只打 `LOGD`**：默认 info 等级不产生任何日志行，不写 SD 卡。
- 数据来源通过 `MjpegServer::setHealthProvider(HealthProvider)` 注入（`using HealthProvider = std::function<HealthInfo()>`）：
  返回一次 `HealthInfo` 快照，server 再调 `buildHealthJson()`。`/health` 请求在主线程事件循环里，
  `source.lastStats()` 也由主线程槽更新，**不需要加锁**。
- 没注入 provider 时返回 `{"ok":false,"reasons":["no-health-provider"]}`（不 404，接线漏了也能看出来）+ 一条 `LOGW`。
- 与 `/snapshot` 的口径统一（板端验收时发现的问题）：`main.cpp` 在 `statsUpdated` 回调里看到
  `state != "streaming"` 就调 `MjpegServer::clearLatestFrame()` 丢掉缓存的最后一帧，此后 `/snapshot` 返回 503，
  不再一直发掉线前的旧图；`/stream` 的长连接不受影响（继续挂着等重连后的新帧）。
- `/health` 上报推流客户端数用 `streamingClients()`（`m_clients.size()`）/ `maxClients()`（`kMaxClients = 8`）。
  `kMaxClients` 从 .cpp 的 `static const int` 挪进 `mjpegserver.h` 类内写成 `enum { kMaxClients = 8 };`
  （C++11 下类内 `static const int` 被 odr-use 时要再给一份类外定义，enum 没这个坑）。

## 2. 正文（`app/net/healthjson.h/.cpp`）

纯函数 `QByteArray buildHealthJson(const HealthInfo &)`，只用 QtCore（`QJsonObject/QJsonDocument`），宿主可单测。
输出是 `QJsonDocument::Compact` 的**紧凑单行**（无空格无换行），方便板上 `curl | grep`。

```json
{"camera":{"attempt":0,"bytesLast":69213,"bytesTotal":3652113240,"dev":"/dev/video1","fps":14.9,"framesDropped":0,"framesIn":52781,"framesOut":52781,"height":720,"lastFrameAgeMs":67,"reconnects":0,"state":"streaming","width":1280},"config":{"error":"","path":"/root/config/gateway.json"},"gatewayId":"gw-imx6ull-01","http":{"clients":1,"maxClients":8},"ok":true,"reasons":[],"time":null,"timeValid":false,"uptimeSec":3521}
```

（字段顺序由 Qt 按键名排序，不保证与手工拼接的示例一致；实际输出就是上面这样的一行。）

| 字段 | 含义 |
|---|---|
| `ok` | `reasons` 为空即 true |
| `reasons` | 字符串数组，降级原因（见 §3）；正常为 `[]` |
| `gatewayId` | 配置里的 `gateway.id` |
| `uptimeSec` | 进程启动至今（单调时钟，`bootMs` 在 `main()` 里尽早取；0/负数按 0，整除取秒） |
| `timeValid` | 系统墙钟是否有效（`Logger::systemTimeValid()`：UTC 年份 ≥ 2020） |
| `time` | 墙钟有效 = `QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)`，如 `2026-12-28T09:52:47.123Z`；无效 = **`null`**（不喂假的 1970） |
| `config.path` / `config.error` | 实际加载的配置路径（空串 = 内置默认）/ 加载失败原因（空串 = 没出错）。坏配置**不退出**，退回默认继续跑，这里报出来 |
| `camera.*` | `FrameStats` 全字段（见 `docs/phase1_reconnect_stats.md` §5）：`state` / `dev` / `width` / `height` / `fps` / `framesIn` / `framesOut` / `framesDropped` / `bytesLast` / `bytesTotal` / `lastFrameAgeMs` / `reconnects` / `attempt` |
| `http.clients` / `http.maxClients` | 当前推流客户端数 / 并发上限（8） |

几个口径说明：

- `camera.state` 为空时写成 `"unknown"`（`reasons` 里对应 `camera-unknown`）。
- `fps` 四舍五入到 **1 位小数**（和 `stats:` 日志行一致，避免 `14.925373134328358` 这种长尾）。
- 计数类字段按 JSON 数字输出（double 承载，`2^53` 以内精确；24h 15fps 也只有 ~1.3e6 帧，远小于 `2^53`）。
- `lastFrameAgeMs = -1` 表示还没有帧，原样输出 `-1`（不写成 null）。
- `uptimeSec` 用单调时钟：板上 RTC 没电是 1970、NTP 对时后墙钟跳变，都不影响 uptime 与 `lastFrameAgeMs`。

## 3. 降级判定（`buildHealthJson`，阈值 `kNoFrameDegradeMs = 3000`）

| # | 条件 | reason |
|---|---|---|
| ① | `camera.state != "streaming"` | `camera-<state>`（`camera-reconnecting` / `camera-idle` / `camera-unknown`） |
| ② | `streaming` 且 `lastFrameAgeMs < 0`（还没出过帧） | `no-frame-yet` |
| ③ | `streaming` 且 `lastFrameAgeMs > 3000` | `no-frame` |
| ④ | `config.error` 非空 | `config-error` |

- ① 与 ②③ 互斥（不是 streaming 就不看帧龄）；④ 独立，可叠加。
- **顺序固定**：相机原因在前、`config-error` 在后（同一输入 `reasons` 顺序恒定，便于 grep / 单测）。
- 边界：`age = 3000` 仍算正常，`3001` 才 `no-frame`。3000ms 在 15fps 下是 45 帧，能容忍偶发卡顿、又能在画面真停住时 3 秒内报警。
- 与 2.4 的关系：采集线程自己的“连续 5s 无帧就重连”仍在（`captureLoop()` 里），`/health` 的 3s 阈值**先于**它报警，
  是给外部监控看的更早信号，不是替代。

## 4. `main.cpp` 的接线

```cpp
const qint64 bootMs = monotonicMs();          // main() 开头（解析参数后、读配置前）
...
MjpegServer server;
server.setHealthProvider([&source, &server, &config, configPath, configError, bootMs]() {
    HealthInfo h;
    h.gatewayId = config.gateway.id;
    h.configPath = configPath;
    h.configError = configError;
    h.uptimeMs = monotonicMs() - bootMs;
    h.timeValid = Logger::systemTimeValid();
    if (h.timeValid)
        h.timeUtc = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    h.camera = source.lastStats();
    h.httpClients = server.streamingClients();
    h.httpMaxClients = server.maxClients();
    return h;
});
```

- lambda 只捕获引用（`source` / `server` / `config`）和几个值（路径、错误串、基准时刻），生命周期覆盖整个 `exec()`。
- headless 与 GUI 两个变体共用 `main.cpp`，不需要 `#ifdef`。

## 5. 改动文件

| 文件 | 说明 |
|---|---|
| `app/net/healthjson.h/.cpp`（新） | `HealthInfo` + `buildHealthJson()`，`kNoFrameDegradeMs`；纯 QtCore |
| `app/net/mjpegserver.h` | `HealthProvider` / `setHealthProvider()` / `streamingClients()` / `maxClients()` / `clearLatestFrame()`；`kMaxClients` 挪进类内写成 `enum` |
| `app/net/mjpegserver.cpp` | `onReadyRead()` 加 `/health` 分支（200 + JSON + `Connection: close`，只 `LOGD`）；删掉 .cpp 里的 `kMaxClients` |
| `app/main.cpp` | 记 `bootMs`、注入 provider、`#include "net/healthjson.h"`；`statsUpdated` 回调里 `state != "streaming"` 时调 `clearLatestFrame()` |
| `app/smartcam.pro` | **两个分支**都加 `net/healthjson.{h,cpp}`（漏 headless 分支只在链接时报错） |
| `tests/healthjson_test.cpp`（新） | 74 条：正常/各降级原因/边界/顺序/time null 与 ISO 串/uptime 取整/转义/大数/fps 取整/可解析性 |
| `tests/run.sh` / `.gitignore` | 第 5 组单测 + 忽略 `tests/healthjson_test` |
| `README.md` | 目录树注释、单测说明、文档表、进度 |

## 6. 宿主单测与冒烟

```
$ ./tests/run.sh
ALL PASSED (91 passed, 0 failed)     # config
ALL PASSED (38 passed, 0 failed)     # logger
ALL PASSED (62 passed, 0 failed)     # framestats
ALL PASSED (28 passed, 0 failed)     # v4l2devicepick
ALL PASSED (74 passed, 0 failed)     # healthjson（新）
```

交叉编译（均 0 warning，`gen_compile_commands.py` 10 条）：

| 变体 | 大小 | md5 | 备注 |
|---|---|---|---|
| `app/build/smartcam`（GUI） | 152164 B | `f91fe1ac6d27005744ef9b73956ace98` | 原 141220 B |
| `app/build_headless/smartcam` | 131532 B | `5f3a8ce5f4585beb1b7ab3dcd157a3ae` | 原 120584 B；`Makefile` 里 `Qt5Widgets` 计数仍为 0 |

宿主（x86-64）冒烟：把 `mjpegserver.cpp` + `healthjson.cpp` + `framestats.cpp` + `logger.cpp` 临时编成 x86 小程序，
监听 `127.0.0.1:18099`、注入假 `HealthInfo`，`curl -s -i http://127.0.0.1:18099/health` 得到：

```
HTTP/1.1 200 OK
Content-Type: application/json
Cache-Control: no-store
Content-Length: 413
Connection: close

{"camera":{...},"config":{"error":"","path":"/root/config/gateway.json"},"gatewayId":"gw-imx6ull-01","http":{"clients":0,"maxClients":8},"ok":true,"reasons":[],"time":null,"timeValid":false,"uptimeSec":3521}
```

`Content-Length` 与正文长度一致、正文是合法 JSON；服务端日志只有 `[DEBUG] [HTTP] health request ...`（info 等级下静默）。
这个冒烟是临时的、没有入库（宿主只有 Qt 运行库，没有完整开发头文件）。

> 上面的大小/md5 是**加了掉线清缓存帧**（`clearLatestFrame()`，见 §7 记录 3）之后的最终值；
> 首版是 152108 B / `b91d18c7…`（GUI）与 131476 B / `feb62742…`（headless）。

## 7. 板端验收（2026-12-29 已执行）

环境：`100ask` Linux 4.9.88 armv7l；USB 相机 `C270 HD WEBCAM`（usb 设备 `1-1.4`，采集节点 `/dev/video1`，`/dev/video0` 是 UVC metadata）；
`logging.file=/var/log/smartcam.log`（`/var/log -> ../tmp`，tmpfs，重启即丢）；板上时钟仍是 1970（日志带 `[TIME?]`）。
部署：`adb push app/build_headless/smartcam /root/smartcam-headless`（131532 B，md5 `5f3a8ce5f4585beb1b7ab3dcd157a3ae`，板上 `md5sum` 一致）。

两条与命令模板不同、已写进下面命令的注意事项：

- **进程名 = 二进制文件名**：部署成 `/root/smartcam-headless`，所以停进程是 `kill $(pidof smartcam-headless)`；
  `pidof smartcam` 为空，旧进程杀不掉，8080 被占会 `listen ... failed`。
- `adb shell` 里普通 `&` 起的后台进程随会话被回收，要 `setsid ... </dev/null`（`start-stop-daemon -b` 也行）。

### 7.1 验收记录

| # | 项 | 实测结果 |
|---|---|---|
| 1 | 启动 | `video /dev/video1 1280x720 MJPG`、`listen 0.0.0.0:8080 ok`；每秒一条 `stats: state=streaming fps=30.0 in=25 out=25 drop=0 last=64KB age=1ms dev=/dev/video1 reconnects=0 attempt=0` |
| 2 | `/health` 正常 | `200 application/json 411` 字节；`ok:true`、`reasons:[]`、`time:null`、`timeValid:false`、`state:"streaming"`、`uptimeSec:10`、`http:{clients:0,maxClients:8}` |
| 3 | `/snapshot` 正常 | `200 image/jpeg 68529` |
| 4 | 推流计数 | 起一个 `curl -m 2 /stream` 后 `/health` 里 `"clients":1`，断开后回 0 |
| 5 | `unbind 1-1.4` 运行中拔相机 | 日志 `camera device error or hangup; retry in 1s (attempt 1 failed)` → `open /dev/video1 failed: No such file or directory; scan /dev/video0..9: no usable MJPG capture device; retry in 2s (attempt 2 failed)` → 5s → 10s；`/health`：`ok:false`、`reasons:["camera-reconnecting"]`、`attempt:2`、`fps:0`、`lastFrameAgeMs:-1`、`reconnects:0`；pid 不变（376）、`uptimeSec` 继续涨 |
| 6 | 掉线中 `/snapshot` | **首轮实测 200 + 掉线前的旧图**（见下），加 `clearLatestFrame()` 重编后复测 `503 0` |
| 7 | `bind 1-1.4` 插回 | `reconnected /dev/video1 1280x720 MJPG (attempt 3)`（首轮另一次是 attempt 4，退避到 10s）；`/health`：`ok:true`、`reconnects:1`、`attempt:0`、`fps:30`、`state:"streaming"`；`/snapshot` `200 68530` |
| 8 | 坏配置 | 200（仍可读）；`config.error:"JSON 解析失败: unterminated object (offset=2)"`、`config.path:"/root/config/gateway.bad.json"`、`reasons:["config-error"]`、`ok:false`、`gatewayId:""`（退回默认配置）；相机照样 streaming；日志 `配置加载失败，已退回默认值继续运行: JSON 解析失败: ...` |
| 9 | 探活不打日志 | 连打 20 次 `/health` 后 `/var/log/smartcam.log` 221 → 224 行，新增 3 行全是 `stats:`（2 秒 + 边界），无 `health` 行 |
| 10 | 资源 | `top`：smartcam `%CPU 8%`、VSZ 63212（13%）；`free`：total 500948K / used 123808K / free 317060K；loadavg 0.79（30fps 1280x720） |

第 6 条是这一轮发现的**问题与修复**：旧实现把最后一帧缓存着，相机掉线后 `/snapshot` 仍返回 200 + 旧图，
与 `/health` 的 `camera-reconnecting` 矛盾、也和 2.4 文档里“拔掉相机 `/snapshot` 503”的预期不符。
修法：`main.cpp` 的 `statsUpdated` 回调里 `state != "streaming"` → `server.clearLatestFrame()`，重连出帧后自然恢复。
修完重编（§6 表里的 md5 是修后的值）复测：掉线中 `/snapshot` → `503 0`，插回后 `200 68530`。

另一条现场观察：**C270 实际以 30fps 出帧**（`stats` 与 `/health` 都是 30.0），配置里的 `camera.fps=15` 只进摘要/设计，
并没有用来限制 UVC 帧率（`V4l2Worker` 不做帧率控制）。要限帧得在应用层丢帧或设置 `VIDIOC_S_PARM`，留作后续。

### 7.2 复跑命令（修正版）

```sh
# 0) push（绝对路径）+ 重启
adb push /home/book/In_gateway/app/build_headless/smartcam /root/smartcam-headless
adb push /home/book/In_gateway/app/config/gateway.json        /root/config/gateway.json
adb shell 'md5sum /root/smartcam-headless; kill $(pidof smartcam-headless) 2>/dev/null; sleep 1; \
            setsid /root/smartcam-headless --headless --config /root/config/gateway.json \
            >/root/smartcam.out 2>&1 </dev/null & sleep 4; pidof smartcam-headless'

# 1) 有相机：ok=true、state=streaming、lastFrameAgeMs 几十毫秒
adb shell 'curl -s http://127.0.0.1:8080/health; echo'                     # 板上无 jq，直接看原文/grep
adb shell 'curl -s http://127.0.0.1:8080/health | grep -c "\"ok\":true"'   # 期望 1
adb shell 'curl -s -o /dev/null -w "%{http_code} %{content_type} %{size_download}\n" http://127.0.0.1:8080/health'
#    实测：200 application/json 411

# 2) 带一个推流客户端时看 http.clients
adb shell '(curl -s -m 2 -o /dev/null http://127.0.0.1:8080/stream &) ; sleep 1; \
            curl -s http://127.0.0.1:8080/health | grep -o "\"clients\":[0-9]*"'   # 实测："clients":1

# 3) 运行中拔相机（设备名见 ls /sys/bus/usb/drivers/usb/，本板是 1-1.4）
adb shell 'echo -n "1-1.4" > /sys/bus/usb/drivers/usb/unbind; sleep 2; \
            curl -s http://127.0.0.1:8080/health; echo; \
            curl -s -o /dev/null -w "snapshot: %{http_code} %{size_download}\n" http://127.0.0.1:8080/snapshot; \
            tail -5 /root/smartcam.out; pidof smartcam-headless'
#    实测：ok:false reasons:["camera-reconnecting"] attempt 递增 / snapshot: 503 0 / pid 不变

# 4) 插回相机（退避最长 10~20s，等 25s 再看）
adb shell 'echo -n "1-1.4" > /sys/bus/usb/drivers/usb/bind; sleep 25; \
            curl -s http://127.0.0.1:8080/health; echo; \
            curl -s -o /dev/null -w "snapshot: %{http_code} %{size_download}\n" http://127.0.0.1:8080/snapshot; \
            grep -E "reconnected|retry in" /root/smartcam.out | tail -5'
#    实测：ok:true reconnects:1 attempt:0 / snapshot: 200 68530

# 5) 坏配置：/health 仍 200，config.error 非空、reasons 含 config-error、服务没退
adb shell 'echo "{bad json" > /root/config/gateway.bad.json; kill $(pidof smartcam-headless); sleep 1; \
            setsid /root/smartcam-headless --headless --config /root/config/gateway.bad.json \
            >/root/smartcam.bad.out 2>&1 </dev/null & sleep 5; \
            curl -s http://127.0.0.1:8080/health; echo; head -3 /root/smartcam.bad.out'
# 恢复好配置 + 清理
adb shell 'kill $(pidof smartcam-headless); sleep 1; \
            setsid /root/smartcam-headless --headless --config /root/config/gateway.json \
            >/root/smartcam.out 2>&1 </dev/null & sleep 4; \
            rm -f /root/config/gateway.bad.json /root/smartcam.bad.out; \
            curl -s http://127.0.0.1:8080/health | grep -o "\"ok\":[a-z]*"'

# 6) 探活不打日志（默认 info）：连打 20 次 /health，日志增量应只有每秒一条 stats
adb shell 'n=$(wc -l < /var/log/smartcam.log); for i in $(seq 1 20); do curl -s -o /dev/null http://127.0.0.1:8080/health; done; \
            sleep 2; m=$(wc -l < /var/log/smartcam.log); echo "lines: $n -> $m"'
#    实测：221 -> 224，新增全是 stats:

# 7) 资源
adb shell 'top -b -n1 | head -8; free | head -3'
```

验收结论：2.5 全部项通过（记录见 §7.1；第 6 条引出的一次修复已合入并复测）。

## 8. 本次未做 / 后续

- 板端 2.4 + 2.5 验收：已完成（本文 §7、`docs/phase1_reconnect_stats.md` §9）。
- 无相机启动（§7.2 第 5 项）：12-29 补测通过——`unbind 1-1.4` 后启动，`/snapshot` 503、`/health` `ok:false`/`camera-reconnecting`、
  退避 1→2→5s、进程存活、`%CPU 0%`、`VSZ 55832KB`，`bind` 回来后自动恢复 `streaming`。
- 3 分钟基线 + 24h 长跑：基线已完成、长跑未跑完（12-30 板子 adb 失联 + 先推进后续阶段），
  方法与结果见 `docs/phase1_longrun.md`。
- `FrameRing` 决策：已定——直播路径维持 mmap 4 buffer + `m_framePending`，`camera.ring` 留给 `recorder` 的触发前预录
  （`docs/phase1_longrun.md` §5）。
- `camera.fps=15` 未生效问题：已做**应用层限帧**（`FrameRateGate`，`docs/phase1_fps.md`）；
  限帧后 `framesDropped` 会含限帧丢的帧（`in≈2×out`），板端验收待板子恢复后按 `docs/phase1_fps.md` §5 做。
- `/health` 目前只读、无鉴权：与 `/stream`、`/snapshot` 同一策略（内网/现场维护口），需要时在 Phase 2 统一加。

