#!/bin/sh
# 板端 /health 周期采样（3 分钟基线 / 24h 长跑用）。
# 用法: board_health_sampler.sh [采样间隔秒=60] [输出文件=/var/lib/smartcam/health_samples.csv]
#
# 注意：
# - 输出写 rootfs（/var/lib/smartcam），不要写 /tmp 或 /var/log（板上 /var/log -> ../tmp 是 tmpfs，重启即丢）。
# - 板上没有 jq：用 grep/cut 抠字段，JSON 里这些键都只出现一次（camera 对象在前、http 在后）。
# - 时间用 /proc/uptime 的相对秒（板上 RTC 没电是 1970、NTP 也没网可对，墙钟不可用）。
# - 服务不在/请求超时：写一行空字段，靠 uptime_s 连续性看出断了多久。
INTERVAL=${1:-60}
OUT=${2:-/var/lib/smartcam/health_samples.csv}
URL=http://127.0.0.1:8080/health
HEADER="uptime_s,ok,state,fps,framesIn,framesOut,framesDropped,reconnects,attempt,lastFrameAgeMs,clients,uptimeSec"

[ -s "$OUT" ] || echo "$HEADER" > "$OUT"

field() { echo "$1" | grep -o "\"$2\":[^,}]*" | head -n 1 | cut -d: -f2- | tr -d '"'; }

while true; do
    up=$(cut -d' ' -f1 /proc/uptime)
    j=$(curl -s -m 3 "$URL")
    if [ -z "$j" ]; then
        echo "$up,,,,,,,,,,," >> "$OUT"
    else
        echo "$up,$(field "$j" ok),$(field "$j" state),$(field "$j" fps),$(field "$j" framesIn),$(field "$j" framesOut),$(field "$j" framesDropped),$(field "$j" reconnects),$(field "$j" attempt),$(field "$j" lastFrameAgeMs),$(field "$j" clients),$(field "$j" uptimeSec)" >> "$OUT"
    fi
    sleep "$INTERVAL"
done
