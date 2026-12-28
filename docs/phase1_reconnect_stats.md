# Phase 1 · 2.4 相机掉线重连 + FrameStats

对应设计方案「Phase 1 · 2.4 相机断连重连 + 帧统计」。目标：**相机拔掉/驱动出错/驱动不给帧时采集不再永久停摆**，
并且现场没有预览窗口时也能从日志（后续从 `/health`）看出 fps、丢帧、无帧与重连次数。

改动前的事实（`v4l2framesource.cpp` 旧实现）：

- `V4l2Worker::run()` 里 `open / QUERYCAP / S_FMT / REQBUFS / mmap / STREAMON` 任一步失败，或者 `poll()/DQBUF`
  出错，直接 `break` → 线程函数返回、线程结束，**之后永远不再采集**（`frameReady` 再也没有），只有进程重启才恢复。
- 节点写死配置里的 `camera.device`（`/dev/video1`）。节点号取决于 USB 枚举顺序，换口/插拔后会变。
- 没有任何统计：fps、丢帧、无帧时长、重连次数都看不到。

## 1. 状态机（`V4l2Worker::run()`）

采集线程现在是一个**常驻循环**，只有 `requestStop()`（进程退出 / `source.stop()`）才会退出：

```
  while (!m_stop):
     openOnce()   ── 探测 + S_FMT/G_FMT + REQBUFS/mmap/QBUF + STREAMON
         │ 成功                          │ 失败
         ▼                               ▼
     captureLoop()  ── 4 类掉线之一 ──► cleanup()  ──► 计算退避 backoffWait(delay) ──┐
         │ m_stop 时返回空                                                             │
         ▼                                                                             │
       退出循环  ── cleanup() ── state=idle                        attempt++ ◄─────────┘
```

- 每次迭代：`openOnce()`（探测+格式+`REQBUFS`+`mmap`+`QBUF`+`STREAMON`）→ `captureLoop()` → `cleanup()`。
- `cleanup()` **幂等**：`STREAMOFF` → 逐个 `munmap` → `delete[] m_buffers; m_buffers=nullptr; m_bufCount=0` → `close(m_fd); m_fd=-1`。
  失败路径每次都会走到它，不能留脏 fd / 泄漏映射。
- 成功打开后 `attempt=0`；之前成功打开过的，再次成功记为**重连**（`reconnects++`）。
- 掉线后从 1s 重新退避（不立即死循环重试）；`backoffWait()` 用 100ms 切片检查 `m_stop`，
  所以"拔了相机以后停服务"最多等 100ms，不会卡满 30s。
- `stop()` 仍是 `requestStop()` + `wait(3000)` + `terminate()` 兜底（线程可能卡在驱动 ioctl 里）。
- **不能**在 `run()` 开头写 `m_stop=false`：`start()` 之后可能立刻 `stop()`，会吞掉 `requestStop()`。
  Worker 每次 `start()` 都是新对象，`std::atomic<bool> m_stop{false}` 的初值已由成员初始化保证。

## 2. 设备探测（`app/camera/v4l2devicepick.h/.cpp` + `V4l2Worker::tryDevice()`）

候选顺序由纯函数 `candidateCaptureDevices(preferred)` 给出：**配置的 `camera.device` 排第一**，
后面补 `/dev/video0 … /dev/video9`（去重、首选前后空白去掉）。空首选就是 video0..9 十个。

每个候选节点按顺序做四步，任一失败就 `cleanup()` 试下一个：

1. `open(O_RDWR|O_NONBLOCK)` —— 失败原因形如 `open /dev/video1 failed: No such file or directory`；
2. `VIDIOC_QUERYCAP` → 取能力位：`capabilities & V4L2_CAP_DEVICE_CAPS ? device_caps : capabilities`
   （多节点设备上 `capabilities` 只表示整机能力，必须看 `device_caps`），
   用 `isCaptureCaps()` 判定必须同时有 `V4L2_CAP_VIDEO_CAPTURE` 与 `V4L2_CAP_STREAMING`
   ——UVC 的 metadata 节点只有 `META_CAPTURE`、纯输出节点只有 `VIDEO_OUTPUT`，都会在这被挡掉；
3. `VIDIOC_S_FMT`（`V4L2_PIX_FMT_MJPEG`，配置里的宽高）；
4. `VIDIOC_G_FMT` **回读**：`pixelformat != MJPEG` → 判失败（`driver format is not MJPG: YUYV`）。
   驱动可能悄悄换成 YUYV 或别的分辨率，不能假定按请求的来；实际宽高以回读为准（`m_activeWidth/Height`）。

全部候选都失败时，状态串把两段合成一条：
`open /dev/video1 failed: No such device; scan /dev/video0..9: no usable MJPG capture device`。

## 3. 掉线判定（4 条）

| # | 判定 | 位置 | 状态串（→ `logCameraStatus` 分级） |
|---|------|------|-----------------------------------|
| ① | 探测/打开/配置/`STREAMON` 任一步失败 | `openOnce()` / `initMmap()` / `startStreaming()` | `<原因>; retry in 2s (attempt 2 failed)` → WARN（含 `failed`） |
| ② | `poll()` 的 `revents` 含 `POLLERR`\|`POLLHUP`\|`POLLNVAL` | `captureLoop()` | `camera device error or hangup; retry in 1s (attempt 1 failed)` → WARN（含 `error`/`hangup`） |
| ③ | `DQBUF` 返回非 `EAGAIN` 错误（含 `ENODEV`） | `captureLoop()` | `VIDIOC_DQBUF failed: No such device; …` → WARN（含 `failed`） |
| ④ | 连续 5s 无帧（单调时钟） | `captureLoop()` 每圈 | `no frame for 5s (capture timeout); …` → WARN（含 `timeout`） |

④ 单独存在的原因：有的固件掉线后 fd 不报错，只是**一直不给帧**，画面停住而日志里什么都没有。
`stalled()` 的计时基准：还没出过帧时从 `STREAMON` 起算，出过帧后从最后一帧起算（在 `FrameStatsMeter` 里实现）。

`poll()` 超时 200ms（`kPollTimeoutMs`）：决定 stop 与无帧判定的响应粒度，不空转 CPU。
`EINTR` 直接 `continue`；`EAGAIN` 的 `DQBUF` 不算错误（非阻塞 + `poll` 报可读后的正常竞态）。

恢复成功的状态串（→ INFO）：
`reconnected /dev/video1 1280x720 MJPG (attempt 2)`（`attempt` = 第几次尝试成功；首次打开是 `video /dev/video1 1280x720 MJPG`）。

## 4. 退避表（`backoffDelayMs(attempt)`，`app/camera/framestats.cpp`）

| 已连续失败 attempt | 0 | 1 | 2 | 3 | 4 | 5 及以上 |
|---|---|---|---|---|---|---|
| 下次重试间隔 | 1s | 2s | 5s | 10s | 20s | 30s（封顶） |

`attempt < 0` 按 0 处理；`attempt` 很大（如 100000）也不会溢出，直接返回 30s。
起点 1s 是为了「拔掉几秒内插回」能快速恢复，封顶 30s 是为了长期无相机时不刷日志。

## 5. FrameStats（`app/camera/framestats.h/.cpp`）

纯逻辑 + 单调时钟，宿主单测可用假时间戳直接喂 `FrameStatsMeter`。

| 字段 | 含义 |
|---|---|
| `dev` / `width` / `height` | 当前**真正打开**的节点与回读到的分辨率（重连后可能不是配置里那个） |
| `state` | `streaming` / `reconnecting` / `idle` |
| `framesIn` | 驱动 `DQBUF` 到的有效帧（`bytesused>0`） |
| `framesOut` | 交给上层（`emit frameReady`）的帧 |
| `framesDropped` | 上层还没消费完就丢掉的帧（`m_framePending` 为 true 时） |
| `bytesLast` / `bytesTotal` | 最后一帧字节数 / 累计字节数 |
| `fps` | 最近一个统计窗口内**出帧**速率（`framesOut / 实际窗口时长`） |
| `lastFrameMs` / `lastFrameAgeMs` | 最后一帧时刻 / 距统计时刻多久（还没有帧 = `-1`） |
| `reconnects` | 掉线后重新打开成功的次数（首次打开不算） |
| `attempt` | 当前连续失败次数，成功打开后清 0 |

日志行（`formatFrameStats()`，由 `main.cpp` 里 `LOGI("camera", …)` 加时间戳/等级/模块）：

```
2026-12-28T09:00:01.123Z [INFO ] [camera] stats: state=streaming fps=14.9 in=15 out=15 drop=0 last=69KB age=67ms dev=/dev/video1 reconnects=0 attempt=0
```

（`last=69KB` 是 `bytesLast/1024` 取整；没有帧时 `age=-`；退避期间照样按窗口出统计，`state=reconnecting fps=0`。）

几个实现上的取舍：

- **必须用单调时钟**（`monotonicMs()`，静态 `QElapsedTimer`）：板上 RTC 没电是 1970，NTP 对时后墙钟还会跳，
  用墙钟算 fps / 无帧超时会算错甚至判成负值。
- **不用 `QTimer`**：采集线程的 `poll` 循环占着线程，且统计要跟帧在同线程里口径一致；
  在 `poll` 循环每圈（以及退避切片的每 100ms）调 `m_meter.tick(now)`，窗口到点才 `emit statsUpdated(...)`。
- 跨线程发 `FrameStats`：`Q_DECLARE_METATYPE(FrameStats)` + `V4l2FrameSource::start()` 里
  `qRegisterMetaType<FrameStats>("FrameStats")`（放 `start()` 里而不是 `main()`：别的入口调 `start()` 也不会漏）。
- `V4l2FrameSource::lastStats()`：主线程保存最近一次快照，给 2.5 的 `/health` 用（本次不接 HTTP）。


## 6. 新增配置项 `camera.statsIntervalSec`

- 默认 `1`（每秒一条 info，约 90 字节/条 ≈ 7.8MB/天，SD 卡可接受）；`0` = 不打统计日志（计数仍更新）；上限 `3600`。
- 校验：非整数 / `<0` / `>3600` → `camera.statsIntervalSec 必须为整数` / `camera.statsIntervalSec 必须在 0..3600（0=关）`。
- 摘要行多一段：`camera: /dev/video1 1280x720 fps=15 ring=8x128KB preview=off stats=1s`。
- `app/config/gateway.json` 已加 `"statsIntervalSec": 1`。

## 7. 改动文件

| 文件 | 说明 |
|---|---|
| `app/camera/framestats.h/.cpp`（新） | `FrameStats` / `FrameStatsMeter` / `backoffDelayMs()` / `formatFrameStats()` / `monotonicMs()` |
| `app/camera/v4l2devicepick.h/.cpp`（新） | `candidateCaptureDevices()` / `isCaptureCaps()` |
| `app/camera/v4l2framesource.h/.cpp` | 常驻循环、设备探测、4 类掉线判定、统计接入、`statsUpdated` 信号、`lastStats()` |
| `app/main.cpp` | 传 `statsIntervalSec*1000`；`statsUpdated` → `LOGI("camera", formatFrameStats(s))` |
| `app/core/gatewayconfig.h/.cpp` | `camera.statsIntervalSec` 解析/校验/摘要 |
| `app/config/gateway.json` | 加 `"statsIntervalSec": 1` |
| `app/smartcam.pro` | 两个分支都加 4 个新源文件/头文件 |
| `tests/framestats_test.cpp`（新） | 退避表、fps 窗口、丢帧、无帧判定、重连计数、行格式、`windowMs=0` |
| `tests/v4l2devicepick_test.cpp`（新） | 候选顺序/去重/空白、`isCaptureCaps`（含 metadata 节点） |
| `tests/config_test.cpp` / `tests/run.sh` / `.gitignore` | 新配置项用例、接入两段新单测、忽略新单测产物 |

## 8. 宿主单测

```
$ ./tests/run.sh
ALL PASSED (91 passed, 0 failed)     # config（原 83 + statsIntervalSec 8）
ALL PASSED (38 passed, 0 failed)     # logger
ALL PASSED (62 passed, 0 failed)     # framestats（新）
ALL PASSED (28 passed, 0 failed)     # v4l2devicepick（新）
```

交叉编译（均 0 warning）：
`app/build/smartcam` 141220B（GUI）；`app/build_headless/smartcam` 120584B（headless，`Makefile` 无 `Qt5Widgets`）。

## 9. 板端验收步骤（待接上 USB / adb 后执行）

> 本轮改代码时板上 `adb devices` 为空，**A7 板端实测尚未做**；下面命令按 stage0 第 9 节的部署路径写好，接上板子即可照跑。

```sh
# 0) 绝对路径 push（adb shell 的 cwd 不可靠）
adb push /home/book/In_gateway/app/build_headless/smartcam /root/smartcam-headless
adb push /home/book/In_gateway/app/config/gateway.json        /root/config/gateway.json
adb shell 'chmod +x /root/smartcam-headless; md5sum /root/smartcam-headless /root/config/gateway.json'

# 1) 重启服务（板上没有 pkill）
adb shell 'kill $(pidof smartcam) 2>/dev/null; sleep 1; nohup /root/smartcam-headless --headless \
            --config /root/config/gateway.json >/root/smartcam.out 2>&1 &'

# 2) 有相机：/snapshot 200 + 日志每秒一行 stats
adb shell 'sleep 3; curl -s -o /dev/null -w "%{http_code} %{size_download}\n" http://127.0.0.1:8080/snapshot;
           tail -n 8 /var/log/smartcam/smartcam.log; grep -E "state=streaming" /var/log/smartcam/smartcam.log | tail -3'

# 3) 运行中拔掉相机（或用 unbind 模拟，先确认设备名）
adb shell 'ls /sys/bus/usb/drivers/usb/; echo -n "1-1.3:1.0" > /sys/bus/usb/drivers/usb/unbind'
adb shell 'sleep 1; curl -s -o /dev/null -w "%{http_code}\n" http://127.0.0.1:8080/snapshot;   # 期望 503
           tail -n 6 /var/log/smartcam/smartcam.log | grep -E "stats:|retry in|hangup|failed"
           pidof smartcam'                                                                    # 进程还活着
#    期望：state=reconnecting fps=0 → "...; retry in 1s (attempt 1 failed)" → 2s/5s/10s… 退避

# 4) 插回相机
adb shell 'echo -n "1-1.3:1.0" > /sys/bus/usb/drivers/usb/bind; sleep 4; curl -s -o /dev/null -w "%{http_code}\n" \
           http://127.0.0.1:8080/snapshot; tail -n 8 /var/log/smartcam/smartcam.log | grep -E "reconnected|stats:"'
#    期望：reconnected /dev/videoX 1280x720 MJPG (attempt N) → state=streaming 且 reconnects=1

# 5) 全程无相机启动（拔掉相机再起进程）
adb shell 'kill $(pidof smartcam); sleep 1; nohup /root/smartcam-headless --headless --config /root/config/gateway.json \
           >/root/smartcam.out 2>&1 & sleep 5; tail -n 10 /var/log/smartcam/smartcam.log;
           curl -s -o /dev/null -w "%{http_code}\n" http://127.0.0.1:8080/snapshot; pidof smartcam'
#    期望：进程正常、8080 仍在监听（/snapshot 503）、日志只有退避状态串，CPU 不空转（top -b -n1 看 %CPU < 5%）

# 6) 3 分钟基线
adb shell 'top -b -n1 | head -12; free'
```

验收记录（`date`、md5、日志片段、top 数据）确认后回填到本节。

## 10. 本次未做 / 后续

- 2.5 `/health`：`MjpegServer::setHealthProvider` + 纯函数 `buildHealthJson`，把 `FrameStats`（`V4l2FrameSource::lastStats()`）暴露出去。
- `qInstallMessageHandler` 统一 Qt 自身告警到 `Logger`。
- 24h 长跑基线、`FrameRing` 决策（当前 4 个 mmap buffer，丢帧只依赖 `m_framePending`）。
- Phase 2 前置摸底（NTP/网络、GPIO `echo 32 > /sys/class/gpio/export`）仍待补。

