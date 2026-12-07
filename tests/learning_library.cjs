// Run with jsdom 26 available in NODE_PATH: node tests/learning_library.cjs <candidate.exe>
// The copied service gets its own library file. No writes reach the user's running instance.
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const net = require('node:net');
const {spawn} = require('node:child_process');
const {once} = require('node:events');
const {JSDOM} = require('jsdom');
const root = path.resolve(__dirname, '..');
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));

async function wait(test) {
  for (let i = 0; i < 120; i++) {
    if (await test()) return;
    await sleep(50);
  }
  throw Error('Timed out: ' + test);
}

async function run() {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'mwb-library-'));
  const exe = path.join(dir, path.basename(process.argv[2]));
  fs.copyFileSync(path.resolve(process.argv[2]), exe);
  const book = path.join(dir, 'library.json');
  const source = 'void DelayUs(void) { /* <tick> */ }\n';
  const legacy = {id:'lib_41', title:'定时器实验', created_at:100, input:'测量时钟',
    source_task:'task_9', files:[{name:'timer.c',content:source}], wiring:'PA1 → TIM2',
    pin_config:[{name:'CH1', pin:'PA1'}], features:['pwm'], code_explanation:{overview:'硬件定时'}, future_field:{v:3}};
  fs.writeFileSync(book, JSON.stringify([legacy]));
  const probe = net.createServer();
  probe.listen(0, '127.0.0.1'); await once(probe, 'listening');
  const port = probe.address().port;
  await new Promise(resolve => probe.close(resolve));
  const base = 'http://127.0.0.1:' + port;
  let server, dom;
  async function start() {
    server = spawn(exe, [], {cwd:dir, env:{...process.env, PORT:String(port), MINIBUDDY_NO_LLM:'1'},
      stdio:'ignore', windowsHide:true});
    await wait(async () => {
      try { return (await fetch(base + '/api/health')).ok; } catch (_) { return false; }
    });
    const health = await (await fetch(base + '/api/health')).json();
    assert.equal(path.resolve(health.cwd).toLowerCase(), path.resolve(dir).toLowerCase());
  }
  async function stop() {
    if (server && server.exitCode === null && !server.killed) {
      const exited = once(server, 'exit'); server.kill(); await exited;
    }
  }
  try {
    await start();
    dom = new JSDOM('<button id="trigger">学习库</button><textarea id="prompt"></textarea><div id="modal"></div>', {
      runScripts:'outside-only', url:base
    });
    const w = dom.window, d = w.document, get = sel => d.querySelector(sel);
    w.fetch = (u, o) => fetch(new URL(u, base), o);
    w.HTMLElement.prototype.scrollIntoView = () => {};
    let discard = false;
    w.confirm = () => discard;
    const scripts = ['core.js', 'editor.js', 'library.js'].map(name =>
      fs.readFileSync(path.join(root,'frontend/js',name),'utf8')).join('\n');
    w.eval(scripts + '\nwindow.openLibraryUI=LearningLibrary.open; window.closeLibraryUI=closeModal;' +
      'Editor.copyText=async t=>window.copied=t; Editor.download=(name,text)=>window.downloaded={name,text};');
    const emit = (el, name) => el.dispatchEvent(new w.Event(name,{bubbles:true,cancelable:true}));
    const change = (name, value) => {
      const field = get('.library-form [name=' + name + ']');
      if (field.type === 'checkbox') field.checked = value; else field.value = value;
      emit(field, 'input');
    };
    const edit = () => get('[data-edit]').click();
    const save = () => emit(get('.library-form'),'submit');
    const list = () => Array.from(d.querySelectorAll('.library-item'), el => el.dataset.id);
    w.openLibraryUI();
    await wait(() => get('[data-files]'));
    assert.match(get('.library-page').textContent,/PA1/);
    assert.match(get('.library-page').textContent,/硬件定时/);
    await get('[data-copy]').onclick();
    assert.equal(w.copied,source);
    get('[data-export]').click();
    assert.equal(w.downloaded.name,'定时器实验.md'); assert.ok(w.downloaded.text.includes(source));
    get('#prompt').value = '已有需求';
    get('[data-reuse]').click();
    assert.equal(get('#prompt').value,'已有需求\n\n定时器实验\n测量时钟');
    w.openLibraryUI(); await wait(() => get('[data-files]'));
    edit(); change('collection','驱动'); change('notes','使用示波器'); change('tags','PWM，定时器'); change('favorite',true);
    assert.equal(w.closeLibraryUI(),false); assert.ok(get('.library-form'));
    save(); await wait(() => get('.library-page h4')?.textContent === '定时器实验' && get('[data-edit]'));
    assert.equal(w.closeLibraryUI(),true);
    await stop(); await start();
    w.openLibraryUI(); await wait(() => get('[data-files]'));
    assert.match(get('.library-page').textContent,/使用示波器/);
    const onDisk = JSON.parse(fs.readFileSync(book))[0];
    assert.deepEqual(onDisk.future_field, legacy.future_field);
    assert.deepEqual(onDisk.files, legacy.files); assert.equal(onDisk.revision, 2);
    get('[data-new]').click(); change('title','UART 笔记'); change('collection','串口'); change('notes','波特率');
    save(); await wait(() => get('[data-edit]') && get('.library-page h4').textContent === 'UART 笔记');
    assert.ok(list().includes('lib_42'));
    const search = get('[name=q]');
    search.value = 'dElAyUs'; emit(search,'input'); await wait(() => list().length === 1 && list()[0] === 'lib_41');
    const filter = (name, value) => {
      const el = get('.library-filter [name=' + name + ']');
      if (el.type === 'checkbox') el.checked = value; else el.value = value;
      emit(el,'change');
    };
    filter('collection','驱动'); filter('tag','PWM'); filter('favorite',true);
    assert.deepEqual(list(),['lib_41']);
    filter('collection','串口'); assert.deepEqual(list(),[]);
    filter('collection','驱动'); get('.library-item').click(); await wait(() => get('[data-files]'));
    edit(); change('notes','未提交草稿');
    const response = await fetch(base + '/api/library/lib_41', {method:'PUT',
      headers:{'Content-Type':'application/json'},body:JSON.stringify({revision:2,notes:'其他窗口的修改'})});
    assert.equal(response.status,200); save(); await wait(() => get('[role=alert]').textContent.includes('其他窗口'));
    assert.equal(get('textarea[name=notes]').value,'未提交草稿');
    assert.equal(JSON.parse(fs.readFileSync(book))[0].notes,'其他窗口的修改');
    discard = true; get('[data-cancel]').click(); await wait(() => get('[data-edit]'));
    assert.match(get('.library-page').textContent,/其他窗口的修改/);
    const staleDelete = await fetch(base + '/api/library/lib_41?revision=2',{method:'DELETE'});
    assert.equal(staleDelete.status,409);
    get('[data-delete]').click(); await wait(() => JSON.parse(fs.readFileSync(book)).length === 1);
    assert.equal(JSON.parse(fs.readFileSync(book))[0].id,'lib_42');
    console.log('PASS: create, edit, close, restart, legacy source, copy, export, draft reuse, compound search, stale update/delete');
  } finally {
    dom?.window.close(); await stop();
    const resolved = path.resolve(dir);
    if (path.dirname(resolved) === path.resolve(os.tmpdir()) && path.basename(resolved).startsWith('mwb-library-'))
      fs.rmSync(resolved,{recursive:true,force:true});
  }
}
run().catch(error => {console.error(error);process.exitCode=1;});
