import {test} from 'node:test';
import assert from 'node:assert/strict';
import {handleModel,parseJson,validatePlan} from '../worker/model.js';
const plan={summary:'ADC采样和串口',files:[{path:'Core/Inc/adc.h',interface:'void ADC_App_Init(void);'},{path:'Core/Src/adc.c'},{path:'Core/Src/main.c'},{path:'README.md'}]};
function req(body={},headers={}) {return new Request('https://example.test/api/model',{method:'POST',headers:{'Content-Type':'application/json',Authorization:'Bearer fixture-not-a-real-key',Origin:'https://example.test',...headers},body:JSON.stringify({operation:'plan',provider:'deepseek',platform:'stm32',request:'ADC采样',...body})});}
const response=(content,finish_reason='stop')=>Response.json({choices:[{finish_reason,message:{content}}]});
test('model gateway rejects missing key/cross origin/arbitrary providers without network',async()=>{
  const never=()=>{throw new Error('should not send');};
  for(const [request,status] of [[req({}, {Authorization:''}),401],[req({}, {Origin:'https://evil.test'}),403],[req({}, {'Sec-Fetch-Site':'cross-site'}),403],[req({provider:'http://localhost'}),400],[req({model:'x\r\nAuthorization: bad'}),400]])assert.equal((await handleModel(request,never)).status,status);
});
test('manifest validates safe paths and mandatory interfaces',()=>{
  assert.equal(validatePlan(plan,'stm32'),'');
  for(const path of ['../secret.c','/secret.c','C:/keys.h','Core/Src/board.c','Core/Inc/stm32f10x_conf.h'])assert.ok(validatePlan({files:[...plan.files,{path}]},'stm32'));
  assert.ok(validatePlan({files:[...plan.files,{path:'CORE/SRC/main.c'}]},'stm32'));
  assert.deepEqual(parseJson('prefix {"text":"brace } and \\\" quote","files":[]} suffix'),{text:'brace } and \" quote',files:[]});
});
test('proxy uses fixed provider and preserves original request and no-store',async()=>{
  const result=await handleModel(req(),async(url,options)=>{
    assert.equal(url,'https://api.deepseek.com/chat/completions');assert.equal(options.redirect,'error');
    assert.equal(options.headers.Authorization,'Bearer fixture-not-a-real-key');
    const payload=JSON.parse(options.body);assert.equal(JSON.parse(payload.messages[1].content).original_request,'ADC采样');
    assert.equal(payload.max_tokens,4096);assert.deepEqual(payload.response_format,{type:'json_object'});
    return response('```json\n'+JSON.stringify(plan)+'\n```');
  });
  assert.equal(result.status,200);assert.equal(result.headers.get('Cache-Control'),'no-store');
  assert.deepEqual(JSON.parse((await result.json()).content),plan);
});
test('file generation forwards complete headers and raises retry budget',async()=>{
  const request=req({operation:'file',plan,current_file:plan.files[1],headers:{'Core/Inc/adc.h':'void ADC_App_Init(void);'},retry:true});
  const result=await handleModel(request,async(_,options)=>{
    const p=JSON.parse(options.body);assert.equal(p.max_tokens,8192);
    const c=JSON.parse(p.messages[1].content);assert.equal(c.generated_headers['Core/Inc/adc.h'],'void ADC_App_Init(void);');
    return response('void ADC_App_Init(void){}');
  });
  assert.equal((await result.json()).content,'void ADC_App_Init(void){}');
});
test('upstream failures redact secrets and distinguish auth/rate/truncation',async()=>{
  for(const status of [401,402,429,503]){
    const result=await handleModel(req(),async()=>new Response('secret fixture-not-a-real-key',{status}));
    const body=await result.text();assert.ok(!body.includes('fixture-not-a-real-key'));assert.equal(JSON.parse(body).error.http_status,status);
  }
  const result=await handleModel(req(),async()=>response('{partial','length'));
  assert.equal(result.status,422);assert.equal((await result.json()).error.kind,'truncated');
});
test('bad provider payload and transport failure are explicit',async()=>{
  assert.equal((await handleModel(req(),async()=>new Response('invalid'))).status,502);
  assert.equal((await handleModel(req(),async()=>{throw new Error('includes secret');})).status,502);
  assert.equal((await handleModel(req({operation:'file',plan,current_file:{path:'elsewhere.c'}}),()=>assert.fail('network'))).status,400);
});
