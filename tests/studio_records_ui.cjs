'use strict';
const fs = require('node:fs'), vm = require('node:vm'), assert = require('node:assert/strict');
const {JSDOM} = require(process.env.JSDOM_PATH || require('node:path').resolve('output/local_studio_review/dom-check/node_modules/jsdom'));
const delay = () => new Promise(resolve => setTimeout(resolve,20));
async function wait(check) { for(let n=0;n<100;n++){if(check())return;await delay();} throw Error('UI timeout'); }
(async () => {
  const dom = new JSDOM('<div id="modal"></div><textarea id="prompt"></textarea>',{runScripts:'outside-only',url:'http://localhost'});
  const w = dom.window, context = dom.getInternalVMContext(), $ = s => w.document.querySelector(s);
  w.TextEncoder = TextEncoder; w.Blob = Blob;
  let blob, download, allow = true;
  w.URL.createObjectURL = value => {blob=value;return 'blob:test';}; w.URL.revokeObjectURL = () => {};
  w.HTMLAnchorElement.prototype.click = function(){download=this.download;};
  w.confirm = () => allow;
  const evaluate = code => vm.runInContext(code,context);
  evaluate(fs.readFileSync('frontend/js/core.js','utf8'));
  evaluate("const Agent={messages:[],render(){}}; const Editor={download(name,text){window.lastDownload={name,text}}};");
  await delay();
  evaluate(fs.readFileSync('frontend/js/studio.js','utf8'));
  evaluate("SummaryEditor.open({title:'驱动',content:'实际测试资料',files:[{name:'驱动.c',content:'void run(void) {}'},{name:'手册.pdf',content:'JVBERg==',encoding:'base64'}],save:async text=>{window.saved=text;}})");
  $('#summary-text').value = '# 手写总结';
  const buttons = () => [...w.document.querySelectorAll('#modal-foot button')];
  await buttons().find(b=>b.textContent==='保存总结').onclick();
  assert.equal(w.saved,'# 手写总结');
  buttons().find(b=>b.textContent==='导出源码和总结 ZIP').click();
  await delay();
  assert.equal(download,'工程资料.zip');
  const zip = Buffer.from(await blob.arrayBuffer());
  const files = new Map();
  let offset=0;
  while(zip.readUInt32LE(offset)===0x04034b50){
    const size=zip.readUInt32LE(offset+18), namesize=zip.readUInt16LE(offset+26), extra=zip.readUInt16LE(offset+28);
    const name=zip.subarray(offset+30,offset+30+namesize).toString();
    const start=offset+30+namesize+extra;
    files.set(name,zip.subarray(start,start+size));offset=start+size;
  }
  assert.equal(files.get('驱动.c').toString(),'void run(void) {}');
  assert.equal(files.get('总结.md').toString(),'# 手写总结');
  assert.equal(files.get('手册.pdf').toString(),'%PDF');
  $('#summary-text').value='unsaved';allow=false;
  $('#modal-close').click();assert($('#summary-text'));
  allow=true;evaluate('closeModal()');
  const original={id:'session_1',title:'开发会话',revision:2,summary:'',messages:[{role:'user',text:'<script>不会执行</script>'}]};
  w.record=structuredClone(original);
  evaluate("API.get=async url=>url==='/api/sessions'?[window.record]:window.record;" +
    "API.request=async (url,options)=>{const patch=JSON.parse(options.body);if(patch.revision!==window.record.revision)throw Error('版本冲突');" +
    "window.record={...window.record,...patch,revision:patch.revision+1};return window.record;};Conversations.open();");
  await wait(()=>$('#session-messages textarea'));
  assert.equal($('#session-messages textarea').value,original.messages[0].text);
  $('#session-messages textarea').value='已编辑并保存';
  $('#session-messages textarea').dispatchEvent(new w.Event('input',{bubbles:true}));
  await $('#session-save').onclick();
  assert.equal(w.record.messages[0].text,'已编辑并保存');
  assert.equal(w.record.revision,3);
  $('#session-export').click();
  assert(w.lastDownload.text.includes('已编辑并保存'));
  evaluate('closeModal(); Conversations.open()');
  await wait(()=>$('#session-messages textarea'));
  assert.equal($('#session-messages textarea').value,'已编辑并保存');
  evaluate('closeModal(); const IDE={openFolder:async root=>{window.openedRoot=root}};');
  let disk = new Map([['/target/a.c',{content:'original',revision:'r1'}]]);
  let failSecond = false, next = 2;
  w.diskGet = async url => {
    if (url.includes('/files')) return {files:[{path:'a.c'},{path:'b.h'}]};
    const key = new URL('http://localhost'+url).searchParams.get('path');
    if (!disk.has(key)) { const e = Error('missing'); e.status=404; throw e; }
    return disk.get(key);
  };
  w.diskPost = async (url,body) => {
    if (body.revision && disk.get(body.path)?.revision !== body.revision) throw Error('conflict');
    if (failSecond && body.path.endsWith('b.h')) throw Error('disk failure');
    const value={content:body.content,revision:'r'+next++};disk.set(body.path,value);return value;
  };
  evaluate("API.get=window.diskGet; API.post=window.diskPost; API.text=async url=>url.includes('a.c')?'new source':'new header';");
  await evaluate("ProjectDelivery.preview({id:'task_1'},'/target')");
  assert.equal(disk.get('/target/a.c').content,'original','preview must not write');
  await buttons().find(b=>b.textContent==='确认写入文件夹').onclick();
  await wait(()=>w.openedRoot === '/target');
  assert.equal(disk.get('/target/a.c').content,'new source');
  assert.equal(w.openedRoot,'/target');
  disk = new Map([['/target/a.c',{content:'original',revision:'r1'}]]);
  failSecond=true;
  await evaluate("ProjectDelivery.preview({id:'task_1'},'/target')");
  await buttons().find(b=>b.textContent==='确认写入文件夹').onclick();
  await wait(()=>$('#delivery-state')?.textContent.includes('回滚'));
  assert.equal(disk.get('/target/a.c').content,'original','failed writes roll back previous files');
  assert($('#delivery-state').textContent.includes('回滚'));
  dom.window.close();
  console.log('PASS summary save, dirty guard, UTF-8 ZIP bytes, attachments, conversation edits/reopen, project preview/apply and rollback');
})().catch(e=>{console.error(e);process.exitCode=1;});
