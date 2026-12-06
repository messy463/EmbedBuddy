'use strict';
// Run: node tests/editor_workflow_regression.cjs (no browser or dependencies).
const fs = require('node:fs');
const vm = require('node:vm');
const assert = require('node:assert/strict');
const path = require('node:path');
let clipboard = null, downloadBlob = null, downloadName = null;
const elements = new Map();
function element() {
  return {
    innerHTML: '', textContent: '', hidden: true, scrollTop: 35, scrollLeft: 12,
    classList: { toggle() {}, add() {}, remove() {} }, style: { setProperty() {} },
    querySelectorAll() { return []; }, focus() {}, select() {}, remove() {}, isConnected: true,
    click() { downloadName = this.download; }
  };
}
const context = vm.createContext({
  console, setTimeout: (fn) => { fn(); }, Blob, URL: {
    createObjectURL(blob) { downloadBlob = blob; return 'blob:test'; }, revokeObjectURL() {}
  },
  store: { files: new Map(), treeFiles: new Map(), openTabs: [], activeFile: null, task: null },
  $: selector => { if (!elements.has(selector)) elements.set(selector, element()); return elements.get(selector); },
  $$: () => [],
  esc: value => String(value ?? '').replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;').replace(/'/g, '&#39;'),
  navigator: { clipboard: { async writeText(text) { clipboard = text; } } },
  window: { isSecureContext: true },
  document: { activeElement: null, createElement: element, body: { appendChild() {} }, execCommand() { return true; } },
  toast() {}, setTermTab() {}, switchTab() {}
});
const base = path.resolve(__dirname, '..');
vm.runInContext(fs.readFileSync(path.join(base, 'frontend/js/editor.js'), 'utf8'), context);
vm.runInContext(fs.readFileSync(path.join(base, 'frontend/js/dag.js'), 'utf8'), context);
const Editor = vm.runInContext('Editor', context);
const DAG = vm.runInContext('DAG', context);

async function main() {
  const source = '#include "stm32f10x.h"\r\n\r\n/* first\n second */\nvoid LED_Init(void)\n{\n\tGPIO_SetBits(GPIOC, GPIO_Pin_13);\n}\n';
  context.store.activeFile = 'Drivers/led.c';
  context.store.files.set('Drivers/led.c', source);
  Editor.renderContent(source);
  assert.match(elements.get('#code-toolbar').innerHTML, /复制当前文件/);
  assert.match(elements.get('#code-toolbar').innerHTML, /STM32 标准外设库/);
  assert.match(elements.get('#editor').innerHTML, /source-table/);
  assert.equal(elements.get('#editor').scrollTop, 35, 'background re-render preserves scroll');
  await elements.get('#code-copy').onclick();
  assert.equal(clipboard, source, 'copy preserves raw file, tabs and line endings without gutter or markup');
  elements.get('#code-download').onclick();
  assert.equal(downloadName, 'led.c');
  assert.equal(await downloadBlob.text(), source, 'download preserves raw file content');
  const highlighted = Editor.highlightC(source.replace(/\r\n/g, '\n'));
  assert.equal(highlighted.split('\n').length, source.split('\n').length, 'syntax coloring preserves source lines');
  assert.match(highlighted, /tok-com[^]*second/);
  assert.match(highlighted, /tok-fn[^]*LED_Init/);
  assert(!Editor.highlightC('"<script>alert(1)</script>"').includes('<script>'), 'source text is escaped');
  assert.equal(Editor.language('Sketch/Sketch.ino'), 'Arduino');
  assert.equal(Editor.language('README.md'), 'Markdown');
  Editor.renderContent('plain <b>readme</b>');

  let resolveFirst;
  const first = new Promise(resolve => { resolveFirst = resolve; });
  Editor.loader = p => p === 'first.c' ? first : Promise.resolve('second');
  const request1 = Editor.open('first.c');
  const request2 = Editor.open('second.c');
  await request2;
  resolveFirst('first');
  await request1;
  assert.equal(context.store.activeFile, 'second.c', 'late response cannot replace last clicked file');

  assert.equal(DAG.phaseStatus([]), 'pending');
  assert.equal(DAG.phaseStatus([{ status: 'done' }, { status: 'pending' }]), 'pending');
  assert.equal(DAG.phaseStatus([{ status: 'done' }, { status: 'skipped' }]), 'skipped');
  assert.equal(DAG.phaseStatus([{ status: 'done' }, { status: 'failed' }]), 'failed');
  const codeStep = { id: 4, tool: 'firmware_codegen', status: 'pending', files: [] };
  context.store.task = { platform: 'stm32', spec: { code_framework: 'spl' } };
  const host = element();
  DAG.render([codeStep], host);
  assert.match(host.innerHTML, /引脚、时钟与中断资源/);
  assert.match(host.innerHTML, /编写独立驱动与头文件接口/);
  assert.match(host.innerHTML, /dev-phase pending/);
  assert(!host.innerHTML.includes('dev-phase done'), 'unexecuted development phases never show completed');
  codeStep.status = 'done';
  codeStep.files = [{ name: 'User/main.c' }, { name: 'Drivers/led.c' }, { name: 'Drivers/led.h' }, { name: 'README.md' }];
  assert.equal(JSON.stringify(DAG.filesFor({ kind: 'drivers' }, [codeStep])), JSON.stringify(['Drivers/led.c', 'Drivers/led.h']));
  assert.equal(JSON.stringify(DAG.filesFor({ kind: 'application' }, [codeStep])), JSON.stringify(['User/main.c']));
  context.store.task = { project_mode: true };
  DAG.render([{ id: 1, tool: 'project_apply', status: 'failed', output: '<script>unsafe</script>' }], host);
  assert.match(host.innerHTML, /跨文件修改/);
  assert(!host.innerHTML.includes('<script>'), 'backend error evidence is escaped');
  console.log('PASS editor/workflow: raw copy/download, syntax lines/escaping, asynchronous file selection, actual phase states and artifact grouping');
}
main().catch(err => { console.error(err); process.exitCode = 1; });
