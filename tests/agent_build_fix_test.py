#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# ============================================================
# Agent 级构建闭环测试（真实启动服务进程，真实编译）
#
#   A. 故障注入：代码生成时注入语法错误 → 编译失败 → 诊断定位 → 大模型补丁 → 重新编译通过
#      期望：任务 done，compile_invoker.fix_rounds >= 1，验证等级 artifacts
#   B. 工具链缺失：MINIBUDDY_ARM_TOOLCHAIN 指向不存在目录
#      期望：任务 failed，compile_invoker failed，错误信息说明未真实编译（绝不伪装成功）
#
# 用法：python tests/agent_build_fix_test.py
# ============================================================
import json
import os
import subprocess
import sys
import time
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(ROOT, 'minibuddy.exe')
passed, failed = 0, []


def check(cond, name, extra=''):
    global passed
    if cond:
        passed += 1
        print('  [PASS]', name)
    else:
        failed.append(name)
        print('  [FAIL]', name, extra)


def http(port, method, path, body=None, timeout=240):
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request('http://127.0.0.1:%d%s' % (port, path), data=data,
                                 method=method, headers={'Content-Type': 'application/json'})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, json.loads(resp.read().decode('utf-8'))
    except urllib.error.HTTPError as e:
        try:
            return e.code, json.loads(e.read().decode('utf-8'))
        except Exception:
            return e.code, {}


def start_server(port, extra_env):
    env = dict(os.environ)
    env['PORT'] = str(port)
    env.update(extra_env)
    log = open(os.path.join(ROOT, 'output', '_agent_test_%d.log' % port), 'wb')
    proc = subprocess.Popen([EXE], cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
    for _ in range(60):
        time.sleep(0.3)
        try:
            s, r = http(port, 'GET', '/api/health', timeout=2)
            if s == 200 and r.get('ok'):
                return proc, log
        except Exception:
            pass
    proc.terminate()
    raise RuntimeError('server on port %d failed to start' % port)


def stop_server(proc, log):
    try:
        proc.terminate()
        proc.wait(timeout=10)
    except Exception:
        try:
            proc.kill()
        except Exception:
            pass
    try:
        log.close()
    except Exception:
        pass


def run_task(port, text, timeout=240):
    s, r = http(port, 'POST', '/api/task', {'input': text})
    tid = (r or {}).get('task_id')
    if not tid:
        return None, None
    t0 = time.time()
    st = None
    while time.time() - t0 < timeout:
        _, st = http(port, 'GET', '/api/task/' + tid)
        if (st or {}).get('status') in ('done', 'failed', 'cancelled'):
            break
        time.sleep(0.5)
    return tid, st


def compile_step(task):
    for s in (task or {}).get('steps', []):
        if s.get('tool') == 'compile_invoker':
            return s
    return None


def main():
    print('=== Agent 构建闭环测试（故障注入 / 工具链缺失）===\n')
    if not os.path.exists(EXE):
        print('缺少 minibuddy.exe，请先运行 build.sh')
        return 2

    # ---------- A. 故障注入 → AI 修复 ----------
    print('[A] 注入语法错误 → Agent 自动修复并重新编译')
    proc_a = log_a = None
    try:
        proc_a, log_a = start_server(8090, {'MINIBUDDY_INJECT_FAULT': '1'})
        tid, st = run_task(8090, 'STM32F103C8T6 做一个 LED 闪烁，间隔 500ms')
        status = (st or {}).get('status')
        cs = compile_step(st)
        data = (cs or {}).get('data', {})
        print('        task:', tid, 'status:', status)
        print('        compile: ok=%s level=%s attempts=%s fix_rounds=%s errors=%s' %
              (data.get('success'), data.get('level'), data.get('attempts'),
               data.get('fix_rounds'), data.get('errors')))
        for a in data.get('attempt_log', []):
            note = (a.get('note') or '')[:120].replace('\n', ' ')
            print('        attempt %s %s ok=%s note=%s' % (a.get('index'), a.get('action'), a.get('ok'), note))
        check(status == 'done', '注入错误后任务最终成功（AI 修复生效）', str(status))
        check(cs is not None and cs.get('status') == 'done', '编译步骤最终为 done')
        check(data.get('fix_rounds', 0) >= 1, '确实执行了 AI 修复轮次', str(data.get('fix_rounds')))
        check(data.get('attempts', 0) >= 2, '修复后重新编译（尝试次数 >= 2）', str(data.get('attempts')))
        check(data.get('level') == 'artifacts', '修复后达到 artifacts 等级', str(data.get('level')))
        check(data.get('errors', 0) == 0, '最终无编译错误', str(data.get('errors')))
    finally:
        if proc_a:
            stop_server(proc_a, log_a)

    # ---------- B. 工具链缺失 → 任务必须失败 ----------
    print('\n[B] 工具链缺失 → 任务必须失败，且不能伪造成功')
    proc_b = log_b = None
    try:
        proc_b, log_b = start_server(8091, {'MINIBUDDY_ARM_TOOLCHAIN': 'Z:/no-such-toolchain'})
        tid, st = run_task(8091, 'STM32F103C8T6 做一个 LED 闪烁，间隔 500ms')
        status = (st or {}).get('status')
        cs = compile_step(st)
        data = (cs or {}).get('data', {})
        print('        task:', tid, 'status:', status)
        print('        compile: ok=%s level=%s strategy=%s' %
              (data.get('success'), data.get('level'), data.get('strategy')))
        print('        error:', ((cs or {}).get('output') or '')[:200].replace('\n', ' | '))
        check(status == 'failed', '任务状态为 failed（不伪造成功）', str(status))
        check(cs is not None and cs.get('status') == 'failed', '编译步骤失败')
        check(data.get('level') != 'artifacts' and data.get('level') != 'linked',
              '验证等级未错误地标记为链接/产物', str(data.get('level')))
        check(not data.get('artifacts'), '未生成任何构建产物', str(data.get('artifacts')))
        err = ((cs or {}).get('data', {}).get('error') or '') + ((cs or {}).get('output') or '')
        check(('真实' in err) or ('工具链' in err), '失败原因说明工具链/真实编译缺失', err[:120])
    finally:
        if proc_b:
            stop_server(proc_b, log_b)

    print('\n结果: %d 通过, %d 失败' % (passed, len(failed)))
    if failed:
        print('失败项:', failed)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
