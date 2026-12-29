# Phase 1.2 真正 headless（无窗口运行）

目的：现场（开机自启、无屏幕、无 DISPLAY）只跑 HTTP MJPEG 服务，不该因为 QtWidgets
初始化失败（没有 `DISPLAY`、没有字体、没有鼠标）而起不来，也不该白背一份 QtWidgets 依赖。

## 两种"无窗口"

| 方式 | 怎么用 | 效果 |
|---|---|---|
| 运行期 headless | 配置 `camera.preview=false`（默认），或命令行加 `--headless` | 只建 `QCoreApplication`，不建 `MainWindow`、不初始化 QtWidgets，不需要 DISPLAY/字体 |
| 构建期 headless | `qmake CONFIG+=headless`（见下） | 产物**不链接** `libQt5Widgets`，`mainwindow.cpp` 不参与编译，`SMARTCAM_HEADLESS` 打开 |

两者可叠加：构建期 headless 时 `--headless` 变成冗余参数（直接被忽略，`Q_UNUSED`），
配置里写 `camera.preview=true` 会打一条 warn 并忽略（因为根本编不出窗口）。

## 改了哪里

1. **`app/main.cpp` 的启动顺序**：以前一进 `main()` 就 `QApplication app(argc, argv)`，
   等于无论如何都要建 GUI 会话。现在：
   - `-h/--help` 仍在建任何 Qt 对象之前处理（板上没 DISPLAY 也能看用法）；
   - 参数用 `argv` 直接拼 `QStringList`（不再用 `QCoreApplication::arguments()`，那需要先有对象）；
   - 默认配置文件查找改用 `/proc/self/exe` 的 `readlink` 取可执行文件目录（新函数 `exeDirPath()`），
     替代 `QCoreApplication::applicationDirPath()`；
   - 读完配置后才知道该建谁：`camera.preview=true` 且没 `--headless` → `QApplication` + `MainWindow`；
     否则 → `QCoreApplication`，不建窗口。两者都用 `QScopedPointer<QCoreApplication>` 持有。
   - 新增命令行选项 `--headless`（强制无窗口，覆盖配置）。
2. **没有窗口时状态串不再静默**：原先 `FrameSource::status`、"video=... http=..." 只写进预览窗口
   的 `QLabel`，headless 下这些信息全丢。现在用 `reportStatus` lambda 统一出口：
   有窗口→`MainWindow::onStatus()`，没窗口→`LOGI("main", msg)`。
   HTTP 监听失败在 headless 下只由 `MjpegServer::listen()` 的 error 日志报（不重复记一遍）。
3. **`app/smartcam.pro`** 拆成两个分支：`contains(CONFIG, headless)` 时 `QT -= widgets`、
   `QT += network`、`DEFINES += SMARTCAM_HEADLESS`，源文件列表去掉 `mainwindow.cpp/.h`；
   否则与原样一致（`QT += widgets network`，含 `mainwindow.*`）。`main.cpp` 里 GUI 相关代码用
   `#ifndef SMARTCAM_HEADLESS` 包住（含 `#include <QApplication>` 与 `mainwindow.h`）。

## 构建命令与体积

```bash
cd app/build
# 默认（带预览窗口，板上能建窗口时用）
qmake -o Makefile ../smartcam.pro && make -j2
# headless（不链接 QtWidgets）
qmake -o Makefile ../smartcam.pro "CONFIG+=headless" && make -j2
```

12-25 实测（cross，`-Os`，`make clean` 后全量重建，0 warning）：

| 变体 | 大小 | 链接的 Qt 库 |
|---|---|---|
| 默认 GUI | 127292 字节 | Core / Network / Gui / Widgets |
| `CONFIG+=headless` | 102564 字节 | Core / Network / Gui（**无 Widgets**） |

`Qt5Gui` 在两个变体里都保留：`QImage`（帧缓冲）、`QPainter`（叠加文字）属于 Gui。
`CONFIG+=headless` 下 `grep Qt5Widgets Makefile` = 0。

## 板上验证步骤

```bash
# 1) 没有 DISPLAY 也能看帮助（应退出码 0）
./smartcam --help
# 2) 强制 headless（配置里 preview=true 也不建窗口），看日志里出现 mode: headless
./smartcam --config /opt/smartcam/config/gateway.json --headless
# 3) 确认没有 GUI：日志应有 "mode: headless"，且不出现 qt.qpa 插件相关报错
#    curl 验证： curl -s -o /dev/null -w '%{http_code}\n' http://127.0.0.1:8080/snapshot
```

## 板上实测（12-25，IMX6ULL，adb）

### 部署方式

```bash
# 宿主：两个变体必须分目录构建（同一个 build 目录来回 qmake 会互相污染）
cd app/build          && qmake -o Makefile ../smartcam.pro                     && make -j2  # GUI
cd app/build_headless && qmake -o Makefile ../smartcam.pro "CONFIG+=headless"  && make -j2  # headless

# 推送必须用绝对路径（板端 cwd 不是宿主 cwd，上次用相对路径导致 push 全失败）
adb push /home/book/In_gateway/app/build/smartcam          /root/smartcam.new
adb push /home/book/In_gateway/app/build_headless/smartcam /root/smartcam-headless
adb shell 'mkdir -p /root/config'
adb push /home/book/In_gateway/app/config/gateway.json     /root/config/gateway.json
adb shell 'chmod 755 /root/smartcam.new /root/smartcam-headless'
adb shell 'kill $(pidof smartcam-headless)'   # 板上没有 pkill；进程名 = 二进制文件名（不是 smartcam）；不先杀旧的，8080 被占会 listen failed
adb shell 'mv /root/smartcam.new /root/smartcam'
```

- 板上原来的 `/root/smartcam`（77600 字节，初始提交 `2f0dda3` 的旧二进制，还在用 `qDebug`）已备份为 `/root/smartcam.2f0dda3.bak`。
- 推完核对 md5（与宿主一致）：GUI `c51cbf5ff5b1e587692c90a923129397`（127292 字节），
  headless `28545c48b248948b503c099f0a1fd085`（102564 字节），配置 `b3cf82944c0018e9f07527b10b39cd6a`。
- 板上原先**没有** `gateway.json`（一直用内置默认）。现在 `/root/config/gateway.json` 存在，
  从 `/root` 启动、不带 `--config` 也能命中（默认查找第一个就是 `<exe目录>/config/gateway.json`）。

### 验证结果

| 项 | 实测 |
|---|---|
| `--help`（无 DISPLAY，GUI 变体） | exit 0，中文用法含 `--config`/`--headless`；**无** `QStandardPaths`/`qt.qpa` 行 |
| 默认配置查找 | 日志 `config (/root/config/gateway.json):`；`gateway.id=gw-imx6ull-01`、`camera: /dev/video1 1280x720 fps=15 ring=8x128KB preview=off` |
| headless 运行 | `mode: headless`、`[HTTP] listen 0.0.0.0:8080 ok`、`video=/dev/video1 1280x720 http=:8080`、`[camera] video /dev/video1 1280x720 MJPG` |
| `curl /snapshot` | `200`，83001~83218 字节（真 JPEG） |
| `curl /` | `404`，并记一条 `[WARN ] [HTTP] 404 GET / from 127.0.0.1:xxxxx`（目前只有 `/snapshot`，正常） |
| 文件日志 | 运行 3~4 秒后 `/var/log/smartcam.log` = 1202~1281 字节 / 13~14 行，`diff` 与控制台**逐字节一致**；`kill` 后内容保留 |
| 系统时间 1970 | 每行行首带 `[TIME?] `，属设计预期（2.1 Logger） |
| headless 变体不依赖 Widgets | `ldd /root/smartcam-headless \| grep -c Qt5Widgets` = **0**，且能正常起服务、出图 |
| `preview=true` + `--headless`（GUI 变体） | `[WARN ] 命令行 --headless 覆盖了配置里的 camera.preview=true`，随后 `mode: headless` |
| headless 构建 + `preview=true` | `[WARN ] headless 构建（未链接 QtWidgets）忽略 camera.preview=true`，随后 `mode: headless` |

其它板端事实：

- `/var/log` 是指向 `../tmp` 的符号链接（tmpfs）：日志落在 `/tmp`，**重启即丢**；正式部署要与
  `storage.root` 一起落到持久分区（见 `docs/stage0_probe.md` 第 5 节）。
- 在 `adb shell` 里用 `&` 起的后台进程，会随该 adb 会话结束被回收（再 `curl` 就是连接失败）；
  验证脚本要把「启动 → curl → kill」放在同一个 shell/脚本里跑。
- 板上工具：`curl/wget/ffmpeg/pidof/netstat/strace/setsid/start-stop-daemon` 都有，**没有 `pkill`**。

### 实测抓到的 bug：日志文件一直是 0 字节（Qt 5.12 `QFile` 写缓冲）

- **现象**：进程跑起来控制台 13 行日志正常，`/var/log/smartcam.log` 已创建，但**一直是 0 字节**（进程存活期间也是）。
- **定位过程**：
  1. `strace -f -e trace=%desc` 里只有 `openat("/tmp/sc2.log", O_WRONLY|O_CREAT|O_APPEND|O_LARGEFILE|O_CLOEXEC, 0666) = 3`，
     **一次 `write(3, ...)` 都没有**（`write(2, ...)` 有，所以控制台正常）；
  2. 进程存活时看 `/proc/<pid>/fdinfo/3` → `pos: 0`，`/proc/<pid>/fd/3` 确实指向目标文件（open 成功、fd 有效）；
  3. 临时在 `Logger::write()` 打 `m_out.write(block)` 返回值：返回 159 / 720 / …（等于请求字节数）、
     `errorString()` 为空 → **写入“成功”但没落盘**；
  4. 查 Qt 5.12 源码 `qtbase/src/corelib/io/qfiledevice.cpp` `QFileDevice::writeData()`：
     `bool buffered = !(d->openMode & Unbuffered);`，小包直接 `d->writeBuffer.append(data, len); return len;`——
     攒在 **16KB 用户态缓冲**里，只有 `flush()` / `close()`（或单条 > 16KB）才真正 `write(2)`。
     进程被 `kill`（SIGTERM 默认终止，不走 Qt 析构）或掉电，缓冲里的日志就整段丢。
- **修复**：`Logger::openLocked()` 打开日志文件时加 `QIODevice::Unbuffered`
  （不是 fsync：只是每条日志立刻 `write(2)` 进内核页缓存；`logger.h` 的设计说明已同步）。
- **回归用例**：`tests/logger_test.cpp` 新增 2.5 节「不调 `flush()`，另一个 `QFile` 也必须立刻读到」。
  用改前的 `logger.cpp` 跑：`FAILED (36 passed, 2 failed)`；修复后 `ALL PASSED (38 passed, 0 failed)`。
  之前所有用例都在读文件前先 `Logger::instance().flush()`，正好把这个 bug 掩盖了。

## 未做 / 已知限制

- **Qt 自身的 `qWarning`/`qCritical` 还没接到 Logger**（仍然直接进 stderr、不进日志文件），
  所以 headless 现场如果 Qt 内部报错，只能在控制台/串口看到。后续可加 `qInstallMessageHandler`。
- 运行期 headless 仍链接着 QtWidgets：`camera.preview=true` 但环境没 DISPLAY 时
  `QApplication` 会 abort，这时请显式加 `--headless` 或改用 `CONFIG+=headless` 构建。
- `MjpegServer` 的 `/health`（2.5）、相机掉线重连（2.4）等仍按原计划在后面做。
