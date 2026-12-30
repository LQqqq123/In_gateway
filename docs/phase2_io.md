# Phase 2 · GPIO / Modbus 地基（配置 + 纯逻辑）

目标：把 Phase 2 的两个现场 I/O —— GPIO 触发输入/报警输出与 Modbus RTU 传感器轮询 ——
先在**配置层 + 纯逻辑层**落地并宿主单测覆盖完，等板子接好线只写 I/O 线程（`GpioPoller` / `ModbusMaster`）
与 `EventStore`/`recorder` 接线，不再在字节序 / 消抖 / CRC 这些地方反复上板试错。

硬件前提（`docs/stage0_probe.md` §2/§3；12-30 板端复核）：

- GPIO：`gpiochip1` = sysfs **32..63**，板载 dump 里没有占用（chip0/2/3/4 都有 `cd_gpio*`/`spi_*` 被占）；
  sysfs GPIO 可用，但 **4.9 内核没有边沿中断**（`edge` 只有 `none`）→ 输入**只能轮询**（100ms 够用）；
  **12-30 实测**：`export 32 → in` 读 0；`export 33 → out` 写 1/0 回读一致；验完 unexport 复原，
  `/sys/class/gpio/` 只剩别的驱动占用的 `gpio133`（§5 命令照此执行）；
- 串口：`/dev/ttymxc2` 存在（`/dev/ttymxc0` 是控制台，`/dev/ttymxc5` 也在）；板上已有
  **`libQt5SerialPort.so.5.12.8`**（运行库，与 sysroot 对得上）；RS485 收发器方向控制（RTS 还是 GPIO）**仍待照原理图确认**；
- 当前 `.pro` 还没链接 `QtSerialPort`；运行时线程可以用 `QSerialPort`（`QT += serialport`），
  也可以直接 termios（待写 `ModbusMaster` 时定，方向控制未确认前倾向 termios，`ioctl(TIOCSERGETLSR)`/RTS 都好控）。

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
方向控制（RTS/GPIO）照原理图确认后再定 `ModbusMaster` 的实现。`GpioPoller` / `ModbusMaster` 落地后
再按 `docs/phase1_health.md` 的方式写板端验收表。

## 6. 下一步（Phase 2 运行时）

1. `app/io/gpiopoller.{h,cpp}`：`QThread`/worker，sysfs export/direction/value、100ms 轮询 + `GpioDebouncer`，
   输出写 `value`（`activeLow` 反相），状态进日志（翻转才打一行 info，不要每次轮询都打）；
2. `app/io/modbusmaster.{h,cpp}`：串口线程 + 轮询，先确认 `QtSerialPort` 链接（`.pro` 加 `QT += serialport`）还是 termios；
3. `recorder/`（存盘）：用 `camera.ring`（`recording.triggerRecordSec=5` 预录）+ `storage.*`（128MB 配额、rootfs 余量 <50MB 停写）；
4. `EventStore`（事件 JSONL + fsync，见 `storage.fsyncEvents`）与 `/health` 增加 gpio/modbus 状态。
