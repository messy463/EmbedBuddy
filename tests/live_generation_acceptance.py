"""Opt-in actual configured provider test. The private config contains no credential."""
import concurrent.futures
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import time
from urllib.request import Request, urlopen
from urllib.error import URLError

root = Path("output/live_generation") / str(time.time_ns())
root.mkdir(parents=True)
root=root.resolve()
settings=json.loads(Path("config.json").read_text(encoding="utf-8-sig"))
key=settings["llm"].pop("api_key","")
settings["llm"]["enabled"]=True
(root/"config.json").write_text(json.dumps(settings),encoding="utf-8")
binary=shutil.copy2(Path(sys.argv[1]).resolve(),root/"minibuddy.exe")
with socket.socket() as socket_probe:
    socket_probe.bind(("127.0.0.1",0))
    port=socket_probe.getsockname()[1]
env=dict(os.environ,PORT=str(port),MINIBUDDY_LLM_API_KEY=key)
env.pop("MINIBUDDY_NO_AI_REPAIR",None)
env.pop("MINIBUDDY_NO_LLM",None)
env.pop("MINIBUDDY_NO_MULTIFILE",None)
def request(route,body=None):
    req=Request(f"http://127.0.0.1:{port}/api/"+route,
        data=None if body is None else json.dumps(body).encode(),
        headers={"Content-Type":"application/json"})
    with urlopen(req,timeout=15) as response:
        return json.load(response)
proc=subprocess.Popen([binary],env=env,stdout=subprocess.DEVNULL)
def run(name,text):
    t=request("task",{"input":text})
    task_id=t["task_id"]
    seen=""
    for _ in range(1800):
        t=request("task/"+task_id)
        progress=t.get("generation_progress",{})
        status=f'{progress.get("stage",t["status"])} {progress.get("file","")} {progress.get("completed",0)}/{progress.get("total",0)}'
        if status!=seen:
            print(name,status,flush=True)
            seen=status
        if t["status"] in ("done","failed","cancelled"):
            (root/(name+"_result.json")).write_text(json.dumps(t,ensure_ascii=False,indent=2),encoding="utf-8")
            print(name,t["status"],t.get("summary",""),flush=True)
            return t["status"]=="done"
        time.sleep(1)
    raise TimeoutError(name)
try:
    for _ in range(100):
        try:
            request("health")
            break
        except URLError:
            time.sleep(.1)
    cases=[
        ("mpu6050","帮我用stm32生成一份mpu6050的驱动"),
        ("adc_uart","STM32F103C8T6标准库，ADC1采集PA0电压，TIM2每10ms触发采样，计算最近16次平均值，通过USART1每秒输出一次电压，并用PC13 LED显示采样正常；中断中只置标志，主循环处理，拆分独立.c/.h模块")]
    if len(sys.argv)>2:
        cases=[case for case in cases if case[0]==sys.argv[2]]
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        results=list(pool.map(lambda case:run(*case),cases))
    print("ARTIFACTS="+str(root),flush=True)
    if not all(results):
        raise SystemExit(1)
finally:
    proc.terminate()
    proc.wait(timeout=15)
