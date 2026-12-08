"""Opt-in real model + isolated HTTP + exported ZIP + Keil complex-project matrix.

Usage: python tests/complex_project_acceptance.py candidate.exe [--cases name,...]
The configured credential is passed only in the private service environment.
This test does not connect to or change the user's 8080 service.
"""
import argparse
import concurrent.futures
import hashlib
import io
import json
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import threading
import time
from urllib.error import URLError
from urllib.request import Request, urlopen
import zipfile


CASES = [
    ("buzzer", "stm32生成蜂鸣器驱动", [r"(?:buzzer|beep)", r"(?:GPIO_(?:SetBits|ResetBits|WriteBit)|TIM_(?:Cmd|SetCompare[1-4]|CCxCmd))"]),
    ("buzzer_pwm", "STM32F103C8T6 SPL标准库，PA8连接无源蜂鸣器，用TIM1 CH1产生2kHz、50%占空比PWM；主循环非阻塞调度，每秒鸣叫100ms，其余900ms静音。拆分独立蜂鸣器.c/.h驱动，main实际调用，导出Keil工程与说明。", [r"TIM1", r"GPIO_Pin_8", r"TIM_OC1Init", r"(?:buzzer|beep)"]),
    ("dht_uart", "STM32F103C8T6 SPL标准库，DHT11数据引脚PB12，PC13 LED显示采集正常，USART1使用PA9/PA10、115200波特率，每2秒输出温湿度；读取错误要返回状态，等待必须有超时，主循环调度，不使用HAL，拆分DHT11、串口、LED独立.c/.h模块，并给Keil工程与接线说明。", [r"DHT11|dht11", r"GPIO_Pin_12", r"USART1", r"GPIO_Pin_13", r"(?i:checksum|check_sum|sum)"]),
    ("mpu_uart", "STM32F103C8T6 SPL标准库，MPU6050通过PB6 SCL和PB7 SDA软件I2C连接，USART1 PA9/PA10每100ms输出XYZ加速度原始值；驱动含设备ID检查、I2C应答超时、读失败状态，主循环非阻塞调度，拆分独立.c/.h模块，导出Keil工程与接线说明。", [r"MPU6050|mpu6050", r"GPIO_Pin_6", r"GPIO_Pin_7", r"USART1", r"0x(?:75|68)"]),
    ("adc_uart", "STM32F103C8T6 SPL标准库，ADC1采集PA0电压，TIM2每10ms触发采样，计算最近16次平均值，通过USART1 PA9/PA10每秒输出一次电压，并用PC13 LED显示采样正常；中断中只置标志，主循环处理，拆分独立.c/.h模块，导出Keil工程与说明。", [r"ADC1", r"GPIO_Pin_0", r"TIM2", r"USART1", r"(?:\b16[uU]?\b|0x10)"]),
    ("motor_uart", "STM32F103C8T6 SPL标准库，用TB6612FNG控制双电机。PWMA=PA6、PWMB=PA7使用TIM3 CH1/CH2产生20kHz PWM；AIN1=PB12、AIN2=PB13、BIN1=PB14、BIN2=PB15、STBY=PB0。USART1 PA9/PA10以115200接收F正转、R反转、S停止；上电待机，反转前先停止，主循环处理串口命令，拆分TB6612与串口独立.c/.h驱动，导出Keil工程及接线说明。", [r"TB6612|tb6612", r"TIM3", r"GPIO_Pin_6", r"GPIO_Pin_7", r"USART1", r"['\"]F['\"]", r"['\"]R['\"]", r"['\"]S['\"]"]),
]
SDK = r"D:\Keil5s\pack\Keil\STM32F1xx_DFP\2.4.0"
CMSIS = r"D:\Keil5s\pack\ARM\CMSIS\5.9.0\CMSIS\Core\Include"
UV4 = r"D:\Keil5s\core\UV4\UV4.exe"
KEIL_LOCK = threading.Lock()


def write_json(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2), encoding="utf-8")


def safe_alias(path, workspace):
    """Legacy ARMCC accepts the existing ASCII workspace junction on this machine."""
    alias = Path("C:/mwb")
    try:
        if alias.exists() and alias.samefile(workspace):
            return alias / path.relative_to(workspace)
    except (OSError, ValueError):
        pass
    return path


def keil_build(project, workspace):
    with KEIL_LOCK:
        target = safe_alias(project, workspace)
        setup = target / "setup_keil.ps1"
        uv = target / "Keil/MiniEmbedBuddy.uvprojx"
        log = target / "Keil/matrix_build.log"
        if not (setup.is_file() and uv.is_file() and Path(UV4).is_file()):
            return {"passed": False, "error": "Keil, setup script, or exported project missing"}
        sdk_ready=all((target/name).is_file() for name in [
            'Libraries/STM32F10x_StdPeriph_Driver/inc/stm32f10x_gpio.h',
            'Libraries/STM32F10x_StdPeriph_Driver/src/stm32f10x_gpio.c',
            'Libraries/CMSIS/CM3/CoreSupport/core_cm3.h',
            'Libraries/CMSIS/CM3/DeviceSupport/ST/STM32F10x/stm32f10x.h'])
        if not sdk_ready:
            setup_result = subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", str(setup),
                                           "-SplRoot", SDK, "-CmsisRoot", CMSIS], capture_output=True, timeout=60)
            if setup_result.returncode:
                return {"passed": False, "error": "Official SDK setup failed", "log": setup_result.stdout.decode("utf-8", "replace") + setup_result.stderr.decode("utf-8", "replace")}
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = 0
        try:
            p = subprocess.run([UV4, "-b", str(uv), "-o", str(log)], startupinfo=startup, capture_output=True, timeout=90)
        except subprocess.TimeoutExpired:
            return {"passed": False, "error": "Keil build timeout"}
        text = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
        summary = re.search(r"(\d+) Error\(s\),\s*(\d+) Warning\(s\)", text)
        errors = int(summary[1]) if summary else None
        warnings = int(summary[2]) if summary else None
        hexfile = target / "Keil/Objects/MiniEmbedBuddy.hex"
        # UV4 returns 1 for a successful build with warnings. Preserve the warning
        # count/review requirement instead of misreporting it as a build error.
        return {"passed": p.returncode in (0,1) and errors == 0 and hexfile.is_file(),
                "warning_free":warnings==0,"warning_review_required":bool(warnings),
                "exit_code": p.returncode, "errors": errors, "warnings": warnings,
                "hex": str(hexfile) if hexfile.is_file() else None, "log_path": str(log), "log_tail": text[-7000:]}


def inspect(case, task, root, request_raw, workspace, do_keil):
    name, text, patterns = case
    result = {"name": name, "request": text, "task_id": task["id"], "status": task["status"],
              "mode": task.get("spec", {}).get("mode"), "summary": task.get("summary", ""), "checks": {}}
    checks = result["checks"]
    checks["task_done"] = task["status"] == "done"
    checks["original_request"] = task.get("spec", {}).get("original_request") == text
    project = root / "output" / task["id"] / "project"
    files = {}
    assembly=next((s for s in task.get("steps",[]) if s.get("tool")=="project_assemble"),{})
    delivered=assembly.get("files",[])
    if delivered and all(isinstance(f,dict) and isinstance(f.get("name"),str) and isinstance(f.get("content"),str) for f in delivered):
        files={f["name"]:f["content"] for f in delivered}
        checks["disk_content"]=all((project/name).is_file() and (project/name).read_bytes().decode("utf8")==content for name,content in files.items())
    elif project.exists():
        files = {str(p.relative_to(project)).replace("\\", "/"): p.read_text(encoding="utf-8", errors="replace")
                 for p in project.rglob("*") if p.is_file() and not str(p.relative_to(project)).startswith("Libraries")}
    source = "\n".join(v for k, v in files.items() if re.search(r"\.(c|h)$", k, re.I))
    app_source = "\n".join(v for k, v in files.items() if re.search(r"\.(c|h)$", k, re.I)
                           and Path(k).stem not in ["board", "mwb_config", "mwb_periph", "stm32f10x_conf", "system_stm32f10x"])
    app_source = re.sub(r"/\*[\s\S]*?\*/|//[^\n]*", "", app_source)
    result["file_count"] = len(files)
    checks["main"] = any(re.search(r"\bint\s+main\s*\(", v) for k, v in files.items() if k.endswith(".c"))
    checks["readme"] = "README.md" in files
    checks["spl"] = "stm32f10x.h" in source and "HAL_" not in source
    placeholders = re.findall(r"(?i)\bTODO\b|待实现|尚未实现|自行实现|未实现的驱动|填入实现", source)
    checks["no_todo_scaffold"] = not placeholders
    result["placeholders"] = placeholders[:15]
    result["missing_requirements"] = [pattern for pattern in patterns if not re.search(pattern, app_source)]
    checks["requested_code"] = not result["missing_requirements"]
    nonboard = [k for k in files if k.endswith(".c") and Path(k).stem not in ["main", "board", "mwb_periph", "system_stm32f10x"]]
    checks["independent_driver"] = bool(nonboard)
    checks["zip"] = False
    if checks["task_done"]:
        try:
            raw = request_raw("zip/" + task["id"])
            (root / (name + "_project.zip")).write_bytes(raw)
            with zipfile.ZipFile(io.BytesIO(raw)) as archive:
                entries = {i.filename: archive.read(i).decode("utf-8", "replace") for i in archive.infolist() if not i.is_dir()}
            checks["zip"] = all(any((n == k or n.endswith("/" + k)) and value == content
                                     for n, value in entries.items()) for k, content in files.items())
        except Exception as error:
            result["zip_error"] = type(error).__name__
    result["failed_steps"] = [{"tool": s.get("tool"), "error": s.get("output"), "data": s.get("data")}
                              for s in task.get("steps", []) if s.get("status") == "failed"]
    for step in result["failed_steps"]:
        model_error = (step.get("data") or {}).get("model_error", {})
        if model_error.get("http_status") in [401, 402, 403, 429]:
            result["external_blocker"] = model_error
            break
    build_report = root / "output" / task["id"] / "build/build_report.json"
    if build_report.is_file():
        build = json.loads(build_report.read_text(encoding="utf-8"))
        result["backend_build"] = {k: build.get(k) for k in ["success", "level", "errors", "warnings", "fix_rounds", "error"]}
        checks["backend_build"] = build.get("success") is True and build.get("level") == "artifacts" and build.get("errors") == 0
    if do_keil and checks["main"] and checks["no_todo_scaffold"]:
        result["keil"] = keil_build(project, workspace)
        checks["keil"] = result["keil"]["passed"]
    elif do_keil:
        checks["keil"] = False
    result["passed"] = all(checks.values())
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary",nargs="?")
    parser.add_argument("--inspect-existing",default="")
    parser.add_argument("--cases", default="")
    parser.add_argument("--label", default="matrix")
    parser.add_argument("--no-keil", action="store_true")
    parser.add_argument("--timeout", type=int, default=1500)
    args = parser.parse_args()
    workspace = Path(__file__).resolve().parents[1]
    if args.inspect_existing:
        root=Path(args.inspect_existing).resolve()
        selected=set(filter(None,args.cases.split(',')))
        results=[]
        for case in CASES:
            if selected and case[0] not in selected:continue
            task_file=root/(case[0]+'_task.json')
            if not task_file.is_file():continue
            task=json.loads(task_file.read_text(encoding='utf8'))
            result=inspect(case,task,root,lambda route,body=None:(root/(case[0]+'_project.zip')).read_bytes(),workspace,not args.no_keil)
            result['reinspection']='existing provider-generated source and ZIP, no model request'
            write_json(root/(case[0]+'_reinspected_result.json'),result)
            results.append(result)
            print(case[0],result['passed'],result.get('missing_requirements'),flush=True)
        write_json(root/'reinspection_results.json',{'cases':results,'model_calls':0,'passed':sum(r['passed'] for r in results)})
        return 0 if results and all(r['passed'] for r in results) else 1
    if not args.binary:parser.error('binary is required for fresh generation')
    settings = json.loads((workspace / "config.json").read_text(encoding="utf-8-sig"))
    key = settings.setdefault("llm", {}).pop("api_key", "") or os.environ.get("MINIBUDDY_LLM_API_KEY", "")
    if not key:
        raise SystemExit("Configured model key is required; no key is printed or saved")
    settings["llm"]["enabled"] = True
    root = workspace / "output/complex_project_matrix" / (re.sub(r"[^a-zA-Z0-9_-]", "_", args.label) + "_" + str(time.time_ns()))
    root.mkdir(parents=True)
    write_json(root / "config.json", settings)
    binary = Path(shutil.copy2(Path(args.binary).resolve(), root / "minibuddy.exe"))
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0)); port = s.getsockname()[1]
    env = dict(os.environ, PORT=str(port), MINIBUDDY_LLM_API_KEY=key)
    for name in ["MINIBUDDY_NO_AI_REPAIR", "MINIBUDDY_NO_LLM", "MINIBUDDY_NO_MULTIFILE"]:
        env.pop(name, None)
    def request_raw(route, body=None):
        req = Request(f"http://127.0.0.1:{port}/api/" + route,
                      data=None if body is None else json.dumps(body).encode("utf-8"),
                      headers={"Content-Type": "application/json"})
        with urlopen(req, timeout=20) as response:
            return response.read()
    def request(route, body=None):
        return json.loads(request_raw(route, body))
    selected = set(filter(None, args.cases.split(",")))
    cases = [c for c in CASES if not selected or c[0] in selected]
    if not cases:
        raise SystemExit("No matching cases")
    metadata = {"binary_sha256": hashlib.sha256(binary.read_bytes()).hexdigest(), "label": args.label,
                "provider": settings["llm"].get("model"), "cases": [], "root": str(root), "started": time.time()}
    proc = subprocess.Popen([str(safe_alias(binary, workspace))], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    lock = threading.Lock()
    provider_block = threading.Event()
    provider_error = {}
    def run(case):
        name, text, _ = case
        if provider_block.is_set():
            result = {"name": name, "request": text, "status": "blocked", "passed": False,
                      "external_blocker": dict(provider_error), "error": "Earlier case exhausted model balance or authorization"}
            write_json(root / (name + "_result.json"), result)
            with lock:
                metadata["cases"].append(result); write_json(root / "results.json", metadata)
            print(name, "BLOCKED: model account unavailable", flush=True)
            return result
        start = time.monotonic()
        task_id = request("task", {"input": text})["task_id"]
        seen = ""
        while time.monotonic() - start < args.timeout:
            t = request("task/" + task_id)
            progress = t.get("generation_progress", {})
            status = f'{t["status"]} {progress.get("stage", "")} {progress.get("file", "")} {progress.get("completed", 0)}/{progress.get("total", 0)}'
            if status != seen:
                print(name, status, flush=True); seen = status
            if t["status"] in ("done", "failed", "cancelled"):
                write_json(root / (name + "_task.json"), t)
                result = inspect(case, t, root, request_raw, workspace, not args.no_keil)
                result["duration_seconds"] = round(time.monotonic() - start, 2)
                write_json(root / (name + "_result.json"), result)
                with lock:
                    if result.get("external_blocker", {}).get("http_status") in [401, 402, 403]:
                        provider_error.update(result["external_blocker"]); provider_block.set()
                    metadata["cases"].append(result); write_json(root / "results.json", metadata)
                print(name, "PASS" if result["passed"] else "FAIL", "mode=" + str(result["mode"]), result.get("summary", ""), flush=True)
                return result
            time.sleep(1)
        request("cancel/" + task_id, {})
        result = {"name": name, "task_id": task_id, "passed": False, "error": "Task deadline exceeded"}
        write_json(root / (name + "_result.json"), result)
        with lock:
            metadata["cases"].append(result); write_json(root / "results.json", metadata)
        return result
    def safe_run(case):
        try:
            return run(case)
        except Exception as error:
            result = {"name": case[0], "passed": False, "error": type(error).__name__, "detail": str(error)[:1000]}
            write_json(root / (case[0] + "_result.json"), result)
            with lock:
                metadata["cases"].append(result); write_json(root / "results.json", metadata)
            print(case[0], "FAIL", result["error"], flush=True)
            return result
    try:
        for _ in range(100):
            try:
                request("health"); break
            except URLError:
                time.sleep(.1)
        else:
            raise RuntimeError("Isolated service did not start")
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            results = list(pool.map(safe_run, cases))
        metadata["finished"] = time.time(); metadata["passed"] = sum(bool(r["passed"]) for r in results)
        metadata["failed"] = len(results) - metadata["passed"]; write_json(root / "results.json", metadata)
        metadata["blocked"] = sum(bool(r.get("external_blocker")) for r in results)
        write_json(root / "results.json", metadata)
        lines = ["# 真实复杂工程验收", "", "模型真实调用；源码通过HTTP与ZIP检查，Keil为本机真实编译链接。未烧录或进行硬件测试。", "",
                 "| 工程 | 任务状态 | 需求源码 | 无TODO骨架 | ZIP一致 | Keil错误/警告 | HEX | 结论 |", "|---|---|---|---|---|---|---|---|"]
        for item in results:
            check = item.get("checks", {}); keil = item.get("keil", {})
            lines.append("| " + " | ".join([item["name"], str(item.get("status", item.get("error", ""))),
                str(check.get("requested_code", False)), str(check.get("no_todo_scaffold", False)), str(check.get("zip", False)),
                str(keil.get("errors", "—")) + "/" + str(keil.get("warnings", "—")), str(bool(keil.get("hex"))),
                "通过" if item["passed"] else "模型服务阻塞" if item.get("external_blocker") else "失败"]) + " |")
        (root / "results.md").write_text("\n".join(lines) + "\n", encoding="utf-8")
        print("RESULT", metadata["passed"], "passed", metadata["failed"], "failed", flush=True)
        print("ARTIFACTS=" + str(root), flush=True)
        return 0 if not metadata["failed"] else 1
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=15)
        except subprocess.TimeoutExpired:
            proc.kill(); proc.wait(timeout=5)


if __name__ == "__main__":
    raise SystemExit(main())
