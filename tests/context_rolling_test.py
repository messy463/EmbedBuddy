#!/usr/bin/env python3
"""HTTP regression for rolling context compression. Does not delete original memories."""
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
    (directory / "chat.json").write_text(json.dumps({"messages": [payload["input"]]}, ensure_ascii=False), encoding="utf-8")


def record(task_id, text, mcu, platform, features, summary):
    source = {"input": text, "platform": platform, "mcu": mcu, "features": features,
              "summary": summary, "project_mode": False}
    return {"id": task_id, "source": source, "input": text, "platform": platform, "mcu": mcu,
            "features": features, "summary": summary, "enabled": True, "created_at": 1,
            "updated_at": 1, "revision": 1, "archived": False}


def main(executable):
    with tempfile.TemporaryDirectory(prefix="context-http-", dir="output") as tmp:
        root = Path(tmp).resolve()
        binary = Path(shutil.copy2(executable, root))
        write_memory(root, "task_1", record("task_1", "STM32F103C8T6 LED 接 PC13", "STM32F103C8T6", "stm32", ["led"], "完成"))
        write_memory(root, "task_2", record("task_2", "按键 PB5，USART PA9，失败原因：error: pin conflict", "STM32F103C8T6", "stm32", ["key"], "任务失败：pin conflict"))
        write_memory(root, "task_3", record("task_3", "Arduino Uno LED D13 与 A0", "ATmega328P", "arduino", ["led"], "完成"))
        write_memory(root, "task_4", record("task_4", "USART PA9 PA10", "STM32F103C8T6", "stm32", ["usart"], "完成"))
        write_memory(root, "task_5", record("task_5", "ESP32 GPIO2 闪灯", "ESP32", "esp32", ["led"], "完成"))
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        env = dict(os.environ, PORT=str(port), MINIBUDDY_NO_LLM="1", MINIBUDDY_CONTEXT_FORCE_RULE="1",
                   MINIBUDDY_CONTEXT_ROUNDS="3", MINIBUDDY_CONTEXT_KEEP="2",
                   MINIBUDDY_CONTEXT_BYTES="500", MINIBUDDY_CONTEXT_TOKENS="150")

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

            status, rows = request("memory")
            assert status == 200 and len(rows) == 5, rows
            status, detail = request("memory/task_1")
            assert status == 200 and "PC13" in detail["input"]
            status, ctx = request("memory/context")
            assert status == 200, ctx
            assert ctx["budget"]["compressed_count"] >= 1
            summary = ctx["summary"]["summary"]
            for token in ("STM32F103C8T6", "PC13", "PB5", "PA9", "D13"):
                assert token in summary or token in json.dumps(ctx["summary"]["entities"]), token
            assert (root / "output/task_1/memory.json").exists()
            assert (root / "output/task_1/chat.json").exists()
            rev = ctx["summary"]["revision"]
            assert request("memory/summary", {"revision": rev - 1, "summary": "stale"})[0] == 409
            status, edited = request("memory/summary", {"revision": rev, "summary": summary + "\n人工补充：保留 PC13"})
            assert status == 200 and "人工补充" in edited["summary"]
            status, rolled = request("memory/summary/rollback",
                                     {"revision": edited["revision"], "target_revision": rev})
            assert status == 200 and rolled["summary"] == summary
            print("PASS context budget, rule compression, original files, revision conflict, edit and rollback")
        finally:
            proc.terminate()
            proc.wait(timeout=10)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "minibuddy")
