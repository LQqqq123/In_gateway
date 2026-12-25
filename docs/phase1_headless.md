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

## 未做 / 已知限制

- **Qt 自身的 `qWarning`/`qCritical` 还没接到 Logger**（仍然直接进 stderr、不进日志文件），
  所以 headless 现场如果 Qt 内部报错，只能在控制台/串口看到。后续可加 `qInstallMessageHandler`。
- 运行期 headless 仍链接着 QtWidgets：`camera.preview=true` 但环境没 DISPLAY 时
  `QApplication` 会 abort，这时请显式加 `--headless` 或改用 `CONFIG+=headless` 构建。
- `MjpegServer` 的 `/health`（2.5）、相机掉线重连（2.4）等仍按原计划在后面做。
