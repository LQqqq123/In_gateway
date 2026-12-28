#!/usr/bin/env python3
"""生成 compile_commands.json（给 clangd / clang-tidy 用）。

本工程用 qmake + make 在 Buildroot 交叉工具链下构建，没有 cdbtool/bear，
而 clangd 不读 .vscode/c_cpp_properties.json，所以这里手工生成编译数据库。
用法：
    python3 scripts/gen_compile_commands.py
新增/删除 app 目录下的 .cpp/.h 后重新跑一次即可。
"""
import json
import os

SDK = "/home/book/100ask_imx6ull-sdk/Buildroot_2020.02.x/output/host"
SYSROOT = SDK + "/arm-buildroot-linux-gnueabihf/sysroot"
CXX = SDK + "/bin/arm-buildroot-linux-gnueabihf-g++"

WS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
APP = os.path.join(WS, "app")

# 与 app/smartcam.pro / qmake 生成的 INCPATH、DEFINES 保持一致
FLAGS = [
    "-I" + APP,
    "-isystem", SYSROOT + "/usr/include",
    "-isystem", SYSROOT + "/usr/include/qt5",
    "-isystem", SYSROOT + "/usr/include/qt5/QtCore",
    "-isystem", SYSROOT + "/usr/include/qt5/QtGui",
    "-isystem", SYSROOT + "/usr/include/qt5/QtWidgets",
    "-isystem", SYSROOT + "/usr/include/qt5/QtNetwork",
    # ARM 工具链自带的 C++ 标准库头文件目录
    "-isystem", SDK + "/arm-buildroot-linux-gnueabihf/include/c++/7.5.0",
    "-isystem", SDK + "/arm-buildroot-linux-gnueabihf/include/c++/7.5.0/arm-buildroot-linux-gnueabihf",
    "-isystem", SDK + "/arm-buildroot-linux-gnueabihf/include/c++/7.5.0/backward",
    "-isystem", SDK + "/lib/gcc/arm-buildroot-linux-gnueabihf/7.5.0/include",
    "-isystem", SDK + "/lib/gcc/arm-buildroot-linux-gnueabihf/7.5.0/include-fixed",
    "-isystem", SDK + "/arm-buildroot-linux-gnueabihf/include",
    "-DQT_NO_DEBUG",
    "-DQT_WIDGETS_LIB",
    "-DQT_GUI_LIB",
    "-DQT_NETWORK_LIB",
    "-DQT_CORE_LIB",
    "-std=c++11",
]


def _walk_sources(root):
    """递归遍历 app 目录（camera/ net/ core/ ui/ 以及以后新增的子目录都会自动带上），
    按路径升序产出文件绝对路径。
    跳过所有 build* 目录（build/ build_headless/ …）：里面是 qmake/moc 生成的
    moc_*.cpp、moc_predefs.h，不属于源码。"""
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(d for d in dirnames
                             if not d.startswith("build") and not d.startswith("."))
        for name in sorted(filenames):
            yield os.path.join(dirpath, name)


def source_files():
    for path in _walk_sources(APP):
        if path.endswith(".cpp"):
            yield path, []


def header_only_files(tu_basenames):
    """没有同名 .cpp 的头文件（如 framesource.h）需要单独一条记录，
    否则 clangd 无法从编译数据库推断它的编译参数。"""
    for path in _walk_sources(APP):
        name = os.path.basename(path)
        if not name.endswith(".h"):
            continue
        if os.path.splitext(name)[0] + ".cpp" in tu_basenames:
            continue
        yield path, ["-x", "c++-header"]


def main():
    entries = []
    tu_basenames = set()
    for path, extra in source_files():
        tu_basenames.add(os.path.basename(path))
        entries.append({
            "directory": os.path.join(APP, "build"),
            "arguments": [CXX, "-c"] + FLAGS + extra + [path],
            "file": path,
        })
    for path, extra in header_only_files(tu_basenames):
        entries.append({
            "directory": os.path.join(APP, "build"),
            "arguments": [CXX, "-c"] + FLAGS + extra + [path],
            "file": path,
        })

    out = os.path.join(WS, "compile_commands.json")
    with open(out, "w") as f:
        json.dump(entries, f, indent=2, ensure_ascii=False)
        f.write("\n")
    print("wrote %s (%d entries)" % (out, len(entries)))


if __name__ == "__main__":
    main()
