# Phase 1 · 收尾：`camera.fps` 应用层限帧

3 分钟基线（`docs/phase1_longrun.md` §3）实测 `fps` 平均 **30.00**：C270 按 30fps 出帧，
配置里的 `camera.fps=15` 之前只进摘要，从未真正生效。本轮补上。

## 1. 方案选择：应用层丢帧，不是 `VIDIOC_S_PARM`

| 方案 | 结论 | 理由 |
|---|---|---|
| `VIDIOC_S_PARM`（设 `timeper_frame`） | 暂不做 | UVC 是否接受取决于驱动/固件，C270 实测不受控；即使接受也要处理驱动静默回退（S_PARM 后还得 G_PARM 回读）。作为后续"降 USB 带宽"的优化项保留 |
| **应用层限帧（已做）** | 采用 | 采集线程 DQBUF 后按目标间隔门控，**确定性、与驱动无关、纯逻辑可宿主单测**；`/health` 能直接看出 limiter 在干活（`in≈2×out`） |

限帧只影响"这一帧要不要 `emit frameReady`"，不影响驱动侧：不合节拍的帧照样 `VIDIOC_QBUF` 归还，
`framesIn` 仍是摄像头真实帧率（30），`framesOut`/`stats.fps` 是出帧速率（15），被限的帧计入 `framesDropped`。
无帧判定（`stalled()`）用的仍是"最近 DQBUF 到的帧"，所以限帧不会误判相机卡死。

## 2. 实现

- `app/camera/framegate.{h,cpp}`：`FrameRateGate`
  - `FrameRateGate(int fps)`，`fps <= 0` = 不限帧（全放行）；
  - `intervalMs()` = `1000 / fps` **向下取整**（15→66ms、30→33ms、60→16ms，最小 1ms）。
    必须向下取整：30fps 源（帧间隔 33ms）降到 15fps 时，66ms 才能"隔一帧放一帧"；
    若四舍五入成 67ms，33ms 均匀帧会变成每 3 帧才放 1 帧（实际只有 10fps）；
  - `allow(nowMs)`：首帧必放并排下第一拍（`m_nextMs = now + interval`）；
    之后按**理想时刻表**判断——`now < m_nextMs` 拒绝，`now >= m_nextMs` 放行并把下一拍 `m_nextMs += interval`
    （不是"上次放行 + 间隔"，见 §3 的板上实测原因）；只有落后达到 `2 × interval`（长时间无帧/卡顿后）
    才把下一拍重新对齐到 `now + interval`，不把积压节拍补发成连帧；
  - `reset()`：重连 / 重新 STREAMON 后调用，下一帧必出（不拿上次连接的旧时刻表比较）。
- `app/camera/v4l2framesource.{h,cpp}`：
  - `V4l2Worker` / `V4l2FrameSource` 构造函数加 `int fps = 0`（默认 0 保持旧调用兼容）；
  - 采集循环里 `gateOpen = m_gate.allow(now)` 先过门控，再走原来的 `m_framePending` 判断；
    **门控关闭时不占 `m_framePending`**，避免把"待消费"标志白占着；
  - `run()` 每次成功 STREAMON 后 `m_gate.reset()`。
- `app/main.cpp`：把 `config.camera.fps` 传给 `V4l2FrameSource`（第 5 个参数）。

## 3. 观测口径变化（`/health` 与 `stats:` 行）

`camera.fps=15` 生效后，无客户端推流时的稳态应变成：

```
stats: state=streaming fps=15.2 in=30 out=15 drop=15 last=69KB age=1ms dev=/dev/video1 reconnects=0 attempt=0
```

- `framesDropped` 现在包含「限帧丢的帧」+「上层没消费完丢的帧」——**限帧生效时它本来就会涨**
  （约 15/s），不再等于"异常丢帧"；异常丢帧看 `framesDropped - (framesIn - framesOut)` 的差值描述不直观，
  现场排查以 `framesOut`/`fps` 是否贴合配置为准。
- `avgfps` 会比配置略高一点（15→约 15.15），是整数毫秒取整的固有误差；
- `framesIn` 保持 30fps 量级（约 2× `framesOut`），说明是应用层丢帧而不是相机降帧。

## 4. 板上实测（12-30）

### 4.1 第一版门控只有 10fps（并被抖动机理打脸）

第一版 `allow()` 是「`now - 上次放行 >= interval`」。上板（`camera.fps=15`）后 `stats` 稳定在
`fps=10.0 in=+30/s out=+10/s drop=+20/s` —— 正好每 3 帧放 1 帧。用临时抓帧工具（`/tmp/v4l2_dt.c`，
只量 DQBUF 间隔，不入库）测出真因：**C270 的 DQBUF 间隔不是均匀 33.3ms，而是 32/32/36ms 三帧一组**
（180 帧/5.967s，均值 29.996fps）：

```
frame 12 dt=32.0ms  frame 13 dt=32.0ms  frame 14 dt=36.0ms
frame 15 dt=32.0ms  frame 16 dt=32.0ms  frame 17 dt=36.0ms   （模式重复）
```

`0 → 32 → 64 → 100`：按「距上次放行 ≥66」判断，`64` 差 2ms 被拒，`100` 才放行；下一次又从 `100` 起算，
仍是每 3 帧放 1 帧。均匀 33ms 的假设在板子上不成立。

### 4.2 改成「理想时刻表」后（最终版）

`allow()` 改为按 `m_nextMs` 时刻表推进（§2）。同一条抖动序列：`0` 放（下一拍 66）、`32/64` 拒、
`100` 放并把下一拍排到 `132`（= 66+66，不是 100+66），于是 `132` 也放 → 稳定每 2 帧放 1 帧。
宿主仿真 180 帧（32/32/36，5.964s）：放行 91 帧、平均 15.09fps、放行间隔 64~68ms
（起始 100ms 一次），同率 30fps 目标 178/180（不再掉到 20fps），2s 停顿后不补发连帧。

板上最终结果（`app/config/gateway.json`，`camera.fps=15`）：

```
stats: state=streaming fps=15.0 in=328 out=166 drop=162 last=67KB age=0ms dev=/dev/video1 reconnects=0 attempt=0
```

| 项目 | 实测 |
|---|---|
| `stats` / `/health` | `fps=15.0`（每秒 15/16 交替），`framesIn` +30/s，`framesOut` +15/s，`framesDropped` +15/s |
| `/snapshot` | 200，69531 字节 |
| 进程 | `VSZ 63244KB`（30fps 时 63216KB）、`VmRSS 17060KB`、top 快照 `%CPU 0%`（与 30fps 时同为 0~8% 量级，板上空闲占主，测不出明显差） |
| 重连 | 运行中 `unbind 1-1.4`：`ok:false`/`camera-reconnecting`/`attempt:2`/`fps:0`；`bind` 后约 30s 恢复 `ok:true`、`reconnects:1`、`attempt:0`、`fps:15.0`，`out` 继续 +15/s（`reset()` 生效） |
| 3 分钟基线（`baseline_3min_fps15.csv`，4s×47 点） | 47 点全 `ok=true`；平均 **15.19fps**（min 14.5 / max 16.0）；`framesIn=186870`、`framesOut=94384`（1.98×）、`framesDropped=92486` **= in−out**（全是限帧丢的，没有上层消费丢帧）；`reconnects=0`、`attempt=0`、平均 `lastFrameAgeMs=0.32` |

## 5. 宿主单测

`tests/framegate_test.cpp`（**45 条**，`tests/run.sh` 第 6 组）：

- 间隔取整：15→66 / 30→33 / 60→16 / 7→142 / 1→1000 / 1001→1；
- `fps=0` / 负值不限帧；首帧在任意时间戳都放行；
- 边界：+65 拒绝、+66 放行；被拒帧不刷新节拍（t=50/60 拒绝后 t=66 仍放行）；
- `reset()` 后立即放行、之后按新节拍限帧；
- 稳态：30fps 源（33ms）×60 帧 → 15fps 目标放行 30 帧；30fps 源 + 30fps 目标全放行；时间戳回退防呆；
- **板上抖动模式 32/32/36ms**（12-30 新增）：15fps 目标放 91/180、最大放行间隔 ≤100ms、末帧放行时刻 5964；
  30fps 目标 178/180；60fps 目标 180/180（不能凭空变多）；10fps 目标 60/180 且间隔恒 100ms；
  33ms 源 + 60fps 目标全放行；2s 停顿后恢复序列 `1,0,1,1,0,1,0,1,0,1`（不补发连帧）。

## 6. 板端验收（已执行，12-30）

```sh
adb push app/build_headless/smartcam /root/smartcam-headless
adb push app/config/gateway.json /root/config/gateway.json
adb shell 'kill $(pidof smartcam-headless) 2>/dev/null; sleep 1; \
           setsid /root/smartcam-headless --headless --config /root/config/gateway.json \
           >/root/smartcam.out 2>&1 </dev/null &'
adb shell 'sleep 5; curl -s http://127.0.0.1:8080/health; echo'
adb shell 'grep "stats:" /var/log/smartcam.log | tail -3'
adb shell 'curl -s -o /dev/null -w "%{http_code}\n" http://127.0.0.1:8080/snapshot'   # 200
# 3 分钟基线
adb shell 'setsid /root/board_health_sampler.sh 4 /var/lib/smartcam/baseline_3min_fps15.csv >/dev/null 2>&1 </dev/null &'
# 重连
adb shell 'echo -n 1-1.4 > /sys/bus/usb/drivers/usb/unbind; sleep 4; \
           echo -n 1-1.4 > /sys/bus/usb/drivers/usb/bind'
```

通过标准（全部达到，数据见 §4.2）：

- `stats:` / `/health`：`fps≈15.1`、`framesIn≈30/s`、`framesOut≈15/s`、`drop≈15/s`、`reconnects=0`、`attempt=0`；
- `/snapshot` 仍 200 且是有效 JPEG；
- 3 分钟基线：平均 fps 15.0~15.3、`ok=true` 全过、`framesDropped` == `framesIn−framesOut`；
- 拔插相机一次：重连后 `fps` 恢复 ≈15，`reconnects=1`，`attempt=0`（`reset()` 生效）。

> 剩余：24h 长跑未跑完（板子掉电中断，见 `docs/phase1_longrun.md` §4）；重挂长跑时口径按 §3 看 `framesOut`/`fps` 与 `framesIn` 的比值。
