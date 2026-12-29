#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
g++ -std=c++17 -O2 -pthread -Iinclude \
  src/main.cpp src/agent.cpp src/tools.cpp src/diagram.cpp src/llm.cpp \
  src/library.cpp src/memory.cpp src/build.cpp src/periph.cpp src/project.cpp \
  src/task_eval.cpp src/diagnostic.cpp src/fsapi.cpp \
  -o minibuddy
cp -f minibuddy minibuddy.exe
echo "[ok] 编译完成: minibuddy"
