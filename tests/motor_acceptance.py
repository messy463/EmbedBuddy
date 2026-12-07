"""Exercise real task entry points against isolated services and a local model fixture."""
import io
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import threading
import time
import zipfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.request import Request, urlopen
from urllib.error import HTTPError, URLError

root = Path("output/motor_acceptance") / str(time.time_ns())
root.mkdir(parents=True)
root = root.resolve()
binary = Path(shutil.copy2(Path(sys.argv[1]).resolve(), root / "minibuddy.exe"))
model_requests = []
basic_files = {}
generated_calls = 0

class Model(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass
    def do_POST(self):
        global generated_calls
        req = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        system = req["messages"][0]["content"]
        user = req["messages"][-1]["content"]
        if "需求解析器" in system:
            result = {"platform": "arduino", "mcu": "ATmega328P", "features": ["led"]}
        elif "脚手架生成器" in system:
            ctx = json.loads(user[user.index("{"):])
            model_requests.append(ctx["spec"])
            generated_calls += 1
            if "ssd1306" in ctx["spec"]["original_request"].lower() or not ctx["spec"].get("_validation_retry"):
                result = {"files": [{"path": "Core/Src/main.c", "content":
                    "int main(void){ HAL_Init(); SystemClock_Config(); while(1){} }"}]}
            else:
                files = {k: v for k, v in basic_files.items() if k in [
                    "Core/Src/main.c", "Core/Src/board.c", "Core/Inc/board.h",
                    "Core/Inc/mwb_config.h", "Core/Inc/stm32f10x_conf.h",
                    "Core/Src/tb6612.c", "Core/Inc/tb6612.h", "Core/Inc/tb6612_config.h", "README.md"]}
                files["Core/Inc/console.h"] = "#include \"stm32f10x.h\"\nvoid Console_Init(void);\nint Console_Read(void);\n"
                files["Core/Src/console.c"] = """
#include "console.h"
void Console_Init(void) {
    GPIO_InitTypeDef g; USART_InitTypeDef u;
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA|RCC_APB2Periph_USART1,ENABLE);
    GPIO_StructInit(&g); g.GPIO_Pin=GPIO_Pin_9; g.GPIO_Mode=GPIO_Mode_AF_PP;
    g.GPIO_Speed=GPIO_Speed_2MHz; GPIO_Init(GPIOA,&g);
    g.GPIO_Pin=GPIO_Pin_10; g.GPIO_Mode=GPIO_Mode_IN_FLOATING; GPIO_Init(GPIOA,&g);
    USART_StructInit(&u); u.USART_BaudRate=115200; USART_Init(USART1,&u); USART_Cmd(USART1,ENABLE);
}
int Console_Read(void) {
    if (USART_GetFlagStatus(USART1,USART_FLAG_RXNE)==RESET) return -1;
    return (int)USART_ReceiveData(USART1);
}
"""
                files["Core/Src/main.c"] = """
#include "board.h"
#include "tb6612.h"
#include "console.h"
int main(void) {
    Board_Init(); TB6612_Init(); Console_Init(); TB6612_Enable(1);
    while (1) {
        int c=Console_Read();
        if(c=='F') TB6612_SetSpeed(TB6612_CHANNEL_A,500);
        else if(c=='R') TB6612_SetSpeed(TB6612_CHANNEL_A,-500);
        else if(c=='S') TB6612_Coast(TB6612_CHANNEL_A);
    }
}
"""
                result = {"files": [{"path": k, "content": v} for k, v in files.items()]}
        else:
            result = {}
        body = json.dumps({"choices": [{"message": {"content": json.dumps(result)}}]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(body)

model = ThreadingHTTPServer(("127.0.0.1", 0), Model)
threading.Thread(target=model.serve_forever, daemon=True).start()
with socket.socket() as s:
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
base = f"http://127.0.0.1:{port}/api/"
env = dict(os.environ, PORT=str(port), MINIBUDDY_NO_LLM="1", MINIBUDDY_NO_AI_REPAIR="1")
env.pop("MINIBUDDY_NO_MULTIFILE", None)
def request(route, body=None):
    req = Request(base + route, data=None if body is None else json.dumps(body).encode(),
                  headers={"Content-Type": "application/json"})
    with urlopen(req, timeout=20) as res:
        return json.load(res)
def start():
    proc = subprocess.Popen([binary], env=env, stdout=subprocess.DEVNULL)
    for _ in range(100):
        try:
            request("health")
            return proc
        except (URLError, ConnectionError):
            time.sleep(.1)
    raise RuntimeError("server failed to start")
def task(text, success):
    result = request("task", {"input": text})
    for _ in range(400):
        result = request("task/" + result.get("task_id", result.get("id")))
        if result["status"] in ("done", "failed", "cancelled"):
            assert (result["status"] == "done") == success, result["summary"]
            return result
        time.sleep(.1)
    raise TimeoutError(text)
def exported(t):
    with urlopen(base + "zip/" + t["id"]) as response:
        data = response.read()
    with zipfile.ZipFile(io.BytesIO(data)) as z:
        return {n: z.read(n).decode("utf-8") for n in z.namelist() if not n.endswith("/")}
proc = start()
try:
    t = task("stm32利用tb6612电机驱动代码", True)
    assert t["spec"]["mode"] == "tb6612" and t["mcu"] == "STM32F103C8T6"
    basic_files = exported(t)
    assert all(k in basic_files for k in ["Core/Src/tb6612.c", "Core/Inc/tb6612.h",
        "Core/Inc/tb6612_config.h", "Keil/MiniEmbedBuddy.uvprojx", "README.md"])
    assert "TIM_OC2Init" in basic_files["Core/Src/tb6612.c"]
    assert "TB6612FNG" in basic_files["README.md"]
    assert "HAL_" not in "".join(v for k, v in basic_files.items() if k.endswith((".c", ".h")))
    for text in ["stm32 tb6612fng PWM 25kHz 驱动", "STM32F103C8T6 TB6612",
                 "STM32 TB-6612 电机", "STM32 TB 6612 驱动"]:
        assert task(text, True)["spec"]["mode"] == "tb6612"
    task("STM32 电机控制代码", False)
    task("STM32 SSD1306 OLED 显示温度", False)
    task("STM32 利用TB6612 编码器 PID闭环", False)
    task("STM32 TB6612 MPU6050", False)
    task("STM32 TB6612 OLED显示", False)
    task("STM32 PC13 LED每500ms闪烁", True)
    proc.terminate(); proc.wait(timeout=10)
    env.pop("MINIBUDDY_NO_LLM")
    (root / "config.json").write_text(json.dumps({"llm": {"enabled": True,
        "host": f"http://127.0.0.1:{model.server_port}", "path": "/chat/completions",
        "api_key": "fixture", "model": "fixture"}}))
    proc = start()
    # Misclassification by the model must not discard motor or change the explicit STM32 platform.
    t = task("stm32利用tb6612电机驱动代码", True)
    assert t["spec"]["mode"] == "tb6612" and t["platform"] == "stm32"
    text = "STM32F103C8T6 利用TB6612电机，USART1收到F正转、R反转、S停止"
    t = task(text, True)
    custom = exported(t)
    assert "Console_Read" in custom["Core/Src/main.c"] and "tb6612.c" in custom["Keil/MiniEmbedBuddy.uvprojx"]
    assert model_requests[-1]["original_request"] == text
    assert "validation_feedback" in model_requests[-1]
    task("STM32 SSD1306 OLED显示温度", False)
    assert generated_calls == 4, generated_calls
    for name, files in [("basic", basic_files), ("custom", custom)]:
        for rel, content in files.items():
            target = root / name / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(content, encoding="utf-8")
    print("PASS TB6612 real task+ZIP, PWM variant, no-model failures, LED regression, model misclassification, retained requirements, validation retry and unrelated-code rejection")
    print("FIXTURES=" + str(root))
finally:
    proc.terminate(); proc.wait(timeout=10)
    model.shutdown()
