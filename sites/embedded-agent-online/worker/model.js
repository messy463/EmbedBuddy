const PROVIDERS = {
  deepseek: {url:'https://api.deepseek.com/chat/completions', model:'deepseek-chat'},
  openai: {url:'https://api.openai.com/v1/chat/completions', model:'gpt-4.1-mini'}
};
const LIMIT=768*1024;
const schema='只输出JSON对象 {"summary":"开发方案、资源分配和假设","files":[{"path":"Core/Inc/device.h","purpose":"职责与依赖","interface":"完整公共函数声明、类型和约束"}]}，不输出正文，最多20个文件。路径为相对路径，允许.c/.h/.cpp/.hpp/.ino/.md。';
const base='你是严谨的嵌入式工程开发助手。逐项落实原始需求，不用简单示例替换业务，不编造已编译或已烧录。明确资源/引脚/时钟/中断冲突。等待必须有限超时，中断只收集事件，业务在主循环处理。用户未给出的参数在说明中列出假设。';
const spl='STM32F103C8T6使用ST SPL标准外设库，禁止HAL。系统提供Core/Inc/board.h和Core/Src/board.c、mwb_config.h、stm32f10x_conf.h及Keil工程；不要重复生成或定义Board_Init、SysTick_Handler、SystemClock_Config、Error_Handler。board.h接口：void Board_Init(void); uint32_t Board_GetMs(void); void Board_DelayMs(uint32_t ms); void Board_DelayUs(uint32_t us); void Error_Handler(void)。系统时钟72MHz、HSE8MHz。生成Core/Src/main.c并调用Board_Init及各驱动，每个器件独立.c/.h。';
const arduino='Arduino Uno/ATmega328P使用Arduino API，必须setup()和loop()，不要main()。.ino/.h/.cpp/.c放同一级草图目录，不使用多层include路径，独立驱动模块。引脚、资源及外部库依赖在README.md列清楚。';
export function modelError(kind,message,status=400,extra={}) {
  return Response.json({error:{kind,message,...extra}},{status,headers:{'Cache-Control':'no-store'}});
}
export function parseJson(text) {
  const s=text.trim().replace(/^```(?:json)?\s*/i,'').replace(/\s*```$/,'');
  try{return JSON.parse(s);}catch{}
  for(let start=0;start<s.length;start++) {
    if(s[start]!=='{')continue;
    let depth=0,quoted=false,escaped=false;
    for(let i=start;i<s.length;i++) {
      const c=s[i];
      if(quoted){if(escaped)escaped=false;else if(c==='\\')escaped=true;else if(c==='"')quoted=false;continue;}
      if(c==='"')quoted=true;
      else if(c==='{')depth++;
      else if(c==='}'&&--depth===0){try{return JSON.parse(s.slice(start,i+1));}catch{break;}}
    }
  }
  return null;
}
export function validatePlan(plan,platform) {
  if(!plan||!Array.isArray(plan.files)||!plan.files.length||plan.files.length>20)return '规划需要1至20个文件';
  const names=new Set();
  for(const f of plan.files) {
    if(!f||typeof f.path!=='string'||!/^(?:[A-Za-z0-9_-]+\/)*[A-Za-z0-9_-]+\.(?:c|h|cpp|hpp|ino|md)$/.test(f.path))return '规划包含不支持的路径';
    if(names.has(f.path.toLowerCase()))return '规划包含重复文件';
    names.add(f.path.toLowerCase());
    if(platform==='stm32'&&/\/(?:board\.[ch]|mwb_config\.h|stm32f10x_conf\.h)$/i.test('/'+f.path))return '请勿重复生成系统基础文件';
  }
  if(![...names].some(p=>p.endsWith('readme.md')))return '规划缺少README.md说明';
  if(platform==='stm32'&&!names.has('core/src/main.c'))return '规划缺少Core/Src/main.c';
  if(platform==='arduino'&&![...names].some(p=>p.endsWith('.ino')))return '规划缺少Arduino草图';
  return '';
}
async function boundedText(response,max) {
  if(!response.body)return '';
  const reader=response.body.getReader();const chunks=[];let size=0;
  try {while(true){const {value,done}=await reader.read();if(done)break;size+=value.byteLength;if(size>max){await reader.cancel();throw new Error('response_size');}chunks.push(value);}}
  finally{reader.releaseLock();}
  const result=new Uint8Array(size);let offset=0;for(const c of chunks){result.set(c,offset);offset+=c.length;}
  return new TextDecoder().decode(result);
}
export async function handleModel(request,fetcher=fetch) {
  if(request.method!=='POST')return modelError('method','仅支持POST请求',405);
  const url=new URL(request.url),origin=request.headers.get('Origin');
  if((origin&&origin!==url.origin)||request.headers.get('Sec-Fetch-Site')==='cross-site')return modelError('origin','请从本站工作台发起请求',403);
  if(!request.headers.get('Content-Type')?.toLowerCase().startsWith('application/json'))return modelError('content_type','请求需使用JSON',415);
  const match=/^Bearer ([^\s\x00-\x1f\x7f]{8,512})$/.exec(request.headers.get('Authorization')||'');
  if(!match)return modelError('authentication','请先在模型设置中填写你自己的API Key',401);
  let data;
  try {data=JSON.parse(await boundedText(request,LIMIT));}
  catch(e){return modelError('input',e.message==='response_size'?'请求内容过大':'请求JSON不完整',e.message==='response_size'?413:400);}
  if(!data||Array.isArray(data)||typeof data!=='object')return modelError('input','无效请求');
  const provider=PROVIDERS[data.provider];
  if(!provider)return modelError('provider','仅支持DeepSeek或OpenAI官方服务');
  const model=typeof data.model==='string'&&data.model.trim()?data.model.trim():provider.model;
  if(!/^[A-Za-z0-9._:-]{1,80}$/.test(model))return modelError('model','模型名称无效');
  const operation=data.operation;
  if(!['plan','file','diagnose','summary','chat','test'].includes(operation))return modelError('operation','不支持的操作');
  if(data.platform&&!['stm32','arduino'].includes(data.platform))return modelError('platform','当前在线版支持STM32F103C8T6和Arduino Uno');
  if(operation!=='test'&&(typeof data.request!=='string'||!data.request.trim()||data.request.length>16000))return modelError('input','请填写需求，最多16000个字符');
  const platform=data.platform||'stm32';
  if(data.mcu&&!['STM32F103C8T6','ATmega328P'].includes(data.mcu))return modelError('mcu','请使用当前支持的芯片型号');
  if(data.mcu&&data.mcu!==(platform==='stm32'?'STM32F103C8T6':'ATmega328P'))return modelError('mcu','芯片型号与平台不匹配');
  let system=base+'\n'+(platform==='stm32'?spl:arduino);
  const context={original_request:data.request,platform,mcu:data.mcu||(platform==='stm32'?'STM32F103C8T6':'ATmega328P')};
  if(typeof data.context==='string')context.history=data.context.slice(-24000);
  let maxTokens=data.retry===true?8192:4096;
  if(operation==='plan')system+='\n本轮只设计模块和公共接口。'+schema;
  if(operation==='file') {
    const error=validatePlan(data.plan,platform);
    if(error)return modelError('manifest',error);
    if(!data.current_file||!data.plan.files.some(f=>f.path===data.current_file.path))return modelError('file','当前文件不在模块计划中');
    context.module_plan=data.plan;context.current_file=data.current_file;
    context.generated_headers=data.headers&&typeof data.headers==='object'?data.headers:{};
    system+='\n只输出current_file的完整文件正文，不用JSON包装或Markdown代码围栏。严格遵守模块接口和已生成头文件。README输出纯Markdown。不得用空函数、TODO或伪代码代替功能。';
  }
  if(operation==='diagnose')system+='\n根据日志和故障描述输出Markdown诊断报告：已知证据、缺失测量、可能根因及置信度、按顺序可执行的验证步骤、修复建议和结果记录。区分证据和推断，不捏造测试。涉及寄存器时说明有效位；先查供电接线时钟，再查软件。';
  if(operation==='summary')system+='\n整理为可导出的Markdown学习/会话总结，包括目标、关键结论、代码和硬件约束、问题与解决方法、下一步待验证事项。只依据提供内容。';
  if(operation==='chat')system+='\n结合上下文回答具体嵌入式开发问题，给出可操作建议，未知信息明确说明。';
  if(operation==='test'){system='只回复：连接成功';maxTokens=32;}
  const payload={model,messages:[{role:'system',content:system},{role:'user',content:JSON.stringify(context)}],max_tokens:maxTokens,stream:false};
  if(operation==='plan'&&data.provider==='deepseek')payload.response_format={type:'json_object'};
  const controller=new AbortController();const timer=setTimeout(()=>controller.abort(),120000);
  const cancel=()=>controller.abort();request.signal?.addEventListener('abort',cancel,{once:true});
  try {
    const response=await fetcher(provider.url,{method:'POST',headers:{'Content-Type':'application/json','Authorization':'Bearer '+match[1]},body:JSON.stringify(payload),redirect:'error',signal:controller.signal});
    if(!response.ok) {
      await response.body?.cancel();
      const status=response.status;
      const message=status===401||status===403?'密钥无效或没有模型访问权限':status===402?'模型账户余额不足':status===429?'模型请求受限，请稍后重试':status>=500?'模型服务暂时不可用':'模型请求被拒绝，请检查模型名称和账户权限';
      return modelError(status===429?'rate_limit':status>=500?'provider':[401,402,403].includes(status)?'authentication':'request',message+'（HTTP '+status+'）',status>=500?502:status,{http_status:status});
    }
    let result;try {result=JSON.parse(await boundedText(response,2*1024*1024));}catch{return modelError('response','模型返回了无效或过大的响应',502);}
    const choice=result.choices?.[0];
    if(choice?.finish_reason==='length')return modelError('truncated','模型响应被截断，可提高本次输出上限后重试',422);
    const content=choice?.message?.content;
    if(typeof content!=='string'||!content.trim())return modelError('response','模型未返回有效内容',502);
    if(content.length>128*1024)return modelError('response_size','单个文件输出过大，请拆分模块',422);
    if(operation==='plan') {
      const plan=parseJson(content),error=validatePlan(plan,platform);
      if(error)return modelError('manifest',error+'，请重新规划',422);
      return Response.json({content:JSON.stringify(plan)},{headers:{'Cache-Control':'no-store'}});
    }
    return Response.json({content},{headers:{'Cache-Control':'no-store'}});
  } catch(error) {
    return modelError(controller.signal.aborted?'timeout':'network',controller.signal.aborted?'模型请求超时或已取消':'连接模型服务失败，请稍后重试',controller.signal.aborted?504:502);
  } finally {clearTimeout(timer);request.signal?.removeEventListener('abort',cancel);}
}
