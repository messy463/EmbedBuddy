#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# ============================================================
# 缺陷回归与安全测试（真实服务 / 真实工具链 / 真实 ZIP）
#
# 覆盖：
#   A. ZIP 安全：路径穿越、保留名、ADS、尾部点、重复条目、符号链接、压缩炸弹、目录条目
#   B. 最大执行步骤：出现 skipped 时必须 failed（不得 done）
#   C. 工程修改成功但导出失败：任务必须 failed 且无 ZIP
#   D. 编译失败且 AI 修复不可用：任务必须 failed、无产物
#
# 用法：python tests/robustness_regression.py
# 前置：8080 服务已启动（./minibuddy.exe）
# ============================================================
import io
import json
import os
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.request
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(ROOT, 'minibuddy.exe')
BASE = 'http://127.0.0.1:8080'
SAMPLE = os.path.join(ROOT, 'data', 'sample_project')
passed, failed = 0, []


def check(cond, name, extra=''):
    global passed
    if cond:
        passed += 1
        print('  [PASS]', name)
    else:
        failed.append(name)
        print('  [FAIL]', name, ('-> ' + str(extra)[:240]) if extra != '' else '')


def req(method, path, body=None, base=BASE, timeout=360):
    data = json.dumps(body).encode() if body is not None else None
    r = urllib.request.Request(base + path, data=data, method=method,
                               headers={'Content-Type': 'application/json'})
    try:
        with urllib.request.urlopen(r, timeout=timeout) as resp:
            raw = resp.read()
            try:
                return resp.status, json.loads(raw.decode('utf-8'))
            except Exception:
                return resp.status, {'raw': raw.decode('utf-8', 'replace')}
    except urllib.error.HTTPError as e:
        raw = e.read()
        try:
            return e.code, json.loads(raw.decode('utf-8'))
        except Exception:
            return e.code, {'raw': raw.decode('utf-8', 'replace')}


def text(path, base=BASE, timeout=120):
    try:
        with urllib.request.urlopen(base + path, timeout=timeout) as r:
            return r.status, r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.read()


def wait_task(tid, base=BASE, timeout=420):
    t0 = time.time()
    st = None
    while time.time() - t0 < timeout:
        _, st = req('GET', '/api/task/' + tid, base=base)
        if (st or {}).get('status') in ('done', 'failed', 'cancelled'):
            return st
        time.sleep(0.6)
    return st


def step(task, tool):
    for s in (task or {}).get('steps', []):
        if s.get('tool') == tool:
            return s
    return None


def upload_zip(content, filename='project.zip', base=BASE):
    boundary = '----mwbrobust'
    body = (('--' + boundary + '\r\n'
             'Content-Disposition: form-data; name="file"; filename="%s"\r\n'
             'Content-Type: application/zip\r\n\r\n' % filename).encode() +
            content + ('\r\n--' + boundary + '--\r\n').encode())
    r = urllib.request.Request(base + '/api/project/import', data=body, method='POST',
                               headers={'Content-Type': 'multipart/form-data; boundary=' + boundary})
    try:
        with urllib.request.urlopen(r, timeout=120) as resp:
            return resp.status, json.loads(resp.read().decode('utf-8'))
    except urllib.error.HTTPError as e:
        try:
            return e.code, json.loads(e.read().decode('utf-8'))
        except Exception:
            return e.code, {}


def py_zip(entries):
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, 'w', zipfile.ZIP_DEFLATED) as z:
        for name, data in entries:
            z.writestr(name, data)
    return buf.getvalue()


def raw_zip(entries):
    """手工构造 ZIP，用于伪造 central directory 属性（符号链接 / 压缩炸弹 / 重复条目）"""
    out = b''
    central = b''
    for e in entries:
        name = e['name'].encode('utf-8')
        local_name = e.get('local_name', e['name']).encode('utf-8')
        data = e.get('data', b'')
        method = e.get('method', 0)
        comp = len(data)
        uncomp = e.get('uncomp', len(data))
        local = struct.pack('<IHHHHHIIIHH', 0x04034b50, 20, 0x0800, method,
                            0, 0, 0, comp, uncomp, len(local_name), 0) + local_name + data
        off = len(out)
        out += local
        central += struct.pack(
            '<IHHHHHHIIIHHHHHII', 0x02014b50, e.get('made_by', 20), 20, 0x0800,
            method, 0, 0, 0, comp, uncomp, len(name), 0, 0, 0, 0,
            e.get('ext_attr', 0), off) + name
    cd_off = len(out)
    out += central
    out += struct.pack('<IHHHHIIH', 0x06054b50, 0, 0, len(entries), len(entries),
                       len(central), cd_off, 0)
    return out


def start_server(port, extra_env):
    env = dict(os.environ)
    env['PORT'] = str(port)
    env.update(extra_env)
    log = open(os.path.join(ROOT, 'output', '_robust_%d.log' % port), 'wb')
    proc = subprocess.Popen([EXE], cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
    for _ in range(80):
        time.sleep(0.3)
        try:
            s, r = req('GET', '/api/health', base='http://127.0.0.1:%d' % port, timeout=2)
            if s == 200 and r.get('ok'):
                return proc, log
        except Exception:
            pass
    stop_server(proc, log)
    raise RuntimeError('server on %d failed to start' % port)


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


def main():
    print('=== 缺陷回归与安全测试 ===\n')
    if not os.path.exists(EXE):
        print('缺少 minibuddy.exe，请先运行 build.sh')
        return 2

    # ---------------- A. ZIP 安全 ----------------
    print('[A] ZIP 安全')
    entries = [('stm32_hal_ch1116/', b'')]
    for base_dir, _, fs in os.walk(SAMPLE):
        for f in fs:
            p = os.path.join(base_dir, f)
            rel = os.path.relpath(p, SAMPLE).replace('\\', '/')
            entries.append(('stm32_hal_ch1116/' + rel, open(p, 'rb').read()))
    s, r = upload_zip(py_zip(entries), 'dir-entries.zip')
    check(s == 200 and r.get('ok'), '含目录条目的正常 ZIP 可导入', r.get('error'))

    cases = [
        ('路径穿越', py_zip([('../evil.c', 'int evil;')]), '不安全路径'),
        ('Windows 保留名 CON', py_zip([('CON', 'x')]), '不安全路径'),
        ('NTFS ADS', py_zip([('a:b.c', 'x')]), '不安全路径'),
        ('尾部点', py_zip([('trailing.', 'x')]), '不安全路径'),
        ('尾部空格', py_zip([('trailing ', 'x')]), '不安全路径'),
        ('重复条目', raw_zip([
            {'name': 'dup.c', 'data': b'int a;'},
            {'name': 'dup.c', 'data': b'int b;'}]), '重复条目'),
        ('符号链接条目', raw_zip([
            {'name': 'link', 'data': b'C:/Windows', 'made_by': 0x0314,
             'ext_attr': (0xA1FF << 16)}]), '符号链接'),
        ('FIFO 特殊文件', raw_zip([
            {'name': 'pipe', 'data': b'', 'made_by': 0x0314,
             'ext_attr': (0x1000 << 16)}]), '特殊文件'),
        ('实际大小与声明不一致', raw_zip([
            {'name': 'fake.c', 'data': b'x' * 10, 'uncomp': 1, 'method': 0}]), '大小'),
        ('本地头穿越', raw_zip([
            {'name': 'safe.c', 'local_name': '../evil.c', 'data': b'int evil;'}]), '本地头'),
        ('本地头与中央目录不一致', raw_zip([
            {'name': 'safe.c', 'local_name': 'other.c', 'data': b'int evil;'}]), '不一致'),
        ('压缩炸弹（声明 300MB）', raw_zip([
            {'name': 'big.c', 'data': b'x', 'uncomp': 300 * 1024 * 1024}]), '压缩炸弹'),
    ]
    for name, data, expect in cases:
        s, r = upload_zip(data, 'bad.zip')
        msg = str(r.get('error', '')) + str(r.get('raw', ''))
        check(s == 422 and (expect in msg or '上限' in msg or '拒绝' in msg),
              'ZIP 拒绝：' + name, '%s %s' % (s, msg[:160]))
        check(not r.get('ok'), 'ZIP 未返回 ok：' + name)

    # ---------------- B. 最大执行步骤 → skipped 不得 done ----------------
    print('\n[B] 最大执行步骤限制（skipped 不得 done）')
    proc_b = log_b = None
    try:
        proc_b, log_b = start_server(8111, {'MINIBUDDY_MAX_STEPS': '2'})
        s, sub = req('POST', '/api/task',
                     {'input': 'STM32F103C8T6 实现 LED 每 500ms 闪烁'},
                     base='http://127.0.0.1:8111')
        tid = (sub or {}).get('task_id')
        st = wait_task(tid, base='http://127.0.0.1:8111', timeout=240) if tid else {}
        status = (st or {}).get('status')
        summary = str((st or {}).get('summary', ''))
        types = [e.get('type') for e in (st or {}).get('events', [])]
        print('        task', tid, 'status', status, 'summary', summary[:120])
        check(status == 'failed', '超过最大步骤时状态为 failed（不是 done）', status)
        check(('未完成' in summary) or ('跳过' in summary) or ('最大' in summary),
              '摘要说明超限/未完成', summary[:160])
        check('limit_reached' in types, '事件流包含 limit_reached', str(types[-6:]))
        check(not os.path.exists(os.path.join(ROOT, 'output', tid or 'none', 'project.zip')),
              '超限任务不产出 ZIP')
    finally:
        if proc_b:
            stop_server(proc_b, log_b)

    # ---------------- C. 修改成功但导出失败 → 不得 done ----------------
    print('\n[C] 工程修改成功但最终导出失败')
    proc_c = log_c = None
    try:
        proc_c, log_c = start_server(8112, {'MINIBUDDY_FAIL_EXPORT': '1'})
        base = 'http://127.0.0.1:8112'
        s, imp = req('POST', '/api/project/import', {'path': SAMPLE}, base=base)
        pid = (imp or {}).get('project_id')
        check(s == 200 and imp.get('ok'), '导入样例工程', imp.get('error'))
        s, sub = req('POST', '/api/project/%s/task' % pid,
                     {'instruction': '增加按键控制 LED，并通过串口输出状态'}, base=base)
        tid = (sub or {}).get('task_id')
        st = wait_task(tid, base=base, timeout=240) if tid else {}
        check((st or {}).get('status') == 'waiting_confirm', '修改计划生成',
              (st or {}).get('status'))
        req('POST', '/api/confirm/' + tid, base=base)
        st = wait_task(tid, base=base, timeout=360)
        status = (st or {}).get('status')
        summary = str((st or {}).get('summary', ''))
        print('        task', tid, 'status', status, 'summary', summary[:140])
        check(status == 'failed', '导出失败时任务为 failed（不是 done）', status)
        check(('导出' in summary) or ('未完成' in summary), '摘要说明导出失败', summary[:160])
        check(not os.path.exists(os.path.join(ROOT, 'output', tid or 'none', 'project.zip')),
              '导出失败时无 ZIP')
        work_main = os.path.join(ROOT, 'output', tid or 'none', 'work', 'Core', 'Src', 'main.c')
        check(os.path.exists(work_main), '工作副本仍存在（失败不留半成品 ZIP）')
    finally:
        if proc_c:
            stop_server(proc_c, log_c)

    # ---------------- D. 编译失败且 AI 修复不可用 → 必须失败 ----------------
    print('\n[D] 编译失败且 AI 修复不可用')
    proc_d = log_d = None
    try:
        proc_d, log_d = start_server(8113, {
            'MINIBUDDY_INJECT_FAULT': '1',
            'MINIBUDDY_NO_AI_REPAIR': '1'})
        base = 'http://127.0.0.1:8113'
        s, sub = req('POST', '/api/task',
                     {'input': 'STM32F103C8T6 实现 LED 每 500ms 闪烁'}, base=base)
        tid = (sub or {}).get('task_id')
        st = wait_task(tid, base=base, timeout=300) if tid else {}
        status = (st or {}).get('status')
        cs = step(st, 'compile_invoker') or {}
        d = cs.get('data') or {}
        print('        task', tid, 'status', status,
              'compile ok=', d.get('success'), 'level=', d.get('level'),
              'fix=', d.get('fix_rounds'))
        check(status == 'failed', '编译失败 + 无 AI 修复 → failed', status)
        check(cs.get('status') == 'failed', '编译步骤 failed')
        check(d.get('success') is False, '编译 success=false')
        check(d.get('level') not in ('linked', 'artifacts'), '验证等级未伪造', d.get('level'))
        check(not d.get('artifacts'), '没有构建产物', str(d.get('artifacts')))
        check(not os.path.exists(os.path.join(ROOT, 'output', tid or 'none', 'project.zip')),
              '编译失败无 ZIP')
    finally:
        if proc_d:
            stop_server(proc_d, log_d)

    print('\n结果: %d 通过, %d 失败' % (passed, len(failed)))
    if failed:
        print('失败项:', failed)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
