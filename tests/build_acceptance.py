#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# ============================================================
# 构建验证验收测试（端到端，真实执行）
#   前置：服务已启动（./minibuddy.exe），本机装有 Arm GNU Toolchain + STM32CubeF1
#   用法：python tests/build_acceptance.py
#
# 覆盖验收标准：
#   A1 正确的 STM32 工程能真实编译成功，并产出 ELF/HEX/BIN/MAP
#   A2 构建结果、资源占用、验证等级如实上报（烧录/真机验证不得标记成功）
#   A3 前端依赖的构建接口（进度/报告/日志/产物下载）可用
#   A4 Arduino 等无真实工具链平台诚实降级为「仅语法检查」，不冒充真实构建
# ============================================================
import json
import sys
import time
import urllib.error
import urllib.request

BASE = 'http://127.0.0.1:8080'
passed, failed = 0, []


def check(cond, name, extra=''):
    global passed
    if cond:
        passed += 1
        print('  [PASS]', name)
    else:
        failed.append(name)
        print('  [FAIL]', name, extra)


def req(method, path, body=None, timeout=240):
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


def submit_and_wait(text, timeout=180):
    _, r, _ = req('POST', '/api/task', {'input': text})
    tid = (r or {}).get('task_id')
    if not tid:
        return None, None
    t0 = time.time()
    st = None
    while time.time() - t0 < timeout:
        _, st, _ = req('GET', '/api/task/' + tid)
        if (st or {}).get('status') in ('done', 'failed', 'cancelled'):
            return tid, st
        time.sleep(0.4)
    return tid, st


def compile_step(task):
    for s in (task or {}).get('steps', []):
        if s.get('tool') == 'compile_invoker':
            return s
    return None


def main():
    print('=== MiniEmbedBuddy 构建验证验收测试 ===\n')

    # ---- 0. 健康检查 + 工具链 ----
    s, r, _ = req('GET', '/api/health')
    check(s == 200 and r and r.get('ok'), '服务健康')
    s, tc, _ = req('GET', '/api/toolchain')
    arm = (tc or {}).get('arm_available')
    fw = (tc or {}).get('firmware', {})
    check(s == 200 and arm, '检测到 Arm GNU Toolchain', str((tc or {}).get('arm_gcc')))
    check(bool(fw.get('valid')), '检测到完整 STM32CubeF1 固件包', str(fw.get('missing')))
    if not arm or not fw.get('valid'):
        print('\n[SKIP] 缺少真实工具链/固件包，后续真实构建用例不执行')
        print('\n结果: %d 通过, %d 失败' % (passed, len(failed)))
        return 1 if failed else 0

    # ---- A1/A2. 正确 STM32 工程真实编译 ----
    print('\n[A1] STM32 工程真实编译')
    tid, st = submit_and_wait('STM32F103C8T6 做一个 LED 闪烁，间隔 500ms')
    check(tid is not None and st and st.get('status') == 'done', '任务执行成功',
          str((st or {}).get('status')) + ' ' + str((st or {}).get('summary')))
    cs = compile_step(st)
    data = (cs or {}).get('data', {})
    check(cs is not None and cs.get('status') == 'done', '编译步骤状态为 done')
    check(data.get('success') is True, '构建判定成功')
    check(data.get('level') == 'artifacts', '验证等级达到 artifacts', str(data.get('level')))
    check(data.get('level_label', '').find('真实构建') >= 0, '等级标签明确为真实构建')
    check(data.get('real_build') is True, '标记为真实交叉编译')
    arts = {a.get('name'): a.get('size', 0) for a in data.get('artifacts', [])}
    check(all(arts.get(n, 0) > 0 for n in ('fw.elf', 'fw.hex', 'fw.bin')), 'ELF/HEX/BIN 均非空', str(arts))

    ladder = data.get('verification', {}).get('ladder', [])
    lm = {x.get('key'): x for x in ladder}
    check(lm.get('compile', {}).get('done') is True, '验证阶梯：真实编译通过')
    check(lm.get('link', {}).get('done') is True, '验证阶梯：链接通过')
    check(lm.get('artifacts', {}).get('done') is True, '验证阶梯：产物生成')
    check(lm.get('flash', {}).get('done') is False, '验证阶梯：烧录未执行（不得标记成功）')
    check(lm.get('hardware', {}).get('done') is False, '验证阶梯：真机验证未执行（不得标记成功）')

    flash = data.get('flash', {})
    ram = data.get('ram', {})
    check(flash.get('used', 0) > 0 and flash.get('limit', 0) > 0, '读取 Flash 使用量', str(flash))
    check(ram.get('used', 0) > 0 and ram.get('limit', 0) > 0, '读取 RAM 使用量', str(ram))
    check('编译验证' in (st or {}).get('summary', ''), '任务摘要包含构建验证结论')

    # ---- A3. 构建接口 ----
    print('\n[A3] 构建接口与产物下载')
    s, bd, _ = req('GET', '/api/build/' + tid)
    check(s == 200 and bd and bd.get('report'), '构建报告接口可用')
    rep = (bd or {}).get('report') or {}
    check(rep.get('success') is True, '报告结论为成功')
    check((bd or {}).get('has_log') and (bd or {}).get('has_report'), '构建日志与验证报告可下载')
    s, _, raw = req('GET', '/api/build/%s/log' % tid)
    check(s == 200 and len(raw) > 500, '构建日志非空', str(len(raw)))
    s, _, raw = req('GET', '/api/build/%s/report' % tid)
    text = raw.decode('utf-8', 'replace')
    check(s == 200 and '烧录' in text and '未执行' in text, '报告中明确标注烧录未执行')
    for name in ('fw.elf', 'fw.hex', 'fw.bin', 'fw.map'):
        s, _, raw = req('GET', '/api/artifact/%s/%s' % (tid, name))
        check(s == 200 and len(raw) > 0, '产物可下载：' + name, str(s))
    s, _, _ = req('GET', '/api/artifact/%s/passwd' % tid)
    check(s == 404, '非白名单产物被拒绝', str(s))

    # 成品 ZIP 包含启动文件与链接脚本
    s, _, raw = req('GET', '/api/zip/' + tid)
    import io
    import zipfile
    z = zipfile.ZipFile(io.BytesIO(raw))
    names = z.namelist()
    check(z.testzip() is None, 'ZIP 完整性校验通过')
    check(any(n.endswith('startup_stm32f103xb.s') for n in names), 'ZIP 含启动文件', str(names))
    check(any(n.endswith('STM32F103XB_FLASH.ld') for n in names), 'ZIP 含链接脚本')

    # ---- A4. Arduino 诚实降级 ----
    print('\n[A4] 无真实工具链平台（Arduino）诚实降级')
    tid2, st2 = submit_and_wait('Arduino Uno，每隔 500ms 闪烁 LED')
    cs2 = compile_step(st2)
    d2 = (cs2 or {}).get('data', {})
    check((st2 or {}).get('status') == 'done', 'Arduino 任务执行成功')
    check(d2.get('level') == 'syntax', '验证等级为 syntax（未冒充真实构建）', str(d2.get('level')))
    check(d2.get('real_build') is False, '标记为非真实构建')
    check('未真实' in (d2.get('level_label') or ''), '等级标签明确说明未真实编译',
          str(d2.get('level_label')))

    print('\n结果: %d 通过, %d 失败' % (passed, len(failed)))
    if failed:
        print('失败项:', failed)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
