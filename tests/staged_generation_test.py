"""Transport and staged protocol regressions with an isolated deterministic provider."""
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import threading
import time
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.request import Request, urlopen
from urllib.error import URLError

mode="success"
counts={}
budgets=[]
class Provider(BaseHTTPRequestHandler):
    def log_message(self,*args):
        pass
    def do_POST(self):
        req=json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        system=req["messages"][0]["content"]
        user=req["messages"][-1]["content"]
        reason="stop"
        if "需求解析器" in system:
            content=json.dumps({"platform":"stm32","mcu":"STM32F103C8T6","features":["led"] if "三短一长" in user else ["max7219"],
                "requires_custom":"三短一长" in user,"requirements":["三短一长循环"] if "三短一长" in user else []})
        elif "current_file指定" in system or "current_file指定" in system.replace(" ",""):
            ctx=json.loads(user)
            name=ctx["current_file"]["path"]
            counts[name]=counts.get(name,0)+1
            if mode=="auth":
                self.send_response(401);self.end_headers();return
            if name.endswith(".h"):
                budgets.append(req["max_tokens"])
                reason="length" if counts[name]==1 else "stop"
                content='#ifndef MAX7219_H\n#define MAX7219_H\nvoid MAX7219_Init(void);\n#endif\n'
            elif name.endswith("max7219.c"):
                time.sleep(9)
                content='#include "max7219.h"\n#include "stm32f10x.h"\nvoid MAX7219_Init(void){ RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOA,ENABLE); }\n'
            elif name.endswith("main.c"):
                if counts[name]==1:
                    self.send_response(429);self.end_headers();return
                content='#include "board.h"\n#include "max7219.h"\nint main(void){Board_Init();MAX7219_Init();while(1){}}\n'
            else:
                content='# README\n\n原文包含引号 "value"、反斜线 C:\\work，以及 [说明] {配置}。\n'
        elif "本轮只设计模块" in system:
            if mode=="auth":
                self.send_response(401);self.end_headers();return
            content=json.dumps({"summary":"传输测试工程","files":[
                {"path":name,"purpose":"测试模块","interface":"MAX7219_Init(void)"}
                for name in ["Core/Inc/max7219.h","Core/Src/max7219.c","Core/Src/main.c","README.md"]]})
        else:
            content="{}"
        data=json.dumps({"choices":[{"finish_reason":reason,"message":{"content":content}}]}).encode()
        self.send_response(200);self.send_header("Content-Type","application/json");self.end_headers();self.wfile.write(data)

provider=ThreadingHTTPServer(("127.0.0.1",0),Provider)
threading.Thread(target=provider.serve_forever,daemon=True).start()
with tempfile.TemporaryDirectory(prefix="staged-test-",dir="output") as tmp:
    root=Path(tmp).resolve()
    binary=shutil.copy2(Path(sys.argv[1]).resolve(),root)
    with socket.socket() as s:
        s.bind(("127.0.0.1",0));port=s.getsockname()[1]
    (root/"config.json").write_text(json.dumps({"llm":{"enabled":True,"host":f"http://127.0.0.1:{provider.server_port}",
        "path":"/chat/completions","api_key":"fixture","model":"fixture"}}))
    env=dict(os.environ,PORT=str(port),MINIBUDDY_NO_AI_REPAIR="1")
    env.pop("MINIBUDDY_NO_LLM",None);env.pop("MINIBUDDY_NO_MULTIFILE",None)
    proc=subprocess.Popen([binary],env=env,stdout=subprocess.DEVNULL)
    def request(route,body=None):
        r=Request(f"http://127.0.0.1:{port}/api/"+route,data=None if body is None else json.dumps(body).encode(),
            headers={"Content-Type":"application/json"})
        with urlopen(r,timeout=10) as reply:return json.load(reply)
    def task(text="STM32生成MAX7219驱动代码"):
        taskid=request("task",{"input":text})["task_id"]
        for _ in range(600):
            t=request("task/"+taskid)
            if t["status"] in ("done","failed"):return t
            time.sleep(.1)
        raise TimeoutError("test task")
    try:
        for _ in range(100):
            try:request("health");break
            except URLError:time.sleep(.1)
        start=time.monotonic()
        t=task()
        assert t["status"]=="done",t["summary"]
        assert time.monotonic()-start>=9
        assert budgets==[4096,8192],budgets
        assert counts["Core/Src/main.c"]==2
        assert counts["Core/Src/max7219.c"]==1
        assert t["generation_progress"]["completed"]==4
        readme=(root/"output"/t["id"]/"project/README.md").read_text(encoding="utf-8")
        assert 'C:\\work' in readme
        mode="auth"
        bad=task()
        assert bad["status"]=="failed"
        step=next(s for s in bad["steps"] if s["tool"]=="firmware_codegen")
        assert step["data"]["model_error"]["http_status"]==401
        assert "401" in step["output"] and "使用内置模板" not in step["output"]
        custom=task("STM32 LED以三短一长循环提示运行状态")
        assert custom["spec"]["mode"]=="custom" and custom["spec"]["requirements"]==["三短一长循环"]
        for text in ["STM32 LED使用状态机切换运行状态", "STM32 DHT11采集温度通过USART1输出"]:
            custom=task(text)
            assert custom["spec"]["mode"]=="custom",custom["spec"]
            assert custom["status"]=="failed" and "401" in custom["summary"]
        print("PASS staged interface manifest, >8s response, truncation retry, HTTP429 recovery, raw Markdown, progress and explicit HTTP401")
    finally:
        proc.terminate();proc.wait(timeout=15)
provider.shutdown()
