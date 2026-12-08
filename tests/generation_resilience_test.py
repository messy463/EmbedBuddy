"""Direct deterministic protocol tests. No real model credential is read or used.

Build the driver with llm.cpp, then pass its path as argv[1].
"""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import json
import os
import subprocess
import sys
import tempfile
import threading

mode = "recovery"
calls = {}
budgets = {}
original = "STM32 MPU6050通过USART1每100ms输出加速度，独立驱动"
names = ["Core/Inc/mpu6050.h", "Core/Src/mpu6050.c", "Core/Src/main.c", "README.md"]
manifest = {"summary":"模块接口验收","files":[{"path":name,"purpose":"验证","interface":"void MPU6050_Init(void);"} for name in names]}

class Provider(BaseHTTPRequestHandler):
    def log_message(self, *args): pass
    def do_POST(self):
        request=json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        system=request["messages"][0]["content"]
        context=json.loads(request["messages"][1]["content"])
        assert context["original_request"]==original
        assert context["required_devices"]==["mpu6050"],context["required_devices"]
        assert "uint32_t Board_GetMs(void)" in context["provided_headers"]["Core/Inc/board.h"]
        name=context.get("current_file",{}).get("path","manifest")
        calls[name]=calls.get(name,0)+1
        budgets.setdefault(name,[]).append(request["max_tokens"])
        if mode=="auth":
            self.send_response(401);self.end_headers();return
        if name=="manifest":
            if mode=="bad_manifest" or (mode=="recovery" and calls[name]==1):
                body={"summary":"缺入口","files":[{"path":"Core/Inc/mpu6050.h"}]}
            else:
                if mode=="recovery": assert "缺少Core/Src/main.c" in context["retry_feedback"]
                body=manifest
            content=json.dumps(body)
        elif name.endswith(".h"):
            content='/* HAL_X is not used: this is an SPL driver. */\n#ifndef MPU_H\n#define MPU_H\n#define MPU_PORT GPIOB\n#define MPU_REFERENCE GPIOB\n#if defined(MPU_PORT)\n/* A presence check is valid. */\n#endif\nvoid MPU6050_Init(void);\n#endif\n'
        elif name.endswith("mpu6050.c"):
            if mode=="todo":content='/* TODO implement I2C */\nvoid MPU6050_Init(void){}\n'
            elif mode=="board_override":content='uint32_t Board_GetMs(void){return 0;}\nvoid MPU6050_Init(void){}\n'
            elif mode=="preprocessor" and calls[name]==1:content='#include "mpu6050.h"\n#if MPU_PORT == MPU_REFERENCE\nvoid MPU6050_Init(void){}\n#endif\n'
            elif mode=="recovery" and calls[name]==1:content='void MPU6050_Init(void){\n'
            else:
                if mode=="recovery":
                    assert "未完整闭合" in context["retry_feedback"]
                    assert "previous_file" in context
                content='#include "mpu6050.h"\n#include "stm32f10x.h"\nvoid MPU6050_Init(void){RCC_APB2PeriphClockCmd(RCC_APB2Periph_GPIOB,ENABLE);}\n'
        elif name.endswith("main.c"):
            if mode=="runtime_calls":
                content='#include "board.h"\nint main(void){Board_Init();if(Board_GetMs()>100U){Board_DelayMs(1U);}while(1){}}\n'
            elif mode=="recovery" and calls[name]==1:
                content=json.dumps({"path":"wrong.c","content":"int main(void){}"})
            else:
                if mode=="recovery": assert "当前文件的正文" in context["retry_feedback"]
                assert "Core/Inc/mpu6050.h" in context["generated_headers"]
                content='#include "board.h"\n#include "mpu6050.h"\nint main(void){Board_Init();MPU6050_Init();while(1){}}\n'
        else:content='# README\nUTF-8说明与引号 "value"、JSON {配置}。\n'
        response=json.dumps({"choices":[{"finish_reason":None,"message":{"content":content}}]}).encode()
        self.send_response(200);self.send_header("Content-Type","application/json");self.end_headers();self.wfile.write(response)

server=ThreadingHTTPServer(("127.0.0.1",0),Provider)
threading.Thread(target=server.serve_forever,daemon=True).start()
binary=Path(sys.argv[1]).resolve()
environment=dict(os.environ)
for name in ["MINIBUDDY_NO_LLM","MINIBUDDY_LLM_API_KEY"]:environment.pop(name,None)
with tempfile.TemporaryDirectory(prefix="generation-protocol-",dir="output") as tmp:
    root=Path(tmp).resolve()
    (root/"config.json").write_text(json.dumps({"llm":{"enabled":True,"host":f"http://127.0.0.1:{server.server_port}","path":"/chat/completions","model":"fixture","api_key":"test-fixture-key"}}),encoding="utf-8")
    def run(next_mode, cancelled=False):
        global mode,calls,budgets
        mode=next_mode;calls={};budgets={}
        request={"cancelled":cancelled,"spec":{"mode":"custom","original_request":original,"requirement":"stale request must not override original",
            "required_devices":["MPU6050"],"features":["usart","timer"],"assigns":[{"name":"USART1_TX","pin":"PA9"}]}}
        result=subprocess.run([str(binary)],cwd=root,env=environment,input=json.dumps(request),text=True,encoding="utf-8",capture_output=True,timeout=30)
        assert result.returncode==0,result.stderr
        return json.loads(result.stdout)
    result=run("recovery")
    assert result["ok"],result
    assert calls=={"manifest":2,names[0]:1,names[1]:2,names[2]:2,names[3]:1},calls
    assert budgets[names[1]]==[4096,8192] and budgets[names[2]]==[4096,8192]
    assert len(result["result"]["files"])==4
    result=run("runtime_calls")
    assert result["ok"] and calls[names[2]]==1,result
    assert not run("board_override")["ok"]
    result=run("preprocessor")
    assert result["ok"] and calls[names[1]]==2 and calls[names[0]]==1,result
    assert run("bad_manifest")["error"]["kind"]=="manifest" and calls=={"manifest":2}
    result=run("todo")
    assert not result["ok"] and result["error"]["file"]==names[1]
    assert calls[names[1]]==2
    assert not run("auth")["ok"] and calls=={"manifest":1}
    assert run("cancelled",True)["error"]["kind"]=="cancelled" and not calls
server.shutdown()
print("PASS original intent/device identity, manifest correction, lexical truncation and wrong-file repair, exact board/header context, placeholder rejection, bounded retries, authentication and cancellation")
