#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# ============================================================
# MiniEmbedBuddy 环境自检：运行前先跑这个脚本定位“为什么跑不起来”
# 用法：python check_env.py
# ============================================================
import json
import os
import socket
import sys
import urllib.error
import urllib.request

ROOT = os.path.dirname(os.path.abspath(__file__))
ok_count = 0
warn_count = 0
fail_count = 0


def report(level, name, detail, fix=''):
    global ok_count, warn_count, fail_count
    icon = {'ok': '[OK]  ', 'warn': '[WARN]', 'fail': '[FAIL]'}[level]
    print('%s %-34s %s' % (icon, name, detail))
    if fix and level != 'ok':
        print('        → ' + fix)
    if level == 'ok':
        ok_count += 1
    elif level == 'warn':
        warn_count += 1
    else:
        fail_count += 1


def read_config():
    path = os.path.join(ROOT, 'config.json')
    if not os.path.exists(path):
        return None
    try:
        return json.load(open(path, encoding='utf-8'))
    except Exception:
        return {}


def get_url(port, path, timeout=3):
    with urllib.request.urlopen('http://127.0.0.1:%d%s' % (port, path), timeout=timeout) as r:
        return r.status, r.read()


def main():
    print('=== 嵌入式单片机工程辅助Agent 环境自检 ===\n')

    # 1. 平台与目录
    if os.name == 'nt':
        report('ok', '操作系统', 'Windows')
    else:
        report('fail', '操作系统', '仅支持 Windows（WinHTTP/CreateProcessW）',
               '请在 Windows 10/11 上运行')
    report('ok', '项目目录', ROOT)

    # 2. 关键文件
    exe = os.path.join(ROOT, 'minibuddy.exe')
    if os.path.exists(exe):
        report('ok', 'minibuddy.exe', '%.1f MB' % (os.path.getsize(exe) / 1024 / 1024))
    else:
        report('fail', 'minibuddy.exe', '未找到', '在项目根目录执行：bash build.sh')

    front = os.path.join(ROOT, 'frontend', 'index.html')
    static_ok = all(os.path.exists(os.path.join(ROOT, 'frontend', p))
                    for p in ('styles.css', 'js/app.js', 'js/core.js'))
    report('ok' if (os.path.exists(front) and static_ok) else 'fail',
           '前端文件', 'index.html + styles.css + js/',
           '不要只复制 exe；请保留完整 frontend 目录')

    cfg = read_config()
    if cfg is None:
        report('warn', 'config.json', '不存在（生成任务可用规则引擎）',
               'copy config.example.json config.json；改工程需要填写 llm.api_key')
    else:
        report('ok', 'config.json', '存在')
        llm = (cfg or {}).get('llm', {})
        if llm.get('enabled') and str(llm.get('api_key', '')).strip():
            report('ok', 'LLM API Key', '已配置（%s）' % llm.get('model', 'unknown'))
        elif os.environ.get('MINIBUDDY_LLM_API_KEY'):
            report('ok', 'LLM API Key', '来自环境变量 MINIBUDDY_LLM_API_KEY')
        else:
            report('warn', 'LLM API Key', '未配置',
                   '生成任务可用；改工程/AI修复/讲解需要 Key。在 Studio「API」或 config.json 配置')

    port = int((cfg or {}).get('port', 8080) or 8080)

    # 3. 服务是否在运行
    running = False
    try:
        status, body = get_url(port, '/api/health')
        data = json.loads(body.decode('utf-8'))
        running = status == 200 and data.get('ok')
        report('ok', '服务运行中', '端口 %d，cwd=%s' % (port, data.get('cwd', '?')))
    except Exception:
        report('fail', '服务未启动', '端口 %d 无响应' % port,
               '双击 start.bat，或在项目根目录运行 minibuddy.exe')

    if running:
        try:
            status, body = get_url(port, '/')
            html = body.decode('utf-8', 'replace')
            report('ok' if (status == 200 and '嵌入式单片机工程辅助Agent' in html) else 'fail',
                   'Studio 首页', 'HTTP %d，%d 字节' % (status, len(body)),
                   '确认 frontend 目录完整，并通过 http://localhost:%d 访问' % port)
        except Exception as e:
            report('fail', 'Studio 首页', str(e), '检查端口/防火墙')
        try:
            status, body = get_url(port, '/static/js/app.js')
            report('ok' if status == 200 else 'fail', '静态资源', 'HTTP %d' % status,
                   'frontend/js 目录缺失或损坏')
        except Exception as e:
            report('fail', '静态资源', str(e), '检查 frontend/js 目录')
        try:
            status, body = get_url(port, '/api/tools')
            n = len(json.loads(body.decode('utf-8')))
            report('ok' if n >= 16 else 'fail', '工具注册', '%d 个' % n, '服务版本过旧，请重新编译')
        except Exception as e:
            report('fail', '工具注册', str(e), '服务异常')
        try:
            status, body = get_url(port, '/api/toolchain')
            tc = json.loads(body.decode('utf-8'))
            fw = tc.get('firmware') or {}
            fw_desc = fw.get('path') or fw.get('dir') or fw.get('hal_conf') or \
                ('已检测到' if fw.get('valid') else '未检测到')
            report('ok' if tc.get('arm_available') else 'fail',
                   'Arm GNU Toolchain', tc.get('arm_version', '未检测到')[:80],
                   '安装 STM32CubeCLT，或设置 MINIBUDDY_ARM_TOOLCHAIN 指向 bin 目录')
            report('ok' if fw.get('valid') else 'fail',
                   'STM32CubeF1 固件包', str(fw_desc)[:80],
                   '安装 STM32CubeF1 到 %%USERPROFILE%%\\STM32Cube\\Repository')
        except Exception as e:
            report('fail', '构建环境探测', str(e), '服务异常')

    # 4. 端口占用（未运行但被其它程序占用）
    if not running:
        s = socket.socket()
        s.settimeout(1)
        try:
            s.connect(('127.0.0.1', port))
            report('fail', '端口 %d' % port, '被其它程序占用', '关闭占用程序，或修改 config.json 的 port')
        except Exception:
            report('ok', '端口 %d' % port, '空闲')
        finally:
            s.close()

    # 5. 可选组件
    edge_paths = [
        r'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe',
        r'C:\Program Files\Microsoft\Edge\Application\msedge.exe',
    ]
    if any(os.path.exists(p) for p in edge_paths):
        report('ok', 'Microsoft Edge', '已安装（浏览器 E2E 可用）')
    else:
        report('warn', 'Microsoft Edge', '未找到', '仅影响 node tests/studio_e2e.mjs')
    try:
        import pypdf  # noqa: F401
        report('ok', 'pypdf', '已安装（PDF 解析可用）')
    except Exception:
        report('warn', 'pypdf', '未安装', '可选：python -m pip install pypdf（原理图助手）')

    # 6. output 可写
    try:
        os.makedirs(os.path.join(ROOT, 'output'), exist_ok=True)
        probe = os.path.join(ROOT, 'output', '_check_env.tmp')
        open(probe, 'w').write('ok')
        os.remove(probe)
        report('ok', 'output 可写', '任务产物目录正常')
    except Exception as e:
        report('fail', 'output 可写', str(e), '检查目录权限/杀毒软件')

    print('\n结果：%d 项正常，%d 项警告，%d 项失败' % (ok_count, warn_count, fail_count))
    if fail_count:
        print('请先按上面 [FAIL] 的提示修复；改工程/讲解还需要配置 API Key。')
        return 1
    print('环境基本正常。双击 start.bat，浏览器访问 http://localhost:%d' % port)
    return 0


if __name__ == '__main__':
    sys.exit(main())
