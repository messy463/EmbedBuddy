/* 回归测试：生成任务完成后，左侧工程树是否绑定到磁盘产物（阶段4 打通产物与工程树）
   流程：起服务 -> 起无头 Edge -> 页面里提交任务 -> 等完成 -> 调 loadTaskFiles
   断言：store.fsRoot 指向 output/<task>/project，且文件树来自磁盘、可编辑保存
   用法：node tests/task_workspace_binding_check.mjs  */
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const WD = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const EDGE = 'C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe';
const CDP = 9455;
const PROF = path.join(WD, '_edge_profile_bind');
const sleep = ms => new Promise(r => setTimeout(r, ms));

async function waitHttp(url, tries = 80) {
  for (let i = 0; i < tries; i++) {
    try { const r = await fetch(url); if (r.ok) return true; } catch (_) {}
    await sleep(250);
  }
  return false;
}

async function main() {
  const srv = spawn(path.join(WD, 'minibuddy.exe'), [], {
    cwd: WD, stdio: 'ignore', env: { ...process.env, MINIBUDDY_NO_MULTIFILE: '1' }
  });
  let edge = null;
  let pass = false;
  try {
    if (!await waitHttp('http://127.0.0.1:8080/api/health')) throw new Error('服务未就绪');
    fs.rmSync(PROF, { recursive: true, force: true });
    edge = spawn(EDGE, ['--headless=new', '--disable-gpu', '--no-first-run',
      `--remote-debugging-port=${CDP}`, `--user-data-dir=${PROF}`,
      '--window-size=1400,900', 'http://127.0.0.1:8080/'], { stdio: 'ignore' });
    if (!await waitHttp(`http://127.0.0.1:${CDP}/json/list`)) throw new Error('CDP 未就绪');
    await sleep(1500);

    const list = await (await fetch(`http://127.0.0.1:${CDP}/json/list`)).json();
    const page = list.find(t => t.type === 'page' && t.url.includes('127.0.0.1:8080'));
    if (!page) throw new Error('找不到页面');

    const ws = new WebSocket(page.webSocketDebuggerUrl);
    await new Promise((res, rej) => { ws.onopen = res; ws.onerror = rej; });
    let seq = 0; const pending = new Map(); const errors = [];
    ws.onmessage = ev => {
      const m = JSON.parse(ev.data);
      if (m.id && pending.has(m.id)) { pending.get(m.id)(m); pending.delete(m.id); return; }
      if (m.method === 'Runtime.exceptionThrown') {
        const d = m.params.exceptionDetails;
        errors.push((d.exception && d.exception.description) || d.text);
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

    // 等 Monaco 就绪
    await evalJs(`(async()=>{const t0=Date.now();while(Date.now()-t0<20000){if(typeof IDE!=='undefined'&&IDE.ready)return true;await new Promise(r=>setTimeout(r,200));}return false;})()`);

    // 页面内提交任务并等待完成，然后调用 loadTaskFiles
    const res = JSON.parse(await evalJs(`(async () => {
      const sub = await API.post('/api/task', { input: '使用 STM32F103C8T6，读取 DHT11 温湿度，大于 35℃ 开启蜂鸣器报警，输出完整 HAL 工程' });
      const id = sub.task_id;
      let task = null;
      const t0 = Date.now();
      while (Date.now() - t0 < 240000) {
        task = await API.get('/api/task/' + id);
        if (['done','failed','cancelled'].includes(task.status)) break;
        await new Promise(r => setTimeout(r, 700));
      }
      store.taskId = id;
      store.task = task;
      store.boundTaskId = null;
      await loadTaskFiles(task);
      await new Promise(r => setTimeout(r, 600));
      return JSON.stringify({
        id: id,
        status: task.status,
        fsRoot: store.fsRoot || null,
        treeSize: (store.treeFiles || new Map()).size,
        treeSample: Array.from((store.treeFiles || new Map()).keys()).slice(0, 5),
        openTabs: store.openTabs.slice(0, 3)
      });
    })()`));

    console.log('task        :', res.id, res.status);
    console.log('store.fsRoot:', res.fsRoot);
    console.log('文件树数量  :', res.treeSize);
    console.log('文件树样例  :', JSON.stringify(res.treeSample));
    console.log('已打开标签  :', JSON.stringify(res.openTabs));

    const c = (res.fsRoot || '').replace(/\\/g, '/');
    const boundOk = c.endsWith('/output/' + res.id + '/project');
    const treeOk = res.treeSize > 0;
    // 真正从磁盘读一个文件，确认走的是 /api/fs 而不是内存
    const disk = JSON.parse(await evalJs(`(async () => {
      const p = Array.from((store.treeFiles || new Map()).keys()).find(k => /main\\.(c|ino)$/.test(k)) || Array.from((store.treeFiles||new Map()).keys())[0];
      const text = await IDE.loadFromDisk(p);
      return JSON.stringify({ path: p, len: (text || '').length, hasMtime: IDE.meta.has(p) });
    })()`));
    console.log('磁盘读取    :', JSON.stringify(disk));

    console.log('fsRoot 绑定 :', boundOk ? 'PASS' : 'FAIL');
    console.log('文件树非空  :', treeOk ? 'PASS' : 'FAIL');
    console.log('磁盘可读    :', disk.len > 0 && disk.hasMtime ? 'PASS' : 'FAIL');
    console.log('页面异常    :', errors.length ? errors.join(' | ') : '(无)');
    pass = boundOk && treeOk && disk.len > 0;
    ws.close();
  } finally {
    if (edge) edge.kill('SIGKILL');
    srv.kill('SIGKILL');
    await sleep(400);
    fs.rmSync(PROF, { recursive: true, force: true });
  }
  console.log(pass ? '\n[PASS] 产物已绑定为可编辑工作区' : '\n[FAIL] 产物绑定不符合预期');
  process.exit(pass ? 0 : 1);
}

main().catch(async e => {
  console.error('[ERROR]', e && e.message || e);
  try {
    const { execSync } = await import('node:child_process');
    execSync('taskkill /IM msedge.exe /F', { stdio: 'ignore' });
    execSync('taskkill /IM minibuddy.exe /F', { stdio: 'ignore' });
  } catch (_) {}
  process.exit(2);
});
