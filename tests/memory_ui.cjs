'use strict';
// Run with JSDOM_PATH set to the test-only jsdom module.
const fs = require('node:fs');
const vm = require('node:vm');
const assert = require('node:assert/strict');
const { JSDOM } = require(process.env.JSDOM_PATH || 'jsdom');

async function run() {
  const dom = new JSDOM('<div id="modal"></div><textarea id="prompt">原有草稿</textarea>', {runScripts: 'outside-only'});
  const w = dom.window, ctx = dom.getInternalVMContext(), $ = s => w.document.querySelector(s);
  const evaluate = s => vm.runInContext(s, ctx);
  const source = {input: 'Arduino LED <alert>', mcu: 'ATmega328P', platform: 'arduino', features: ['led'], summary: '源码已交付'};
  let row = { ...source, id: 'task_7', source, enabled: true, revision: 1 };
  w.fetch = async (url, options) => {
    let data, status = 200;
    if (options.method === 'POST') {
      const req = JSON.parse(options.body);
      if (row.revision !== req.revision) { status = 409; data = {error: '版本冲突'}; }
      else { row = { ...row, ...req, revision: row.revision + 1 }; data = row; }
    } else if (String(url).includes('/memory/context')) data = {budget:{enabled_count:1,compressed_count:0,uncompressed_count:1,bytes:20,tokens:8,byte_limit:12000,token_limit:3000,round_limit:8,keep_recent:4,over_budget:false},summary:null};
    else if (String(url).includes('/memory/long_term')) data = {revision:1,preferences:[],experiences:[],merge:{interval:5,merged_count:0,tasks_until_next:5,mode:''},history:[]};
    else data = url.endsWith('/memory') ? [row] : row;
    return {ok: status === 200, status, async text() { return JSON.stringify(data); }};
  };
  w.confirm = () => false;
  for (const name of ['core', 'memory']) evaluate(fs.readFileSync('frontend/js/' + name + '.js', 'utf8'));
  const tick = () => new Promise(resolve => setImmediate(resolve));
  evaluate('MemoryDesk.open()');
  await tick();
  assert.equal($('.mem-text').textContent, source.input);
  assert(!$('alert'));
  $('#mem-edit').click();
  $('#mem-input').value = 'ESP32 每秒点灯';
  $('#mem-board').value = 'ESP32';
  $('#modal-close').click();
  assert($('.mem-form'), 'close protects pending edits');
  ++row.revision;
  $('.mem-form').dispatchEvent(new w.Event('submit', {cancelable:true}));
  await tick();
  assert($('.mem-error button'), 'version conflict offers reload');
  assert.equal($('#mem-input').value, 'ESP32 每秒点灯');
  $('.mem-error button').click();
  assert($('.mem-form'), 'reload protects pending edits');
  w.confirm = () => true;
  $('.mem-error button').click();
  await tick();
  $('#mem-edit').click();
  $('#mem-input').value = 'ESP32 每秒点灯';
  $('#mem-board').value = 'ESP32';
  $('.mem-form').dispatchEvent(new w.Event('submit', {cancelable:true}));
  await tick();
  assert.equal($('.mem-text').textContent, 'ESP32 每秒点灯');
  assert.equal($('.mem-source .mem-text').textContent, source.input);
  $('#modal-close').click();
  evaluate('MemoryDesk.open()');
  await tick();
  $('#mem-reuse').click();
  assert($('#prompt').value.startsWith('原有草稿\nESP32 每秒点灯'));
  assert($('#prompt').value.includes('目标芯片 ESP32'));
  dom.window.close();
  console.log('PASS detail, escaping, dirty guard, conflict, reload, save, original source, reuse');
}
run().catch(err => { console.error(err); process.exitCode = 1; });
