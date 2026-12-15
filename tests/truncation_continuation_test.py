"""Regression: a file whose output hits max_tokens twice must be continued, not restarted.

Mock provider: Core/Src/max7219.c is truncated on both normal attempts (4096 and 8192),
then the app must issue continuation request(s) that append the remaining tail and succeed.
"""
import json, os, shutil, socket, subprocess, sys, tempfile, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.request import Request, urlopen
from urllib.error import URLError

PARTIAL = '''#include "max7219.h"
#include "stm32f10x.h"

void MAX7219_Init(void)
{
    GPIO_InitTypeDef gpio;
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA, ENABLE);
    gpio.GPIO_Pin = GPIO_Pin_0;
    gpio.GPIO_Mode = GPIO_Mode_Out_PP;
    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(GPIOA, &gpio);
    GPIO_SetBits(GPIOA, GPIO_Pin_0);
'''
TAIL = '}\n'

counts = {}
budgets = {}
saw_continuation = {'v': False}


class Provider(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        req = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        system = req["messages"][0]["content"]
        user = req["messages"][-1]["content"]
        reason = "stop"
        if "需求解析器" in system:
            content = json.dumps({"platform": "stm32", "mcu": "STM32F103C8T6", "features": ["max7219"],
                                  "requires_custom": True, "requirements": ["实现MAX7219显示驱动"]})
        elif "本轮只设计模块" in system:
            content = json.dumps({"summary": "截断续写测试工程", "files": [
                {"path": name, "purpose": "测试模块", "interface": "MAX7219_Init(void)"}
                for name in ["Core/Inc/max7219.h", "Core/Src/max7219.c", "Core/Src/main.c", "README.md"]]})
        elif "上一次输出在写当前文件时因长度上限被截断" in system:
            ctx = json.loads(user)
            name = ctx["current_file"]["path"]
            assert name == "Core/Src/max7219.c", name
            assert "previous_file" in ctx and "MAX7219_Init" in ctx["previous_file"], ctx.keys()
            assert "continuation_note" in ctx, ctx.keys()
            counts[name] = counts.get(name, 0) + 1
            budgets.setdefault(name, []).append(req["max_tokens"])
            saw_continuation['v'] = True
            content = TAIL
        elif "current_file指定" in system or "current_file指定" in system.replace(" ", ""):
            ctx = json.loads(user)
            name = ctx["current_file"]["path"]
            counts[name] = counts.get(name, 0) + 1
            budgets.setdefault(name, []).append(req["max_tokens"])
            if name.endswith(".h"):
                content = '#ifndef MAX7219_H\n#define MAX7219_H\nvoid MAX7219_Init(void);\n#endif\n'
            elif name.endswith("max7219.c"):
                reason = "length" if counts[name] <= 2 else "stop"
                content = PARTIAL
            elif name.endswith("main.c"):
                content = '#include "board.h"\n#include "max7219.h"\nint main(void){Board_Init();MAX7219_Init();while(1){}}\n'
            else:
                content = '# README\n\nMAX7219 截断续写回归测试。\n'
        else:
            content = "{}"
        data = json.dumps({"choices": [{"finish_reason": reason, "message": {"content": content}}]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(data)


provider = ThreadingHTTPServer(("127.0.0.1", 0), Provider)
threading.Thread(target=provider.serve_forever, daemon=True).start()
with tempfile.TemporaryDirectory(prefix="trunc-test-", dir="output") as tmp:
    root = Path(tmp).resolve()
    binary = shutil.copy2(Path(sys.argv[1]).resolve(), root)
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0)); port = s.getsockname()[1]
    (root / "config.json").write_text(json.dumps({"llm": {
        "enabled": True, "host": f"http://127.0.0.1:{provider.server_port}",
        "path": "/chat/completions", "api_key": "fixture", "model": "fixture"}}))
    env = dict(os.environ, PORT=str(port), MINIBUDDY_NO_AI_REPAIR="1")
    env.pop("MINIBUDDY_NO_LLM", None); env.pop("MINIBUDDY_NO_MULTIFILE", None)
    proc = subprocess.Popen([binary], cwd=str(root), env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def request(route, body=None):
        r = Request(f"http://127.0.0.1:{port}/api/" + route,
                    data=None if body is None else json.dumps(body).encode(),
                    headers={"Content-Type": "application/json"})
        with urlopen(r, timeout=15) as reply:
            return json.load(reply)

    try:
        for _ in range(100):
            try:
                request("health"); break
            except URLError:
                time.sleep(0.1)
        taskid = request("task", {"input": "STM32生成MAX7219驱动代码"})["task_id"]
        result = None
        for _ in range(600):
            result = request("task/" + taskid)
            if result["status"] in ("done", "failed"):
                break
            time.sleep(0.1)
        assert result and result["status"] == "done", result and result["summary"]
        assert saw_continuation['v'], "continuation request was never sent"
        assert counts.get("Core/Src/max7219.c") == 3, counts
        assert budgets.get("Core/Src/max7219.c") == [4096, 8192, 4096], budgets
        assert counts.get("Core/Inc/max7219.h") == 1 and counts.get("Core/Src/main.c") == 1, counts
        body = (root / "output" / taskid / "project" / "Core/Src/max7219.c").read_text(encoding="utf-8")
        assert "GPIO_SetBits(GPIOA, GPIO_Pin_0);" in body and body.rstrip().endswith("}"), body
        assert result["generation_progress"]["completed"] == 4, result["generation_progress"]
        print("PASS truncation continuation: 2 truncated attempts -> continuation append -> done "
              f"(counts={counts}, budgets={budgets})")
    finally:
        proc.terminate(); proc.wait(timeout=15)
provider.shutdown()
