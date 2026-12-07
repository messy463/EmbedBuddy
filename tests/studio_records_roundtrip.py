"""Private server regression for conversations, revisions, summaries and attachments."""
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import time
from urllib.request import Request, urlopen
from urllib.error import HTTPError, URLError
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import threading
import sys

class Model(BaseHTTPRequestHandler):
    def do_POST(self):
        self.rfile.read(int(self.headers["Content-Length"]))
        body = json.dumps({"choices": [{"message": {"content": "# 工程总结\n\n测试资料，硬件验证待完成。"}}]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(body)
    def log_message(self, *args):
        pass

def main():
    model = ThreadingHTTPServer(("127.0.0.1", 0), Model)
    threading.Thread(target=model.serve_forever, daemon=True).start()
    with tempfile.TemporaryDirectory(prefix="records-", dir="output") as folder:
        root = Path(folder).resolve()
        binary = shutil.copy2(Path(sys.argv[1]).resolve(), root)
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        env = dict(os.environ, PORT=str(port))
        env.pop("MINIBUDDY_NO_LLM", None)
        (root / "config.json").write_text(json.dumps({"llm": {
            "enabled": True, "host": f"http://127.0.0.1:{model.server_port}",
            "path": "/chat/completions", "api_key": "local-test-fixture", "model": "fixture"}}))
        def request(route, body=None, method=None):
            req = Request(f"http://127.0.0.1:{port}/api/" + route,
                data=None if body is None else json.dumps(body).encode(),
                method=method, headers={"Content-Type": "application/json"})
            try:
                with urlopen(req, timeout=15) as r:
                    return r.status, json.load(r)
            except HTTPError as e:
                return e.code, json.load(e)
        def start():
            p = subprocess.Popen([binary], env=env, stdout=subprocess.DEVNULL)
            for _ in range(100):
                try:
                    if request("health")[0] == 200:
                        return p
                except (URLError, ConnectionError):
                    time.sleep(.1)
            raise RuntimeError("server startup failed")
        p = start()
        try:
            code, record = request("sessions", {"title": "电机工程"})
            assert code == 201
            route = "sessions/" + record["id"]
            messages = [{"role": "user", "text": "STM32 驱动", "time": 1},
                        {"role": "agent", "text": "已生成多个驱动", "time": 2}]
            code, record = request(route, {"revision": 1, "messages": messages}, "PUT")
            assert code == 200 and record["revision"] == 2
            assert request(route + "?revision=1")[1]["messages"] == []
            assert request(route, {"revision": 1, "summary": "stale"}, "PUT")[0] == 409
            code, result = request("studio/summary", {"content": "STM32项目，硬件测试未完成"})
            assert code == 200 and "硬件验证" in result["summary"], result
            code, record = request(route, {"revision": 2, "summary": result["summary"]}, "PUT")
            assert code == 200 and record["messages"] == messages
            code, item = request("library", {"title": "驱动学习", "files": [{"name": "motor.c", "content": "void motor(void) {}"}]})
            assert code == 200
            code, item = request("library/" + item["id"], {"revision": item["revision"],
                "summary": result["summary"], "files": [{"name": "motor.c", "content": "/* edited */"},
                {"name": "manual.pdf", "content": "JVBERg==", "encoding": "base64"}]}, "PUT")
            assert code == 200 and len(item["files"]) == 2
            p.terminate()
            p.wait(timeout=10)
            p = start()
            saved = request(route)[1]
            assert saved["revision"] == 3 and saved["summary"] == result["summary"]
            assert request(route + "?revision=2")[1]["messages"] == messages
            saved_lib = request("library/" + item["id"])[1]
            assert saved_lib["files"][0]["content"] == "/* edited */"
            assert saved_lib["summary"] == result["summary"]
            print("PASS sessions, original revisions, stale-write conflict, real model protocol, summary/attachment edits and restart persistence")
        finally:
            p.terminate()
            p.wait(timeout=10)
    model.shutdown()

if __name__ == "__main__":
    main()
