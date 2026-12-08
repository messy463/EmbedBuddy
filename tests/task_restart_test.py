"""Real HTTP restart test; isolated workspace, model disabled, no API spending."""
import json
import os
from pathlib import Path
import socket
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.request
import zipfile

binary = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory(prefix="task-restart-", dir="output") as folder:
    root = Path(folder).resolve()
    local_binary = Path(shutil.copy2(binary, root / "minibuddy.exe"))
    (root / "output").mkdir()
    (root / "config.json").write_text('{"llm":{"enabled":false}}', encoding="utf-8")
    for n in (1, 2, 3, 4):
        d = root / f"output/task_{n}"
        d.mkdir()
        with zipfile.ZipFile(d / "project.zip", "w") as z:
            z.writestr("README.md", "legacy source")
    (root / "output/task_2/memory.json").write_text(json.dumps({"source": {
        "input": "legacy original", "summary": "legacy completed delivery",
        "platform": "stm32", "mcu": "STM32F103C8T6", "project_mode": False,
    }}), encoding="utf-8")
    (root / "output/task_3/task_state.json").write_text('{"broken":', encoding="utf-8")
    (root / "output/task_4/task_state.json").write_text(json.dumps({
        "schema_version": 1, "id": "task_4", "status": "done", "input": "invalid",
        "summary": "invalid", "spec": {}, "steps": [], "events": [],
        "project_mode": "invalid", "project_id": "", "platform": "stm32", "mcu": "",
    }), encoding="utf-8")
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    env = dict(os.environ, PORT=str(port), MINIBUDDY_NO_LLM="1", MINIBUDDY_NO_AI_REPAIR="1")
    env.pop("MINIBUDDY_LLM_API_KEY", None)
    base = f"http://127.0.0.1:{port}"
    startup = subprocess.STARTUPINFO() if os.name == "nt" else None
    if startup:
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    process = None

    def request(route, body=None):
        raw = None if body is None else json.dumps(body).encode("utf-8")
        req = urllib.request.Request(base + route, data=raw, headers={
            "Content-Type": "application/json", "X-LLM-Key": "restart-secret-sentinel",
        })
        with urllib.request.urlopen(req, timeout=30) as response:
            return json.load(response)

    def start():
        global process
        process = subprocess.Popen([str(local_binary)], cwd=root, env=env, startupinfo=startup,
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        for _ in range(100):
            try:
                health = request("/api/health")
                if health["ok"]:
                    assert Path(health["cwd"]).samefile(root), "test must use isolated workspace"
                    return
            except OSError:
                time.sleep(0.1)
        raise AssertionError("test service did not start")

    def stop():
        if process and process.poll() is None:
            process.terminate()
            process.wait(timeout=15)

    def run(text, expected):
        task_id = request("/api/task", {"input": text})["task_id"]
        if expected == "cancelled":
            request("/api/cancel/" + task_id, {})
        deadline = time.monotonic() + 180
        while time.monotonic() < deadline:
            task = request("/api/task/" + task_id)
            if task["status"] in ("done", "failed", "cancelled"):
                assert task["status"] == expected, (task_id, task["status"], task["summary"])
                saved = root / "output" / task_id / "task_state.json"
                assert saved.is_file(), (task_id, "missing final snapshot")
                assert "restart-secret-sentinel" not in saved.read_text(encoding="utf-8")
                return task
            time.sleep(0.2)
        raise AssertionError("task timed out: " + task_id)

    try:
        start()
        assert request("/api/task/task_1")["status"] == "archived", "ZIP alone is not success"
        assert request("/api/task/task_2")["status"] == "done"
        assert request("/api/task/task_3")["status"] == "archived", "corrupt snapshot fallback"
        assert request("/api/task/task_4")["status"] == "archived", "invalid typed snapshot fallback"
        before = [
            run("STM32F103C8T6 PC13 LED闪烁", "done"),
            run("STM32 MPU6050软件I2C读取加速度并融合姿态滤波，拆分独立驱动", "failed"),
            run("STM32 PC13 LED 烧录", "cancelled"),
        ]
        stop()
        start()
        for old in before:
            new = request("/api/task/" + old["id"])
            assert new["restored"]
            for key in ("status", "input", "summary", "spec", "steps", "events", "llm_calls"):
                assert new[key] == old[key], (old["id"], key)
            assert new["has_zip"] == old["has_zip"]
        items = {x["id"]: x for x in request("/api/workspace")["tasks"]}
        for old in before:
            assert items[old["id"]]["status"] == old["status"]
            assert items[old["id"]]["input"] == old["input"]
        print("PASS restart preserves success/failure/cancel, original input, steps, diagnostics and events; "
              "workspace includes failures without ZIP, legacy/corrupt records are safe, keys excluded")
    finally:
        stop()
