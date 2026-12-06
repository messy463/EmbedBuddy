/* 回归测试：用 CDP 驱动无头 Edge，验证 Monaco IDE 全链路
   1) Monaco 是否就绪（IDE.ready / .monaco-editor DOM）
   2) 打开真实本地文件夹 -> 左侧文件树
   3) 打开文件 -> Monaco 内容与语言
   4) 改内容 + Ctrl+S 保存 -> 磁盘文件真的变了
   用法：node tests/ide_e2e.mjs   （需要先编译出 minibuddy.exe）
   跑完自动清理，不修改项目源码。 */
import { spawn } from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const WD = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const EDGE = 'C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe';
const CDP = 9444;
const PROF = path.join(WD, '_edge_profile_ide');
const SCRATCH = path.join(WD, '_ide_scratch');

function sleep(ms) { return new Promise(r => setTimeout(r, ms)); }

async function waitHttp(url, tries = 60) {
  for (let i = 0; i < tries; i++) {
    try { const r = await fetch(url); if (r.ok) return true; } catch (_) {}
    await sleep(250);
  }
  return false;
}

function startServer() {
  return spawn(path.join(WD, 'minibuddy.exe'), [], { cwd: WD, stdio: 'ignore' });
}

async function main() {
  // 准备一个独立的临时目录，绝不碰项目源码
  fs.rmSync(SCRATCH, { recursive: true, force: true });
  fs.mkdirSync(path.join(SCRATCH, 'src'), { recursive: true });
  fs.writeFileSync(path.join(SCRATCH, 'src', 'hello.c'), 'int main(void) { return 0; }\n', 'utf8');

  const srv = startServer();
  if (!await waitHttp('http://127.0.0.1:8080/api/health')) throw new Error('服务未就绪');

  fs.rmSync(PROF, { recursive: true, force: true });
  const edge = spawn(EDGE, [
    '--headless=new', '--disable-gpu', '--no-first-run', '--no-default-browser-check',
    `--remote-debugging-port=${CDP}`, `--user-data-dir=${PROF}`,
    '--window-size=1400,900', 'http://127.0.0.1:8080/'
  ], { stdio: 'ignore' });

  const okList = await waitHttp(`http://127.0.0.1:${CDP}/json/list`);
  if (!okList) throw new Error('Edge CDP 未就绪');
  await sleep(1500);

  const list = await (await fetch(`http://127.0.0.1:${CDP}/json/list`)).json();
  const page = list.find(t => t.type === 'page' && t.url.includes('127.0.0.1:8080'));
  if (!page) throw new Error('找不到页面目标: ' + JSON.stringify(list.map(t => t.url)));

  const ws = new WebSocket(page.webSocketDebuggerUrl);
  await new Promise((res, rej) => { ws.onopen = res; ws.onerror = rej; });

  let seq = 0;
  const pending = new Map();
  const consoleErrors = [];
  ws.onmessage = ev => {
    const msg = JSON.parse(ev.data);
    if (msg.id && pending.has(msg.id)) { pending.get(msg.id)(msg); pending.delete(msg.id); return; }
    if (msg.method === 'Runtime.exceptionThrown') {
      const d = msg.params.exceptionDetails;
      consoleErrors.push((d.exception && d.exception.description) || d.text);
    }
  };
  const send = (method, params = {}) => new Promise(res => {
    const id = ++seq;
    pending.set(id, res);
    ws.send(JSON.stringify({ id, method, params }));
  });
  const evalJs = async (expression) => {
    const r = await send('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true });
    if (r.result && r.result.exceptionDetails) {
      throw new Error('页面异常: ' + JSON.stringify(r.result.exceptionDetails.exception || r.result.exceptionDetails));
    }
    return r.result && r.result.result ? r.result.result.value : undefined;
  };

  await send('Runtime.enable');
  await send('Page.enable');

  // 1) 等待 Monaco 就绪
  const boot = await evalJs(`(async () => {
    const t0 = Date.now();
    while (Date.now() - t0 < 20000) {
      if (typeof IDE !== 'undefined' && IDE.ready) break;
      await new Promise(r => setTimeout(r, 200));
    }
    return JSON.stringify({
      ideReady: typeof IDE !== 'undefined' && !!IDE.ready,
      hasMonaco: typeof window.monaco !== 'undefined',
      editorDom: !!document.querySelector('.monaco-editor'),
      host: !!document.querySelector('#monaco-host'),
      saveBtn: !!document.querySelector('#btn-save'),
      folderBtn: !!document.querySelector('#btn-open-folder')
    });
  })()`);
  const bootObj = JSON.parse(boot);

  // 2) 打开真实文件夹
  const dirLit = JSON.stringify(SCRATCH.replace(/\\/g, '/'));
  const tree = await evalJs(`(async () => {
    await IDE.openFolder(${dirLit});
    await new Promise(r => setTimeout(r, 400));
    return JSON.stringify({
      fsRoot: store.fsRoot || null,
      treeRows: Array.from(document.querySelectorAll('#file-tree .row.file')).map(r => r.dataset.path),
      mapped: Array.from(IDE.fileMap.keys())
    });
  })()`);
  const treeObj = JSON.parse(tree);

  // 3) 打开文件，读 Monaco 内容
  const opened = await evalJs(`(async () => {
    await Editor.open('src/hello.c');
    await new Promise(r => setTimeout(r, 300));
    const model = IDE.editor && IDE.editor.getModel();
    return JSON.stringify({
      active: store.activeFile,
      value: model ? model.getValue() : null,
      lang: model ? model.getLanguageId() : null,
      tabs: document.querySelectorAll('#file-tabs .ftab').length
    });
  })()`);
  const openedObj = JSON.parse(opened);

  // 4) 改内容并保存，验证磁盘
  const saved = await evalJs(`(async () => {
    IDE.editor.setValue('int main(void) {\\n    /* edited by IDE */\\n    return 42;\\n}\\n');
    await new Promise(r => setTimeout(r, 150));
    const dirtyBefore = IDE.dirty.size;
    await IDE.save();
    await new Promise(r => setTimeout(r, 400));
    return JSON.stringify({ dirtyBefore, dirtyAfter: IDE.dirty.size });
  })()`);
  const savedObj = JSON.parse(saved);

  const onDisk = fs.readFileSync(path.join(SCRATCH, 'src', 'hello.c'), 'utf8');

  console.log('=== 1) Monaco 启动 ===');
  console.log(JSON.stringify(bootObj, null, 2));
  console.log('=== 2) 打开文件夹 ===');
  console.log(JSON.stringify(treeObj, null, 2));
  console.log('=== 3) 打开文件 ===');
  console.log(JSON.stringify(openedObj, null, 2));
  console.log('=== 4) 编辑并保存 ===');
  console.log(JSON.stringify(savedObj, null, 2));
  console.log('=== 磁盘内容 ===');
  console.log(JSON.stringify(onDisk));
  console.log('=== 页面异常 ===');
  console.log(consoleErrors.length ? consoleErrors.join('\n') : '(无)');

  const pass =
    bootObj.ideReady && bootObj.editorDom &&
    treeObj.treeRows.includes('src/hello.c') &&
    openedObj.lang === 'c' && (openedObj.value || '').includes('int main') &&
    savedObj.dirtyAfter === 0 && onDisk.includes('edited by IDE');
  console.log(pass ? '\n[PASS] IDE 全链路通过' : '\n[FAIL] 见上方各项');

  ws.close();
  edge.kill('SIGKILL');
  srv.kill('SIGKILL');
  await sleep(500);
  fs.rmSync(PROF, { recursive: true, force: true });
  fs.rmSync(SCRATCH, { recursive: true, force: true });
  process.exit(pass ? 0 : 1);
}

main().catch(async e => {
  console.error('[ERROR]', e && e.stack || e);
  try {
    const { execSync } = await import('node:child_process');
    execSync('taskkill /IM msedge.exe /F', { stdio: 'ignore' });
    execSync('taskkill /IM minibuddy.exe /F', { stdio: 'ignore' });
  } catch (_) {}
  process.exit(2);
});
