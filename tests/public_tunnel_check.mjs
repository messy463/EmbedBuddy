/* 验证公网隧道链接在真实浏览器里可用（页面加载 + 线上模式识别 + API 通） */
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';

const URL_ = process.argv[2] || 'https://sad-areas-speak.loca.lt';
const EDGE = 'C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe';
const WD = path.dirname(new URL(import.meta.url).pathname.replace(/^\//, ''));
const PROF = 'C:\\mwb_online\\_edge_public';
const CDP = 9477;
const sleep = ms => new Promise(r => setTimeout(r, ms));

async function waitHttp(url, tries = 60) {
  for (let i = 0; i < tries; i++) {
    try { const r = await fetch(url); if (r.ok) return true; } catch (_) {}
    await sleep(300);
  }
  return false;
}

let edge = null, pass = false, ws = null;
try {
  fs.rmSync(PROF, { recursive: true, force: true });
  edge = spawn(EDGE, ['--headless=new', '--disable-gpu', '--no-first-run',
    `--remote-debugging-port=${CDP}`, `--user-data-dir=${PROF}`,
    '--window-size=1400,900', URL_], { stdio: 'ignore' });
  if (!await waitHttp(`http://127.0.0.1:${CDP}/json/list`)) throw new Error('CDP 未就绪');
  await sleep(3000);

  const list = await (await fetch(`http://127.0.0.1:${CDP}/json/list`)).json();
  const wantHost = new URL(URL_).host;
  // 只挑真正打开了目标站点的标签页（Edge 首次运行可能额外开出同步/引导页）
  const page = list.find(t => t.type === 'page' && (t.url || '').includes(wantHost)) ||
               list.find(t => t.type === 'page' && /^https?:/.test(t.url || ''));
  if (!page) throw new Error('找不到目标页面: ' + JSON.stringify(list.map(t => t.url).slice(0, 5)));
  ws = new WebSocket(page.webSocketDebuggerUrl);
  await new Promise((res, rej) => { ws.onopen = res; ws.onerror = rej; });

  let seq = 0; const pending = new Map(); const errs = [];
  ws.onmessage = ev => {
    const m = JSON.parse(ev.data);
    if (m.id && pending.has(m.id)) { pending.get(m.id)(m); pending.delete(m.id); return; }
    if (m.method === 'Runtime.exceptionThrown') {
      const d = m.params.exceptionDetails;
      errs.push((d.exception && d.exception.description) || d.text);
    }
  };
  const send = (method, params = {}) => new Promise(res => {
    const id = ++seq; pending.set(id, res);
    ws.send(JSON.stringify({ id, method, params }));
  });
  const evalJs = async expr => {
    const r = await send('Runtime.evaluate', { expression: expr, awaitPromise: true, returnByValue: true });
    if (r.result && r.result.exceptionDetails)
      throw new Error('页面异常: ' + JSON.stringify(r.result.exceptionDetails.exception || {}));
    return r.result && r.result.result ? r.result.result.value : undefined;
  };
  await send('Runtime.enable');

  const res = JSON.parse(await evalJs(`(async () => {
    const t0 = Date.now();
    while (Date.now() - t0 < 25000) {
      if (typeof IDE !== 'undefined' && IDE.ready) break;
      await new Promise(r => setTimeout(r, 200));
    }
    const h = await fetch('/api/health').then(r => r.json()).catch(e => ({ err: String(e) }));
    const cfg = await fetch('/api/config').then(r => r.json()).catch(() => ({}));
    const fsStatus = await fetch('/api/fs/roots').then(r => r.status).catch(() => -1);
    return JSON.stringify({
      title: document.title,
      ideReady: typeof IDE !== 'undefined' && IDE.ready,
      onlineFlag: (typeof store !== 'undefined') ? store.online : null,
      cfgOnline: cfg.online === true,
      healthOk: h.ok === true,
      fsApiStatus: fsStatus,
      monacoDom: !!document.querySelector('.monaco-editor'),
      pill: (document.querySelector('#llm-status') || {}).textContent || ''
    });
  })()`));

  console.log(JSON.stringify(res, null, 2));
  console.log('页面异常:', errs.length ? errs.slice(0, 2).join(' | ').slice(0, 240) : '(无)');
  pass = res.ideReady && res.cfgOnline && res.onlineFlag === true && res.healthOk && res.fsApiStatus !== 200;
} finally {
  if (ws) try { ws.close(); } catch (_) {}
  if (edge) edge.kill('SIGKILL');
  await sleep(300);
  try { fs.rmSync(PROF, { recursive: true, force: true }); } catch (_) {}
}
console.log(pass ? '\n[PASS] 公网链接在真实浏览器里可用' : '\n[FAIL] 公网页面不可用');
process.exit(pass ? 0 : 1);
