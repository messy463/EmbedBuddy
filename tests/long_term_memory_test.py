#!/usr/bin/env python3
"""HTTP regression for long-term memory merge, revision lock and original file retention."""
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


def record(task_id, text, mcu, platform, features, summary):
    source = {"input": text, "platform": platform, "mcu": mcu, "features": features,
              "summary": summary, "project_mode": False}
    return {"id": task_id, "source": source, "input": text, "platform": platform, "mcu": mcu,
            "features": features, "summary": summary, "enabled": True, "created_at": 1,
            "updated_at": 1, "revision": 1, "archived": False}


def main(executable):
    with tempfile.TemporaryDirectory(prefix="longterm-http-", dir="output") as tmp:
        root = Path(tmp).resolve()
        binary = Path(shutil.copy2(executable, root))
        write_memory(root, "task_1", record("task_1", "STM32F103C8T6 LED 接 PC13，波特率 115200", "STM32F103C8T6", "stm32", ["led"], "完成"))
        write_memory(root, "task_2", record("task_2", "按键 PB5，失败原因：error: pin conflict", "STM32F103C8T6", "stm32", ["key"], "任务失败：pin conflict"))
        write_memory(root, "task_3", record("task_3", "STM32F103C8T6 USART1 使用 PA9", "STM32F103C8T6", "stm32", ["usart"], "完成"))
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        env = dict(os.environ, PORT=str(port), MINIBUDDY_NO_LLM="1", MINIBUDDY_CONTEXT_FORCE_RULE="1",
                   MINIBUDDY_LONGTERM_INTERVAL="2", MINIBUDDY_CONTEXT_ROUNDS="8")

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

            status, before = request("memory/long_term")
            assert status == 200, before
            status, merged = request("memory/consolidate", {})
            assert status == 200 and merged.get("ok"), merged
            status, after = request("memory/long_term")
            assert status == 200 and after["preferences"] and after["experiences"], after
            assert after["merge"]["mode"] == "rule"
            blob = json.dumps(after, ensure_ascii=False)
            assert "STM32F103C8T6" in blob and "PC13" in blob
            assert (root / "output/task_1/memory.json").exists()
            assert (root / "output/memory/long_term.json").exists()
            rev = after["revision"]
            assert request("memory/long_term", {"revision": rev - 1, "preferences": after["preferences"],
                                                "experiences": after["experiences"]})[0] == 409
            pref = after["preferences"][0]
            status, edited = request("memory/long_term", {"revision": rev, "action": "update", "kind": "preference",
                                                          "id": pref["id"], "title": pref["title"],
                                                          "content": "人工修订偏好 STM32F103C8T6"})
            assert status == 200 and "人工修订" in json.dumps(edited, ensure_ascii=False)
            status, rolled = request("memory/long_term/rollback",
                                     {"revision": edited["revision"], "target_revision": rev})
            assert status == 200
            status, ctx = request("memory/context")
            assert status == 200
            kinds = [item.get("kind") for item in ctx.get("assembled", [])]
            assert "preference" in kinds or "experience" in kinds or "long_term" in kinds, kinds
            print("PASS long-term merge, rule dedup, original files, revision conflict, edit/rollback, context injection")
        finally:
            proc.terminate()
            proc.wait(timeout=10)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "minibuddy")
