# Phase 2 · GPIO / Modbus 地基（配置 + 纯逻辑）

目标：把 Phase 2 的两个现场 I/O —— GPIO 触发输入/报警输出与 Modbus RTU 传感器轮询 ——
先在**配置层 + 纯逻辑层**落地并宿主单测覆盖完，再写运行时线程（`GpioPoller` / `ModbusMaster`）与
`/health` 快照，不在字节序 / 消抖 / CRC 这些地方反复上板试错。运行时线程与板端验收见 §6 / §7。

硬件前提（`docs/stage0_probe.md` §2/§3；12-30 板端复核）：

- GPIO：`gpiochip1` = sysfs **32..63**，板载 dump 里没有占用（chip0/2/3/4 都有 `cd_gpio*`/`spi_*` 被占）；
  sysfs GPIO 可用，但 **4.9 内核没有边沿中断**（`edge` 只有 `none`）→ 输入**只能轮询**（100ms 够用）；
  **12-30 实测**：`export 32 → in` 读 0；`export 33 → out` 写 1/0 回读一致；验完 unexport 复原，
  `/sys/class/gpio/` 只剩别的驱动占用的 `gpio133`（§5 命令照此执行）；
- 串口：`/dev/ttymxc2` 存在（`/dev/ttymxc0` 是控制台，`/dev/ttymxc5` 也在）；板上已有
  **`libQt5SerialPort.so.5.12.8`**（运行库，与 sysroot 对得上）；RS485 收发器方向控制（RTS 还是 GPIO）**仍待照原理图确认**；
- 当前 `.pro` 还没链接 `QtSerialPort`；运行时线程可以用 `QSerialPort`（`QT += serialport`），
  也可以直接 termios（**已定：termios**，见 §6.2；方向控制未确认前 termios 好控，`ioctl`/RTS 都能加）。

## 1. 配置扩展（`app/core/gatewayconfig.{h,cpp}`）

示例见 `app/config/gateway.json` 末尾（默认 `enabled=false`，不影响现有板端运行）。

### `gpio`

| 字段 | 类型 | 默认 | 校验 | 说明 |
|---|---|---|---|---|
| `enabled` | bool | `false` | — | 打开后才起轮询线程 |
| `pollIntervalMs` | int | `100` | 50..10000 | 轮询周期（100ms 足够，不空转 CPU） |
| `inputs[]` | array | `[]` | `enabled=true` 时 inputs+outputs 不能都空 | 触发输入 |
| `inputs[].name` | string | — | 非空、in/out 全局唯一 | 日志/事件里认线用 |
| `inputs[].pin` | int | — | 0..511（chip1 = 32..63）、全局唯一 | sysfs 全局编号 |
| `inputs[].activeLow` | bool | `false` | — | 低电平有效（按下/触发时读 0） |
| `inputs[].debounceMs` | int | `50` | 0..5000 | 电平连续保持这么久才算稳定变化 |
| `outputs[]` | array | `[]` | 同上 | 报警/继电器输出 |
| `outputs[].name` / `pin` / `activeLow` | — | `false` | 同 inputs | — |
| `outputs[].initial` | bool | `false` | — | 启动时先写这个逻辑值 |

### `modbus`

| 字段 | 类型 | 默认 | 校验 | 说明 |
|---|---|---|---|---|
| `enabled` | bool | `false` | — | 打开后才起串口轮询线程 |
| `device` | string | `/dev/ttymxc2` | 绝对路径 | — |
| `baud` | int | `9600` | 1200/2400/4800/9600/19200/38400/57600/115200 | — |
| `parity` | string | `"N"` | N/E/O | — |
| `dataBits` | int | `8` | 7/8 | — |
| `stopBits` | int | `1` | 1/2 | — |
| `unitId` | int | `1` | 1..247 | 从站地址 |
| `timeoutMs` | int | `300` | 50..5000 | 单次请求超时 |
| `pollIntervalMs` | int | `1000` | 100..60000 | 轮询周期 |
| `registers[]` | array | `[]` | `enabled=true` 时不能空 | 要读的量 |
| `registers[].name` | string | — | 非空、唯一 | — |
| `registers[].function` | int | `3` | 1..4 | 1=读线圈 2=读离散输入 3=读保持寄存器 4=读输入寄存器 |
| `registers[].address` | int | `0` | 0..65535 | **协议地址（从 0 起）**，不是 40001 那种写法 |
| `registers[].count` | int | `1` | 1..125（3/4）或 1..2000（1/2） | 协议上限：寄存器 125、线圈/离散输入 2000 |
| `registers[].type` | string | `"u16"` | u16/s16/u32/s32；u32/s32 需 `count>=2` | 大端，高字在前 |
| `registers[].scale` | number | `1.0` | 数字 | 工程量换算 `value * scale` |
| `registers[].unit` | string | `""` | — | 仅日志/事件展示 |

`summarizeConfig()` 多两行（启动日志里能直接看到生效的线/寄存器数）：

```
gpio: off poll=100ms in=1 out=1
modbus: off /dev/ttymxc2 9600 8N1 unit=1 timeout=300ms poll=1000ms regs=2
```

## 2. `gpio` 纯逻辑（`app/io/gpiologic.{h,cpp}`）

- 路径函数：`gpioExportPath()` / `gpioUnexportPath()` / `gpioValuePath(pin)` / `gpioDirectionPath(pin)` / `gpioEdgePath(pin)`；
- `isValidGpioPin(pin)`：0..511（i.MX6ULL 6 组，504..511 是 snvs 域）；
- `parseGpioValue(raw)`：`"0\n"`→0、`"1\n"`→1，其他/空→**-1**（读失败，本次采样作废）；
- `gpioLogicalLevel(rawLevel, activeLow, &out)`：line 电平 → 逻辑有效值，activeLow 时反转；非法电平返回 false；
- `GpioDebouncer(debounceMs)`：
  - **首次采样只建初值、不产生事件**（上电/重连不会误报一次触发）；
  - 采样回到当前稳定值 → 未决变化作废（消抖）；
  - 新电平连续保持 `debounceMs` → `sample()` 返回 true 且 `stable()` 已是新值，**只报一次**；
  - `debounceMs=0` → 电平一变立刻上报；
  - `reset()`：清初值（重新 export 或线程重启时用）。

后续 `GpioPoller` 线程要做的事（不在本轮）：export（已导出跳过）→ 写 `direction`（in/out，输出先写 `initial`）→
按 `pollIntervalMs` 读各 input 的 `value` → `parseGpioValue` + `gpioLogicalLevel` + `debounce.sample()` →
翻转即发信号（后续接事件/录像/报警）；退出时把本进程 export 的 pin unexport。

## 3. `modbus` 纯逻辑（`app/io/modbusrtu.{h,cpp}`）

- 帧格式：`unitId(1) + PDU + CRC16(2，低字节在前)`；寄存器大端（高字节、高字在前）；
- `modbusCrc16(data)`：多项式 0xA001、初值 0xFFFF（已用标准向量 `01 03 00 00 00 02 → 0x0BC4` 钉住）；
- `modbusAppendCrc(frame)` / `modbusCrcOk(frame)`；
- `modbusBuildReadRequest(unitId, function, address, count)`：功能码 1..4，8 字节；
- `modbusParseReadResponse(frame, unitId, function, expectedCount, &values, &error)`：
  - 校验顺序：长度(≥5) → CRC → unitId → 异常应答（fc|0x80，错误文案带异常码解释）→ 功能码 → byteCount 与载荷一致 → 按功能码解析；
  - fc 3/4：寄存器值（大端）；fc 1/2：线圈/离散输入位（每字节 LSB 在前，只取前 `expectedCount` 位）；
  - 失败时 `values` 清空、`error` 写明原因（`CRC 校验失败` / `unitId 不匹配` / `功能码不匹配` /
    `异常响应 0x02 (非法数据地址)` / `字节数不匹配` / `寄存器字节数不符` / `位字节数不符` …）；
- `modbusExceptionText(code)`：0x01..0x0B 中文解释，未知码 `未知异常码 0xNN`；
- `modbusDecodeRegister(words, index, type, scale, &out)`：u16/s16/u32/s32（大端，高字在前），`out = 值 * scale`；
  u32/s32 需要连续两个字，越界/未知 type 返回 false。

后续 `ModbusMaster` 线程要做的事（不在本轮）：打开 `modbus.device`（QSerialPort 或 termios，8N1/校验位、
raw 模式、超时 `timeoutMs`）→ 每 `pollIntervalMs` 按 `registers[]` 逐条 `buildReadRequest` → 收响应（按功能码算期望长度，
RTU 靠帧间 ≥3.5 字符静默 + 长度判断）→ `modbusParseReadResponse` → `modbusDecodeRegister` →
打日志/更新快照（后续可作为 `/health` 或事件字段）；失败按退避重试，不能卡死其他任务；RS485 方向控制待确认后加。

## 4. 宿主单测

- `tests/gpio_test.cpp`（63 条，`tests/run.sh` 第 7 组）：路径 / pin 范围 / `parseGpioValue` 各种脏输入 /
  active-low 翻转 / 消抖初值不触发、窗口边界、弹回作废重新计时、`debounceMs=0`、`reset`、负值与超大值；
- `tests/modbusrtu_test.cpp`（73 条，`tests/run.sh` 第 8 组）：CRC 已知向量 / 请求构造 5 组向量 /
  fc3、fc4、fc1 解析（含只取前 N 位）/ 长度、CRC、unitId、功能码、异常码、byteCount、寄存器/线圈字节数各类错误 /
  异常码文字表 / u16、s16、u32、s32 解码与 scale、index 越界；
- `tests/config_test.cpp` 从 91 条扩到 **137 条**：gpio/modbus 默认值、正常解析、校验失败、摘要两行（摘要 7 行 → 9 行）。
- `tests/gpiopoller_test.cpp`（86 条，`tests/run.sh` 第 9 组）：假 `GpioBackend` 跑
  `prepare()` 顺序/方向/`initial`/activeLow 初值、activeLow + 消抖 + 毛刺拒收、`setOutput` 落地/未知名/写失败与恢复、
  读失败不产生事件、单 pin prepare 失败隔离、`SysfsGpioBackend` 指 `QTemporaryDir` 验 export/EBUSY/unexport，
  门面 `start/stop/重启`（pin 999 失败不崩）；
- `tests/modbusmaster_test.cpp`（102 条，`tests/run.sh` 第 10 组）：假 `ModbusTransport` 按写调用回放应答，跑
  fc3(u16)/fc4(u32)/fc1(位)+`valuesUpdated`、**分片帧**、半帧超时、尾随脏字节+坏 CRC、异常帧、
  多寄存器部分失败、开不来→恢复、传输错误→`close()`→下一拍重开、s16 负数，
  门面线程生命周期，以及 `TermiosSerialTransport` 走真 pty（`posix_openpt`）验 `discardInput` 与非法波特率拒绝；
- `tests/healthjson_test.cpp` 从 74 条扩到 **90 条**：`gpio`/`modbus` 两个对象（布尔/计数/逐 pin/逐读数/浮点长尾/默认未启用不影响 `ok`）。

合计 **10 组 / 731 条**（`./tests/run.sh`）。`run.sh` 需要 `moc`（会生成 `moc_gpiopoller.cpp`/`moc_modbusmaster.cpp`），
默认从 PATH 找，找不到时按 `MOC=/path/to/moc ./tests/run.sh` 指定（本机 moc 在 Buildroot host 工具链里）。

## 5. 板端验收（GPIO 已验，Modbus 待接线）

GPIO（不接外设也能先验）——**12-30 已执行通过**：

```sh
adb shell 'cd /sys/class/gpio && echo 32 > export && echo in > gpio32/direction && cat gpio32/value'
# → 0（pin32 输入可读，未被占用）
adb shell 'cd /sys/class/gpio && echo 33 > export && echo out > gpio33/direction && echo 1 > gpio33/value && cat gpio33/value'
# → 1；再 echo 0 > gpio33/value && cat gpio33/value → 0（输出可写可回读）
adb shell 'cd /sys/class/gpio && echo 32 > unexport; echo 33 > unexport; ls'
# → 只剩 export gpiochip* unexport gpio133（gpio133 是别的驱动占的）
```

（输出线别直接带负载；验完必须 unexport。板上没有 pkill，采样/线程进程用 `kill $(pidof ...)`。）

Modbus：`/dev/ttymxc2` 接 USB-RS485 转换器对 PC 上的从站模拟器（或反过来用板子当主站扫地址）；
板上只有运行库 `libQt5SerialPort.so.5.12.8`、**没有 `mbpoll`/`modbus` 等工具**，从站模拟器要在 PC 侧准备；
方向控制（RTS/GPIO）照原理图确认后再定 `ModbusMaster` 的实现。`GpioPoller` / `ModbusMaster` 已落地（§6），
按 `docs/phase1_health.md` 的方式做板端验收的步骤见 §7。

## 6. 运行时实现（`GpioPoller` / `ModbusMaster`）

两层沿用同一套路：**门面（主线程）+ worker（工作线程）+ 后端抽象（真硬件）**。
把真正碰硬件的那层抽掉，宿主单测就能把线程逻辑、分片/超时/错误恢复全跑透，板上只换一个后端实现。

两边都用 `QThread` + 常驻 `run()`（不是事件循环）：`requestStop()`（`std::atomic<bool>`）后最多 20ms 退出
（等待切成 20ms 片，停止时不用干等一个完整 `pollIntervalMs`）；`lastStatus()` 是互斥量保护的快照，
主线程可随时取，**停掉之后仍保留最后一次快照**（只是 `running=false`）。

### 6.1 `app/io/gpiopoller.{h,cpp}`

| 层 | 干什么 |
|---|---|
| `GpioBackend` | 读写抽象：`prepareInput/prepareOutput`、`writeRaw`、`readRaw`、`release`（`readRaw` 返回 -1 = 读失败） |
| `SysfsGpioBackend` | 直接读写 `/sys/class/gpio`；`root` 可注入（单测指向 `QTemporaryDir`）；导出遇 `EBUSY`（已被导出）**不算失败**；只 unexport 本进程导出过的 pin |
| `GpioWorker` | `prepare()`：export + 写 `direction`（输出先写 `initial`）；`pollOnce(nowMs)`：先落地待写输出，再逐输入读 `value` → `parseGpioValue` → `gpioLogicalLevel` → `GpioDebouncer::sample()`，稳定翻转才发信号；`setOutput(name, logical)` 只登记期望值；`status()` 快照 |
| `GpioPoller` | 门面：`start()/stop()`（`start()` 幂等）、`setOutput()`、`isRunning()`、`lastStatus()`、`inputChanged/outputChanged` 信号 |

行为要点：

- **单 pin 失败不拖累别的 pin**：`prepare()` 某个 pin 导出/定方向失败，其余照常工作；`prepare()` 返回 false 只表示"不是全部成功"，原因逐 pin 在 `GpioStatus::inputs[i].error` / `outputs[i].error`；
- **读失败不进消抖器**：`readRaw` 返回 -1 的那一拍直接跳过（`ok=false` + `error` 记录），不会因为脏采样误报一次触发，也不会把之前累积的消抖计时清掉；
- **输出只在 worker 线程写**：`setOutput()` 只登记到 `m_pending`（互斥量保护），下一拍 `pollOnce()` 落地，`GpioStatus::outputs[i].ok` 反映写成功与否；不在调用线程里碰 sysfs（否则多线程写同一个 `value` 文件）；
- **事件只发信号**：消抖后的稳定翻转发一次 `inputChanged(name, pin, level)`，`events` 计数 +1；本轮不接录像/事件存储，也不每拍打日志；
- 停止（`stop()`/析构）时 `release()` 本进程导出的 pin，板上 `/sys/class/gpio` 复原成只有 `gpio133`。

### 6.2 `app/io/modbusmaster.{h,cpp}`

传输层用 **termios**（`open` + `tcsetattr` + `poll` + `tcflush`），不链接 `QtSerialPort`
（板上只有运行库、`.pro` 也没链接它；termios 不引入新依赖）。

| 层 | 干什么 |
|---|---|
| `ModbusTransport` | 收发抽象：`open/close/isOpen/write/read(timeoutMs)/discardInput`；`read()` 超时返回空且 `*error` 为空，传输错误返回空并写 `error` |
| `TermiosSerialTransport` | `O_RDWR|O_NOCTTY|O_NONBLOCK` 打开，原始模式（`cfmakeraw` 等价设置、`CLOCAL|CREAD`、关流控、`VMIN=0/VTIME=0`）；波特率/校验位/数据位来自配置（白名单校验在 `gatewayconfig`）；`read()` 用 `poll()` 等 `timeoutMs`；`discardInput()` 丢残留字节 |
| `ModbusMasterWorker` | `pollOnce()`：串口没开就开 → 逐条 `registers[]`：`modbusBuildReadRequest` → `write` → `readResponse(timeoutMs)` → `modbusParseReadResponse` → `modbusDecodeRegister` → 快照；`logValueChanges()` 只在读数变化时打一行 info |
| `ModbusMaster` | 门面：`start()/stop()`（`start()` 幂等）、`isRunning()`、`lastStatus()`、`valuesUpdated` 信号 |

行为要点：

- **收帧按功能码算长度**（`expectedFrameLength`）：异常应答 5 字节；fc 1..4 = `3 + byteCount`（先收 3 字节头拿 byteCount 再收尾）；**分片累积**到齐才交给解析器，`timeoutMs` 内没收齐就判超时（半帧丢弃并 `discardInput()`）；
- **线路有垃圾字节/上一帧尾巴**：解析失败（CRC）后 `discardInput()`，本轮该寄存器记错，下一拍自然恢复；
- **串口坏了就关掉重开**：传输层错误（`write` 失败 / `read` 返回错误）→ `close()`，本轮**剩余寄存器全部跳过**（同一原因），下一拍再 `open()`，不会死循环卡在一个坏 fd 上；
- **错误只打一次**：同一个错误持续存在时只记一行 warn，错误变化或恢复（`connected` 打回 true）各打一行，`/health` 排障时不会被日志刷屏；
- `consecutiveErrors`：整轮里只要有一个寄存器失败就 +1，整轮全成功清 0；
- `readResponse()` 公开，单测直接喂假 transport 的字节流验证分片/半帧超时/尾随脏字节/异常帧；
- **RS485 方向控制仍待原理图确认**：现在是全双工串口收发，要加 RTS 或 GPIO 方向控制时只改 `TermiosSerialTransport::write()/read()`（收发切换点集中在这两处，线程逻辑不用动）。

### 6.3 接线（`app/main.cpp`、`app/smartcam.pro`）

- `.pro` 两个分支都加了 `io/gpiopoller.{h,cpp}` 与 `io/modbusmaster.{h,cpp}`（不新增 `QT +=` 模块）；
- `main.cpp`：`MjpegServer server;` 之后构造 `GpioPoller gpioPoller(config.gpio)` / `ModbusMaster modbusMaster(config.modbus)`；
  **`config.gpio.enabled` / `config.modbus.enabled` 为 true 才 `start()`**，配了但没启用打一行 info 说明"已配置未启用"（`enabled=false` 时线程不起、不碰 `/sys` 和串口）；
- `server.setHealthProvider(...)` 的 lambda 里填 `h.gpioEnabled/h.gpio/h.modbusEnabled/h.modbus = ...lastStatus()`；
- **SIGTERM/SIGINT 优雅退出**（`main.cpp` 末尾）：板上停进程都是 `kill $(pidof smartcam-headless)`，
  默认动作会立刻杀进程 → 局部对象析构跑不到 → GPIO 本进程 export 的 pin 不会 unexport、串口也不 close。
  现在用 self-pipe + `QSocketNotifier`（信号处理函数里只 `write` 一个字节）把信号搬回主线程 `quit()`，
  事件循环退出后 `GpioPoller::stop()` 才跑得到 unexport（板端已验，见 §7）。

### 6.4 `/health` 新字段（`app/net/healthjson.{h,cpp}`）

两个对象**恒定存在**（没启用时 `enabled=false`、数组为空），**不进 `ok`/`reasons`**（它们是可选功能，掉了不降级推流）：

```json
"gpio":{"enabled":true,"running":true,"prepared":true,"polls":1234,"events":2,"lastError":"",
        "inputs":[{"name":"door","pin":32,"activeLow":true,"level":true,"ok":true,"error":""}],
        "outputs":[{"name":"relay","pin":33,"activeLow":false,"level":false,"ok":true,"error":""}]},
"modbus":{"enabled":true,"running":true,"connected":false,"polls":7,"consecutiveErrors":3,
          "lastError":"current: 响应超时（无数据）",
          "values":[{"name":"bus_v","unit":"V","value":23.5,"ok":true,"error":""}]}
```

工程量 `value` 保留 6 位小数（`scale=0.1` 会算出 `23.500000000000004`，正文里不给现场看浮点长尾）。

## 7. 板端验收

### 7.1 `GpioPoller` 运行时（12-30 已执行通过）

板上 `smartcam-headless`，配置副本 `gpio.enabled=true`（`inputs: door1 pin=32 activeLow=true debounceMs=50` /
`outputs: alarm pin=33 activeLow=true initial=false`），`modbus.enabled` 仍为 false：

```sh
adb push app/build_headless/smartcam /root/smartcam-headless
adb push /tmp/gateway.gpio.json /root/config/gateway.gpio.json    # 板上的 gateway.json 只改 gpio.enabled=true
adb shell 'setsid /root/smartcam-headless --headless --config /root/config/gateway.gpio.json >/root/smartcam.out 2>&1 </dev/null &'
adb shell 'ls /sys/class/gpio; cat /sys/class/gpio/gpio32/direction /sys/class/gpio/gpio33/direction /sys/class/gpio/gpio33/value'
adb shell 'curl -s http://127.0.0.1:8080/health'                  # 看 gpio / modbus 两个对象
# 模拟触发：pin32 悬空，外部把方向改成 out 直接写电平（sysfs 属性是全局的，poller 只读 value）
adb shell 'echo out > /sys/class/gpio/gpio32/direction; echo 1 > /sys/class/gpio/gpio32/value; sleep 0.4; echo 0 > /sys/class/gpio/gpio32/value'
adb shell 'kill $(pidof smartcam-headless); sleep 2; ls /sys/class/gpio'
```

结果（全通过）：

- 启动日志：`gpio: on poll=100ms in=1 out=1`、`[gpio] poller 启动: poll=100ms in=1 out=1`、
  `modbus: 配了寄存器但 modbus.enabled=false，不启动轮询`（1 行 info，无 warn/error）；
- `/sys/class/gpio` 出现 `gpio32`(direction=`in`) / `gpio33`(direction=`out`)，**`gpio33/value` = 1**
  （`activeLow=true` + `initial=false` → raw 反相写 1，确认初值写对了）；
- `/health`：`gpio = {enabled:true, running:true, prepared:true, polls:413, events:0, lastError:"",
  inputs:[{name:"door1", pin:32, activeLow:true, level:true, ok:true, error:""}],
  outputs:[{name:"alarm", pin:33, activeLow:true, level:false, ok:true, error:""}]}`（`polls` 按 100ms 累加）；
  `modbus = {enabled:false, running:false, connected:false, polls:0, consecutiveErrors:0, lastError:"", values:[]}`；
  整份正文仍 `ok:true reasons:[]`；
- 触发：`echo 1 > value`（raw 1 → 逻辑 0）后 0.4s 内日志出现 `[gpio] 输入 door1 pin=32 level=0 (raw=1)`、`events=1`；
  `echo 0 > value` 后出现 `level=1 (raw=0)`、`events=2`；**只在翻转时打一行**，轮询本身不打日志；
- 停止：`kill`（SIGTERM）→ 日志 `[main] 收到终止信号，正在停止线程并释放资源` + `[gpio] poller 停止`，
  进程退出后 `/sys/class/gpio` 回到只剩 `gpio133`（本进程 export 的两个 pin 已 unexport）；
  加信号处理之前这里会留下 `gpio32`/`gpio33`（`kill` 直接杀进程，析构没机会跑）——所以 `main.cpp` 补了 §6.3 的 self-pipe 退出；
- 顺带修掉的噪声：首版首次读到有效值时会误打一行 `输入 door1 pin=32 读取恢复`（把"初次成功"当成恢复），
  已改成只有 `error` 非空（真的失败过）才报"恢复"。

（验收完 `rm /root/config/gateway.gpio.json`，`/sys/class/gpio` 已复原；输出线别直接带负载。）

### 7.2 `ModbusMaster` 运行时（待接线）

`/dev/ttymxc2` 接 USB-RS485 对 PC 侧 Modbus RTU 从站模拟器（板上没有 `mbpoll` 等工具）：先验 fc3 单寄存器读数、
`/health` 的 `modbus.values`、拔线后 `consecutiveErrors` 增长 + 同一条错误只打一次日志、插回 `轮询恢复正常`；
RS485 方向控制（RTS/GPIO）照原理图确认后再补。

## 8. 下一步（Phase 2 余下部分）

1. `ModbusMaster` 板端验收（§7.2）+ RS485 方向控制（RTS 或 GPIO）补进 `TermiosSerialTransport`；
2. `recorder/`（存盘）：用 `camera.ring`（`recording.triggerRecordSec=5` 预录）+ `storage.*`（128MB 配额、rootfs 余量 <50MB 停写）；
3. `EventStore`（事件 JSONL + fsync，见 `storage.fsyncEvents`），把 `inputChanged` / `valuesUpdated` 接进去。
