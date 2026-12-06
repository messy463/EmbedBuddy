'use strict';
/*
 * HTTP acceptance for the Studio source/diagnosis upgrade (Node 18+, no packages).
 * Start a test service first. Does not alter configuration or start a browser.
 * BASE_URL=http://127.0.0.1:18089 node tests/studio_upgrade_acceptance.cjs
 * Optional EXPECT_SOURCE_ONLY=1 requires build.success=false for every case.
 * Saves task IDs and checks under output/studio_upgrade_acceptance/results.json.
 */
const fs = require('node:fs');
const path = require('node:path');
const { inflateRawSync } = require('node:zlib');
const BASE = (process.env.BASE_URL || 'http://127.0.0.1:18089').replace(/\/$/, '');
const TIMEOUT = Math.max(10000, Number(process.env.TASK_TIMEOUT_MS) || 180000);
const OUT = path.resolve(__dirname, '../output/studio_upgrade_acceptance');
const report = { base: BASE, started_at: new Date().toISOString(), cases: [], checks: [], task_ids: [] };
let failures = 0;
function check(ok, label, detail = '') {
  report.checks.push({ label, ok: !!ok, detail });
  if (!ok) {
    failures++;
    const error = new Error(label + (detail ? ': ' + detail : ''));
    error.failureCounted = true;
    throw error;
  }
  console.log('  PASS', label);
}
async function jsonRequest(method, route, body) {
  const response = await fetch(BASE + route, {
    method, headers: body === undefined ? undefined : { 'Content-Type': 'application/json' },
    body: body === undefined ? undefined : JSON.stringify(body), signal: AbortSignal.timeout(20000)
  });
  const text = await response.text();
  let data;
  try { data = JSON.parse(text); } catch (_) { data = text; }
  return { status: response.status, data };
}
const pause = ms => new Promise(resolve => setTimeout(resolve, ms));

// Inspect both stored and deflated ZIP entries without extracting to disk.
function readZip(buffer) {
  let end = -1;
  for (let i = buffer.length - 22; i >= Math.max(0, buffer.length - 65557); --i) {
    if (buffer.readUInt32LE(i) === 0x06054b50) { end = i; break; }
  }
  if (end < 0) throw new Error('ZIP end record missing');
  const count = buffer.readUInt16LE(end + 10);
  let central = buffer.readUInt32LE(end + 16);
  const files = new Map();
  for (let i = 0; i < count; ++i) {
    if (buffer.readUInt32LE(central) !== 0x02014b50) throw new Error('Invalid ZIP directory');
    const method = buffer.readUInt16LE(central + 10);
    const packedSize = buffer.readUInt32LE(central + 20);
    const size = buffer.readUInt32LE(central + 24);
    const nameLength = buffer.readUInt16LE(central + 28);
    const extra = buffer.readUInt16LE(central + 30), comment = buffer.readUInt16LE(central + 32);
    const local = buffer.readUInt32LE(central + 42);
    const name = buffer.subarray(central + 46, central + 46 + nameLength).toString('utf8');
    if (buffer.readUInt32LE(local) !== 0x04034b50) throw new Error('Invalid ZIP local header');
    const start = local + 30 + buffer.readUInt16LE(local + 26) + buffer.readUInt16LE(local + 28);
    const compressed = buffer.subarray(start, start + packedSize);
    const content = method === 0 ? compressed : method === 8 ? inflateRawSync(compressed) : null;
    if (!content || content.length !== size) throw new Error('Invalid ZIP entry: ' + name);
    if (!name.endsWith('/')) files.set(name, content.toString('utf8'));
    central += 46 + nameLength + extra + comment;
  }
  return files;
}

const scenarios = [
  { id: 'stm32_led', text: '使用 STM32F103C8T6 标准库，实现 PC13 LED 每隔 500ms 闪烁', platform: 'stm32', modules: ['bsp_led'] },
  { id: 'stm32_key_usart', text: '使用 STM32F103C8T6 标准库，实现按键中断控制 LED，每次按下翻转状态，并通过 USART1 输出当前状态，波特率 115200', platform: 'stm32', modules: ['bsp_led', 'bsp_key', 'bsp_usart'] },
  { id: 'stm32_timer', text: '使用 STM32F103C8T6 标准库，通过定时器每隔 500ms 翻转 LED', platform: 'stm32', modules: ['bsp_led', 'bsp_timer'] },
  { id: 'stm32_pwm', text: '使用 STM32F103C8T6 标准库，实现 PWM 呼吸灯，频率 1000Hz，占空比 50%', platform: 'stm32', modules: ['bsp_pwm'] },
  { id: 'stm32_dht_buzzer', text: '使用 STM32F103C8T6 标准库，读取 DHT11 温湿度，高于 35 度开启蜂鸣器报警', platform: 'stm32', modules: ['bsp_dht11', 'bsp_buzzer'] },
  { id: 'arduino_led', text: 'Arduino Uno，每隔 500ms 闪烁 LED，输出可在 Arduino IDE 使用的工程', platform: 'arduino', modules: [] },
  { id: 'arduino_dht_buzzer', text: 'Arduino Uno 读取 DHT11 温湿度，大于 35 度蜂鸣器报警，使用 Arduino IDE', platform: 'arduino', modules: [], dht: true }
];

async function runScenario(scenario) {
  console.log('\n[' + scenario.id + '] ' + scenario.text);
  const entry = { scenario: scenario.id, ok: false };
  report.cases.push(entry);
  try {
    const submitted = await jsonRequest('POST', '/api/task', { input: scenario.text });
    check(submitted.status === 200 && submitted.data.task_id, scenario.id + ': submitted');
    const id = submitted.data.task_id;
    entry.task_id = id;
    entry.url = BASE + '/#task=' + encodeURIComponent(id);
    report.task_ids.push({ scenario: scenario.id, task_id: id, url: entry.url });
    console.log('  TASK', id, entry.url);
    const deadline = Date.now() + TIMEOUT;
    let task;
    while (Date.now() < deadline) {
      const current = await jsonRequest('GET', '/api/task/' + encodeURIComponent(id));
      if (current.status !== 200) throw new Error('Poll HTTP ' + current.status);
      task = current.data;
      if (['done', 'failed', 'cancelled', 'waiting_confirm'].includes(task.status)) break;
      await pause(350);
    }
    entry.status = task && task.status;
    check(task && task.status === 'done', scenario.id + ': source delivery completed', task && task.summary);
    check(task.platform === scenario.platform, scenario.id + ': target platform');
    check(task.spec && task.spec.delivery === 'source_export', scenario.id + ': explicitly source_export');
    const assembled = (task.steps || []).find(s => s.tool === 'project_assemble');
    const files = new Map(((assembled && assembled.files) || []).map(f => [f.name, f.content]));
    entry.files = [...files.keys()];
    check(files.size >= 3, scenario.id + ': assembled files returned by task API');
    check(files.has('README.md') && files.get('README.md').trim().length > 50, scenario.id + ': README.md exported');
    check(files.has('BUILD_STATUS.md'), scenario.id + ': honest build status documentation');
    const source = [...files].filter(([name]) => /\.(c|h|cpp|hpp|ino)$/i.test(name));
    check(source.length > 0 && source.every(([, text]) => typeof text === 'string' && text.trim().length), scenario.id + ': nonempty source files');
    check(source.every(([, text]) => !/\{\{[A-Z_]+\}\}/.test(text)), scenario.id + ': no unresolved code template variables');
    if (scenario.platform === 'stm32') {
      check(task.spec.code_framework === 'spl', scenario.id + ': SPL framework');
      check(files.has('Core/Src/main.c') && files.has('Core/Inc/board.h') && files.has('Core/Src/board.c'), scenario.id + ': main/board separation');
      check(files.has('Keil/MiniEmbedBuddy.uvprojx'), scenario.id + ': Keil project exported');
      check(files.has('project_manifest.json'), scenario.id + ': module manifest exported');
      check(!files.has('platformio.ini'), scenario.id + ': no misleading HAL PlatformIO environment');
      check(source.every(([, text]) => !/\bHAL_[A-Za-z0-9_]*|stm32f1xx_hal/.test(text)), scenario.id + ': no HAL API in SPL source');
      check(source.some(([, text]) => /stm32f10x\.h/.test(text)), scenario.id + ': STM32 standard library include');
      for (const module of scenario.modules) {
        check(files.has('Core/Src/' + module + '.c') && files.has('Core/Inc/' + module + '.h'), scenario.id + ': separate ' + module + '.c/.h');
      }
      check(/Keil|uVision/i.test(files.get('README.md')) && /SPL|标准库|标准外设库/i.test(files.get('README.md')), scenario.id + ': IDE/dependency instructions');
    } else {
      const ino = 'Arduino/MiniEmbedBuddy/MiniEmbedBuddy.ino';
      check(files.has(ino), scenario.id + ': Arduino IDE sketch folder matches .ino name');
      check(files.get(ino) === files.get('src/main.ino'), scenario.id + ': sketch and preview sources match');
      check(/void\s+setup\s*\(/.test(files.get(ino)) && /void\s+loop\s*\(/.test(files.get(ino)), scenario.id + ': Arduino entry points');
      if (scenario.dht) check(/DHT/i.test(files.get('README.md')), scenario.id + ': DHT dependency documented');
    }
    const buildStep = (task.steps || []).find(s => s.tool === 'compile_invoker');
    const build = (buildStep && buildStep.data) || {};
    entry.build = { success: build.success, level: build.level, source_export: build.source_export };
    check(typeof build.success === 'boolean', scenario.id + ': compiler outcome explicit');
    if (process.env.EXPECT_SOURCE_ONLY === '1') check(build.success === false, scenario.id + ': no SDK means unverified source only');
    if (!build.success) {
      check(build.source_export === true, scenario.id + ': failed/missing compiler is not relabeled successful');
      check(/未|not|pending|验证|源码/i.test(files.get('BUILD_STATUS.md')), scenario.id + ': source-only limitation included');
    }
    const response = await fetch(BASE + '/api/zip/' + encodeURIComponent(id), { signal: AbortSignal.timeout(20000) });
    check(response.status === 200, scenario.id + ': ZIP downloadable even for unverified source');
    const zip = Buffer.from(await response.arrayBuffer());
    check(zip.length > 100, scenario.id + ': ZIP nonempty');
    const zipped = readZip(zip);
    check(zipped.has('README.md'), scenario.id + ': ZIP includes local Markdown explanation');
    check([...files].every(([name, text]) => zipped.get(name) === text), scenario.id + ': ZIP retains exact file names and source contents');
    entry.ok = true;
  } catch (error) {
    entry.error = error.message;
    // A transport/parse failure is not necessarily a failed check above.
    if (!error.failureCounted) failures++;
    console.error('  FAIL', scenario.id, error.message);
  }
}

async function diagnosticCase(label, payload, verify) {
  try {
    const r = await jsonRequest('POST', '/api/debug', payload);
    check(r.status === 200 && r.data.ok === true, label + ': endpoint successful');
    const d = r.data.data;
    check(d && d.source === 'local_evidence', label + ': offline evidence analysis');
    check(Array.isArray(d.evidence) && d.evidence.length > 0, label + ': evidence present');
    check(Array.isArray(d.likely_causes) && d.likely_causes.every(c => c.evidence && c.confidence), label + ': candidate causes have evidence/confidence');
    check(Array.isArray(d.steps) && d.steps.length >= 2 && d.steps.every(s => s.method && s.expected && s.if_failed), label + ': actionable ordered verification steps');
    check(typeof r.data.report_markdown === 'string' && r.data.report_markdown.startsWith('# '), label + ': exportable Markdown report');
    verify(d);
  } catch (error) { if (!error.failureCounted) failures++; console.error('  FAIL', label, error.message); }
}

async function main() {
  fs.mkdirSync(OUT, { recursive: true });
  console.log('Studio upgrade acceptance ->', BASE);
  const health = await jsonRequest('GET', '/api/health');
  check(health.status === 200 && health.data.ok, 'service health');
  for (const scenario of scenarios) await runScenario(scenario);
  await diagnosticCase('UART', { platform: 'stm32', category: 'uart', symptom: 'USART1 115200 输出一直乱码，预期每秒输出 OK', log: '复位后仍乱码，外部晶振 8MHz' }, d => {
    check(d.category === 'uart', 'UART: classified as serial fault');
    check(d.missing_info.length > 0, 'UART: missing measurements requested');
  });
  await diagnosticCase('HardFault', { platform: 'stm32', category: 'fault', symptom: 'STM32F103 HardFault', log: 'CFSR=0x00008200 HFSR=0x40000000 BFAR=0x20000004 PC=0x08001234 LR=0x08000101' }, d => {
    check(d.fault_flags.some(f => f.name === 'PRECISERR') && d.fault_flags.some(f => f.name === 'FORCED'), 'HardFault: CFSR/HFSR decoded');
    check(d.registers.some(r => r.name === 'BFAR' && /BFARVALID=1/.test(r.note)), 'HardFault: BFAR valid bit honored');
  });
  await diagnosticCase('Invalid BFAR', { platform: 'stm32', symptom: 'HardFault', log: 'CFSR=0x00000200 BFAR=0x00000000' }, d => {
    check(d.registers.some(r => r.name === 'BFAR' && /不可|BFARVALID=0/.test(r.note)), 'Invalid BFAR: unusable address explicitly marked');
  });
  for (const payload of [{ log: [] }, { platform: 12, symptom: '故障' }, { symptom: {} }, { symptom: '  ' }]) {
    try { const r = await jsonRequest('POST', '/api/debug', payload); check(r.status === 400 && r.data.error, 'debug invalid fields -> HTTP 400', JSON.stringify(payload)); }
    catch (error) { if (!error.failureCounted) failures++; console.error('  FAIL', error.message); }
  }
  const invalidTask = await jsonRequest('POST', '/api/task', { input: [] });
  check(invalidTask.status === 400, 'task invalid input -> HTTP 400');
}

main().catch(error => { if (!error.failureCounted) failures++; console.error('FAIL', error.stack || error.message); }).finally(() => {
  report.finished_at = new Date().toISOString();
  report.failures = failures;
  report.passed_checks = report.checks.filter(c => c.ok).length;
  fs.mkdirSync(OUT, { recursive: true });
  fs.writeFileSync(path.join(OUT, 'results.json'), JSON.stringify(report, null, 2));
  console.log('\nTASKS FOR BROWSER DEMO\n' + report.task_ids.map(t => t.scenario + ': ' + t.task_id + ' ' + t.url).join('\n'));
  console.log('\nRESULT:', report.passed_checks, 'checks passed;', failures, 'failures');
  console.log('Report:', path.join(OUT, 'results.json'));
  process.exitCode = failures ? 1 : 0;
});
