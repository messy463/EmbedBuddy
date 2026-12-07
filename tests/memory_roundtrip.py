"""Run against a private copy of the executable. No requests touch the user's service."""
import concurrent.futures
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


def main(executable):
    with tempfile.TemporaryDirectory(prefix="memory-test-", dir="output") as tmp:
        root = Path(tmp).resolve()
        binary = Path(shutil.copy2(executable, root))
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        env = dict(os.environ, PORT=str(port), MINIBUDDY_NO_LLM="1")

        def request(path, body=None):
            data = None if body is None else json.dumps(body).encode()
            req = Request(f"http://127.0.0.1:{port}/api/{path}", data=data,
                          headers={"Content-Type": "application/json"})
            try:
                with urlopen(req, timeout=10) as res:
                    return res.status, json.load(res)
            except HTTPError as err:
                return err.code, json.load(err)

        def start():
            proc = subprocess.Popen([binary], env=env, cwd=root, stdout=subprocess.DEVNULL)
            try:
                for _ in range(100):
                    if proc.poll() is not None:
                        raise RuntimeError("server exited")
                    try:
                        if request("health")[0] == 200:
                            return proc
                    except URLError:
                        time.sleep(.1)
                raise TimeoutError("service startup")
            except BaseException:
                proc.terminate()
                proc.wait(timeout=10)
                raise

        def task(text):
            status, result = request("task", {"input": text})
            assert status == 200, result
            for _ in range(360):
                _, result = request("task/" + result.get("task_id", result.get("id", "")))
                if result["status"] in ("failed", "cancelled", "done"):
                    assert result["status"] == "done", result["summary"]
                    return result
                time.sleep(.25)
            raise TimeoutError("task completion")

        legacy = root / "output/task_1"
        legacy.mkdir(parents=True)
        (legacy / "execution_log.md").write_text(
            "# MiniEmbedBuddy 执行过程记录\n\n输入: 旧需求\n第二行\n\n- 平台: stm32（STM32F103C8T6）\n"
            "- 规划方式: 规则引擎\n\n## [完成] 导出\n外设: led\n", encoding="utf-8")
        (legacy / "project.zip").write_bytes(b"archive fixture")
        proc = start()
        try:
            _, rows = request("memory")
            assert len(rows) == 1 and rows[0]["archived"] and not rows[0]["enabled"]
            t = task("Arduino Uno LED 闪烁")
            path = "memory/" + t["id"]
            _, record = request(path)
            assert record["source"]["input"] == t["input"] and record["enabled"]
            edit = dict(revision=record["revision"], mcu="ESP32", features=["led"], enabled=True,
                        input="用 ESP32 驱动 LED")
            assert request(path, dict(edit, input=" "))[0] == 400
            assert request(path, dict(edit, mcu="unknown"))[0] == 400
            with concurrent.futures.ThreadPoolExecutor(max_workers=2) as executor:
                results = list(executor.map(lambda _: request(path, edit), range(2)))
            assert sorted(status for status, data in results) == [200, 409], results
            _, updated = request(path)
            assert updated["source"] == record["source"] and updated["input"] == edit["input"]
            assert updated["revision"] == record["revision"] + 1
        finally:
            proc.terminate()
            proc.wait(timeout=10)
        proc = start()
        try:
            assert request(path)[1] == updated
            t2 = task("LED 闪烁")
            assert t2["mcu"] == "ESP32", t2["mcu"]
            for item in request("memory")[1]:
                if item["enabled"]:
                    assert request("memory/" + item["id"], dict(item, enabled=False))[0] == 200
            assert task("LED 闪烁")["mcu"] == "STM32F103C8T6"
            print("PASS archived import, original source, edit validation, concurrent conflict, restart, enabled/paused task context")
        finally:
            proc.terminate()
            proc.wait(timeout=10)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "minibuddy.exe")
