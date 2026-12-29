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
│   │   └── framestats.{h,cpp}       # FrameStats/Meter、退避表、统计行格式（纯逻辑，可单测）
│   ├── net/                 # 网络服务模块
│   │   ├── mjpegserver.{h,cpp}      # HTTP：/stream、/snapshot、/health（HealthProvider 注入）
│   │   └── healthjson.{h,cpp}       # HealthInfo + buildHealthJson()（纯逻辑，可单测）
│   ├── core/                # 基础设施（配置、日志）
│   │   ├── logger.{h,cpp}           # 日志：等级过滤 / UTC 毫秒 / 模块 / 文件轮转
│   │   └── gatewayconfig.{h,cpp}    # JSON 配置加载、校验、摘要
│   ├── ui/                  # 预览界面（headless 构建不编译）
│   │   └── mainwindow.{h,cpp}       # 全屏预览窗口
│   ├── config/gateway.json  # 默认配置（板上部署到 /root/config/gateway.json）
│   └── build/  build_headless/  # 构建产物（gitignore）
├── tests/                   # 宿主（x86-64）单测，直接 g++ + 宿主 QtCore，不交叉
│   ├── run.sh               #   全跑：config / logger / framestats / v4l2devicepick / healthjson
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
# ALL PASSED (91) config / (45) logger / (62) framestats / (28) v4l2devicepick / (74) healthjson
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
| `docs/phase1_longrun.md` | Phase 1 · 资源基线：3 分钟基线实测 + 24h 长跑方案/采样脚本/分析口径 |

## 当前进度

- 已完成：配置系统、V4L2 采集 + MJPEG 推流/抓图、Logger、headless 构建、2.4 掉线重连 + FrameStats、2.5 `/health`；
  **2.4 + 2.5 已过板端验收**（`docs/phase1_reconnect_stats.md` 第 9 节、`docs/phase1_health.md` 第 7 节：`/health` 200/JSON、
  掉线 `camera-reconnecting` + `/snapshot` 503、插回 `reconnects=1`、坏配置 `config-error`、探活不刷日志、30fps 下 `%CPU 8%`、
  无相机启动 `/snapshot` 503 + `%CPU 0%`）。
- 已完成（12-29 收尾）：Qt 自身告警接 Logger（`Logger::installQtMessageHandler()`，`[qt]` 模块，单测 38→45）、
  NTP 排查结论（板子没网 + RTC 无电池，`docs/stage0_probe.md` 第 6 节）、3 分钟基线（45 点全 ok，平均 30.00fps，0 丢帧）、
  24h 长跑已启动（日志改 `/var/lib/smartcam/smartcam.log` 出 tmpfs，采样 `scripts/board_health_sampler.sh` 60s/点）。
- 待办：24h 长跑结果回填（`docs/phase1_longrun.md`）、`FrameRing` 决策、`camera.fps` 限帧、
  Phase 2 GPIO（chip1 32~63）/ Modbus（`/dev/ttymxc2`）。

