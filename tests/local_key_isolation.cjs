'use strict';
const fs=require('node:fs'), vm=require('node:vm'), assert=require('node:assert/strict');
const calls=[];
const context=vm.createContext({console,Map,Set,setTimeout,clearTimeout,
  document:{addEventListener(){},querySelector(){return null;},querySelectorAll(){return[];}},
  localStorage:{getItem(){return 'fixture-stale-browser-key';}},
  fetch:async(url,options)=>{calls.push(options);return {ok:true,text:async()=>'{"ok":true}'};}
});
vm.runInContext(fs.readFileSync(require('node:path').join(__dirname,'../frontend/js/core.js'),'utf8'),context);
(async()=>{
  await vm.runInContext("API.post('/api/task',{input:'local request'})",context);
  assert.equal(calls.at(-1).headers['X-LLM-Key'],undefined,'local requests must use saved backend configuration');
  vm.runInContext('store.online=true',context);
  await vm.runInContext("API.post('/api/task',{input:'explicit online mode'})",context);
  assert.equal(calls.at(-1).headers['X-LLM-Key'],'fixture-stale-browser-key');
  console.log('PASS local model configuration cannot be overridden by a leftover browser key');
})().catch(error=>{console.error(error);process.exitCode=1;});
