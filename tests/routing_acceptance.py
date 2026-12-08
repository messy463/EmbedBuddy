"""Real task-entry routing checks with a deterministic local provider, never an owner key.

Usage: python tests/routing_acceptance.py <candidate.exe>
The provider deliberately refuses code generation. Custom requests must fail explicitly,
while verified simple templates may still deliver their own matching implementations.
"""
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.request import Request, urlopen
from urllib.error import URLError


class Provider(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        system = request["messages"][0]["content"]
        user = request["messages"][-1]["content"]
        if "需求解析器" in system:
            features = ["led"]
            if "dht22" in user.lower():
                features = ["dht22"]
            elif "采集PA0电压" in user:
                features = ["led", "adc", None, 9, {}]
            content = json.dumps({"platform": "arduino", "mcu": "ATmega328P",
                "features": features, "requires_custom": False,
                "params": {"period_ms": 123, "threshold": 999}})
        elif "规划器" in system:
            content = "[]"
        else:
            self.send_response(401)
            self.end_headers()
            return
        raw = json.dumps({"choices": [{"finish_reason": "stop", "message": {"content": content}}]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(raw)


custom_cases = [
    ("STM32F103C8T6生成DHT11独立驱动", ["dht11"]),
    ("STM32按键驱动", []),
    ("STM32 USART1收到A点亮LED，收到B熄灭LED", []),
    ("STM32 LED每100ms闪烁，USART1每1s发送状态", []),
    ("STM32 PA1 LED每500ms闪烁", []),
    ("STM32 使用TIM4输出PWM，固定占空比30%", []),
    ("STM32 PWM 1kHz 固定占空比30%", []),
    ("STM32 DHT22温湿度采集", ["dht22"]),
    ("STM32温湿度采集，通过USART1输出", []),
    ("STM32采集PA0电压，LED显示采样状态", []),
    ("STM32 ADC12 DMA1采集，TIM4_CH1触发，PA13输出状态LED", []),
    ("STM32 W25Q64 SPI独立驱动", ["w25q64"]),
    ("STM32 A4988步进电机驱动", ["a4988"]),
    ("STM32 TB6612 USART1控制电机，AIN1=PB12、AIN2=PB13、BIN1=PB14、BIN2=PB15", ["tb6612"]),
    ("STM32 MPU6050 I2C采样，R1=10k上拉，C1=100nF去耦，U1为模块位号", ["mpu6050"]),
    ("Arduino D6 LED每500ms闪烁", []),
    ("Arduino Uno串口接收命令控制LED", []),
    ("STM32 LED常亮", []),
]
simple_cases = [
    ("STM32 PC13 LED每500ms闪烁", "component"),
    ("按键按下时点亮 LED，松开熄灭", "component"),
    ("按下点亮，再按熄灭", "component"),
    ("stm32生成蜂鸣器驱动", ""),
    ("串口每秒发送 hello", "component"),
    ("DHT11 串口打印", ""),
    ("Arduino 按键按下时点亮 LED，松开熄灭", ""),
    ("STM32按键中断控制LED，每次按下翻转，通过USART1输出当前状态", "component"),
    ("STM32使用TIM2定时器每500ms翻转LED", "component"),
    ("STM32 PA6 PWM呼吸灯，1000Hz，占空比50%", "component"),
    ("STM32 DHT11温湿度高于35度开启蜂鸣器报警", ""),
    ("STM32 TB6612电机驱动", "tb6612"),
]

provider = ThreadingHTTPServer(("127.0.0.1", 0), Provider)
threading.Thread(target=provider.serve_forever, daemon=True).start()
try:
    with tempfile.TemporaryDirectory(prefix="routing-", dir="output") as folder:
        root = Path(folder).resolve()
        binary = shutil.copy2(Path(sys.argv[1]).resolve(), root / "minibuddy.exe")
        # The bundled Arm linker cannot use a non-ASCII temporary directory. Reuse
        # the existing workspace alias when available; no new filesystem mapping is made.
        alias = Path("C:/mwb")
        if os.name == "nt" and alias.exists() and alias.resolve() == Path.cwd().resolve():
            binary = str(alias / root.relative_to(Path.cwd().resolve()) / "minibuddy.exe")
        (root / "config.json").write_text(json.dumps({"llm": {"enabled": True,
            "host": f"http://127.0.0.1:{provider.server_port}", "path": "/chat/completions",
            "api_key": "routing-fixture", "model": "routing-fixture"}}), encoding="utf-8")
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
        env = dict(os.environ, PORT=str(port), MINIBUDDY_NO_AI_REPAIR="1")
        for variable in ["MINIBUDDY_NO_LLM", "MINIBUDDY_NO_MULTIFILE", "MINIBUDDY_ONLINE", "MINIBUDDY_LLM_API_KEY"]:
            env.pop(variable, None)
        service = subprocess.Popen([binary], env=env, stdout=subprocess.DEVNULL)

        def request(route, body=None):
            req = Request(f"http://127.0.0.1:{port}/api/" + route,
                data=None if body is None else json.dumps(body).encode(),
                headers={"Content-Type": "application/json"})
            with urlopen(req, timeout=15) as response:
                return json.load(response)

        def task(text):
            identifier = request("task", {"input": text})["task_id"]
            for _ in range(800):
                result = request("task/" + identifier)
                if result["status"] in ["done", "failed", "cancelled"]:
                    return result
                time.sleep(.05)
            raise TimeoutError(text)

        try:
            for _ in range(100):
                try:
                    request("health")
                    break
                except URLError:
                    time.sleep(.1)
            for text, expected_devices in custom_cases:
                result = task(text)
                spec = result.get("spec", {})
                assert spec.get("mode") == "custom", (text, result.get("summary"), spec)
                assert spec["original_request"] == text
                assert spec.get("required_devices") == expected_devices, (text, spec.get("required_devices"))
                assert spec.get("scaffold") is not True
                assert result["status"] == "failed", (text, "unimplemented skeleton claimed success", result.get("summary"))
                assert "模板需要" not in result.get("summary", ""), (text, result.get("summary"))
                assert result["platform"] == ("arduino" if "Arduino" in text else "stm32")
                if "500ms" in text:
                    assert spec["params"]["period_ms"] == 500, (text, spec["params"])
                print("PASS custom:", text, flush=True)
            for text, mode in simple_cases:
                result = task(text)
                compile_step=next((s for s in result.get("steps",[]) if s.get("tool")=="compile_invoker"),{})
                assert result["status"] == "done", (text, result.get("summary"),compile_step.get("data"),compile_step.get("output"))
                assert result["spec"].get("mode", "") == mode, (text, result["spec"])
                if "500ms" in text:
                    assert result["spec"]["params"]["period_ms"] == 500
                if "35度" in text:
                    assert result["spec"]["params"]["threshold"] == 35
                print("PASS supported:", text, flush=True)
            unsupported = task("STM32F407VGT6 LED每500ms闪烁")
            assert unsupported["status"] == "failed" and "不支持的 MCU" in unsupported["summary"]
            print(f"PASS {len(custom_cases)+len(simple_cases)+1} routing cases: preserved requirements, explicit pins/params/platform, unsupported-chip boundary, no skeleton-success", flush=True)
        finally:
            service.terminate()
            service.wait(timeout=15)
finally:
    provider.shutdown()
