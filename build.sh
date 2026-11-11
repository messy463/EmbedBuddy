#!/usr/bin/env bash
# 一键编译（Windows / MinGW g++）
set -e
cd "$(dirname "$0")"
g++ -std=c++17 -O2 -static -Iinclude src/main.cpp src/agent.cpp src/tools.cpp src/llm.cpp src/library.cpp src/build.cpp src/periph.cpp src/project.cpp -o minibuddy.exe -lws2_32 -lwinhttp
echo "[ok] 编译完成: minibuddy.exe"
echo "运行: ./minibuddy.exe  然后浏览器打开 http://localhost:8080"
