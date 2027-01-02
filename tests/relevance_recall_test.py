#!/usr/bin/env python3
"""HTTP checks for relevance recall, disabled memories, budget, and long-term cleanup."""
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen


def write_memory(root, task_id, payload):
    directory = root / "output" / task_id
    directory.mkdir(parents=True)
    (directory / "memory.json").write_text(json.dumps(payload, ensure_ascii=False, indent=2), encoding="utf-8")


def record(task_id, text, mcu, platform, features, summary, enabled=True):
    source = {"input": text, "platform": platform, "mcu": mcu, "features": features,
              "summary": summary, "project_mode": False}
    return {"id": task_id, "source": source, "input": text, "platform": platform, "mcu": mcu,
            "features": features, "summary": summary, "enabled": enabled, "created_at": 1,
            "updated_at": 1, "revision": 1, "archived": False}


def main(executable):
    with tempfile.TemporaryDirectory(prefix="recall-http-", dir="output") as tmp:
        root = Path(tmp).resolve()
        binary = Path(shutil.copy2(executable, root))
        write_memory(root, "task_1", record("task_1", "STM32F103C8T6 LED 接 PC13", "STM32F103C8T6", "stm32", ["led"], "完成"))
        write_memory(root, "task_2", record("task_2", "STM32 按键 PB5，失败原因：引脚冲突", "STM32F103C8T6", "stm32", ["key"], "任务失败：引脚冲突"))
        write_memory(root, "task_3", record("task_3", "Arduino Uno 读取 A0 并通过串口输出", "ATmega328P", "arduino", ["adc"], "完成"))
        write_memory(root, "task_4", record("task_4", "STM32 USART1 使用 PA9 PA10", "STM32F103C8T6", "stm32", ["usart"], "完成"))
        write_memory(root, "task_5", record("task_5", "ESP32 GPIO2 闪灯，最近无关任务", "ESP32", "esp32", ["led"], "完成"))
        write_memory(root, "task_6", record("task_6", "已停用的 STM32 LED 记录", "STM32F103C8T6", "stm32", ["led"], "完成", False))
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        env = dict(os.environ, PORT=str(port), MINIBUDDY_NO_LLM="1", MINIBUDDY_CONTEXT_FORCE_RULE="1",
                   MINIBUDDY_CONTEXT_BYTES="2500", MINIBUDDY_CONTEXT_TOKENS="700")

        def request(path, body=None):
            data = None if body is None else json.dumps(body).encode()
            req = Request(f"http://127.0.0.1:{port}/api/{path}", data=data,
                          headers={"Content-Type": "application/json"})
            try:
                with urlopen(req, timeout=10) as res:
                    return res.status, json.load(res)
            except HTTPError as err:
                return err.code, json.load(err)

        proc = subprocess.Popen([str(binary)], env=env, cwd=root, stdout=subprocess.DEVNULL)
        try:
            for _ in range(100):
                if proc.poll() is not None:
                    raise RuntimeError("server exited")
                try:
                    if request("health")[0] == 200:
                        break
                except URLError:
                    time.sleep(.1)
            else:
                raise TimeoutError("service startup")

            status, recalled = request("memory/recall", {
                "input": "STM32F103C8T6 LED 接 PC13", "platform": "stm32",
                "mcu": "STM32F103C8T6", "features": ["led"], "purpose": "codegen"})
            assert status == 200, recalled
            ids = [item.get("id") for item in recalled.get("tasks", [])]
            assert "task_1" in ids, ids
            assert "task_6" not in ids, ids
            blob = json.dumps(recalled, ensure_ascii=False)
            assert "PC13" in blob
            assert recalled["budget"]["assembled_tokens"] <= recalled["budget"]["token_limit"] + 80
            status, merged = request("memory/consolidate", {})
            assert status == 200, merged
            status, lt = request("memory/long_term")
            serial = [p for p in lt.get("preferences", []) if "串口" in p.get("title", "")]
            assert all("A0" not in json.dumps(p) for p in serial), serial
            conflicts = [e for e in lt.get("experiences", []) if "引脚冲突" in e.get("content", "")]
            assert len(conflicts) <= 1, conflicts
            assert (root / "output/task_1/memory.json").exists()
            print("PASS relevance recall, disabled filter, budget, pin retention, A0 serial fix, experience merge")
        finally:
            proc.terminate()
            proc.wait(timeout=10)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "minibuddy")
