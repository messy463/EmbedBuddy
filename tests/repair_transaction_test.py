"""Exercise the production repair path with length-changing and overlapping patches."""
import json, os, subprocess, sys, tempfile, threading
from pathlib import Path
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
patches=[]
class Provider(BaseHTTPRequestHandler):
    def log_message(self,*args):pass
    def do_POST(self):
        data=json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        if '结构化补丁' not in data['messages'][0]['content'] and 'patches' not in data['messages'][0]['content']:
            self.send_response(401);self.end_headers();return
        body=json.dumps({'choices':[{'finish_reason':'stop','message':{'content':json.dumps({'analysis':'fixture','patches':patches})}}]}).encode()
        self.send_response(200);self.end_headers();self.wfile.write(body)
server=ThreadingHTTPServer(('127.0.0.1',0),Provider)
threading.Thread(target=server.serve_forever,daemon=True).start()
env=dict(os.environ)
for name in ['MINIBUDDY_NO_LLM','MINIBUDDY_LLM_API_KEY']:env.pop(name,None)
binary=Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory(prefix='repair-transaction-',dir='output') as folder:
    (Path(folder)/'config.json').write_text(json.dumps({'llm':{'enabled':True,'host':f'http://127.0.0.1:{server.server_port}','path':'/chat/completions','model':'fixture','api_key':'fixture-not-real'}}))
    original={'driver.c':'prefix\nint first=1;\n/* 中间 */\nint second=2;\nint third=3;\n','driver.h':'void driver(void);\n'}
    def run(next_patches):
        global patches
        patches=next_patches
        result=subprocess.run([str(binary)],cwd=folder,env=env,input=json.dumps({'files':original,'diagnostics':[{'file':p} for p in original]}),text=True,encoding='utf8',capture_output=True,timeout=30)
        assert result.returncode==0,result.stderr
        return json.loads(result.stdout)
    result=run([{'file':'driver.c','find':'int first=1;','replace':'static unsigned long first=100000;'},
                {'file':'driver.c','find':'int second=2;','replace':'int second=200;'},
                {'file':'driver.c','find':'int third=3;','replace':'int third=300;'}])
    assert result['ok'] and result['files']['driver.c']==original['driver.c'].replace('int first=1;','static unsigned long first=100000;').replace('int second=2;','int second=200;').replace('int third=3;','int third=300;'),result
    for bad in [[{'file':'driver.c','find':'int first=1;','replace':'changed'},{'file':'driver.h','find':'missing','replace':'x'}],
                [{'file':'driver.c','find':'int first=1;','replace':'x'},{'file':'driver.c','find':'first=1','replace':'y'}],
                [{'file':'driver.c','find':'int first=1;','replace':'int first=1;'}]]:
        result=run(bad);assert not result['ok'] and result['files']==original,result
    result=run([{'file':'driver.c','find':'int ','replace':'unsigned int ','replace_all':True}])
    assert result['ok'] and result['files']['driver.c']==original['driver.c'].replace('int ','unsigned int '),result
server.shutdown()
print('PASS snapshot offsets, UTF8, atomic invalid/overlapping/no-op rejection and explicit repeated replacements')
