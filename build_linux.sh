#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
SSL_FLAGS=()
if echo '#include <openssl/ssl.h>' | g++ -E - >/dev/null 2>&1; then
  SSL_FLAGS=(-DCPPHTTPLIB_OPENSSL_SUPPORT -lssl -lcrypto)
fi
g++ -std=c++17 -O2 -pthread -Iinclude \
  src/main.cpp src/agent.cpp src/tools.cpp src/diagram.cpp src/llm.cpp \
  src/library.cpp src/memory.cpp src/context_manager.cpp src/long_term_memory.cpp src/build.cpp src/periph.cpp src/project.cpp \
  src/task_eval.cpp src/diagnostic.cpp src/fsapi.cpp \
  -o minibuddy "${SSL_FLAGS[@]}"
cp -f minibuddy minibuddy.exe
echo "[ok] 编译完成: minibuddy"
