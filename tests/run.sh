#!/bin/sh
# 宿主（x86-64）单测：配置加载/校验 + Logger + FrameStats/退避 + 设备探测纯逻辑 + /health 正文
# + camera.fps 限帧 + Phase 2 GPIO 纯逻辑 + Modbus RTU 编解码
# + GPIO 轮询运行时（gpiopoller）+ Modbus 主站运行时（modbusmaster）。
# 不交叉编译，直接用宿主 g++ + 宿主 QtCore。
# 用法：./tests/run.sh      （可覆盖：CXX=g++ QT_INC=... QT_LIB=... MOC=moc ./tests/run.sh）
set -e
cd "$(dirname "$0")"

CXX=${CXX:-g++}
QT_INC=${QT_INC:-/home/book/imx6ull-sysroot/usr/include/qt5}
QT_LIB=${QT_LIB:-/usr/lib/x86_64-linux-gnu/libQt5Core.so.5}
MOC=${MOC:-$(command -v moc || true)}
PROJ=$(cd .. && pwd)

if [ -z "$MOC" ]; then
    echo "找不到 moc，请用 MOC=/path/to/moc ./tests/run.sh 指定（Qt5 自带）" >&2
    exit 1
fi

CXXFLAGS="-std=c++11 -fPIC -Wall -Wextra -DQT_CORE_LIB -I$PROJ/app \
-isystem $QT_INC -isystem $QT_INC/QtCore"
LDLIBS="$QT_LIB -lpthread -ldl"

# 1) 配置加载/校验（示例配置 app/config/gateway.json 由宏注入路径）
"$CXX" $CXXFLAGS \
    -DSMARTCAM_EXAMPLE_CONFIG="\"$PROJ/app/config/gateway.json\"" \
    config_test.cpp "$PROJ/app/core/gatewayconfig.cpp" $LDLIBS \
    -o config_test
./config_test

# 2) Logger：等级过滤 / 行格式 / 多行 / 轮转
"$CXX" $CXXFLAGS logger_test.cpp "$PROJ/app/core/logger.cpp" $LDLIBS -o logger_test
./logger_test

# 3) FrameStats / 重连退避：fps 窗口 / 丢帧计数 / 无帧判定 / 重连计数 / 行格式
"$CXX" $CXXFLAGS framestats_test.cpp "$PROJ/app/camera/framestats.cpp" $LDLIBS -o framestats_test
./framestats_test

# 4) 设备探测纯逻辑：候选节点顺序 + QUERYCAP 能力判定
"$CXX" $CXXFLAGS v4l2devicepick_test.cpp "$PROJ/app/camera/v4l2devicepick.cpp" $LDLIBS -o v4l2devicepick_test
./v4l2devicepick_test

# 5) /health 正文：ok/reasons 判定、边界值、时间字段、大数、JSON 转义
"$CXX" $CXXFLAGS healthjson_test.cpp "$PROJ/app/net/healthjson.cpp" $LDLIBS -o healthjson_test
./healthjson_test

# 6) camera.fps 限帧门控：间隔取整 / 首帧 / 边界 / reset / 30fps->15fps 节奏
"$CXX" $CXXFLAGS framegate_test.cpp "$PROJ/app/camera/framegate.cpp" $LDLIBS -o framegate_test
./framegate_test

# 7) Phase 2 GPIO 纯逻辑：sysfs 路径 / value 解析 / active-low / 消抖+边沿
"$CXX" $CXXFLAGS gpio_test.cpp "$PROJ/app/io/gpiologic.cpp" $LDLIBS -o gpio_test
./gpio_test

# 8) Phase 2 Modbus RTU 编解码：CRC16 / 读请求 / 应答与异常解析 / 寄存器解码
"$CXX" $CXXFLAGS modbusrtu_test.cpp "$PROJ/app/io/modbusrtu.cpp" $LDLIBS -o modbusrtu_test
./modbusrtu_test

# 9) Phase 2 GPIO 运行时：导出/方向/输出初值 / activeLow 换算 / 消抖事件 / 输出落地 /
#    读写失败不误报 / sudo 假 sysfs / 线程起停。gpiopoller.h 有 Q_OBJECT，要连 moc 一起编。
"$MOC" -I"$PROJ/app" -I"$QT_INC" -I"$QT_INC/QtCore" "$PROJ/app/io/gpiopoller.h" -o moc_gpiopoller.cpp
"$CXX" $CXXFLAGS gpiopoller_test.cpp moc_gpiopoller.cpp \
    "$PROJ/app/io/gpiopoller.cpp" "$PROJ/app/io/gpiologic.cpp" "$PROJ/app/core/logger.cpp" \
    $LDLIBS -o gpiopoller_test
./gpiopoller_test

# 10) Phase 2 Modbus 主站运行时：组帧读应答（分片/尾巴/异常/CRC/超时）/ 多寄存器部分失败 /
#     串口打不开与传输错误重开 / pty 真串口收发。modbusmaster.h 有 Q_OBJECT，要连 moc 一起编。
"$MOC" -I"$PROJ/app" -I"$QT_INC" -I"$QT_INC/QtCore" "$PROJ/app/io/modbusmaster.h" -o moc_modbusmaster.cpp
"$CXX" $CXXFLAGS modbusmaster_test.cpp moc_modbusmaster.cpp \
    "$PROJ/app/io/modbusmaster.cpp" "$PROJ/app/io/modbusrtu.cpp" "$PROJ/app/core/logger.cpp" \
    $LDLIBS -o modbusmaster_test
./modbusmaster_test
