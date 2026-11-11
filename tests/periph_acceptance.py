#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# ============================================================
# 外设组件组合验收测试（端到端，真实编译）
#   前置：服务已启动（./minibuddy.exe），本机有 Arm GNU Toolchain + STM32CubeF1
#   用法：python tests/periph_acceptance.py
#
# 验收三个场景：
#   S1 GPIO 控制 LED 闪烁
#   S2 按键中断（EXTI）切换 LED 状态
#   S3 按键 + LED + USART1 状态输出组合工程
# 另含：组件库/平台能力接口、引脚唯一性、工程文件与 ZIP、构建产物、旧模板回归
# ============================================================
import io
import json
import sys
import time
import urllib.error
import urllib.request
import zipfile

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
            if 'json' in resp.headers.get('Content-Type', ''):
                return resp.status, json.loads(raw.decode('utf-8')), raw
            return resp.status, None, raw
    except urllib.error.HTTPError as e:
        raw = e.read()
        try:
            return e.code, json.loads(raw.decode('utf-8')), raw
        except Exception:
            return e.code, None, raw


def run_task(text, timeout=240):
    _, r, _ = req('POST', '/api/task', {'input': text})
    tid = (r or {}).get('task_id')
    if not tid:
        return None, None
    t0 = time.time()
    st = None
    while time.time() - t0 < timeout:
        _, st, _ = req('GET', '/api/task/' + tid)
        if (st or {}).get('status') in ('done', 'failed', 'cancelled'):
            break
        time.sleep(0.4)
    return tid, st


def step(task, tool):
    for s in (task or {}).get('steps', []):
        if s.get('tool') == tool:
            return s
    return None


def files_of(task):
    asm = step(task, 'project_assemble') or {}
    return {f['name']: f['content'] for f in (asm.get('files') or [])}


def main():
    print('=== MiniEmbedBuddy 外设组件组合验收测试 ===\n')

    # ---------- 0. 组件库 / 平台能力 ----------
    s, per, _ = req('GET', '/api/peripherals')
    comps = [c.get('id') for c in (per or {}).get('components', [])]
    check(s == 200, '组件库接口可用')
    for want in ('gpio_out', 'gpio_in', 'exti', 'usart', 'timer', 'pwm'):
        check(want in comps, '组件库包含 ' + want)
    cap = (per or {}).get('capabilities', {})
    check((per or {}).get('matched_platform') == 'stm32f1', 'STM32F103 匹配 stm32f1 平台')
    check(len(cap.get('pins', [])) >= 30, '平台能力表含引脚清单', str(len(cap.get('pins', []))))
    check(len(cap.get('usart', [])) == 3, '平台能力表含 3 个 USART')
    check((per or {}).get('platforms') and
          any(p.get('implemented') is False for p in per['platforms']),
          '预留 ESP32/NXP/TI 平台扩展位')

    # ---------- 场景定义 ----------
    scenarios = [
        dict(key='S1', text='GPIO 控制 LED 闪烁，间隔 500ms',
             logic='blink', comps=['gpio_out'],
             must=[]),
        dict(key='S2', text='使用 STM32F103 实现按键中断控制 LED，每次按下切换 LED 状态',
             logic='exti_toggle', comps=['gpio_out', 'gpio_in', 'exti'],
             must=['HAL_GPIO_EXTI_Callback', 'EXTI9_5_IRQHandler']),
        dict(key='S3', text='使用 STM32F103 实现按键控制 LED，每次按下切换 LED 状态，'
                            '并通过 USART1 输出当前状态。',
             logic='exti_toggle_report', comps=['gpio_out', 'gpio_in', 'exti', 'usart'],
             must=['USART1_IRQHandler', 'HAL_UART_RxCpltCallback', 'MWB_USART_Printf']),
    ]

    for sc in scenarios:
        print('\n[%s] %s' % (sc['key'], sc['text']))
        tid, st = run_task(sc['text'])
        status = (st or {}).get('status')
        check(tid is not None and status == 'done', sc['key'] + ' 任务执行成功',
              str(status) + ' ' + str((st or {}).get('summary')))
        if not st:
            continue
        spec = st.get('spec') or {}
        check(spec.get('mode') == 'component', sc['key'] + ' 走组件化组合路径',
              str(spec.get('mode')))
        check(spec.get('logic') == sc['logic'], sc['key'] + ' 逻辑类型正确',
              str(spec.get('logic')))
        got = [c.get('id') for c in spec.get('components', [])]
        check(got == sc['comps'], sc['key'] + ' 组件集合正确', str(got))

        # 引脚唯一性（EXTI 与 gpio_in 共用按键引脚属设计内复用）
        owners = {}
        dup = False
        for c in spec.get('components', []):
            if c.get('id') == 'exti':
                continue
            for k, v in (c.get('pins') or {}).items():
                if v in owners:
                    dup = True
                owners[v] = c.get('id')
        check(not dup, sc['key'] + ' 引脚无重复占用', json.dumps(owners, ensure_ascii=False))
        check(len(owners) >= 1, sc['key'] + ' 已分配引脚', json.dumps(owners, ensure_ascii=False))

        # 真实构建
        cs = step(st, 'compile_invoker') or {}
        d = cs.get('data') or {}
        check(cs.get('status') == 'done' and d.get('success') is True,
              sc['key'] + ' 真实构建通过', str(d.get('error')))
        check(d.get('level') == 'artifacts', sc['key'] + ' 达到产物等级', str(d.get('level')))
        check(d.get('real_build') is True, sc['key'] + ' 标记为真实交叉编译')
        check((d.get('flash') or {}).get('used', 0) > 0, sc['key'] + ' 读取到 Flash 占用')

        # 工程文件
        fs = files_of(st)
        for want in ('Core/Inc/mwb_config.h', 'Core/Inc/mwb_periph.h',
                     'Core/Src/mwb_periph.c', 'Core/Src/main.c', 'PROJECT.md'):
            check(want in fs, sc['key'] + ' 生成 ' + want)
        check('引脚分配' in fs.get('PROJECT.md', ''), sc['key'] + ' PROJECT.md 含引脚分配')
        src = fs.get('Core/Src/mwb_periph.c', '')
        for token in sc['must']:
            check(token in src, sc['key'] + ' 生成代码包含 ' + token)
        check('MWB_Periph_Init' in fs.get('Core/Src/main.c', ''),
              sc['key'] + ' main.c 调用统一初始化')
        check('MWB_LED_Toggle' in fs.get('Core/Src/main.c', ''),
              sc['key'] + ' 应用逻辑包含 LED 控制')

        # 配置说明（wiring）
        check('外设组件' in fs.get('wiring.md', ''), sc['key'] + ' wiring.md 含组件清单')

        # ZIP 与产物
        s2, _, raw = req('GET', '/api/zip/' + tid)
        z = zipfile.ZipFile(io.BytesIO(raw))
        names = z.namelist()
        check(z.testzip() is None, sc['key'] + ' ZIP 完整性通过')
        check(any(n.startswith('Core/Src/') for n in names), sc['key'] + ' ZIP 含 Core/Src')
        check('PROJECT.md' in names, sc['key'] + ' ZIP 含 PROJECT.md')
        s3, _, hexdata = req('GET', '/api/artifact/%s/fw.hex' % tid)
        check(s3 == 200 and len(hexdata) > 0, sc['key'] + ' 可下载 HEX 产物')
        s4, bd, _ = req('GET', '/api/build/' + tid)
        check(s4 == 200 and (bd or {}).get('report', {}).get('success') is True,
              sc['key'] + ' 构建报告结论为成功')

    # ---------- 旧模板回归（DHT11 仍走原生成器） ----------
    print('\n[R] 旧模板回归：DHT11 + 蜂鸣器')
    tid, st = run_task('使用 STM32F103C8T6，读取 DHT11 温湿度，大于 35℃ 开启蜂鸣器报警，'
                       '输出完整 HAL 工程，给出引脚接线说明')
    check((st or {}).get('status') == 'done', 'DHT11 任务执行成功',
          str((st or {}).get('status')))
    spec = (st or {}).get('spec') or {}
    check(spec.get('mode') != 'component', 'DHT11 仍走原有模板路径', str(spec.get('mode')))
    fs = files_of(st)
    check('src/dht11.c' in fs and 'src/main.c' in fs, 'DHT11 生成原有模板文件', str(list(fs)[:6]))
    d = (step(st, 'compile_invoker') or {}).get('data') or {}
    check(d.get('level') == 'artifacts', 'DHT11 真实构建达到产物等级', str(d.get('level')))

    print('\n结果: %d 通过, %d 失败' % (passed, len(failed)))
    if failed:
        print('失败项:', failed)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
