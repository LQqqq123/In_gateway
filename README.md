# In_gateway（smartcam）

IMX6ULL 网关相机服务：V4L2 采集 MJPEG → HTTP 推流/抓图（`/stream`、`/snapshot`），
可选全屏预览窗口（Qt Widgets）。后续 Phase 1/2 继续加 `/health`、录像存盘、GPIO/Modbus。

## 目录结构

```
In_gateway/
├── app/                     # 源码根（qmake 工程在 app/ 内，`-I app`，include 带模块前缀）
│   ├── smartcam.pro         #   两个构建分支：默认（含预览）/ CONFIG+=headless（不含 QtWidgets）
│   ├── main.cpp             #   启动：读配置 → 建 QCoreApplication/QApplication → 起采集 + HTTP
│   ├── camera/              # 相机采集模块
│   │   ├── framesource.h    #     帧源抽象接口（frameReady / status）
│   │   ├── v4l2framesource.{h,cpp}  # V4L2 采集线程：常驻重连（能力扫描 + 退避）、4 类掉线判定
│   │   ├── v4l2devicepick.{h,cpp}   # 候选节点顺序 + QUERYCAP 能力判定（纯函数，可单测）
│   │   ├── framestats.{h,cpp}       # FrameStats/Meter、退避表、统计行格式（纯逻辑，可单测）
│   │   └── framegate.{h,cpp}        # camera.fps 应用层限帧门控（纯逻辑，可单测）
│   ├── io/                  # Phase 2 现场 I/O（纯逻辑 + 运行时线程）
│   │   ├── gpiologic.{h,cpp}        # sysfs 路径 / value 解析 / active-low / 消抖+边沿（纯逻辑）
│   │   ├── gpiopoller.{h,cpp}       # GPIO 运行时：sysfs 轮询 + 消抖（GpioBackend/SysfsGpioBackend/GpioWorker/GpioPoller）
│   │   ├── modbusrtu.{h,cpp}        # Modbus RTU CRC16 / 读请求 / 响应解析 / 寄存器解码（纯逻辑）
│   │   └── modbusmaster.{h,cpp}     # Modbus RTU 主站：termios 串口 + 轮询（Transport/Worker/ModbusMaster）
│   ├── net/                 # 网络服务模块
│   │   ├── mjpegserver.{h,cpp}      # HTTP：/stream、/snapshot、/health（HealthProvider 注入）
│   │   └── healthjson.{h,cpp}       # HealthInfo + buildHealthJson()（含 gpio/modbus 快照，纯逻辑，可单测）
│   ├── core/                # 基础设施（配置、日志）
│   │   ├── logger.{h,cpp}           # 日志：等级过滤 / UTC 毫秒 / 模块 / 文件轮转
│   │   └── gatewayconfig.{h,cpp}    # JSON 配置加载、校验、摘要
│   ├── ui/                  # 预览界面（headless 构建不编译）
│   │   └── mainwindow.{h,cpp}       # 全屏预览窗口
│   ├── config/gateway.json  # 默认配置（板上部署到 /root/config/gateway.json）
│   └── build/  build_headless/  # 构建产物（gitignore）
├── tests/                   # 宿主（x86-64）单测，直接 g++ + 宿主 QtCore，不交叉
│   ├── run.sh               #   全跑：config / logger / framestats / v4l2devicepick / healthjson / framegate / gpio / modbusrtu
│   │                        #        + gpiopoller / modbusmaster（需要 moc；找不到时 MOC=/path/to/moc ./tests/run.sh）
│   └── *_test.cpp
├── docs/                    # 阶段文档（见下）
├── scripts/gen_compile_commands.py  # 生成 compile_commands.json（clangd 用）
├── scripts/board_health_sampler.sh  # 板端 /health 周期采样（3 分钟基线 / 24h 长跑）
└── compile_commands.json    # 新增/删除 .cpp 后重跑上面的脚本
```

> 约定：新模块建 `app/<模块>/`，如 Phase 2 的 `io/`（GPIO/Modbus）、`recorder/`（存盘）。
> include 一律写 `"<模块>/<文件>.h"`（同目录内可写 `"<文件>.h"`）；
> 新增文件后同步 `smartcam.pro` 两个分支、`tests/run.sh`，再跑 `scripts/gen_compile_commands.py`。

## 构建（交叉编译，qmake 在 PATH 里）

```sh
cd app/build          && qmake -o Makefile ../smartcam.pro                    && make -j2  # GUI（含预览）
cd app/build_headless && qmake -o Makefile ../smartcam.pro "CONFIG+=headless" && make -j2  # headless
python3 scripts/gen_compile_commands.py    # 改了源文件清单后同步 clangd 数据库
```

两个变体必须分目录构建（同一个 build 目录来回 qmake 会互相污染）。
headless 变体不链接 `libQt5Widgets`，无 DISPLAY/无屏幕的现场用它。

## 宿主单测

```sh
./tests/run.sh
# ALL PASSED (137) config / (45) logger / (62) framestats / (28) v4l2devicepick / (90) healthjson
#            (45) framegate / (63) gpio / (73) modbusrtu / (86) gpiopoller / (102) modbusmaster
# 共 10 组 / 731 条。gpiopoller / modbusmaster 带 Q_OBJECT，run.sh 先用 moc 生成 moc_*.cpp；
# moc 不在 PATH 里时：MOC=/home/book/100ask_imx6ull-sdk/Buildroot_2020.02.x/output/host/bin/moc ./tests/run.sh
```

## 板端部署（adb，绝对路径）

```sh
adb push /home/book/In_gateway/app/build_headless/smartcam /root/smartcam-headless
adb push /home/book/In_gateway/app/config/gateway.json     /root/config/gateway.json
adb shell 'kill $(pidof smartcam-headless) 2>/dev/null; sleep 1; \
           setsid /root/smartcam-headless --headless --config /root/config/gateway.json >/root/smartcam.out 2>&1 </dev/null &'
adb shell 'curl -s -o /dev/null -w "%{http_code}\n" http://127.0.0.1:8080/snapshot'   # 200
adb shell 'curl -s http://127.0.0.1:8080/health; echo'                               # ok:true / reasons:[]
```

- 板上**没有 `pkill`**，用 `kill $(pidof smartcam-headless)`——**进程名 = 二进制文件名**，部署成 `smartcam-headless` 就得按这个名字找（`pidof smartcam` 为空、杀不掉旧进程，8080 会被占）。
- `adb shell` 里普通 `&` 起的后台进程随会话被回收，长跑要 `setsid ... </dev/null`（或 `start-stop-daemon -b`）。
- adb shell 的 cwd 不可靠，push 用绝对路径。
- 日志在 `/var/log/smartcam.log`（`/var/log -> ../tmp` tmpfs，重启即丢）；板上时钟是 1970，日志会带 `[TIME?]`。
- 运行参数：`smartcam [设备节点] [--config 路径] [--headless]`；不指定 `--config` 时依次找
  `<exe>/config/gateway.json`、`<exe>/gateway.json`、`<exe>/../config/gateway.json`、`<exe>/../gateway.json`。

## 文档

| 文档 | 内容 |
|---|---|
| `docs/stage0_probe.md` | 板端摸底：相机控件、sysfs/ioctl、分区/rootfs 余量、部署环境（第 9 节） |
| `docs/phase1_logger.md` | Phase 1 · 2.1 Logger（等级过滤/轮转/Qt 告警接入/板端日志 0 字节定位） |
| `docs/phase1_headless.md` | Phase 1 · 2.2 headless 构建与部署 |
| `docs/phase1_reconnect_stats.md` | Phase 1 · 2.4 相机掉线重连 + FrameStats（状态机/退避/单测/验收步骤） |
| `docs/phase1_health.md` | Phase 1 · 2.5 `/health`（路由/JSON 字段/降级判定/接线/单测/验收步骤） |
| `docs/phase1_longrun.md` | Phase 1 · 资源基线：3 分钟基线实测 + 24h 长跑方案/采样脚本/分析口径 + `FrameRing` 决策 |
| `docs/phase1_fps.md` | Phase 1 收尾 · `camera.fps` 应用层限帧（方案对比/门控语义/观测口径/单测/板端验收） |
| `docs/phase2_io.md` | Phase 2 · GPIO/Modbus（配置结构/校验/纯逻辑模块/**运行时线程 GpioPoller + ModbusMaster**/`/health` 字段/单测/板端验收计划） |

## 当前进度

- 已完成：配置系统、V4L2 采集 + MJPEG 推流/抓图、Logger、headless 构建、2.4 掉线重连 + FrameStats、2.5 `/health`；
  **2.4 + 2.5 已过板端验收**（`docs/phase1_reconnect_stats.md` 第 9 节、`docs/phase1_health.md` 第 7 节：`/health` 200/JSON、
  掉线 `camera-reconnecting` + `/snapshot` 503、插回 `reconnects=1`、坏配置 `config-error`、探活不刷日志、30fps 下 `%CPU 8%`、
  无相机启动 `/snapshot` 503 + `%CPU 0%`）。
- 已完成（12-29 收尾）：Qt 自身告警接 Logger（`Logger::installQtMessageHandler()`，`[qt]` 模块，单测 38→45）、
  NTP 排查结论（板子没网 + RTC 无电池，`docs/stage0_probe.md` 第 6 节）、3 分钟基线（45 点全 ok，平均 30.00fps，0 丢帧）、
  24h 长跑启动（日志改 `/var/lib/smartcam/smartcam.log` 出 tmpfs，采样 `scripts/board_health_sampler.sh` 60s/点）。
- 已完成（12-30）：`camera.fps` **应用层限帧**（`FrameRateGate`，`docs/phase1_fps.md`，单测 `framegate` 45），
  **已过板端验收**：`fps=15.0`、`framesIn` 30/s、`framesOut` 15/s、`framesDropped` 15/s、`/snapshot` 200、
  重连后 `reconnects=1` 仍 15fps、限帧 3 分钟基线 47 点平均 15.19fps（`framesDropped` 恰等于 `framesIn−framesOut`）；
  上板时发现 C270 的 DQBUF 间隔是 32/32/36ms 抖动，第一版"距上次放行"门控只有 10fps，已改为理想时刻表门控；
  `FrameRing` 决策（保留给 `recorder` 预录，`docs/phase1_longrun.md` §5）；
  **Phase 2 地基**：`gatewayconfig` 加 `gpio`/`modbus` 段（校验+摘要+示例，config 单测 91→137）、
  `app/io/gpiologic`（sysfs/active-low/消抖，单测 63）、`app/io/modbusrtu`（CRC16/读请求/应答与异常/解码，单测 73）；
  GPIO 32/33 sysfs 实测通过（`docs/phase2_io.md` §5）；回收了 24h 长跑的部分数据（66 点 / 65.8 分钟，全 ok、30.00fps、0 丢帧 0 重连）。
- 已完成（12-30）：Phase 2 运行时 I/O：`app/io/gpiopoller.{h,cpp}`（sysfs 轮询 + 消抖，`GpioBackend/SysfsGpioBackend/GpioWorker/GpioPoller`，
  单测 86）、`app/io/modbusmaster.{h,cpp}`（termios 串口 + Modbus RTU 轮询，`ModbusTransport/TermiosSerialTransport/ModbusMasterWorker/ModbusMaster`，
  单测 102）；两者按 `config.gpio.enabled` / `config.modbus.enabled` 在 `main.cpp` 里起线程；
  `/health` 增加 `gpio` / `modbus` 两个快照对象（不进 `ok`/`reasons`，healthjson 单测 74→90）；合计 **10 组 / 731 条**宿主单测全过，
  headless/GUI 两个分支交叉编译零告警（`docs/phase2_io.md` §6）。
- 已完成（12-30，板端）：**`GpioPoller` 运行时已过板端验收**（`docs/phase2_io.md` §7.1）：`gpio32`(in)/`gpio33`(out) export +
  `activeLow` 初值 `value=1`、`/health` 的 `gpio` 对象、模拟触发 `events=0→1→2` 且只在翻转时打日志、`kill`（SIGTERM）后
  `/sys/class/gpio` 复原（顺带给 `main.cpp` 加了 self-pipe + `QSocketNotifier` 的 SIGTERM/SIGINT 优雅退出，之前 `kill` 直接杀进程析构跑不到）。
- 进行中/受阻：24h 长跑未跑完（板子掉电中断，仅回收 65.8 分钟）；RS485 方向控制待照原理图确认（`TermiosSerialTransport` 里加）。
- 待办：`ModbusMaster` 板端验收（`docs/phase2_io.md` §7.2，要 PC 侧从站模拟器）；
  `recorder`（`camera.ring` 触发前 5s 预录）/ `EventStore`（事件 JSONL，把 `inputChanged`/`valuesUpdated` 接进去）。

