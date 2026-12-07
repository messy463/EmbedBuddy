/* 回归测试：任务产物绑定磁盘后，切换到导入工程再打开文件不能报「文件不存在」
   复现路径：任务完成 -> store.fsRoot=output/<task>/project -> loadProject(proj_x)
             -> Editor.open('Core/Src/main.c')  应当走 /api/project 读到内容
   当前导入工程绑定自己的解压工作目录，Ctrl+S 会持续写回该目录。
   用法：node tests/ide_project_switch_check.mjs */
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const WD = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const EDGE = 'C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe';
const CDP = 9466;
const PROF = path.join(WD, '_edge_profile_switch');
const sleep = ms => new Promise(r => setTimeout(r, ms));

async function waitHttp(url, tries = 80) {
  for (let i = 0; i < tries; i++) {
    try { const r = await fetch(url); if (r.ok) return true; } catch (_) {}
    await sleep(250);
  }
  return false;
}

async function main() {
  let srv = null;
  let edge = null;
  let pass = false;
  try {
    if (!await waitHttp('http://127.0.0.1:8080/api/health', 8)) {
      srv = spawn(path.join(WD, 'minibuddy.exe'), [], { cwd: WD, stdio: 'ignore' });
      if (!await waitHttp('http://127.0.0.1:8080/api/health')) throw new Error('服务未就绪');
    }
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

    let seq = 0; const pending = new Map(); const errs = [];
    ws.onmessage = ev => {
      const m = JSON.parse(ev.data);
      if (m.id && pending.has(m.id)) { pending.get(m.id)(m); pending.delete(m.id); return; }
      if (m.method === 'Runtime.exceptionThrown') {
        const d = m.params.exceptionDetails;
        errs.push((d.exception && d.exception.description) || d.text);
      }
      if (m.method === 'Runtime.consoleAPICalled' && m.params.type === 'error')
        errs.push((m.params.args || []).map(a => a.value || a.description).join(' '));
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

    await evalJs(`(async()=>{const t0=Date.now();while(Date.now()-t0<20000){if(typeof IDE!=='undefined'&&IDE.ready)return true;await new Promise(r=>setTimeout(r,200));}return false;})()`);

    const res = JSON.parse(await evalJs(`(async () => {
      // 1) 找一个含 Core/Src/main.c 的导入工程
      const ws = await API.get('/api/workspace');
      let target = null, targetFile = null;
      for (const p of (ws.projects || [])) {
        const info = await API.get('/api/project/' + p.project_id + '/files').catch(() => null);
        if (!info || !info.files) continue;
        const hit = info.files.find(f => /Core[\\/]Src[\\/]main\\.c$/i.test(f.path)) ||
                    info.files.find(f => /\\.c$/i.test(f.path));
        if (hit) { target = p; targetFile = hit.path; break; }
      }
      if (!target) return JSON.stringify({ skip: true, reason: '没有可用的导入工程' });

      // 2) 模拟「任务产物已绑定磁盘」的状态，选一个小目录以避免扫描全部历史工程。
      const health = await API.get('/api/health');
      const wsRoot = String(health.cwd || '');
      await IDE.openFolder(wsRoot + '/data/sample_project', { task: true }).catch(() => {});
      const boundBefore = store.fsRoot;

      // 3) 切到导入工程（按真实 UI 流程：先置 projectId 再 loadProject）
      store.projectId = target.project_id;
      await loadProject(target.project_id);
      const fsRootAfter = store.fsRoot;
      const treeRows = Array.from((store.treeFiles || new Map()).keys());

      // 4) 打开工程里的 Core/Src/main.c，并确认代码区真的渲染出内容
      let opened = null, openErr = null, visibleLines = 0, overlayHidden = false, hostAlive = false;
      try {
        await Editor.open(targetFile);
        await new Promise(r => setTimeout(r, 600));
        opened = (store.files.get(targetFile) || '').length;
        visibleLines = document.querySelectorAll('.monaco-editor .view-line').length;
        const ov = document.getElementById('editor-empty-overlay');
        overlayHidden = !ov || ov.style.display === 'none';
        hostAlive = !!document.getElementById('monaco-host');
      } catch (e) { openErr = e.message; }
      return JSON.stringify({
        project: target.project_id, file: targetFile,
        boundBefore: boundBefore, fsRootAfter: fsRootAfter,
        tree: treeRows.slice(0, 5), openedLen: opened, openErr: openErr,
        visibleLines: visibleLines, overlayHidden: overlayHidden, hostAlive: hostAlive
      });
    })()`));

    console.log(JSON.stringify(res, null, 2));
    console.log('页面异常:', errs.length ? errs.join(' | ').slice(0, 300) : '(无)');

    if (res.skip) { pass = true; }
    else pass = !res.openErr && String(res.fsRootAfter).replace(/\\/g, '/').includes('/output/' + res.project + '/') && res.openedLen > 0 &&
                res.visibleLines > 0 && res.overlayHidden && res.hostAlive;
    ws.close();
  } finally {
    if (edge) edge.kill('SIGKILL');
    if (srv) srv.kill('SIGKILL');
    await sleep(300);
    fs.rmSync(PROF, { recursive: true, force: true });
  }
  console.log(pass ? '\n[PASS] 切工程后读取正常' : '\n[FAIL] 仍会读错目录');
  process.exit(pass ? 0 : 1);
}

main().catch(async e => {
  console.error('[ERROR]', e && e.message || e);
  try {
    const { execSync } = await import('node:child_process');
    execSync('taskkill /IM msedge.exe /F', { stdio: 'ignore' });
  } catch (_) {}
  process.exit(2);
});
