'use strict';
// Run against an isolated server whose executable lives in output/local_studio_review.
// The optional JSDOM_PATH points to a test-only jsdom installation.
const fs = require('node:fs');
const path = require('node:path');
const http = require('node:http');
const vm = require('node:vm');
const assert = require('node:assert/strict');
const { JSDOM, VirtualConsole } = require(process.env.JSDOM_PATH ||
  path.resolve('output/local_studio_review/dom-check/node_modules/jsdom'));
const base = process.env.TEST_BASE || 'http://127.0.0.1:18089';
const scratch = path.resolve('output/local_studio_review/integration');
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
async function until(check, label) {
  for (let i = 0; i < 160; ++i) {
    if (await check()) return;
    await sleep(50);
  }
  throw new Error('Timed out: ' + label);
}
function monacoDouble(window) {
  let model = null;
  const changes = [];
  const editor = {
    setModel(value) { model = value; },
    getModel() { return model; },
    getValue() { return model ? model.getValue() : ''; },
    getPosition() { return { lineNumber: 1, column: 1 }; },
    addCommand() {}, onDidChangeModelContent(fn) { changes.push(fn); },
    onDidChangeCursorPosition() {}, focus() {}, layout() {}, dispose() {},
    revealLineInCenter() {}, setPosition() {}, updateOptions() {},
    getAction() { return { run() {} }; }
  };
  window.monaco = {
    KeyMod: { CtrlCmd: 1 }, KeyCode: { KeyS: 1, KeyF: 2 },
    Uri: { parse(value) { return value; } },
    editor: {
      create() { return editor; }, setTheme() {},
      createModel(initial) {
        let value = initial;
        return {
          getValue() { return value; },
          setValue(next) { value = next; changes.forEach(fn => fn()); },
          dispose() {}, getLineContent(line) { return value.split('\n')[line - 1] || ''; }
        };
      }
    }
  };
  window.require = (_modules, ready) => ready();
  window.require.config = () => {};
}
async function main() {
  fs.mkdirSync(scratch, { recursive: true });
  const health = await (await fetch(base + '/api/health')).json();
  assert.equal(fs.realpathSync(health.cwd), fs.realpathSync('output/local_studio_review'),
    'Only the isolated QA server may run this test');
  for (const headers of [
    { Origin: 'https://example.org' },
    { Origin: 'null' },
    { 'Sec-Fetch-Site': 'cross-site' }
  ]) assert.equal((await fetch(base + '/api/fs/roots', { headers })).status, 403);
  const badHost = await new Promise((resolve, reject) => {
    http.get(base + '/api/fs/roots', { headers: { Host: 'untrusted.example' } },
      response => { response.resume(); resolve(response.statusCode); }).on('error', reject);
  });
  assert.equal(badHost, 403);
  assert.equal((await fetch(base + '/api/fs/roots', { headers: { Origin: base } })).status, 200);
  const html = await (await fetch(base)).text();
  const sources = [...html.matchAll(/<script src="([^"]+)"/g)].map(m => m[1]);
  const styles = [...html.matchAll(/<link rel="stylesheet" href="([^"]+)"/g)].map(m => m[1]);
  for (const resource of [...sources, ...styles])
    assert.equal((await fetch(base + resource)).status, 200, resource);
  const errors = [];
  const virtualConsole = new VirtualConsole();
  virtualConsole.on('jsdomError', e => errors.push(e.message));
  const dom = new JSDOM(html, { url: base, runScripts: 'outside-only', virtualConsole,
    pretendToBeVisual: true });
  const w = dom.window;
  const pendingRequests = new Set(), intervals = [];
  const setInterval = w.setInterval.bind(w);
  w.setInterval = (...args) => { const id = setInterval(...args); intervals.push(id); return id; };
  w.fetch = (url, options) => fetch(new URL(url, base), options);
  w.HTMLElement.prototype.scrollIntoView = function () {};
  let confirmAnswer = true;
  w.confirm = () => confirmAnswer;
  w.addEventListener('error', e => errors.push(e.message));
  monacoDouble(w);
  // Let jsdom's initial lifecycle finish, then register the real app scripts.
  await sleep(0);
  const context = dom.getInternalVMContext();
  for (const source of sources.filter(s => !s.includes('/vendor/')))
    vm.runInContext(await (await fetch(base + source)).text(), context, {filename: source});
  w.document.dispatchEvent(new w.Event('DOMContentLoaded'));
  const evaluate = source => vm.runInContext(source, context);
  const api = evaluate('API');
  for (const name of ['get','post','text']) {
    const original = api[name].bind(api);
    api[name] = (...args) => {
      const request = original(...args);
      pendingRequests.add(request);
      return Promise.resolve(request).finally(() => pendingRequests.delete(request));
    };
  }
  await until(() => evaluate('IDE.ready && store.workspace.tasks !== undefined'), 'app ready');
  const IDE = evaluate('IDE');
  const store = evaluate('store');
  const Editor = evaluate('Editor');
  const $ = selector => w.document.querySelector(selector);
  const name = 'STM32_中文_' + Date.now();
  $('#btn-new-project').click();
  assert.equal($('#modal-title').textContent, '新建本地工程');
  $('#np-name').value = name;
  $('#np-parent').value = scratch;
  $('#np-template').value = 'stm32';
  $('#modal-foot .primary').click();
  await until(() => store.fsRoot && store.fsRoot.includes(name) && store.activeFile === 'Core/Src/main.c', 'new STM32 opened');
  const root = path.join(scratch, name);
  for (const file of ['Core/Src/main.c', 'Core/Inc/board.h', 'Keil/MiniEmbedBuddy.uvprojx', 'README.md'])
    assert(fs.existsSync(path.join(root, file)), file);
  const source = IDE.editor.getValue();
  assert(source.includes('int main'));
  const edited = source + '\n/* local integration save */\n';
  IDE.editor.getModel().setValue(edited);
  assert(IDE.dirty.has('Core/Src/main.c'));
  $('#btn-save').click();
  await until(() => !IDE.dirty.size, 'Ctrl+S entry saved');
  assert.equal(fs.readFileSync(path.join(root, 'Core/Src/main.c'), 'utf8'), edited);
  // Another project's same-named file must have its own model and save destination.
  const other = path.join(scratch, 'other_' + Date.now());
  fs.mkdirSync(path.join(other, 'Core/Src'), { recursive: true });
  fs.writeFileSync(path.join(other, 'Core/Src/main.c'), 'int main(void) { return 7; }\n');
  await IDE.openFolder(other);
  assert.equal(IDE.editor.getValue(), 'int main(void) { return 7; }\n');
  IDE.editor.getModel().setValue('int main(void) { return 8; }\n');
  confirmAnswer = false;
  assert.equal(await IDE.openFolder(root), false, 'cancelled switch keeps changes');
  assert.equal(IDE.editor.getValue(), 'int main(void) { return 8; }\n');
  confirmAnswer = true;
  await IDE.save();
  assert.equal(fs.readFileSync(path.join(other, 'Core/Src/main.c'), 'utf8'), 'int main(void) { return 8; }\n');
  await evaluate('loadProject')(IDE.recent().find(p => p.path.replaceAll('\\', '/').includes(name)).project_id);
  assert.equal(IDE.editor.getValue(), edited, 'recent entry reopens actual disk content');
  // Source changed in another IDE must be detected before overwriting.
  fs.writeFileSync(path.join(root, 'Core/Src/main.c'), source + '\n/* external editor */\n');
  IDE.editor.getModel().setValue(edited + '/* new local edit */\n');
  confirmAnswer = false;
  await IDE.save();
  assert(IDE.dirty.size);
  assert(fs.readFileSync(path.join(root, 'Core/Src/main.c'), 'utf8').includes('external editor'));
  confirmAnswer = true;
  await IDE.save();
  assert(!IDE.dirty.size);
  assert(fs.readFileSync(path.join(root, 'Core/Src/main.c'), 'utf8').includes('new local edit'));
  const diskContent = fs.readFileSync(path.join(root, 'Core/Src/main.c'), 'utf8');
  IDE.editor.getModel().setValue('/* discard this buffer */');
  Editor.closeTab('Core/Src/main.c');
  await Editor.open('Core/Src/main.c');
  assert.equal(IDE.editor.getValue(), diskContent, 'discarded buffer must reopen from disk');
  assert(!IDE.dirty.size);
  fs.mkdirSync(path.join(root, '.mwb-trash'), { recursive: true });
  fs.writeFileSync(path.join(root, '.mwb-trash/deleted_driver.h'), '/* removed */');
  const importedResponse = await fetch(base + '/api/project/import', {
    method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify({ path: root })
  });
  const imported = await importedResponse.json();
  assert.equal(importedResponse.status, 200, JSON.stringify(imported));
  assert(imported.ok, 'Unicode local project can create an AI modification snapshot');
  assert(!JSON.stringify(imported.info.files).includes('.mwb-trash'), 'trash is excluded from task snapshots');
  assert.equal(await evaluate('loadProject')(imported.project_id), true);
  assert.equal(IDE.editor.getValue(), diskContent, 'imported project opens real extracted files');
  IDE.editor.getModel().setValue(diskContent + '/* imported snapshot edit */\n');
  await IDE.save();
  const snapshotPath = path.join(health.cwd, 'output', imported.project_id, store.projectBase, 'Core/Src/main.c');
  assert(fs.readFileSync(snapshotPath, 'utf8').includes('imported snapshot edit'));
  assert.equal(fs.readFileSync(path.join(root, 'Core/Src/main.c'), 'utf8'), diskContent);
  // Shared modal hooks must retain dirty forms for close, Escape and replacement.
  $('#btn-library').click();
  await until(() => $('[data-new]'), 'library entry');
  $('[data-new]').click();
  $('.library-form [name=title]').value = 'draft';
  $('.library-form').dispatchEvent(new w.Event('input', { bubbles: true }));
  confirmAnswer = false;
  $('#modal-close').click();
  assert($('.library-form'), 'dirty close remains open');
  w.document.dispatchEvent(new w.KeyboardEvent('keydown', { key: 'Escape' }));
  assert($('.library-form'), 'dirty Escape remains open');
  evaluate('MemoryDesk.open()');
  assert($('.library-form'), 'dirty modal replacement remains open');
  confirmAnswer = true;
  evaluate('closeModal()');
  $('#btn-memory').click();
  await until(() => $('.mem-desk'), 'memory entry');
  evaluate('closeModal()');
  evaluate('clearPoll()');
  intervals.forEach(id => w.clearInterval(id));
  // Let HTTP bodies and their UI continuations settle before destroying document.
  for(let n=0;n<2;n++) { await until(() => pendingRequests.size===0,'pending UI requests'); await sleep(0); }
  assert.equal(errors.length, 0, errors.join('\n'));
  dom.window.close();
  console.log('PASS studio integration: main entry, resource loading, project templates, Chinese paths, disk save, recent reopen, isolated models, conflicts, and modal draft protection');
}
main().catch(e => { console.error(e); process.exitCode = 1; });
