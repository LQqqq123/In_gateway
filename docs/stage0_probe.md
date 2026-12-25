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
| 曝光/增益控制项 | **待补**：`v4l2-ctl -d /dev/video1 --list-ctrls` 的输出在截图顶部被截断 | Phase 5 `CameraControl` 前必须拿到 |
| 节点号是否漂移 | **待验证**：需拔插摄像头前后各 `ls /dev/video*` 对比 | 决定重连时是死认 `/dev/video1` 还是要按能力扫描 |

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
- **待验证**：`ls /sys/class/gpio` 是否含 `export`（内核是否开 `CONFIG_GPIO_SYSFS`）；
  `echo 32 > /sys/class/gpio/export` 试一下能不能成功（不能就改用 libgpiod 或字符设备 `/dev/gpiochipN`）。

## 3. 串口

- 存在：`/dev/ttymxc0`（控制台）、`/dev/ttymxc1`、`/dev/ttymxc2`（截图里 `ttymxc2` = 主 207 次 2）
- RS485 候选：`/dev/ttymxc2`（需照原理图确认收发器方向控制走 RTS 还是 GPIO）

## 4. 看门狗

- `/dev/watchdog`（char 10:130）和 `/dev/watchdog0`（char 248:0）都存在 → **Phase 6 硬件看门狗可做**
- **待补**：`cat /sys/class/watchdog/watchdog0/identity`、`cat /sys/class/watchdog/watchdog0/timeout`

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
- 必须在 Phase 3 之前解决：Buildroot 里启用 NTP（`ntpd`/`ntpdate`），或者板端开机脚本校时；
  离线现场要先在产线/开机流程里 `date -s` 写入大致时间（再用 NTP 校正）。
- 已经可以用的：`cat /proc/sys/kernel/random/boot_id` → `30bc9264-30c3-4198-b057-8cb70167219c`
  （`eventId` 的 bootId 段可用它前 6 位）。
- 待确认：`which ntpd ntpdate`、网络是否可达、`/etc/init.d/` 里有没有 `S49ntp` 之类脚本。

## 7. 本次摸底还缺的输出（下次补）

```bash
v4l2-ctl -d /dev/video1 --list-ctrls       # 曝光/增益/防闪烁等控制项（Phase 5 前置）
ls -l /sys/class/gpio; cat /sys/class/gpio/export 2>&1
cat /sys/class/watchdog/watchdog0/identity; cat /sys/class/watchdog/watchdog0/timeout
# 拔掉摄像头 → ls /dev/video* → 插回 → ls /dev/video*
which ntpd ntpdate; cat /etc/init.d/S* | head -3
```
