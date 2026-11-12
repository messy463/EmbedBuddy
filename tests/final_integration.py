#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# ============================================================
# MiniEmbedBuddy 最终系统集成 / 回归 / 异常验收
#
# 覆盖：
#   A. 环境与接口（工具数、组件库、工具链、静态资源）
#   B. 生成闭环（自然语言 → 规划 → 工具 → 编译 → ZIP → 报告 → 学习库）
#   C. 改工程闭环（导入 → 计划 → Diff → 确认 → 编译 → 交付 → 撤销）
#   D. 异常：非法输入 / 路径穿越 / 不支持需求 / 任务取消 / 工程本身编译失败
#   E. 无 API Key 降级（规则引擎生成 + 改工程明确失败）
#   F. 工具链缺失（任务必须失败，不能伪造成功）
#
# 前置：服务已在 8080 启动（./minibuddy.exe），本机已装 Arm GNU Toolchain + STM32CubeF1
# 用法：python tests/final_integration.py
# ============================================================
import io
import json
import os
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
BROKEN = os.path.join(ROOT, 'tests', 'fixtures', 'broken_project')
passed, failed = 0, []


def check(cond, name, extra=''):
    global passed
    if cond:
        passed += 1
        print('  [PASS]', name)
    else:
        failed.append(name)
        print('  [FAIL]', name, ('-> ' + str(extra)[:220]) if extra != '' else '')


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


def wait_task(tid, base=BASE, timeout=420, wait_confirm=False):
    t0 = time.time()
    st = None
    while time.time() - t0 < timeout:
        _, st = req('GET', '/api/task/' + tid, base=base)
        status = (st or {}).get('status')
        if status in ('done', 'failed', 'cancelled'):
            return st
        if wait_confirm and status == 'waiting_confirm':
            return st
        time.sleep(0.6)
    return st


def step(task, tool):
    for s in (task or {}).get('steps', []):
        if s.get('tool') == tool:
            return s
    return None


def start_server(port, extra_env):
    env = dict(os.environ)
    env['PORT'] = str(port)
    env.update(extra_env)
    log = open(os.path.join(ROOT, 'output', '_final_%d.log' % port), 'wb')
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


def make_store_zip(entries):
    import struct
    out = b''
    central = b''
    for name, content in entries:
        name_b = name.encode('utf-8')
        off = len(out)
        out += struct.pack('<IHHHHHIIIHH', 0x04034b50, 20, 0x0800, 0, 0, 0x21,
                           0, len(content), len(content), len(name_b), 0)
        out += name_b + content
        central += struct.pack('<IHHHHHHIIIHHHHHII', 0x02014b50, 20, 20, 0x0800, 0, 0, 0x21,
                               0, len(content), len(content), len(name_b), 0, 0, 0, 0, 0, off)
        central += name_b
    cd_off = len(out)
    out += central
    out += struct.pack('<IHHHHIIH', 0x06054b50, 0, 0, len(entries), len(entries), len(central), cd_off, 0)
    return out


def upload_zip(entries, base=BASE):
    content = make_store_zip(entries)
    boundary = '----mwbfinal'
    body = (('--' + boundary + '\r\n'
             'Content-Disposition: form-data; name="file"; filename="p.zip"\r\n'
             'Content-Type: application/zip\r\n\r\n').encode() + content +
            ('\r\n--' + boundary + '--\r\n').encode())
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


def main():
    print('=== MiniEmbedBuddy 最终系统集成与异常验收 ===\n')
    if not os.path.exists(EXE):
        print('缺少 minibuddy.exe，请先执行 build.sh')
        return 2

    # ---------------- A. 环境与接口 ----------------
    print('[A] 环境与接口')
    s, h = req('GET', '/api/health')
    check(s == 200 and h.get('ok'), '服务健康')
    s, tools = req('GET', '/api/tools')
    names = [t.get('name') for t in (tools or [])]
    check(s == 200 and len(names) >= 16, '工具数量 >= 16', len(names))
    for need in ('board_info_query', 'firmware_codegen', 'compile_invoker',
                 'project_scan', 'project_plan', 'project_apply', 'project_export'):
        check(need in names, '工具已注册: ' + need)
    s, per = req('GET', '/api/peripherals')
    check(s == 200 and len(per.get('components', [])) >= 6, '外设组件库 >= 6', len(per.get('components', [])))
    check((per.get('capabilities') or {}).get('platform') == 'stm32f1', '平台能力表为 STM32F1')
    s, tc = req('GET', '/api/toolchain')
    check(s == 200 and tc.get('arm_available') is True, 'Arm GNU Toolchain 可用', tc.get('arm_gcc'))
    check(bool((tc.get('firmware') or {}).get('valid')), 'STM32CubeF1 固件包可用',
          (tc.get('firmware') or {}).get('path'))
    s, cfg = req('GET', '/api/config')
    check(not (cfg.get('enabled') and not cfg.get('has_key')), 'LLM 配置自洽（启用则必须有 Key）')
    check(cfg.get('has_key') is True, '验收环境已配置 API Key（否则改工程无法规划）')
    s, ws = req('GET', '/api/workspace')
    check(s == 200 and isinstance(ws.get('tasks'), list) and isinstance(ws.get('projects'), list),
          '工作区接口返回任务与工程')
    code, page = text('/')
    check(code == 200 and b'MiniEmbedBuddy' in page, 'Studio 首页可访问')
    for asset in ('/static/styles.css', '/static/js/core.js', '/static/js/app.js'):
        code, _ = text(asset)
        check(code == 200, '静态资源 200: ' + asset)
    s, mem = req('GET', '/api/memory')
    check(s == 200 and isinstance(mem, list), '会话记忆接口可用', len(mem) if isinstance(mem, list) else '')

    # ---------------- B. 生成闭环 ----------------
    print('\n[B] 生成闭环（一句话 → 规划 → 工具 → 编译 → ZIP）')
    s, sub = req('POST', '/api/task',
                 {'input': '使用 STM32F103C8T6 实现 LED 每 500ms 闪烁，并通过 USART1 每秒输出一次状态'})
    gen_id = (sub or {}).get('task_id')
    check(s == 200 and bool(gen_id), '生成任务创建', sub)
    gen = wait_task(gen_id, timeout=420)
    check((gen or {}).get('status') == 'done', '生成任务完成',
          str((gen or {}).get('status')) + ' ' + str((gen or {}).get('summary'))[:120])
    check(len((gen or {}).get('steps') or []) >= 6, '生成 DAG 步骤 >= 6',
          len((gen or {}).get('steps') or []))
    gcomp = step(gen, 'compile_invoker') or {}
    gd = gcomp.get('data') or {}
    check(gcomp.get('status') == 'done' and gd.get('success') is True, '生成工程真实编译通过')
    check(gd.get('level') == 'artifacts', '生成工程达到 artifacts 等级', gd.get('level'))
    check((gd.get('flash') or {}).get('used', 0) > 0 and (gd.get('ram') or {}).get('used', 0) > 0,
          'Flash/RAM 占用为真实数值',
          '%s/%s' % ((gd.get('flash') or {}).get('used'), (gd.get('ram') or {}).get('used')))
    s, raw = text('/api/zip/' + gen_id)
    check(s == 200 and raw[:2] == b'PK', '生成工程 ZIP 可下载')
    main_c = ''
    if s == 200 and raw[:2] == b'PK':
        z = zipfile.ZipFile(io.BytesIO(raw))
        check(z.testzip() is None, 'ZIP 完整性校验通过')
        names_z = z.namelist()
        check('Core/Src/main.c' in names_z, 'ZIP 含 Core/Src/main.c', names_z[:6])
        if 'Core/Src/main.c' in names_z:
            main_c = z.read('Core/Src/main.c').decode('utf-8', 'replace')
    s, _ = text('/api/build/%s/report' % gen_id)
    check(s == 200, '构建验证报告可下载')
    s, _ = text('/api/build/%s/log' % gen_id)
    check(s == 200, '完整编译日志可下载')
    s, _ = text('/api/artifact/%s/fw.hex' % gen_id)
    check(s == 200, '固件 HEX 产物可下载')
    s, lib = req('POST', '/api/library/save/' + gen_id)
    check(s == 200 and bool((lib or {}).get('id')), '生成任务可保存到学习库', lib)
    s, libs = req('GET', '/api/library')
    check(any(x.get('id') == (lib or {}).get('id') for x in (libs or [])), '学习库已包含该条目')
    if cfg.get('has_key') and main_c:
        line = next((i + 1 for i, l in enumerate(main_c.split('\n')) if 'HAL_Init' in l), 10)
        s, exp = req('POST', '/api/explain', {'code': main_c, 'line': line})
        check(s == 200 and bool(exp.get('explanation')), 'AI 行级代码讲解可用', exp if s != 200 else '')

    # ---------------- C. 改工程闭环 ----------------
    print('\n[C] 改工程闭环（导入 → 计划 → Diff → 编译 → 交付 → 撤销）')
    before_main = open(os.path.join(SAMPLE, 'Core/Src/main.c'), encoding='utf-8').read()
    s, imp = req('POST', '/api/project/import', {'path': SAMPLE})
    pid = (imp or {}).get('project_id')
    info = (imp or {}).get('info') or {}
    check(s == 200 and imp.get('ok'), '导入样例工程', imp.get('error'))
    check(info.get('mcu') == 'STM32F103C8T6', '识别 MCU', info.get('mcu'))
    check((info.get('name') or '') != 'input', '工程名取自导入源', info.get('name'))
    s, pfiles = req('GET', '/api/project/%s/files' % pid)
    check(s == 200 and len(pfiles.get('files') or []) >= 7, '工程文件接口可用',
          len(pfiles.get('files') or []))
    s, sub2 = req('POST', '/api/project/%s/task' % pid,
                  {'instruction': '在我现有 STM32F103 工程中增加按键控制 LED 的功能，'
                                  '每次按下改变 LED 状态，同时通过串口输出状态。'})
    mod_id = (sub2 or {}).get('task_id')
    check(s == 200 and bool(mod_id), '修改任务创建')
    mod = wait_task(mod_id, timeout=300, wait_confirm=True)
    check((mod or {}).get('status') == 'waiting_confirm', '计划生成后等待确认',
          (mod or {}).get('status'))
    plan = ((mod or {}).get('spec') or {}).get('edit_plan') or {}
    check(len(plan.get('files') or []) >= 1, '计划包含文件', plan.get('files'))
    s, diff_raw = text('/api/task/%s/diff' % mod_id)
    diff_txt = diff_raw.decode('utf-8', 'replace')
    check(s == 200 and diff_txt.startswith('--- a/'), 'Diff 可下载且格式正确')
    check(('KEY' in diff_txt.upper()) or ('UART' in diff_txt.upper()), 'Diff 包含按键/串口改动')
    check(open(os.path.join(SAMPLE, 'Core/Src/main.c'), encoding='utf-8').read() == before_main,
          '确认前原工程未被修改')
    check(not os.path.isdir(os.path.join(ROOT, 'output', mod_id, 'work')), '确认前无工作副本')
    s, c = req('POST', '/api/confirm/' + mod_id)
    check(s == 200 and c.get('ok'), '确认接口可用')
    mod = wait_task(mod_id, timeout=420)
    check((mod or {}).get('status') == 'done', '修改任务完成',
          (mod or {}).get('status'))
    mcomp = step(mod, 'compile_invoker') or {}
    md = mcomp.get('data') or {}
    check(mcomp.get('status') == 'done' and md.get('success') is True, '修改后工程真实编译通过')
    check(md.get('level') == 'artifacts', '修改后达到 artifacts 等级', md.get('level'))
    changed = (((mod or {}).get('spec') or {}).get('apply_result') or {}).get('changed_files') or []
    check(len(changed) >= 2 and 'Core/Src/main.c' in changed, '跨文件修改已应用', changed)
    s, mraw = text('/api/zip/' + mod_id)
    check(s == 200 and mraw[:2] == b'PK', '修改后工程 ZIP 可下载')
    if s == 200 and mraw[:2] == b'PK':
        mz = zipfile.ZipFile(io.BytesIO(mraw))
        mnames = mz.namelist()
        mmin = mz.read('Core/Src/main.c').decode('utf-8', 'replace')
        check(any(n.endswith(('.c', '.h')) and ('key' in n.lower() or 'uart' in n.lower()) for n in mnames),
              'ZIP 含新增按键/串口模块', mnames)
        check('LED' in mmin and ('KEY' in mmin.upper() or 'UART' in mmin.upper()),
              'main.c 保留 LED 逻辑并集成新功能')
    s, _ = text('/api/task/%s/changes' % mod_id)
    check(s == 200, '变更清单可下载')
    s, _ = text('/api/task/%s/report' % mod_id)
    check(s == 200, '修改报告可下载')
    s, tf = req('GET', '/api/task/%s/files' % mod_id)
    check(s == 200 and len(tf.get('files') or []) >= 8, '任务工作副本文件列表可用',
          len(tf.get('files') or []))
    s, body = req('GET', '/api/task/%s/file?path=Core/Src/main.c' % mod_id)
    check(s == 200 and 'HAL_Init' in str(body.get('raw', '')), '任务文件内容可读取')
    s, _ = req('GET', '/api/task/%s/file?path=../config.json' % mod_id)
    check(s == 404, '任务文件路径穿越被拒绝', s)
    s, _ = req('GET', '/api/project/%s/file?path=../../config.json' % pid)
    check(s == 404, '工程文件路径穿越被拒绝', s)
    s, rv = req('POST', '/api/task/%s/revert' % mod_id)
    check(s == 200 and rv.get('ok'), '撤销修改成功')
    work_main = os.path.join(ROOT, 'output', mod_id, 'work', 'Core', 'Src', 'main.c')
    check(open(work_main, encoding='utf-8').read() == before_main, '工作副本恢复为导入快照')
    s, _ = text('/api/zip/' + mod_id)
    check(s == 404, '撤销后修改版 ZIP 已删除', s)
    s, pfiles2 = req('GET', '/api/project/%s/files' % pid)
    check(pfiles2.get('base') == 'input', '撤销后工程文件来源为导入快照', pfiles2.get('base'))

    # ---------------- D. 异常场景 ----------------
    print('\n[D] 异常场景（非法输入 / 不支持需求 / 取消 / 工程损坏）')
    s, r = req('POST', '/api/project/import', {'path': 'no/such/dir_xyz'})
    check(s == 422 and not r.get('ok'), '导入不存在目录被拒绝', s)
    s, r = req('POST', '/api/task', {'input': '   '})
    check(s == 400, '空需求被拒绝', s)
    s, r = req('GET', '/api/task/task_999999')
    check(s == 404, '未知任务返回 404', s)
    s, r = req('GET', '/api/project/proj_999999')
    check(s == 404, '未知工程返回 404', s)
    s, r = upload_zip([('../evil.c', b'int evil;'), ('ok.c', b'int ok;')])
    check(s == 422 and not r.get('ok'), '路径穿越 ZIP 被拒绝', s)
    s, sub3 = req('POST', '/api/project/%s/task' % pid,
                  {'instruction': '把工程改成 ESP32 并删除所有文件'})
    bad_id = (sub3 or {}).get('task_id')
    bad = wait_task(bad_id, timeout=180) if bad_id else {}
    check((bad or {}).get('status') == 'failed', '不合理需求被拒绝（failed）',
          (bad or {}).get('status'))
    check(not os.path.isdir(os.path.join(ROOT, 'output', bad_id or 'none', 'work')),
          '不合理需求未创建/破坏工作副本')
    check(open(os.path.join(SAMPLE, 'Core/Src/main.c'), encoding='utf-8').read() == before_main,
          '原工程仍未被修改')

    # 任务取消
    cancelled = None
    for _ in range(3):
        s, sub4 = req('POST', '/api/task',
                      {'input': '使用 STM32F103C8T6 实现三路 PWM 呼吸灯并输出完整工程'})
        cid = (sub4 or {}).get('task_id')
        if not cid:
            break
        time.sleep(0.8)
        req('POST', '/api/cancel/' + cid)
        st = wait_task(cid, timeout=180)
        if (st or {}).get('status') == 'cancelled':
            cancelled = st
            break
        if (st or {}).get('status') == 'done':
            continue
        cancelled = st
        break
    check((cancelled or {}).get('status') == 'cancelled', '任务可取消且状态为 cancelled',
          (cancelled or {}).get('status'))
    if cancelled:
        check(not os.path.exists(os.path.join(ROOT, 'output', cancelled['id'], 'project.zip')),
              '取消的任务不产出 ZIP（不伪造成品）')

    # 工程本身有语法错误
    s, bimp = req('POST', '/api/project/import', {'path': BROKEN})
    bpid = (bimp or {}).get('project_id')
    check(s == 200 and bimp.get('ok'), '损坏工程可导入（用于诊断）', bimp.get('error'))
    s, bsub = req('POST', '/api/project/%s/task' % bpid,
                  {'instruction': '把 LED 初始化改为 PA0 推挽输出，并在主循环中加入 500ms 闪烁'})
    btid = (bsub or {}).get('task_id')
    if btid:
        btask = wait_task(btid, timeout=300, wait_confirm=True)
        bstatus = (btask or {}).get('status')
        check(bstatus in ('waiting_confirm', 'done', 'failed'), '损坏工程任务有明确终态', bstatus)
        if bstatus == 'waiting_confirm':
            req('POST', '/api/confirm/' + btid)
            btask = wait_task(btid, timeout=420)
            bstatus = (btask or {}).get('status')
        bcomp = step(btask, 'compile_invoker') or {}
        bd = bcomp.get('data') or {}
        if bstatus == 'done':
            check(bd.get('success') is True and bd.get('level') == 'artifacts',
                  '损坏工程被 AI 修复后编译通过（修复闭环）', bd.get('level'))
            check(os.path.exists(os.path.join(ROOT, 'output', btid, 'project.zip')),
                  '修复成功后才有 ZIP')
        else:
            check(bstatus == 'failed', '损坏工程无法修复时任务失败', bstatus)
            check(not os.path.exists(os.path.join(ROOT, 'output', btid, 'project.zip')),
                  '失败时不产出 ZIP（不伪造成品）')
            check(('编译' in str((btask or {}).get('summary'))) or ('错误' in str((btask or {}).get('summary'))),
                  '失败原因说明编译问题', (btask or {}).get('summary'))
    else:
        check(False, '损坏工程任务创建', bsub)

    # ---------------- E. 无 API Key 降级 ----------------
    print('\n[E] 无 API Key 降级（规则引擎）')
    proc_e = log_e = None
    try:
        proc_e, log_e = start_server(8097, {'MINIBUDDY_NO_LLM': '1'})
        s, cfg2 = req('GET', '/api/config', base='http://127.0.0.1:8097')
        check(s == 200 and cfg2.get('enabled') is False and cfg2.get('has_key') is False,
              '无 Key 时 /api/config 如实报告未启用', cfg2)
        s, sub5 = req('POST', '/api/task',
                      {'input': 'STM32F103C8T6 实现 LED 每 500ms 闪烁'},
                      base='http://127.0.0.1:8097')
        tid5 = (sub5 or {}).get('task_id')
        st5 = wait_task(tid5, base='http://127.0.0.1:8097', timeout=300) if tid5 else {}
        check((st5 or {}).get('status') == 'done', '无 Key 时生成任务仍可完成（规则引擎）',
              (st5 or {}).get('status'))
        c5 = step(st5, 'compile_invoker') or {}
        check((c5.get('data') or {}).get('success') is True, '无 Key 时仍真实编译通过')
        s, bimp2 = req('POST', '/api/project/import', {'path': SAMPLE}, base='http://127.0.0.1:8097')
        bp2 = (bimp2 or {}).get('project_id')
        s, sub6 = req('POST', '/api/project/%s/task' % bp2,
                      {'instruction': '增加按键控制 LED'}, base='http://127.0.0.1:8097')
        tid6 = (sub6 or {}).get('task_id')
        st6 = wait_task(tid6, base='http://127.0.0.1:8097', timeout=120) if tid6 else {}
        check((st6 or {}).get('status') == 'failed', '无 Key 时改工程任务明确失败',
              (st6 or {}).get('status'))
        check('大模型' in str((st6 or {}).get('summary')) or 'API' in str((st6 or {}).get('summary')),
              '失败原因说明需要大模型/Key', (st6 or {}).get('summary'))
        check(not os.path.isdir(os.path.join(ROOT, 'output', tid6 or 'none', 'work')),
              '无 Key 失败时工程未被改动')
    finally:
        if proc_e:
            stop_server(proc_e, log_e)

    # ---------------- F. 工具链缺失 ----------------
    print('\n[F] 工具链缺失（不能伪造编译成功）')
    proc_f = log_f = None
    try:
        proc_f, log_f = start_server(8098, {'MINIBUDDY_ARM_TOOLCHAIN': 'Z:/no-such-toolchain'})
        s, sub7 = req('POST', '/api/task',
                      {'input': 'STM32F103C8T6 做一个 LED 闪烁，间隔 500ms'},
                      base='http://127.0.0.1:8098')
        tid7 = (sub7 or {}).get('task_id')
        st7 = wait_task(tid7, base='http://127.0.0.1:8098', timeout=240) if tid7 else {}
        check((st7 or {}).get('status') == 'failed', '工具链缺失时任务失败', (st7 or {}).get('status'))
        c7 = step(st7, 'compile_invoker') or {}
        d7 = c7.get('data') or {}
        check(c7.get('status') == 'failed', '编译步骤失败')
        check(d7.get('level') not in ('linked', 'artifacts'), '验证等级未伪造', d7.get('level'))
        check(not d7.get('artifacts'), '未生成构建产物')
        msg = str(d7.get('error') or '') + str(c7.get('output') or '')
        check(('工具链' in msg) or ('真实' in msg), '失败原因说明工具链缺失', msg[:160])
    finally:
        if proc_f:
            stop_server(proc_f, log_f)

    print('\n结果: %d 通过, %d 失败' % (passed, len(failed)))
    if failed:
        print('失败项:', failed)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
