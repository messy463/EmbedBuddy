"""Regression: generated SSD1306 code mixing horizontal addressing (0x20,0x00) with page commands (0xB0)
is auto-corrected to page mode (0x20,0x02) before the task is accepted (no task failure, no broken driver)."""
import json, os, shutil, socket, subprocess, sys, tempfile, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.request import Request, urlopen
from urllib.error import URLError

OLED_C = '''#include "oled.h"
#include "board.h"
#include "stm32f10x.h"

#define OLED_SCL_PIN GPIO_Pin_6
#define OLED_SDA_PIN GPIO_Pin_7

static void oled_gpio_init(void)
{
    GPIO_InitTypeDef gpio;
    RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOB, ENABLE);
    gpio.GPIO_Pin = OLED_SCL_PIN | OLED_SDA_PIN;
    gpio.GPIO_Mode = GPIO_Mode_Out_OD;
    gpio.GPIO_Speed = GPIO_Speed_50MHz;
    GPIO_Init(GPIOB, &gpio);
}

static void oled_send_init(void)
{
    static const uint8_t seq[] = { 0xAEU, 0x20U, 0x00U, 0xAFU };
    static const uint8_t test_font[2][6] = {
        {0x00,0x00,0x00,0x00,0x00,0x00},
        {0x02,0x04,0x08,0x10,0x20, 0x00}
    };
    volatile uint8_t page_cmd = (uint8_t)(0xB0U | 0U);
    uint16_t i;
    for (i = 0; i < (uint16_t)sizeof(seq); i++) { (void)seq[i]; }
    (void)page_cmd;
    (void)test_font[1][5];
}

void OLED_Init(void)
{
    oled_gpio_init();
    oled_send_init();
}
'''


class Provider(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_POST(self):
        req = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        system = req["messages"][0]["content"]
        if "需求解析器" in system:
            content = json.dumps({"platform": "stm32", "mcu": "STM32F103C8T6", "features": ["oled"],
                                  "requires_custom": True, "requirements": ["初始化OLED"]})
        elif "本轮只设计模块" in system:
            content = json.dumps({"summary": "SSD1306 自动修正测试", "files": [
                {"path": "Core/Inc/oled.h", "purpose": "接口", "interface": "void OLED_Init(void);"},
                {"path": "Core/Src/oled.c", "purpose": "驱动", "interface": "void OLED_Init(void);"},
                {"path": "Core/Src/main.c", "purpose": "入口", "interface": "int main(void);"},
                {"path": "README.md", "purpose": "说明", "interface": "markdown"}],
                "connections": [
                    {"name": "OLED SSD1306", "device_pin": "SCL", "pin": "PB6", "type": "i2c", "voltage": "3.3V", "desc": "软件I2C时钟"},
                    {"name": "OLED SSD1306", "device_pin": "SDA", "pin": "PB7", "type": "i2c", "voltage": "3.3V", "desc": "软件I2C数据"},
                    {"name": "OLED SSD1306", "device_pin": "VCC", "pin": "3V3", "type": "power", "voltage": "3.3V", "desc": "3.3V电源"},
                    {"name": "OLED SSD1306", "device_pin": "GND", "pin": "GND", "type": "power", "voltage": "0V", "desc": "公共地"}]})
        elif "current_file指定" in system:
            ctx = json.loads(req["messages"][-1]["content"])
            name = ctx["current_file"]["path"]
            if name.endswith(".h"):
                content = '#ifndef OLED_H\n#define OLED_H\nvoid OLED_Init(void);\n#endif\n'
            elif name.endswith("oled.c"):
                content = OLED_C
            elif name.endswith("main.c"):
                content = '#include "board.h"\n#include "oled.h"\nint main(void){Board_Init();OLED_Init();while(1){}}\n'
            else:
                content = '# README\n\nSSD1306 寻址模式自动修正测试。\n'
        else:
            content = "{}"
        data = json.dumps({"choices": [{"finish_reason": "stop", "message": {"content": content}}]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(data)


provider = ThreadingHTTPServer(("127.0.0.1", 0), Provider)
threading.Thread(target=provider.serve_forever, daemon=True).start()
with tempfile.TemporaryDirectory(prefix="ssd-test-", dir="output") as tmp:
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
        taskid = request("task", {"input": "stm32生成oled驱动"})["task_id"]
        result = None
        for _ in range(600):
            result = request("task/" + taskid)
            if result["status"] in ("done", "failed"):
                break
            time.sleep(0.1)
        assert result and result["status"] == "done", result and result["summary"]
        project = root / "output" / taskid / "project"
        body = (project / "Core/Src/oled.c").read_text(encoding="utf-8")
        assert "0x20, 0x02" in body and "0x20U, 0x00U" not in body, body
        assert "0xB0U" in body, body
        # The line-scoped auto-fix must not touch bitmap/font brace rows that happen to contain 0x20,0x00.
        assert "{0x02,0x04,0x08,0x10,0x20, 0x00}" in body, body
        wiring = (project / "wiring.md").read_text(encoding="utf-8")
        assert "OLED SSD1306" in wiring and "PB6" in wiring and "PB7" in wiring, wiring
        assert "LED | A" not in wiring and "| LED |" not in wiring, wiring
        bom = (project / "bom.md").read_text(encoding="utf-8")
        assert "OLED 显示模块" in bom and "发光二极管 LED" not in bom, bom
        print("PASS SSD1306 addressing auto-fix + OLED wiring/BOM: 0x20,0x00 + 0xB0 -> 0x20,0x02; "
              "wiring keeps OLED SCL/SDA on PB6/PB7; BOM lists OLED instead of LED")
    finally:
        proc.terminate(); proc.wait(timeout=15)
provider.shutdown()
