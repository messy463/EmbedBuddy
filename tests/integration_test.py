#!/usr/bin/env python3
# MiniEmbedBuddy 集成测试 / 异常测试
# 用法：先启动服务（./minibuddy.exe），再运行 python tests/integration_test.py
import urllib.request, urllib.error, json, time, sys

BASE = 'http://localhost:8080'
passed, failed = 0, []

def req(method, path, body=None):
    data = json.dumps(body).encode() if body is not None else None
    r = urllib.request.Request(BASE + path, data=data, method=method,
                               headers={'Content-Type': 'application/json'})
    try:
        with urllib.request.urlopen(r, timeout=60) as resp:
            return resp.status, json.loads(resp.read().decode())
    except urllib.error.HTTPError as e:
        try: return e.code, json.loads(e.read().decode())
        except: return e.code, {}

def check(cond, name, extra=''):
    global passed
    if cond:
        passed += 1
        print('  [PASS]', name)
    else:
        failed.append(name)
        print('  [FAIL]', name, extra)

def submit_and_wait(inp, timeout=180):
    _, r = req('POST', '/api/task', {'input': inp})
    tid = r.get('task_id')
    if not tid: return None
    t0 = time.time()
    while time.time() - t0 < timeout:
        _, st = req('GET', '/api/task/' + tid)
        if st.get('status') in ('done', 'failed', 'cancelled'):
            return st
        time.sleep(0.4)
    return req('GET', '/api/task/' + tid)[1]

def main():
    print('=== MiniEmbedBuddy 集成测试 ===\n')

    # 1. 健康检查
    s, r = req('GET', '/api/health')
    check(s == 200 and r.get('ok'), '健康检查', str(r))

    # 2. 工具列表（应 12 个工具）
    s, r = req('GET', '/api/tools')
    check(s == 200 and len(r) >= 12, '工具列表含 12 个工具', str(len(r)) if isinstance(r, list) else '')

    # 3. 正常链路：LED 闪烁
    st = submit_and_wait('STM32F103C8T6 做一个 LED 闪烁，间隔 500ms')
    check(st and st.get('status') == 'done', '正常链路 LED 闪烁', str(st.get('status')))

    # 4. 验收用例：按键控制 LED
    st = submit_and_wait('为 STM32 设计一个按键控制 LED 的工程')
    feats = (st or {}).get('spec', {}).get('features', [])
    check(st and st.get('status') == 'done' and 'key' in feats and 'led' in feats,
          '验收用例：按键控制 LED', str(feats))

    # 5. 编译验证闭环（真实构建）
    compile_step = next((s for s in (st or {}).get('steps', []) if s['tool'] == 'compile_invoker'), None)
    cdata = (compile_step or {}).get('data') or {}
    check(compile_step and cdata.get('success'),
          '编译验证闭环通过', str(cdata.get('level') if cdata else ''))
    check(cdata.get('level') == 'artifacts' and cdata.get('real_build') is True,
          '真实交叉编译达到产物等级', str(cdata.get('level')))

    # 6. 空输入（应 400）
    s, _ = req('POST', '/api/task', {'input': '   '})
    check(s == 400, '空输入被拒绝(400)', str(s))

    # 7. 非法 JSON（应 400）
    data = b'not-json'
    rr = urllib.request.Request(BASE + '/api/task', data=data, method='POST',
                                headers={'Content-Type': 'application/json'})
    try:
        urllib.request.urlopen(rr, timeout=10); code = 200
    except urllib.error.HTTPError as e:
        code = e.code
    check(code == 400, '非法 JSON 被拒绝(400)', str(code))

    # 8. 未知平台（树莓派 → 降级默认 STM32）
    st = submit_and_wait('树莓派做一个 LED 点灯')
    check(st and st.get('status') == 'done' and st.get('mcu') == 'STM32F103C8T6',
          '未知平台降级到默认 STM32', str(st.get('mcu') if st else ''))

    # 9. 特殊字符输入
    st = submit_and_wait('测试 "引号" 和 <标签> 做一个LED')
    check(st and st.get('status') in ('done', 'failed'), '特殊字符不崩溃', str(st.get('status')))

    # 10. 危险操作 → 取消
    _, r = req('POST', '/api/task', {'input': '生成 STM32 点灯工程并烧录到板子'})
    tid = r.get('task_id')
    st = req('GET', '/api/task/' + tid)[1]
    check(st.get('status') == 'waiting_confirm', '危险操作进入等待确认', str(st.get('status')))
    if tid:
        _, cr = req('POST', '/api/cancel/' + tid)
        check(cr.get('ok') == True, '取消等待确认任务', str(cr))
        st = req('GET', '/api/task/' + tid)[1]
        check(st.get('status') == 'cancelled', '取消后状态为 cancelled', str(st.get('status')))

    # 11. 取消已完成任务（应失败）
    _, cr = req('POST', '/api/cancel/task_1')
    check(cr.get('ok') == False, '取消已完成任务被拒绝', str(cr))

    # 12. 调试诊断
    s, r = req('POST', '/api/debug', {'symptom': '串口输出乱码，波特率 115200'})
    check(s == 200 and r.get('ok'), '调试诊断正常', str(r.get('matched_fault') if isinstance(r, dict) else ''))

    print('\n结果: %d 通过, %d 失败' % (passed, len(failed)))
    if failed:
        print('失败项:', failed)
        sys.exit(1)

if __name__ == '__main__':
    main()
