# 阶段 0 板端摸底结果（IMX6ULL PRO，2026-12-25 实测）

> 依据：板端串口执行 `v4l2-ctl --list-formats-ext / --list-ctrls`、`cat /sys/kernel/debug/gpio`、
> `ls -l /dev/watchdog* /dev/ttymxc* /dev/video*`、`df -h / /var/lib`、`date; hwclock -r`、
> `cat /proc/sys/kernel/random/boot_id` 的输出。

## 1. 摄像头（/dev/video1，UVC）

| 项 | 实测 | 对配置/代码的影响 |
|---|---|---|
| 采集节点 | `/dev/video1`（`/dev/video0` 为 metadata 节点） | `camera.device = "/dev/video1"` 保持不变 |
| 格式 | `YUYV 4:2:2` + `MJPG (Motion-JPEG, compressed)` | 代码只取 MJPEG，OK |
| 分辨率 | 列表覆盖 320x240、640x480、800x600、1280x720 等多档（1280x720 在 YUYV 与 MJPG 两段都出现） | `1280x720` 可用 |
| 帧率档位 | `30 / 25 / 24 / 15 / 10 / 7.5 / 5` fps | `camera.fps = 15` 可用；30fps 档存在但单核 A7 建议 15 |
| 曝光/增益控制项 | 见 1.1：共 11 个控件；**没有 `Exposure, Auto Priority`** | Phase 5 `CameraControl` 必须"控件缺失就跳过"，不能硬设 |
| 节点号是否漂移 | 实测**不漂**：拔掉只剩 `video0`，插回仍是 `video0` + `video1`（见 1.2） | 重连仍按能力扫描，不写死 `/dev/video1` |

### 1.1 `v4l2-ctl -d /dev/video1 --list-ctrls` 实测（12-25）

| 控件 | 类型 | 范围 / 默认值 | 备注 |
|---|---|---|---|
| `brightness` | int | 0..255，默认 128 | 可用 |
| `contrast` | int | 0..255，默认 32 | 可用 |
| `saturation` | int | 0..255，默认 32 | 可用 |
| `white_balance_temperature_auto` | bool | 默认 1 | 自动白平衡 |
| `gain` | int | 0..255，默认 0 | 配置里 `exposure.gain = 0` 在范围内 |
| `power_line_frequency` | menu | 0..2，**默认 2** | 菜单一般为 0=Disabled / 1=50Hz / 2=60Hz，国内应设 **1**；Phase 5 需新增配置项 `camera.exposure.powerLineFrequency` |
| `white_balance_temperature` | int | 0..10000，默认 4600，`flags=inactive` | 自动白平衡开着时不可写 |
| `sharpness` | int | 0..255，默认 24 | 可用 |
| `backlight_compensation` | int | 0..2，默认 1 | 可用 |
| `exposure_auto` | menu | 0..3，**默认 3**（Aperture Priority） | 设 1（Manual）之后才能写 `exposure_absolute` |
| `exposure_absolute` | int | 1..10000，默认 156，`flags=inactive` | `inactive` 是因为 `exposure_auto=3`；配置里 `exposure.value = 300` 在范围内（UVC 单位 100µs ≈ 30ms） |

其它输出：

- `error 5 getting ext_ctrl Exposure, Auto Priority` —— 该相机**没有** `exposure_auto_priority` 控件（EIO）。
  `CameraControl` 必须逐项 `VIDIOC_QUERYCTRL`，缺失的控件记一条 warn 后跳过，不能当失败。
- 同时刷了一行内核信息 `uvcvideo: Failed to query (GET_CUR) UVC control 3 on unit 1: -32 (exp. 1)`（-32 = EPIPE）：
  老 UVC 固件的 quirk，**不影响 MJPEG 采集**，不用管。

结论（给 Phase 5）：`CameraControl` 的最小集合是
`exposure_auto`(1=manual) → `exposure_absolute` → `gain` → `power_line_frequency`(1=50Hz) →
`white_balance_temperature_auto` / `white_balance_temperature` → `brightness`；
全部按"存在才设、失败不致命"处理。

### 1.2 拔插测试：节点号是否漂移（12-25 实测）

```
[root@100ask:~]# ls /dev/video*
/dev/video0  /dev/video1
[root@100ask:~]# [ 2264.516242] usb 1-1.4: USB disconnect, device number 4
[root@100ask:~]# ls /dev/video*
/dev/video0
[root@100ask:~]# [ 2288.364186] usb 1-1.4: new high-speed USB device number 5 using ci_hdrc
[ 2288.747638] uvcvideo: Found UVC 1.00 device C270 HD WEBCAM (046d:0825)
[ 2288.950383] input: C270 HD WEBCAM as /devices/soc0/soc/2100000.aips-bus/2184200.usb/ci_hdrc.1/usb1/1-1/1-1.4/1-1.4:1.0/input/input4
[ 2289.020737] usb 1-1.4: set resolution quirk: cval->res = 384
[root@100ask:~]# sleep 5
[root@100ask:~]# ls /dev/video*
/dev/video0  /dev/video1
```

- 相机型号确认：**Logitech C270 HD WEBCAM，VID:PID = 046d:0825，UVC 1.00**，挂在 `usb1/1-1.4`（`ci_hdrc.1`）；
  `set resolution quirk: cval->res = 384` 是内核针对 C270 的带宽/分辨率 quirk，无害。
- **拔掉后只剩 `/dev/video0`，插回后又是 `/dev/video0` + `/dev/video1`** → 采集节点仍是 `video1`，**重插没有漂**。
- 但**不能因此写死节点号**：
  1. 拔掉瞬间 `video0` 还在，是 uvcvideo 注销两个节点与 `ls` 的竞态（这两个节点属于同一台相机，最终都会消失）；
  2. 节点号取决于枚举顺序，接第二台 UVC 相机、换 USB 口都可能变。
- **重连策略（写进 Phase 2.4 的相机重连）**：
  1. 默认先开 `camera.device`（`/dev/video1`）；
  2. 打开后 `VIDIOC_QUERYCAP` 必须带 `V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING`（metadata 节点过不了），再 `S_FMT` 试 MJPG；
  3. 失败就按 `/dev/video0` ~ `/dev/video9` 扫一遍，挑第一个"能采集且能设成 MJPG"的节点；
  4. 重试退避 1s → 2s → 5s（上限 30s），重连成功/失败都写 `camera` 日志。
- 顺带看到板子还有 **`wlan0`**（`IPv6: ADDRCONF(NETDEV_UP): wlan0: link is not ready`），排查 S49ntp 没对时时要连 `wlan0` 一起看。

## 2. GPIO

- 控制器分布（`/sys/kernel/debug/gpio`）：
  - `gpiochip0`：GPIOs 0-31，parent `platform/0209c000.gpio`
  - `gpiochip1`：GPIOs 32-63，parent `platform/020a0000.gpio`
  - `gpiochip2`：GPIOs 64-95，parent `platform/020a4000.gpio`
  - `gpiochip3`：GPIOs 96-127，parent `platform/020a8000.gpio`
  - `gpiochip4`：GPIOs 128-159，parent `platform/020ac000.gpio`
  - `gpiochip5`：GPIOs 504-511，parent snvs 域（唤醒/电源域）
- 已被板载占用的编号（dump 里带名字的，**不能动**）：
  - chip0：`cd_gpio1`、`cd_gpio10`、`cd_gpio11`，以及 `spi_*` 一组
  - chip2：`cd_gpio84`、`cd_gpio85`
  - chip3：`cd_gpio103` ~ `cd_gpio113` 一整段
  - chip4：`cd_gpio129` ~ `cd_gpio140` 一整段
- **chip1（32 ~ 63）在 dump 里没有列出任何占用** → 触发输入优先在这里挑；最终以板子原理图/排针丝印为准。
- **sysfs GPIO 可用（12-25 复查）**：`/sys/class/gpio` 下有 `export`、`unexport`，还有一个别人已经导出的 `gpio133`；
  `gpiochip0/32/64/96/128` 分别指向 `209c000.gpio` / `20a0000.gpio` / `20a4000.gpio` / `20a8000.gpio` / `20ac000.gpio`，
  `gpiochip504` 指向 snvs。即 **sysfs 编号 = bank 基址 + 偏移**（如 `gpio32` = GPIO2_IO0）。
- 说明 `echo N > /sys/class/gpio/export` 这条路是通的（`gpio133` 就是被导出出来的）。
- **待验证**：`echo 32 > /sys/class/gpio/export` 能否成功（chip1 没被占用，预期可以）。
- 注意：i.MX6ULL 的 sysfs GPIO 没有边沿中断（`edge` 只有 `none`），**触发输入只能轮询**（100~200ms 一次足够）；
  要用中断得走 `/dev/gpiochipN` 的字符设备接口（是否启用 `CONFIG_GPIO_CDEV` 待确认）。

## 3. 串口

- 存在：`/dev/ttymxc0`（控制台）、`/dev/ttymxc1`、`/dev/ttymxc2`（截图里 `ttymxc2` = 主 207 次 2）
- RS485 候选：`/dev/ttymxc2`（需照原理图确认收发器方向控制走 RTS 还是 GPIO）

## 4. 看门狗

- `/dev/watchdog`（char 10:130）和 `/dev/watchdog0`（char 248:0）都存在 → **Phase 6 硬件看门狗可做**
- `/sys/class/watchdog/` **不存在**（`cat: ... No such file or directory`）→ 内核没开 `CONFIG_WATCHDOG_SYSFS`，
  `identity` / `timeout` 读不到。
- 结论：Phase 6 的 `Watchdog` 类**只能用 ioctl 实现**：`WDIOC_GETTIMEOUT` / `WDIOC_SETTIMEOUT` / `WDIOC_KEEPALIVE`，
  不要依赖 sysfs；也不要只做 `open()+write()+close()`（那样超时不可控，且没做 magic close 会直接复位）。
- 测试注意：往 `/dev/watchdog` 写数据后正常 close（无 `V` magic close）会在超时后**重启板子**，
  第一次验证要先 `ioctl(WDIOC_GETTIMEOUT)` 读出当前值、并把喂狗周期留足余量。

## 5. 存储

```
Filesystem  Size  Used  Avail  Use%  Mounted on
/dev/root   1.5G  1.1G  341M   76%   /
/dev/root   1.5G  1.1G  341M   76%   /var/lib      ← 与 / 同一个 ext4 分区，不是独立分区、不是 tmpfs
```

**结论与改动**：

- `/var/lib` 落在系统 rootfs（ext4, rw, relatime, data=ordered），**只剩 341MB**；
  原先 `storage.maxSpoolBytes = 350MB`（`gateway.json` 里 367001600）**大于可用空间**，会直接把 rootfs 写满。
  → 已把默认值和 `app/config/gateway.json` 都改为 **128MB**（`134217728`）。
- 还需要水位保护：`storage.maxSpoolBytes` 只能保证"我们自己的文件 ≤ 128MB"，
  建议清理时再加一条"剩余空间 < 50MB 就停止写入/报警"（Phase 3 `EventStore` 里实现）。
- 现场长期运行建议把 `storage.root` 指到挂载的 SD/U 盘（`/mnt/sd/smartcam` 之类），
  rootfs 只当系统盘；这需要 Phase 0 再确认 USB 存储能否自动挂载。

## 6. 时间（重要）

```
[root@100ask:~]# date; hwclock -r
Thu Jan  1 00:01:27 UTC 1970
Thu Jan  1 00:01:24 1970  0.000000 seconds
```

- **RTC 没有电/没有设置，系统时间停在 1970**。这会让 `eventId` 的 UTC 时间、日志时间戳、
  MQTT 时间戳、`retentionDays` 清理全部错乱。
- 12-25 复查：`which ntpd ntpdate` → `/usr/sbin/ntpd`、`/usr/bin/ntpdate` **都在**；
  `/etc/init.d/` 里有 **`S49ntp`**（另有 `S40network`、`S45network-manager`、`S50telnet`）。
  但时间仍是 1970 → **S49ntp 没有生效**（开机时网络还没起来 / 没有 `/etc/ntp.conf` / 没有默认网关），
  待排查（见第 7 节）。
- 代码侧兜底（2.1 Logger、3 EventStore 都必须有）：
  - 系统时间无效（UTC 年份 < 2020）时，日志/事件里打标记 `timeValid=false`，
    并且**不要**用当前时间去判断 `retentionDays` 清理（否则刚写的记录会被当成 1970 年的旧数据删掉）。
  - `eventId` 用 `bootId 前 6 位 + 单调序号`，时间只作为附加字段，没对时也不会重号。
- 已经可以用的：`cat /proc/sys/kernel/random/boot_id` → `30bc9264-30c3-4198-b057-8cb70167219c`。
- **12-29 排查结论：不是 ntpd 配置问题，是板上根本没网**：
  - `ip addr`：`eth0`/`eth1`/`wlan0`/`wlan1` 全是 `NO-CARRIER`（没插网线、没连 wifi）；
    `/proc/net/route` 只有 `lo`，没有默认网关，`/etc/resolv.conf` 为空。
  - `ps` 显示 `/usr/sbin/ntpd -g` 确实在跑（S49ntp 启动，读 `/etc/ntp.conf` = `pool.ntp.org` ×4），
    但没有外网路径、DNS 也解不了，永远同步不上。
  - `hwclock -r` 读到 0；dmesg 有 `snvs_rtc ... setting system clock to 1970-01-01 00:00:00 UTC (0)`
    → SNVS RTC 没电池 / 没写过，断电即丢。
  - 结论：现状下无法对时。要么接网线 / 配 wifi 让 ntpd 工作，要么人工 `date -s`（掉电即失）；
    代码侧继续按 `timeValid=false` 兜底（日志 `[TIME?]`、`/health` 的 `timeValid`/`time`；长跑采样用 `/proc/uptime`）。

## 7. 还缺的输出（下次补，共 2 条）

```bash
# 1) S49ntp 为什么没对时 / 网络通不通（顺带看 wlan0）
cat /etc/ntp.conf; ps w | grep -c [n]tpd; ip a; ping -c1 223.5.5.5; ntpdate -u 223.5.5.5

# 2) GPIO chip1 能不能导出（chip1 空着，预期可以）
echo 32 > /sys/class/gpio/export; ls /sys/class/gpio/gpio32; cat /sys/class/gpio/gpio32/direction
echo 32 > /sys/class/gpio/unexport
```

## 8. 阶段 0 收尾状态

| 摸底项 | 状态 |
|---|---|
| 摄像头格式/分辨率/帧率 | ✅ 完成（1280x720 MJPG，15fps 可用） |
| 摄像头控制项（曝光/增益/防闪烁） | ✅ 完成（11 个控件，无 Exposure Auto Priority） |
| 摄像头节点号是否漂移 | ✅ 完成（C270 046d:0825，重插后仍是 `/dev/video1`，不漂；重连仍按能力扫描） |
| GPIO 可用性与编号规则 | ✅ 完成（sysfs 可用；chip1 空闲，待试导出） |
| 串口 / 看门狗设备 | ✅ 完成（`/dev/ttymxc2`、`/dev/watchdog`；看门狗无 sysfs，走 ioctl） |
| 存储余量 | ✅ 完成（rootfs 剩 341MB → maxSpoolBytes 已降为 128MB） |
| 时间/NTP | ✅ 排查完成（12-29）：板子没网（全 NIC `NO-CARRIER`、无默认路由）+ RTC 无电池读 0，`ntpd` 在跑也无从同步；代码侧靠 `timeValid=false`/`[TIME?]` 兜底 |

## 9. 板端部署环境（12-25 实测，adb）

| 项 | 实测 | 备注 |
|---|---|---|
| 连接方式 | `adb`（`adb devices` 显示的 `product:occam/model:Nexus_4` 是板端 adbd 描述符写错；`adb shell uname -a` = `Linux 100ask ... armv7l` 就是目标板） | 部署/验证脚本走 adb |
| 板上原有配置 | **没有** `gateway.json`（一直用内置默认） | 部署时推仓库示例配置到 `/root/config/gateway.json`；程序启动按 `<exe目录>/config/gateway.json` 查找 |
| `/var/log` | 符号链接 → `../tmp`（tmpfs） | 日志落 `/tmp`，**重启即丢**；长期运行要改到持久分区 |
| 1883 | `0.0.0.0:1883` 已有 MQTT broker 在监听 | Phase 4 可复用（发布前确认 broker 类型与权限） |
| 常用工具 | 有 `curl`、`wget`、`ffmpeg`、`pidof`、`netstat`、`strace`、`setsid`、`start-stop-daemon` | **没有 `pkill`** → 停进程用 `kill $(pidof <二进制名>)`（部署成 `smartcam-headless` 时就是 `pidof smartcam-headless`） |
| rootfs 余量 | `/` 剩 341MB（同第 5 节） | 与 `storage.maxSpoolBytes = 128MB` 配套 |
| 系统时间 | 仍为 1970（同第 6 节） | 日志行首带 `[TIME?] ` 属设计预期 |
| 板上旧二进制 | `/root/smartcam` = 77600 字节（初始提交 `2f0dda3`，还在用 `qDebug`） | 已备份 `/root/smartcam.2f0dda3.bak`，现 `/root/smartcam` 为新版 127292 字节（另放 `/root/smartcam-headless` 102564 字节） |
| 台架注意事项 | `adb shell` 里 `&` 起的后台进程随会话结束被回收（再 curl 会连接失败） | 验证脚本要把启动 + curl + kill 放同一会话；且先杀旧进程，否则 8080 被占 `listen failed` |
