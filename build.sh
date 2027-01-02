#!/usr/bin/env bash
# 一键编译（Windows / MinGW g++）；编译前检查服务是否占用 exe
set -e
cd "$(dirname "$0")"

if tasklist //FI "IMAGENAME eq minibuddy.exe" 2>/dev/null | grep -qi "minibuddy.exe"; then
  echo "[ERROR] minibuddy.exe 正在运行，Windows 无法覆盖正在使用的 exe。"
  echo "        请先关闭服务窗口，或执行：taskkill /IM minibuddy.exe /F"
  echo "        然后重新运行：bash build.sh"
  exit 1
fi

g++ -std=c++17 -O2 -static -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -Iinclude src/main.cpp src/agent.cpp src/tools.cpp src/diagram.cpp src/llm.cpp src/library.cpp src/memory.cpp src/context_manager.cpp src/long_term_memory.cpp src/build.cpp src/periph.cpp src/project.cpp src/task_eval.cpp src/diagnostic.cpp src/fsapi.cpp -o minibuddy.exe -lws2_32 -lwinhttp
echo "[ok] 编译完成: minibuddy.exe"
echo "运行: ./minibuddy.exe  然后浏览器打开 http://localhost:8080"
