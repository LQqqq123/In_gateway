#!/bin/sh
# 宿主（x86-64）单测：配置加载/校验。不交叉编译，直接用宿主 g++ + 宿主 QtCore。
# 用法：./tests/run.sh      （可覆盖：CXX=g++ QT_INC=... QT_LIB=... ./tests/run.sh）
set -e
cd "$(dirname "$0")"

CXX=${CXX:-g++}
QT_INC=${QT_INC:-/home/book/imx6ull-sysroot/usr/include/qt5}
QT_LIB=${QT_LIB:-/usr/lib/x86_64-linux-gnu/libQt5Core.so.5}
PROJ=$(cd .. && pwd)

"$CXX" -std=c++11 -fPIC -Wall -Wextra -DQT_CORE_LIB \
    -I"$PROJ/app/app" -isystem "$QT_INC" -isystem "$QT_INC/QtCore" \
    -DSMARTCAM_EXAMPLE_CONFIG="\"$PROJ/app/config/gateway.json\"" \
    config_test.cpp "$PROJ/app/app/gatewayconfig.cpp" "$QT_LIB" -lpthread -ldl \
    -o config_test

./config_test
