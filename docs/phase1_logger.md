# Phase 1 · 2.1 Logger 落地记录

对应设计方案 3.11「配置、日志、时间、安全」中的日志要求，以及 Phase 1 的 `Logger` 条目。

## 做了什么

| 文件 | 内容 |
|---|---|
| `app/core/logger.h` / `app/core/logger.cpp` | 新增单例 `Logger`：等级过滤 + UTC 毫秒时间戳 + 模块名 + 文件轮转 |
| `app/main.cpp` | 启动时 `Logger::instance().configure(config)`；`qWarning`/`qInfo` 全部换成 `LOGW`/`LOGI`；相机状态串额外进日志（`camera` 模块）；系统时间无效时打一条 warn |
| `app/net/mjpegserver.cpp` | 23 处 `qDebug` 全部换成 `LOGD/LOGI/LOGW/LOGE`，并重新分级：连接/抓图类降到 debug，推流开始/断开、拒绝连接、慢客户端、写失败留 info/warn |
| `app/smartcam.pro` | 加入 `logger.cpp` / `logger.h` |
| `tests/logger_test.cpp` | 新增 36 条宿主单测（见下），`tests/run.sh` 串起 config_test + logger_test |

## 行格式

```
2026-12-25T02:10:33.123Z [INFO ] [HTTP] listen 0.0.0.0:8080 ok
[TIME?] 1970-01-01T00:00:33.123Z [WARN ] [main] ...   ← 只有系统时间无效时才有行首 [TIME?]
```

- 时间戳固定 UTC（带 `Z`、毫秒 3 位），和 `eventId` 的 UTC 段、MQTT 时间戳口径一致。
- 等级列宽固定 5 字符（`INFO ` / `WARN ` / `ERROR`），模块列是 `main` / `camera` / `HTTP` / `http` 等短名。
- 多行消息（启动时的配置摘要）每一行都会重复完整前缀，方便 `grep`。
- **系统时间无效**（UTC 年份 < 2020）时行首加 `[TIME?]`，同时启动时打一条 warn：
  板端 RTC 没电、S49ntp 未生效就是这种情况（见 `docs/stage0_probe.md` 第 6 节）。

## 配置语义（`logging.*`，之前只解析不生效，现在生效了）

| 字段 | 行为 |
|---|---|
| `level` | `debug`/`info`/`warn`/`error`，未知值退回 `info`（与配置校验一致）；宏里先判断 `enabled()`，关掉的等级连 QString 都不拼 |
| `file` | 空字符串 = 只输出到控制台；非空时**同时**写控制台（stderr）和文件，目录不存在会自动 `mkpath` |
| `maxBytes` | 文件阈值，**写之前**判断放不下就先轮转，所以当前文件永远含最新日志且不超过阈值（单条日志本身超阈值时仍会写入，避免每行都轮转） |
| `rotateCount` | 保留的历史份数（`.1` ~ `.N`）；`0` 表示不保留历史，写满直接清空重写 |

其它实现细节：

- 不加 `fsync`：日志最后几行丢了无所谓，避免每行一次刷盘把 SD 卡拖死。
- `QFile` 不是线程安全的，所有写入走 `QMutex`；采集线程后续要打日志也能直接用宏。
- 控制台用 `fwrite(stderr)` + `fflush`，板子上 init/systemd 收 stderr 就能进日志系统。

## 分级约定（避免写满 SD）

- `info`：启动/配置摘要、HTTP 监听成功、推流客户端接入/断开、相机打开结果。全是低频事件。
- `debug`：每次连接、每次 `readyRead`、抓图请求、404 等。**默认 info 时一律不输出**。
- `warn`：连接数超限、请求过大、400/404、慢客户端、写失败、相机错误、时间无效、bindAddress 回退。
- `error`：HTTP 监听失败（端口被占/权限）。

前端每秒抓一次 `/snapshot` 时，默认 info 级别只会在 console 里产生 0 行日志，不会往 SD 卡写。

## Qt 自身告警接入（12-29 补）

`Logger::installQtMessageHandler()`（`app/core/logger.{h,cpp}`）用 `qInstallMessageHandler` 把 Qt 自己的
`qDebug/qInfo/qWarning/qCritical/qFatal` 接到 Logger，模块名统一 `qt`：

| Qt | Logger | 说明 |
|---|---|---|
| `QtDebugMsg` | `Debug` | 默认 info 过滤掉（Qt 内部每帧/每请求的调试信息不刷日志） |
| `QtInfoMsg` | `Info` | |
| `QtWarningMsg` | `Warn` | 如 `setFileName: File is already opened`、`QObject::connect` 失败 |
| `QtCriticalMsg` / `QtFatalMsg` | `Error` | fatal 记完返回后 Qt 仍会 abort |

- `main.cpp` 在 `Logger::instance().configure(config)` 之后、建 `QCoreApplication/QApplication` **之前**装好，
  Qt 初始化阶段的告警也能进同一个文件/轮转，带统一时间戳。
- 非 `default` 的 category 拼在消息前：`[qt.network] ...`，一眼看出是哪个 Qt 模块。
- 有 `thread_local` 递归保护（handler 里再触发 Qt 日志就丢弃这一条）。
- 仍受 `logging.level` 过滤：`Off` 时一条 Qt 消息都不写。

## 单测（`tests/logger_test.cpp`，45 条）

等级名解析（含大小写/未知值）、info 过滤 debug、行格式正则（UTC 毫秒 + 等级 + 模块）、
`[TIME?]` 标记与 `systemTimeValid()` 一致、多行消息前缀不重复、轮转生成 `.1/.2` 且不超 `rotateCount`、
`rotateCount=0` 清空重写、`file` 为空不建文件、重复 `configure` 是追加写、`Off` 全关、日志目录自动创建、`fileSize()` 与实际一致、
Qt 消息四个等级都进 `[qt]` 行、默认 info 过滤 `qDebug`、`debug` 等级下 `qDebug` 落地、`Off` 时 Qt 消息不写。

> 这套单测抓到了两个真 bug：① `rotateLocked()` 没先 `close()` 旧 `QFile`，导致 rename 之后还在写旧 inode
> （Qt 还会报 `setFileName: File is already opened`）；② 原来是「写满再轮转」，让刚写进去的最新日志落到 `.1` 里。
> 现在改成「写之前放不下就先轮转」。

## 还没做（Phase 1 剩余）

- 2.2 真正 headless：去掉 `QApplication` / widget 依赖（现在仍建 `QApplication` 和 `MainWindow`）。
- 2.4 相机掉线重连 + `FrameStats`（1s 一条的帧统计，用 `LOGI` 输出，别用 debug 否则看不到）。
- 2.5 `/health` 接口。
- ~~把 Qt 自身的消息（`qWarning` 之类）接到 Logger~~ → 已完成（见上「Qt 自身告警接入」）。
