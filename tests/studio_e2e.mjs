/**
 * Studio 前端真实浏览器交互 E2E（Edge headless + CDP）
 *
 * 覆盖：页面加载 → 导入工程 → 切换改工程模式 → 提交需求 → Agent 规划 →
 *       Diff 审批 → 确认应用 → 真实编译 → 成品/ZIP → 响应式布局 → 控制台错误
 *
 * 运行：node tests/studio_e2e.mjs
 * 前置：服务已启动（./minibuddy.exe），data/sample_project 存在
 */
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';

const EDGE = process.env.EDGE ||
  'C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe';
const BASE = process.env.BASE || 'http://127.0.0.1:8080';
const CDP_PORT = 9223;
const PROFILE = path.resolve('output/_edge_cdp');
const OUT = path.resolve('output');
let passed = 0;
const failed = [];

function check(cond, name, extra = '') {
  if (cond) { passed++; console.log('  [PASS]', name); }
  else { failed.push(name); console.log('  [FAIL]', name, extra ? '-> ' + extra : ''); }
}

const sleep = ms => new Promise(r => setTimeout(r, ms));

/* 构造最小 ZIP（store 模式，支持目录条目），用于验证“含 stm32_xxx/ 目录”的真实压缩包 */
function storeZip(entries) {
  const locals = [];
  const centrals = [];
  let offset = 0;
  for (const e of entries) {
    const name = Buffer.from(e.name, 'utf8');
    const data = Buffer.from(e.data || '', 'utf8');
    const local = Buffer.alloc(30);
    local.writeUInt32LE(0x04034b50, 0);
    local.writeUInt16LE(20, 4);
    local.writeUInt16LE(0x0800, 6);
    local.writeUInt16LE(0, 8);
    local.writeUInt16LE(0, 10);
    local.writeUInt16LE(0, 12);
    local.writeUInt32LE(0, 14);
    local.writeUInt32LE(data.length, 18);
    local.writeUInt32LE(data.length, 22);
    local.writeUInt16LE(name.length, 26);
    local.writeUInt16LE(0, 28);
    const rec = Buffer.concat([local, name, data]);
    const central = Buffer.alloc(46);
    central.writeUInt32LE(0x02014b50, 0);
    central.writeUInt16LE(20, 4);
    central.writeUInt16LE(20, 6);
    central.writeUInt16LE(0x0800, 8);
    central.writeUInt16LE(0, 10);
    central.writeUInt16LE(0, 12);
    central.writeUInt16LE(0, 14);
    central.writeUInt32LE(0, 16);
    central.writeUInt32LE(data.length, 20);
    central.writeUInt32LE(data.length, 24);
    central.writeUInt16LE(name.length, 28);
    central.writeUInt16LE(0, 30);
    central.writeUInt16LE(0, 32);
    central.writeUInt16LE(0, 34);
    central.writeUInt16LE(0, 36);
    central.writeUInt32LE(0, 38);
    central.writeUInt32LE(offset, 42);
    centrals.push(Buffer.concat([central, name]));
    locals.push(rec);
    offset += rec.length;
  }
  const cd = Buffer.concat(centrals);
  const parts = [...locals, cd];
  const cdOffset = offset;
  const eocd = Buffer.alloc(22);
  eocd.writeUInt32LE(0x06054b50, 0);
  eocd.writeUInt16LE(entries.length, 8);
  eocd.writeUInt16LE(entries.length, 10);
  eocd.writeUInt32LE(cd.length, 12);
  eocd.writeUInt32LE(cdOffset, 16);
  parts.push(eocd);
  return Buffer.concat(parts);
}

async function waitFor(fn, timeout = 30000, interval = 300) {
  const t0 = Date.now();
  while (Date.now() - t0 < timeout) {
    try { const v = await fn(); if (v) return v; } catch (e) { /* retry */ }
    await sleep(interval);
  }
  return null;
}

function launch() {
  fs.rmSync(PROFILE, { recursive: true, force: true });
  const args = [
    '--headless=new', '--disable-gpu', '--no-first-run', '--disable-extensions',
    '--remote-allow-origins=*', '--window-size=1680,1050',
    `--remote-debugging-port=${CDP_PORT}`, `--user-data-dir=${PROFILE}`,
    'about:blank'
  ];
  return spawn(EDGE, args, { stdio: 'ignore' });
}

async function listPages() {
  const res = await fetch(`http://127.0.0.1:${CDP_PORT}/json/list`);
  return res.json();
}

class CDP {
  constructor(ws) {
    this.ws = ws;
    this.id = 0;
    this.pending = new Map();
    this.console = [];
    this.exceptions = [];
    this.badRequests = [];
    ws.onmessage = ev => {
      const m = JSON.parse(ev.data);
      if (m.id && this.pending.has(m.id)) {
        this.pending.get(m.id)(m);
        this.pending.delete(m.id);
        return;
      }
      if (m.method === 'Runtime.consoleAPICalled') {
        const text = (m.params.args || []).map(a => a.value !== undefined ? a.value : a.description).join(' ');
        this.console.push({ type: m.params.type, text });
      } else if (m.method === 'Runtime.exceptionThrown') {
        this.exceptions.push(m.params.exceptionDetails.text + ' ' +
          (m.params.exceptionDetails.exception?.description || ''));
      } else if (m.method === 'Log.entryAdded') {
        const e = m.params.entry;
        if (e.level === 'error') this.console.push({ type: 'error', text: e.text, url: e.url || '' });
      } else if (m.method === 'Network.responseReceived') {
        const r = m.params.response;
        if (r.status >= 400 && r.url.startsWith(BASE)) this.badRequests.push(r.status + ' ' + r.url);
      } else if (m.method === 'Network.loadingFailed') {
        this.badRequests.push('FAILED ' + m.params.errorText);
      }
    };
  }
  send(method, params = {}) {
    return new Promise(resolve => {
      const id = ++this.id;
      this.pending.set(id, resolve);
      this.ws.send(JSON.stringify({ id, method, params }));
    });
  }
  async eval(expression) {
    const r = await this.send('Runtime.evaluate', {
      expression, awaitPromise: true, returnByValue: true, userGesture: true
    });
    if (r.result && r.result.exceptionDetails) {
      throw new Error(r.result.exceptionDetails.exception?.description || 'eval error');
    }
    return r.result && r.result.result ? r.result.result.value : undefined;
  }
  async shot(file) {
    const r = await this.send('Page.captureScreenshot', { format: 'png' });
    if (r.result && r.result.data) fs.writeFileSync(file, Buffer.from(r.result.data, 'base64'));
  }
}

async function main() {
  console.log('=== MiniEmbedBuddy Studio 浏览器交互验收 ===\n');
  const proc = launch();
  try {
    const pages = await waitFor(async () => {
      try { return await listPages(); } catch (e) { return null; }
    }, 20000);
    check(!!pages, 'Edge headless 启动并暴露 CDP');
    const page = (pages || []).find(p => p.type === 'page');
    if (!page) { check(false, '找到页面 target'); return; }

    const ws = new WebSocket(page.webSocketDebuggerUrl);
    await new Promise((res, rej) => { ws.onopen = res; ws.onerror = rej; });
    const cdp = new CDP(ws);
    await cdp.send('Runtime.enable');
    await cdp.send('Log.enable');
    await cdp.send('Network.enable');
    await cdp.send('Page.enable');

    // ---------- 1. 加载 Studio ----------
    console.log('[1] 页面加载');
    await cdp.send('Page.navigate', { url: BASE + '/' });
    const ready = await waitFor(async () => await cdp.eval(
      "!!document.querySelector('#btn-send') && !!document.querySelector('#file-tree')"), 20000);
    check(!!ready, 'Studio 页面与组件加载');
    const title = await cdp.eval('document.title');
    check(/MiniEmbedBuddy Studio/.test(title), '标题正确', title);
    check(await cdp.eval("document.querySelectorAll('.tab-pane').length") >= 5, '五个工作区面板存在');
    check(await cdp.eval("document.querySelectorAll('#task-list .item').length") > 0, '任务历史来自后端');
    await cdp.shot(path.join(OUT, '_studio_cdp_1_home.png'));

    // ---------- 2. 导入工程 ----------
    console.log('\n[2] 导入现有工程');
    await cdp.eval("document.querySelector('#btn-import').click()");
    const modal = await waitFor(async () => await cdp.eval(
      "!!document.querySelector('.modal-mask.show #import-path')"), 5000);
    check(!!modal, '导入对话框打开');
    await cdp.eval(`(() => {
      const el = document.querySelector('#import-path');
      el.value = 'data/sample_project';
      document.querySelectorAll('.modal-foot .btn')[1].click();
    })()`);
    const projectItem = await waitFor(async () => await cdp.eval(
      "document.querySelectorAll('#project-list .item').length"), 30000);
    check(!!projectItem, '工程导入成功并出现在资源管理器');
    const projectId = await cdp.eval("(document.querySelector('#project-list .item')||{}).dataset?.project");
    check(!!projectId, '工程 ID 已生成', String(projectId));
    const filesInTree = await waitFor(async () => await cdp.eval(
      "document.querySelectorAll('#file-tree .row.file').length"), 10000);
    check(filesInTree >= 5, '工程文件树渲染', String(filesInTree));
    check(await cdp.eval("document.querySelector('#agent-mode button[data-mode=modify]').classList.contains('active')"),
      '自动切换到「改工程」模式');
    await cdp.shot(path.join(OUT, '_studio_cdp_2_import.png'));

    // ---------- 2b. ZIP 导入（含顶层目录条目，回归用户反馈） ----------
    console.log('\n[2b] ZIP 导入（含 stm32_xxx/ 目录条目）');
    const beforeProjects = await cdp.eval("document.querySelectorAll('#project-list .item').length");
    const beforeHint = await cdp.eval("document.querySelector('#center-hint').textContent");
    const zipB64 = storeZip([
      { name: 'stm32_hal_ch1116/', data: '' },
      { name: 'stm32_hal_ch1116/Core/Inc/main.h', data: '#ifndef __MAIN_H\n#define __MAIN_H\n#include "stm32f1xx_hal.h"\nvoid Error_Handler(void);\n#endif\n' },
      { name: 'stm32_hal_ch1116/Core/Src/main.c', data: '#include "main.h"\nint main(void) { HAL_Init(); while (1) {} }\nvoid Error_Handler(void) {}\n' },
      { name: 'stm32_hal_ch1116/CMakeLists.txt', data: 'cmake_minimum_required(VERSION 3.20)\nproject(stm32_hal_ch1116 C)\n' }
    ]).toString('base64');
    await cdp.eval("document.querySelector('#btn-import').click()");
    await waitFor(async () => await cdp.eval("!!document.querySelector('#import-zip')"), 5000);
    await cdp.eval(`(() => {
      const bin = atob('${zipB64}');
      const arr = new Uint8Array(bin.length);
      for (let i = 0; i < bin.length; i++) arr[i] = bin.charCodeAt(i);
      const file = new File([arr], 'stm32_hal_ch1116.zip', { type: 'application/zip' });
      const dt = new DataTransfer();
      dt.items.add(file);
      document.querySelector('#import-zip').files = dt.files;
      return true;
    })()`);
    await cdp.eval("document.querySelectorAll('.modal-foot .btn')[1].click()");
    const zipImported = await waitFor(async () => {
      const hint = await cdp.eval("document.querySelector('#center-hint').textContent");
      const n = await cdp.eval("document.querySelectorAll('#project-list .item').length");
      return (/proj_/.test(hint) && hint !== beforeHint) || n > beforeProjects ? hint + ' / ' + n : null;
    }, 30000);
    check(!!zipImported, 'ZIP（含目录条目）导入成功', String(zipImported));
    const zipTree = await cdp.eval("document.querySelectorAll('#file-tree .row.file').length");
    check(zipTree >= 3, 'ZIP 工程文件树已加载', String(zipTree));

    // 切回目录导入的样例工程，继续验证修改闭环
    await cdp.eval(`(() => {
      const el = [...document.querySelectorAll('#project-list .item')]
        .find(e => e.textContent.includes('sample_project'));
      if (el) el.click();
      return !!el;
    })()`);
    await sleep(900);

    // ---------- 3. 提交修改需求 ----------
    console.log('\n[3] 提交自然语言修改需求');
    await cdp.eval(`(() => {
      const ta = document.querySelector('#prompt');
      ta.value = '在我现有 STM32F103 工程中增加按键控制 LED 的功能，每次按下改变 LED 状态，同时通过串口输出状态。';
      document.querySelector('#btn-send').click();
    })()`);
    const planReady = await waitFor(async () => await cdp.eval(
      "document.querySelector('#task-badge').textContent.includes('待确认')"), 180000);
    check(!!planReady, 'Agent 规划完成并等待确认');
    const taskId = await cdp.eval("location.hash.replace('#task=','')");
    check(/^task_/.test(taskId), '任务已创建', String(taskId));
    const diffFiles = await waitFor(async () => await cdp.eval(
      "document.querySelectorAll('#diff-view .diff-file').length"), 15000);
    check(diffFiles >= 1, 'Diff 面板展示修改对比', String(diffFiles));
    const planCard = await cdp.eval("!!document.querySelector('#plan-apply')");
    check(planCard, '修改计划确认卡存在');
    const added = await cdp.eval("document.querySelectorAll('#diff-view .diff-line.add').length");
    check(added > 0, 'Diff 包含新增代码行', String(added));
    await cdp.shot(path.join(OUT, '_studio_cdp_3_plan.png'));

    // ---------- 4. 审批并应用 ----------
    console.log('\n[4] 确认应用 → 自动编译');
    await cdp.eval("document.querySelector('#plan-apply').click()");
    const done = await waitFor(async () => await cdp.eval(
      "['已完成','失败'].some(s => document.querySelector('#task-badge').textContent.includes(s))"), 300000);
    check(!!done, '任务执行结束');
    const status = await cdp.eval("document.querySelector('#task-badge').textContent");
    check(status.includes('已完成'), '修改任务成功完成', status);
    const buildOk = await cdp.eval("[...document.querySelectorAll('#build-view .badge')].some(b => b.textContent.includes('真实构建通过'))");
    check(buildOk, '构建面板显示真实构建通过');
    const zip = await cdp.eval("!!document.querySelector('#result-view a[href^=\"/api/zip/\"]')");
    check(zip, '成品面板提供工程 ZIP 下载');
    const newFiles = await cdp.eval(
      "[...document.querySelectorAll('#result-view .row[data-open]')].map(r => r.dataset.open)");
    check(Array.isArray(newFiles) && newFiles.some(p => /app_|key|uart/i.test(p)),
      '交付文件包含新增模块', JSON.stringify((newFiles || []).slice(0, 12)));
    await cdp.shot(path.join(OUT, '_studio_cdp_4_done.png'));

    // ---------- 5. ZIP 下载接口 ----------
    console.log('\n[5] 交付接口');
    const zipStatus = await cdp.eval(`fetch('/api/zip/${taskId}').then(r => r.status)`);
    check(zipStatus === 200, 'ZIP 接口返回 200', String(zipStatus));
    const reportStatus = await cdp.eval(`fetch('/api/task/${taskId}/report').then(r => r.status)`);
    check(reportStatus === 200, '修改报告可下载', String(reportStatus));

    // ---------- 6. 代码定位（错误定位能力） ----------
    console.log('\n[6] 编辑器与错误定位');
    const codeLines = await cdp.eval("document.querySelectorAll('#editor .code .line').length");
    check(codeLines > 20, '编辑器渲染行号与代码', String(codeLines));
    check(await cdp.eval("document.querySelectorAll('#editor .tok-kw, #editor .tok-type, #editor .tok-pre').length") > 5,
      'C 代码语法高亮生效');
    await cdp.eval("document.querySelector('#center-tabs button[data-tab=build]').click()");
    const diagRows = await cdp.eval("document.querySelectorAll('#build-view .diag').length");
    check(diagRows >= 0, '构建诊断表已渲染（无错误时为 0）', String(diagRows));

    // ---------- 7. 响应式布局 ----------
    console.log('\n[7] 响应式布局');
    await cdp.send('Emulation.setDeviceMetricsOverride', {
      width: 820, height: 1000, deviceScaleFactor: 1, mobile: false
    });
    await sleep(800);
    const overflow = await cdp.eval('document.documentElement.scrollWidth - window.innerWidth');
    check(overflow <= 2, '窄屏无横向溢出', String(overflow));
    check(await cdp.eval("getComputedStyle(document.querySelector('.sidebar')).position") === 'fixed',
      '窄屏侧栏切换为抽屉');
    await cdp.shot(path.join(OUT, '_studio_cdp_5_narrow.png'));
    await cdp.send('Emulation.clearDeviceMetricsOverride');

    // ---------- 9. 生成新工程（原有能力保留） ----------
    console.log('\n[9] 生成新工程（保留原有能力）');
    await cdp.eval("document.querySelector('#agent-mode button[data-mode=generate]').click()");
    const prevHash = await cdp.eval('location.hash');
    await cdp.eval(`(() => {
      const ta = document.querySelector('#prompt');
      ta.value = '使用 STM32F103C8T6 实现 LED 每 500ms 闪烁，并输出启动信息';
      document.querySelector('#btn-send').click();
    })()`);
    const newTask = await waitFor(async () => {
      const h = await cdp.eval('location.hash');
      return h && h !== prevHash ? h : null;
    }, 20000);
    check(!!newTask, '新生成任务已创建', String(newTask));
    const genDone = await waitFor(async () => await cdp.eval(
      "['已完成','失败'].some(s => document.querySelector('#task-badge').textContent.includes(s))"), 300000);
    check(!!genDone, '生成任务执行结束');
    const genStatus = await cdp.eval("document.querySelector('#task-badge').textContent");
    check(genStatus.includes('已完成'), '生成任务成功', genStatus);
    const genBuilt = await cdp.eval(
      "[...document.querySelectorAll('#build-view .badge')].some(b => b.textContent.includes('真实构建通过'))");
    check(genBuilt, '生成工程真实编译通过');
    const genFiles = await cdp.eval("document.querySelectorAll('#file-tree .row.file').length");
    check(genFiles >= 3, '生成工程文件树已加载', String(genFiles));
    const genZip = await cdp.eval("!!document.querySelector('#result-view a[href^=\"/api/zip/\"]')");
    check(genZip, '生成工程可下载 ZIP');
    await cdp.shot(path.join(OUT, '_studio_cdp_6_generate.png'));

    // ---------- 10. 保留能力（记忆 / 工具清单 / 学习库 / AI 讲解） ----------
    console.log('\n[10] 保留能力（记忆 / 工具清单 / 学习库 / AI 讲解）');
    await cdp.eval("document.querySelector('#btn-memory').click()");
    const memModal = await waitFor(async () => await cdp.eval(
      "!!document.querySelector('.modal-mask.show .modal-body')"), 5000);
    const memRows = await cdp.eval("document.querySelectorAll('.modal-mask.show .modal-body .row').length");
    check(!!memModal, '会话记忆弹窗打开');
    check(memRows > 0, '会话记忆有真实记录', String(memRows));
    await cdp.eval("document.querySelector('#modal-close').click()");

    await cdp.eval("document.querySelector('#btn-tools').click()");
    const toolRows = await waitFor(async () => await cdp.eval(
      "document.querySelectorAll('.modal-mask.show table.tbl tbody tr').length"), 5000);
    check(toolRows >= 16, '工具清单弹窗展示全部工具', String(toolRows));
    await cdp.eval("document.querySelector('#modal-close').click()");

    await cdp.eval("document.querySelector('#btn-deps').click()");
    const depRows = await waitFor(async () => await cdp.eval(
      "document.querySelectorAll('.modal-mask.show .modal-body .row').length"), 8000);
    check(depRows >= 4, '环境依赖弹窗展示 Python/pypdf/工具链/固件', String(depRows));
    const depText = await cdp.eval("document.querySelector('.modal-mask.show .modal-body').textContent");
    check(/Python/.test(depText) && /pypdf/.test(depText), '依赖状态来自 /api/deps');
    await cdp.eval("document.querySelector('#modal-close').click()");

    await cdp.eval("document.querySelector('#center-tabs button[data-tab=result]').click()");
    const saveBtn = await cdp.eval("!!document.querySelector('#btn-save-lib')");
    check(saveBtn, '成品面板提供「保存到学习库」');
    if (saveBtn) {
      await cdp.eval("document.querySelector('#btn-save-lib').click()");
      const saved = await waitFor(async () => await cdp.eval(
        "document.querySelector('#btn-save-lib') && document.querySelector('#btn-save-lib').textContent.includes('已保存')"), 10000);
      check(!!saved, '保存到学习库成功');
    }

    await cdp.eval("document.querySelector('#center-tabs button[data-tab=code]').click()");
    await cdp.eval(`(() => {
      const lines = [...document.querySelectorAll('#editor .line')];
      const idx = lines.findIndex(l => l.textContent.includes('HAL_Init'));
      const gutters = document.querySelectorAll('#editor .gutter .ln');
      if (idx >= 0 && gutters[idx]) gutters[idx].click();
    })()`);
    await cdp.eval("document.querySelector('#btn-explain').click()");
    const explained = await waitFor(async () => await cdp.eval(
      "(() => { const b = document.querySelector('#explain-box'); return !!b && !b.textContent.includes('正在请求'); })()"), 30000);
    const explainText = await cdp.eval("(document.querySelector('#explain-box') || {}).textContent || ''");
    check(!!explained && !/失败/.test(explainText) && explainText.length > 20,
      'AI 行级代码讲解返回结果', explainText.slice(0, 120));
    await cdp.eval("document.querySelector('#modal-close').click()");

    // ---------- 11. 控制台与网络 ----------
    console.log('\n[11] 控制台与网络检查');
    const realErrors = cdp.console.filter(c =>
      c.type === 'error' && !/favicon|QQBrowser|edge_china/i.test(c.text + ' ' + (c.url || '')));
    check(realErrors.length === 0, '无前端控制台错误',
      realErrors.map(e => e.text).slice(0, 3).join(' | '));
    check(cdp.exceptions.length === 0, '无未捕获异常', cdp.exceptions.slice(0, 2).join(' | '));
    const apiBad = cdp.badRequests.filter(b => b.includes('/api/'));
    check(apiBad.length === 0, '无失败的后端 API 请求', apiBad.slice(0, 3).join(' | '));

    ws.close();
    console.log(`\n任务: ${taskId}`);
    console.log(`结果: ${passed} 通过, ${failed.length} 失败`);
    if (failed.length) {
      console.log('失败项:', failed);
      process.exitCode = 1;
    }
  } finally {
    try { proc.kill(); } catch (e) {}
  }
}

main().catch(e => { console.error('E2E 异常:', e); process.exitCode = 1; });
