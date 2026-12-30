# Phase 1 · 资源基线（3 分钟）与 24h 长跑

目的：给 2.4 + 2.5 一个可信的运行期基线（fps 稳不稳、丢帧/重连计数、CPU/内存、日志增长），
同时为 `FrameRing` 决策和 `camera.fps` 限帧提供数据。方案见 `docs/phase1_health.md` 第 8 节。

## 1. 先修掉的两个前置问题

| 问题 | 处理 |
|---|---|
| `logging.file=/var/log/smartcam.log` 在 tmpfs（板上 `/var/log -> ../tmp`），重启即丢、容量也受内存限制 | 长跑改用 `/root/config/gateway.longrun.json`：只把 `logging.file` 换成 `/var/lib/smartcam/smartcam.log`（rootfs，340MB 可用；轮转 5MB×4 封顶 20MB），其余与 `app/config/gateway.json` 一致 |
| 板上时钟是 1970（RTC 无电池 + 板子没网，见 `docs/stage0_probe.md` 第 6 节），`[TIME?]` 时间戳没法排序 | 采样脚本用 `/proc/uptime` 的相对秒当时间轴，24h 长跑也不依赖墙钟 |

## 2. `/health` 采样脚本（`scripts/board_health_sampler.sh`）

```sh
# 板上没有 jq：用 grep/cut 抠字段；输出写 rootfs（不要写 /tmp、/var/log）
adb push scripts/board_health_sampler.sh /root/board_health_sampler.sh
adb shell 'chmod +x /root/board_health_sampler.sh'
# 3 分钟基线：5s 一个点，写到 baseline_3min.csv
adb shell 'setsid /root/board_health_sampler.sh 5  /var/lib/smartcam/baseline_3min.csv >/dev/null 2>&1 </dev/null &'
# 24h 长跑：60s 一个点（1440 行/天），写到 health_samples.csv
adb shell 'setsid /root/board_health_sampler.sh 60 /var/lib/smartcam/health_samples.csv  >/dev/null 2>&1 </dev/null &'
# 停：ps | grep board_health_sampler 拿到 pid 后 kill（没有 pkill）
```

CSV 列（一行一个采样点）：
`uptime_s,ok,state,fps,framesIn,framesOut,framesDropped,reconnects,attempt,lastFrameAgeMs,clients,uptimeSec`
请求失败/超时（`curl -m 3`）写一行空字段，靠 `uptime_s` 的连续性看断了多久。

## 3. 3 分钟基线实测（2026-12-29，`baseline_3min.csv`）

条件：headless 版本，`--config /root/config/gateway.longrun.json`，`/dev/video1` 1280x720 MJPG，
5s 采样 × 运行 260s，`/health` 每 5s 打一次（`clients=0`，没有推流客户端）。

| 指标 | 实测 |
|---|---|
| 采样点 | 45 个，全部 `ok=true` / `state=streaming` |
| fps | 平均 **30.00**（min 30.0 / max 30.1）→ 与 §2 说明一致：C270 实出 30fps，`camera.fps=15` 当时还没生效（12-30 已做应用层限帧，见 `docs/phase1_fps.md`） |
| 丢帧 / 重连 | `framesDropped` 0、`reconnects` 0、`attempt` 0 |
| 帧计数 | 260s 内 `framesIn=10283`（≈ 39.5 帧/秒 的积分，含 5s 窗口边界） |
| `lastFrameAgeMs` | 采样瞬间都是 0（没有延迟堆积） |
| 进程 | `VSZ 63216 KB`（≈ 62MB），瞬时 `%CPU 0~8%`（top 单次快照有跳动，30fps 时空闲占主） |
| 内存 | `Mem: 122684K used / 500948K total，available 378716K`，无 swap 压力 |
| 日志 | `/var/lib/smartcam/smartcam.log` 增长 ≈ 5.4KB/min（stats 每秒一行），轮转 5MB×4 封顶 20MB → 24h 约 7.8MB，会轮转 1~2 次 |

结论：3 分钟基线干净（无丢帧/无重连/无延迟堆积），可以把 24h 长跑挂上去。

> 限帧（`camera.fps=15`）落地后的 3 分钟基线已重跑：`baseline_3min_fps15.csv` 47 点全 `ok=true`、
> 平均 15.19fps、`framesIn`/`framesOut` = 1.98×、`framesDropped` 恰等于 `framesIn−framesOut`；数据与命令见
> `docs/phase1_fps.md` §4.2 / §6。

## 4. 24h 长跑（本轮未跑完；方案与口径保留）

状态（12-30）：长跑启动后**没有跑满 24h** —— 板上掉电/重启（恢复 adb 后 `uptime 0:01`、RTC 回到 1970、
`/root/smartcam.out` 尾部是掉电留下的 NUL 字节），进程没有在跑。已采到的部分数据现已**回收**（见下），
长跑本身仍未完成，是否重挂待定（限帧版本重挂时口径改为看 `framesOut`/`fps` 与 `framesIn` 的比例）。

**部分数据（`health_samples.csv`，12-30 回收，已存 `/tmp/health_samples_partial.csv`，未入库）：**

| 指标 | 值 |
|---|---|
| 有效采样点 | 66 个（60s/点；文件最后 1 行是掉电写坏的 NUL 字节行，已剔除） |
| 时间跨度 | `/proc/uptime` 1242s → 5187s，**65.8 分钟**，中间无断档（无空字段行） |
| `ok` / `state` | 66/66 `ok=true`、`state=streaming` |
| fps | 平均 **30.00**（min 30.0 / max 30.1）；`framesIn=118469`、`framesOut=118469` |
| 丢帧 / 重连 | `framesDropped=0`、`reconnects=0`、`attempt=0` |
| `lastFrameAgeMs` | 平均 0.12（采样瞬间全 0） |

**注意**：`camera.fps` 限帧已落地（`docs/phase1_fps.md`），限帧后 `framesDropped` 会随限帧增长（约 15/s），
本节的「`framesDropped` 稳定为 0」只适用于**未限帧**版本；限帧版本的板端验收与 3 分钟基线已做完
（`docs/phase1_fps.md` §4.2 / §6）。

同一套命令，采样间隔换 60s：

```sh
adb shell 'rm -f /var/lib/smartcam/health_samples.csv; \
           setsid /root/board_health_sampler.sh 60 /var/lib/smartcam/health_samples.csv >/dev/null 2>&1 </dev/null &'
adb shell 'cat /var/lib/smartcam/health_samples.csv'                    # 回来收数据
adb shell 'ls -l /var/lib/smartcam/; df -h /; free | head -3'          # 日志/rootfs/内存
```

### 回收时的分析口径

```sh
# 在宿主上（或板上的 awk）：
awk -F, 'NR>1{n++; ok+=($2=="true"); s+=$4; if($4+0<mn||mn==0)mn=$4+0; if($4+0>mx)mx=$4+0;
         if($6+0<$5+0)drop+=$5-$6; rc+=$8; last=$6; age+=$10}
        END{printf "n=%d ok=%d avgfps=%.2f min=%.1f max=%.1f dropped=%d reconnects=%d frames=%d avgAge=%.1f\n",
            n, ok, s/n, mn, mx, drop, rc, last, age/n}' health_samples.csv
# 时间轴连续性（找断档 / 掉线窗口）：
awk -F, 'NR==2{p=$1;next} NR>2{d=$1-p; if(d>150) print p" -> "$1" gap="d; p=$1}' health_samples.csv
```

### 通过标准（24h）

- `ok=true` 占比 ≥ 99%（掉线/坏配置等异常窗口要能对上日志）；
- `reconnects` 不增长（没有外部拔插的话应为 0），`framesDropped` 稳定为 0（**未限帧**且没有推流客户端时；
  限帧版本 `framesDropped≈framesOut` 属正常，见 `docs/phase1_fps.md`）；
- `framesIn` 单调递增、`avgfps` ≈ 30；`lastFrameAgeMs` 正常为 0（推流时也不应持续 > 1000）；
- 无内存增长趋势（`VSZ` / `free` 不持续上涨）、日志不超 20MB 封顶、rootfs 余量不被采样文件吃穿（1440 行 ≈ 80KB）；
- 进程存活（`pidof smartcam-headless` 长跑结束时仍在，没有 OOM/看门狗重启）。

### 结果（回填位置）

> 本轮未跑满 24h（见本节开头的状态说明）：仅回收了 65.8 分钟的 66 个有效采样点（全 `ok=true`、avgfps 30.00、
> `framesDropped=0`、`reconnects=0`、`lastFrameAgeMs` 平均 0.12）。完整 24h 数据待重挂后按上面两条 awk 口径回填：
> 采样点数、`ok` 占比、`avgfps`/min/max、`framesDropped`/`reconnects`、`lastFrameAgeMs`、`VSZ`/`free`/rootfs、
> 日志大小与轮转、异常窗口及对应日志片段。

## 5. 与后续项的衔接

### `FrameRing` 决策（已定，12-30）

**结论：直播路径不改（4 个 mmap buffer + `m_framePending` 丢帧），`camera.ring`（8×128KB）保留在配置里、
暂不接入直播路径，留给 Phase 2/3 的 `recorder` 做触发前 5s 预录（`recording.triggerRecordSec=5`）。**

依据：

- 3 分钟基线与掉线验收里 `framesDropped=0`、`lastFrameAgeMs=0`、无延迟堆积：
  主线程来不及消费时 `m_framePending` 丢帧已经把「最新帧」语义兜住了，直播不需要历史环；
- 给直播加 ring 每帧多一次 69KB 拷贝（30fps ≈ 2MB/s），板上 CPU 余量没必要花在这里；
- 预录**必须**有历史环（事件触发时要能交出触发前 5s 的帧），等 `recorder` 落地时一起写、一起测，
  避免现在先放一段没人读的 ring 代码。

### `camera.fps=15` 限帧（已完成）

选了应用层丢帧（`FrameRateGate`），实现/口径/单测/板端验收步骤见 `docs/phase1_fps.md`；
限帧后要在板子上重跑本基线，对比 `%CPU`、`framesOut`（≈15/s）与 `framesIn`（≈30/s）。
