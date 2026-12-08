"""Full custom-task HTTP/compile/ZIP/restart path using saved source and a local provider."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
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
from urllib.request import Request, urlopen
import zipfile

original=json.loads(Path('output/task_321/task_state.json').read_text(encoding='utf-8-sig'))
code=next(s['files'] for s in original['steps'] if s['tool']=='firmware_codegen')
project={'summary':'离线协议验收','connections':[{'name':'buzzer','pin':'PB1','device_pin':'SIG','type':'pwm','voltage':'3.3V'}],
         'files':[{'path':f['name'],'content':f['content']} for f in code
                  if f['name'].startswith('Core/') or f['name']=='README.md']}
class Provider(BaseHTTPRequestHandler):
    def log_message(self,*args):pass
    def do_POST(self):
        data=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        system=data['messages'][0]['content']
        if '需求解析器' in system:content={'platform':'stm32','mcu':'STM32F103C8T6','features':['buzzer'],'params':{},'requires_custom':True}
        elif '规划器' in system:content=[]
        else:content=project
        raw=json.dumps({'choices':[{'finish_reason':'stop','message':{'content':json.dumps(content)}}]}).encode()
        self.send_response(200);self.send_header('Content-Type','application/json');self.end_headers();self.wfile.write(raw)
provider=ThreadingHTTPServer(('127.0.0.1',0),Provider)
threading.Thread(target=provider.serve_forever,daemon=True).start()
binary=Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory(prefix='hardware-pipeline-',dir='output') as folder:
    root=Path(folder).resolve();exe=shutil.copy2(binary,root/'minibuddy.exe')
    config={'llm':{'enabled':True,'host':f'http://127.0.0.1:{provider.server_port}','path':'/chat/completions','model':'fixture','api_key':'sk-fixture-not-real'}}
    (root/'config.json').write_text(json.dumps(config),encoding='utf-8')
    with socket.socket() as sock:sock.bind(('127.0.0.1',0));port=sock.getsockname()[1]
    env=dict(os.environ,PORT=str(port))
    for name in ('MINIBUDDY_NO_LLM','MINIBUDDY_NO_MULTIFILE','MINIBUDDY_LLM_API_KEY'):env.pop(name,None)
    env['MINIBUDDY_NO_AI_REPAIR']='1'
    startup=subprocess.STARTUPINFO() if os.name=='nt' else None
    if startup:startup.dwFlags|=subprocess.STARTF_USESHOWWINDOW
    process=None
    def call(route,body=None,raw=False):
        request=Request(f'http://127.0.0.1:{port}/api/'+route,data=None if body is None else json.dumps(body).encode(),headers={'Content-Type':'application/json'})
        with urlopen(request,timeout=30) as response:return response.read() if raw else json.load(response)
    def start():
        global process
        process=subprocess.Popen([exe],cwd=root,env=env,startupinfo=startup,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        for _ in range(100):
            try:
                if call('health')['ok']:return
            except OSError:time.sleep(.1)
        raise AssertionError('isolated server startup failed')
    def stop():
        if process and process.poll() is None:process.terminate();process.wait(timeout=15)
    try:
        start();task_id=call('task',{'input':'stm32生成蜂鸣器驱动'})['task_id']
        deadline=time.monotonic()+150
        while time.monotonic()<deadline:
            task=call('task/'+task_id)
            if task['status'] in ('done','failed','cancelled'):break
            time.sleep(.2)
        assert task['status']=='done',task['summary']
        tools=[s['tool'] for s in task['steps']]
        events=task['events']
        compile_id=next(s['id'] for s in task['steps'] if s['tool']=='compile_invoker')
        docs=next(s for s in task['steps'] if s['tool']=='hardware_doc_generator')
        built=next(i for i,e in enumerate(events) if e['type']=='step_done' and e['step_id']==compile_id)
        drawn=next(i for i,e in enumerate(events) if e['type']=='step_start' and e['step_id']==docs['id'])
        assert built<drawn,'hardware docs must follow final compile/repair'
        pins={a['pin'] for a in docs['data']['assigns']}
        assert 'PB8' in pins and 'PB1' not in pins and docs['data']['warnings']
        report=call('build/'+task_id)['report'];assert report['success'] and report['level']=='artifacts'
        archive=call('zip/'+task_id,raw=True)
        with zipfile.ZipFile(io.BytesIO(archive)) as z:
            for name in ('wiring.svg','circuit.svg','wiring.md','hardware_connections.json'):
                disk=call('task/'+task_id+'/file?path='+name,raw=True)
                assert z.read(name)==disk and disk
            assert b'wiring.svg' in z.read('README.md') and b'circuit.svg' in z.read('README.md')
        out=Path('output/hardware_review/e2e');out.mkdir(parents=True,exist_ok=True)
        (out/'task.json').write_text(json.dumps(task,ensure_ascii=False,indent=2),encoding='utf-8')
        (out/'project.zip').write_bytes(archive)
        stop();start()
        restored=call('task/'+task_id)
        assert restored['status']=='done' and restored['restored']
        assert restored['steps']==task['steps']
        print('PASS custom task: final compile before diagrams, source pins override wrong manifest, all diagrams in actual ZIP/README, artifacts, restart persistence; real model calls=0')
    finally:stop();provider.shutdown()
