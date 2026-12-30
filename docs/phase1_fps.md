# Phase 1 · 收尾：`camera.fps` 应用层限帧

3 分钟基线（`docs/phase1_longrun.md` §3）实测 `fps` 平均 **30.00**：C270 按 30fps 出帧，
配置里的 `camera.fps=15` 之前只进摘要，从未真正生效。本轮补上。

## 1. 方案选择：应用层丢帧，不是 `VIDIOC_S_PARM`

| 方案 | 结论 | 理由 |
|---|---|---|
| `VIDIOC_S_PARM`（设 `timeper_frame`） | 暂不做 | UVC 是否接受取决于驱动/固件，C270 实测不受控；即使接受也要处理驱动静默回退（S_PARM 后还得 G_PARM 回读）。作为后续"降 USB 带宽"的优化项保留 |
| **应用层限帧（已做）** | 采用 | 采集线程 DQBUF 后按目标间隔门控，**确定性、与驱动无关、纯逻辑可宿主单测**；`/health` 能直接看出 limiter 在干活（`in≈2×out`） |

限帧只影响"这一帧要不要 `emit frameReady`"，不影响驱动侧：不到间隔的帧照样 `VIDIOC_QBUF` 归还，
`framesIn` 仍是摄像头真实帧率（30），`framesOut`/`stats.fps` 是出帧速率（15），被限的帧计入 `framesDropped`。
无帧判定（`stalled()`）用的仍是"最近 DQBUF 到的帧"，所以限帧不会误判相机卡死。

## 2. 实现

- `app/camera/framegate.{h,cpp}`：`FrameRateGate`
  - `FrameRateGate(int fps)`，`fps <= 0` = 不限帧（全放行）；
  - `intervalMs()` = `1000 / fps` **向下取整**（15→66ms、30→33ms、60→16ms，最小 1ms）。
    必须向下取整：30fps 源（帧间隔 33ms）降到 15fps 时，66ms 才能"隔一帧放一帧"；
    若四舍五入成 67ms，33ms 均匀帧会变成每 3 帧才放 1 帧（实际只有 10fps）；
  - `allow(nowMs)`：首帧必放；`nowMs - 上次放行 >= intervalMs()` 才放，**被拒的帧不刷新基准**（否则连续拒绝会导致实际速率一路偏低）；
  - `reset()`：重连 / 重新 STREAMON 后调用，下一帧必出（不拿上次连接的旧时间戳比较）。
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

## 4. 宿主单测

`tests/framegate_test.cpp`（36 条，`tests/run.sh` 第 6 组）：

- 间隔取整：15→66 / 30→33 / 60→16 / 7→142 / 1→1000 / 1001→1；
- `fps=0` / 负值不限帧；首帧在任意时间戳都放行；
- 边界：+65 拒绝、+66 放行；被拒帧不刷新基准（t=50/60 拒绝后 t=66 仍放行）；
- `reset()` 后立即放行、之后按新基准限帧；
- 稳态：30fps 源（33ms）×60 帧 → 15fps 目标放行 30 帧；
- 30fps 源 + 30fps 目标全放行；时间戳回退防呆。

## 5. 板端验收步骤（待板子恢复后做）

```sh
adb push app/build_headless/smartcam /root/smartcam-headless
adb push app/config/gateway.json /root/config/gateway.json
adb shell 'kill $(pidof smartcam-headless) 2>/dev/null; sleep 1; \
           setsid /root/smartcam-headless --headless --config /root/config/gateway.json \
           >/root/smartcam.out 2>&1 </dev/null &'
adb shell 'sleep 5; curl -s http://127.0.0.1:8080/health; echo'
adb shell 'grep "stats:" /var/log/smartcam.log | tail -3'
adb shell 'curl -s -o /dev/null -w "%{http_code}\n" http://127.0.0.1:8080/snapshot'   # 200
```

通过标准：

- `stats:` / `/health`：`fps≈15.1`、`framesIn≈30/s`、`framesOut≈15/s`、`drop≈15/s`、`reconnects=0`、`attempt=0`；
- `/snapshot` 仍 200 且是有效 JPEG；
- 再跑 3 分钟 `board_health_sampler.sh 5` 基线：平均 fps 15.0~15.3、`ok=true` 全过、
  `%CPU` 应比 30fps 时更低（限帧后推流/写 socket 的帧数减半）；
- 拔插相机一次：重连后 `fps` 恢复 ≈15，`reconnects=1`，`attempt=0`（`reset()` 生效）。
