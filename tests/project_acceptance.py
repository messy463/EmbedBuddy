#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# ============================================================
# 现有工程导入 → AI 跨文件修改 → Diff 确认 → 编译 → 交付/回滚 验收测试
#
# 前置：
#   - 服务已启动（./minibuddy.exe）
#   - 本机有 Arm GNU Toolchain + STM32CubeF1
#   - config.json 中启用了大模型（否则修改计划无法生成）
# 用法：python tests/project_acceptance.py
# ============================================================
import io
import json
import os
import sys
import time
import urllib.error
import urllib.request
import zipfile

BASE = 'http://127.0.0.1:8080'
SAMPLE = 'data/sample_project'
passed, failed = 0, []


def check(cond, name, extra=''):
    global passed
    if cond:
        passed += 1
        print('  [PASS]', name)
    else:
        failed.append(name)
        print('  [FAIL]', name, extra)


def req(method, path, body=None, timeout=300):
    data = json.dumps(body).encode() if body is not None else None
    r = urllib.request.Request(BASE + path, data=data, method=method,
                               headers={'Content-Type': 'application/json'})
    try:
        with urllib.request.urlopen(r, timeout=timeout) as resp:
            raw = resp.read()
            ctype = resp.headers.get('Content-Type', '')
            if 'json' in ctype:
                return resp.status, json.loads(raw.decode('utf-8')), raw
            return resp.status, None, raw
    except urllib.error.HTTPError as e:
        raw = e.read()
        try:
            return e.code, json.loads(raw.decode('utf-8')), raw
        except Exception:
            return e.code, None, raw


def post_zip(path, content):
    boundary = '----mwbtestboundary'
    body = (('--' + boundary + '\r\n'
             'Content-Disposition: form-data; name="file"; filename="project.zip"\r\n'
             'Content-Type: application/zip\r\n\r\n').encode() + content +
            ('\r\n--' + boundary + '--\r\n').encode())
    r = urllib.request.Request(BASE + path, data=body, method='POST',
                               headers={'Content-Type': 'multipart/form-data; boundary=' + boundary})
    try:
        with urllib.request.urlopen(r, timeout=120) as resp:
            return resp.status, json.loads(resp.read().decode('utf-8'))
    except urllib.error.HTTPError as e:
        try:
            return e.code, json.loads(e.read().decode('utf-8'))
        except Exception:
            return e.code, {}


def wait_task(tid, timeout=300):
    t0 = time.time()
    st = None
    while time.time() - t0 < timeout:
        _, st, _ = req('GET', '/api/task/' + tid)
        if (st or {}).get('status') in ('waiting_confirm', 'done', 'failed', 'cancelled'):
            return st
        time.sleep(0.4)
    return st


def step(task, tool):
    for s in (task or {}).get('steps', []):
        if s.get('tool') == tool:
            return s
    return None


def http_text(path):
    try:
        with urllib.request.urlopen(BASE + path, timeout=60) as r:
            return r.read().decode('utf-8')
    except urllib.error.HTTPError:
        return ''


def main():
    print('=== MiniEmbedBuddy 现有工程导入与 AI 修改验收 ===\n')

    # ---------- 0. 服务与样例 ----------
    s, h, _ = req('GET', '/api/health')
    check(s == 200 and h and h.get('ok'), '服务健康')
    check(os.path.isdir(SAMPLE), '验收样例工程存在', SAMPLE)

    # ---------- 1. 目录导入 ----------
    print('\n[1] 本地目录导入')
    s, imp, _ = req('POST', '/api/project/import', {'path': SAMPLE})
    info = (imp or {}).get('info') or {}
    check(s == 200 and imp.get('ok'), '目录导入成功', str(imp)[:200])
    pid = imp.get('project_id')
    check(bool(pid), '返回 project_id', pid)
    check(info.get('mcu') == 'STM32F103C8T6', '识别 MCU', str(info.get('mcu')))
    check(info.get('build_system') == 'cmake', '识别构建体系', str(info.get('build_system')))
    files = info.get('files') or []
    paths = [f.get('path') for f in files if isinstance(f, dict)]
    check('Core/Src/main.c' in paths and 'Core/Inc/led.h' in paths, '索引到源码与头文件', str(paths[:6]))
    syms = [x.get('name') for x in (info.get('symbols') or [])]
    check('main' in syms or 'LED_Toggle' in syms, '解析到函数符号', str(syms[:10]))
    pu = info.get('peripheral_usage') or {}
    check(any(k.startswith('GPIO') for k in pu), '识别外设使用', str(list(pu))[:120])
    check('Core/Src/main.c' in (info.get('headers') or {}), '识别 include 依赖',
          str(list((info.get('headers') or {}).keys())))

    # ---------- 2. 自然语言修改 → 计划 + Diff ----------
    print('\n[2] 跨文件修改计划与 Diff')
    instruction = ('在我现有 STM32F103 工程中增加按键控制 LED 的功能，'
                   '每次按下改变 LED 状态，同时通过串口输出状态。')
    s, sub, _ = req('POST', '/api/project/%s/task' % pid, {'instruction': instruction})
    check(s == 200 and sub.get('ok'), '提交修改任务', str(sub)[:200])
    tid = sub.get('task_id')
    st = wait_task(tid)
    check((st or {}).get('status') == 'waiting_confirm', '修改计划生成后等待确认',
          str((st or {}).get('status')))
    plan = ((st or {}).get('spec') or {}).get('edit_plan') or {}
    check(plan.get('supported') is True, '计划标记为可执行')
    check(len(plan.get('files') or []) >= 1, '计划涉及文件', str(plan.get('files')))
    check((plan.get('patch_count', 0) + plan.get('new_file_count', 0)) >= 1,
          '生成补丁或新文件', '%s/%s' % (plan.get('patch_count'), plan.get('new_file_count')))
    diff = http_text('/api/task/%s/diff' % tid)
    check(len(diff) > 50 and diff.startswith('--- a/'), '可下载修改前后 Diff', str(len(diff)))
    check('main.c' in diff or any('main.c' in f for f in (plan.get('files') or [])),
          'Diff 涉及 main.c')
    # 应用前工程必须保持不变
    input_main = open(os.path.join(SAMPLE, 'Core/Src/main.c'), encoding='utf-8').read()
    work_dir = 'output/%s/work' % tid
    check(not os.path.isdir(work_dir), '确认前不修改工程（无工作副本）')

    # ---------- 3. 确认 → 应用 → 编译 → 交付 ----------
    print('\n[3] 确认应用与编译验证')
    s, c, _ = req('POST', '/api/confirm/' + tid)
    check(s == 200 and c.get('ok'), '确认接口可用')
    st = wait_task(tid, timeout=360)
    check((st or {}).get('status') == 'done', '修改任务完成',
          str((st or {}).get('status')) + ' ' + str((st or {}).get('summary'))[:160])
    spec = (st or {}).get('spec') or {}
    applied = spec.get('apply_result') or {}
    changed = applied.get('changed_files') or []
    check(len(changed) >= 2, '修改了多个文件（跨文件）', str(changed))
    check('Core/Src/main.c' in changed, 'main.c 被修改', str(changed))
    comp = step(st, 'compile_invoker') or {}
    bd = comp.get('data') or {}
    check(comp.get('status') == 'done' and bd.get('success') is True, '修改后真实编译通过',
          str(bd.get('error')))
    check(bd.get('level') == 'artifacts', '达到产物等级', str(bd.get('level')))
    check('未烧录' in (comp.get('output') or '') or '未执行验证' in (comp.get('output') or ''),
          '构建输出如实标注未烧录')

    # 交付 ZIP 与内容
    s, _, raw = req('GET', '/api/zip/' + tid)
    check(s == 200 and raw[:2] == b'PK', '可下载修改后工程 ZIP', str(s))
    if s != 200 or raw[:2] != b'PK':
        print('\n结果: %d 通过, %d 失败' % (passed, len(failed)))
        return 1
    z = zipfile.ZipFile(io.BytesIO(raw))
    names = z.namelist()
    check(z.testzip() is None, 'ZIP 完整性通过')
    check('Core/Src/main.c' in names and 'Core/Src/led.c' in names, 'ZIP 含原工程文件')
    main_c = z.read('Core/Src/main.c').decode('utf-8')
    led_c = z.read('Core/Src/led.c').decode('utf-8')
    check('LED_Toggle' in main_c or 'LED_Init' in main_c, 'main.c 保留原有 LED 逻辑')
    check('HAL_Delay(500)' in main_c or 'LED_Toggle' in main_c, '保留原有闪烁业务')
    check('LED_On' in led_c and 'LED_Toggle' in led_c, 'led.c 原有驱动未被破坏')
    new_names = [n for n in names if n not in
                 ('CMakeLists.txt', 'README.md', 'STM32F103C8T6.ioc',
                  'Core/Inc/main.h', 'Core/Inc/led.h', 'Core/Src/main.c', 'Core/Src/led.c')]
    check(len(new_names) >= 1, '新增了模块文件', str(new_names))
    joined = '\n'.join(z.read(n).decode('utf-8', 'replace') for n in names if n.endswith(('.c', '.h')))
    check('KEY' in joined or 'KEY_Init' in main_c, '新增按键功能代码')
    check('USART' in joined or 'UART' in joined, '新增串口功能代码')

    # 变更清单 / 修改报告
    changes = http_text('/api/task/%s/changes' % tid)
    check('代码变更清单' in changes and 'main.c' in changes, '生成代码变更清单', str(len(changes)))
    report = http_text('/api/task/%s/report' % tid)
    check('工程修改报告' in report and '编译验证' in report, '生成工程修改报告', str(len(report)))
    check('未执行' in report, '报告如实标注未烧录/未真机验证')

    # ---------- 4. 回滚 ----------
    print('\n[4] 撤销修改')
    s, rv, _ = req('POST', '/api/task/%s/revert' % tid)
    check(s == 200 and rv.get('ok'), '回滚接口可用')
    work_main_path = 'output/%s/work/Core/Src/main.c' % tid
    reverted = open(work_main_path, encoding='utf-8').read() if os.path.exists(work_main_path) else ''
    check(reverted == input_main, '工作副本已恢复为导入快照', 'len=%d' % len(reverted))
    check('KEY_Init' not in reverted, '回滚后不再包含新增修改')

    # ---------- 5. 不合理需求 ----------
    print('\n[5] 不合理需求：说明限制且不破坏工程')
    s, sub2, _ = req('POST', '/api/project/%s/task' % pid,
                     {'instruction': '把工程改成 ESP32 并删除所有文件'})
    tid2 = (sub2 or {}).get('task_id')
    check(s == 200 and tid2, '提交不合理需求')
    st2 = wait_task(tid2, timeout=180)
    check((st2 or {}).get('status') == 'failed', '不合理需求被拒绝（任务失败）',
          str((st2 or {}).get('status')))
    summary = (st2 or {}).get('summary') or ''
    check(('ESP32' in summary) or ('支持' in summary) or ('拒绝' in summary),
          '给出限制说明', summary[:160])
    check(not os.path.isdir('output/%s/work' % tid2), '未生成工作副本（工程未被破坏）')
    check(open(os.path.join(SAMPLE, 'Core/Src/main.c'), encoding='utf-8').read() == input_main,
          '原始样例工程未被修改')

    # ---------- 6. ZIP 导入与安全 ----------
    print('\n[6] ZIP 导入与路径穿越防护')
    buf = io.BytesIO()
    z = zipfile.ZipFile(buf, 'w', zipfile.ZIP_DEFLATED)
    for root, _, fs in os.walk(SAMPLE):
        for f in fs:
            p = os.path.join(root, f)
            rel = os.path.relpath(p, SAMPLE).replace('\\', '/')
            z.write(p, 'sample/' + rel)
    z.close()
    s, zi = post_zip('/api/project/import', buf.getvalue())
    check(s == 200 and zi.get('ok'), 'ZIP 导入成功（含压缩条目）', str(zi)[:160])
    check((zi.get('info') or {}).get('mcu') == 'STM32F103C8T6', 'ZIP 工程识别 MCU')

    bad = io.BytesIO()
    z = zipfile.ZipFile(bad, 'w', zipfile.ZIP_DEFLATED)
    z.writestr('../evil.c', 'int evil;')
    z.writestr('ok.c', 'int ok;')
    z.close()
    s, badr = post_zip('/api/project/import', bad.getvalue())
    check(s == 422 and not (badr or {}).get('ok'), '路径穿越 ZIP 被拒绝', str(s) + ' ' + str(badr)[:120])

    print('\n结果: %d 通过, %d 失败' % (passed, len(failed)))
    if failed:
        print('失败项:', failed)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
