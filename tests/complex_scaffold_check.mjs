/* 验证「复杂需求」在无 LLM 时也能交付可用骨架（而不是直接失败）
   用法：node tests/complex_scaffold_check.mjs */
import { spawn } from 'node:child_process';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const WD = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const PORT = 8082;
const B = `http://127.0.0.1:${PORT}`;
const sleep = ms => new Promise(r => setTimeout(r, ms));
const INPUT = process.argv[2] || 'stm32生成mpu6050驱动';

async function waitHealth(tries = 80) {
  for (let i = 0; i < tries; i++) {
    try { const r = await fetch(B + '/api/health'); if (r.ok) return true; } catch (_) {}
    await sleep(300);
  }
  return false;
}

const srv = spawn(path.join(WD, 'minibuddy.exe'), [], {
  cwd: WD, stdio: 'ignore',
  env: { ...process.env, PORT: String(PORT), MINIBUDDY_NO_LLM: '1' }
});
let pass = false;
try {
  if (!await waitHealth()) throw new Error('服务未就绪（端口被占用？）');
  const r = await fetch(B + '/api/task', {
    method: 'POST', headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ input: INPUT })
  });
  const { task_id: id } = await r.json();
  console.log('input =', INPUT, '\ntask  =', id);

  let t = null;
  const t0 = Date.now();
  while (Date.now() - t0 < 300000) {
    t = await (await fetch(`${B}/api/task/${id}`)).json();
    if (['done', 'failed', 'cancelled'].includes(t.status)) break;
    await sleep(800);
  }
  console.log('status =', t && t.status);
  console.log('summary=', t && t.summary);

  const cg = (t.steps || []).find(s => s.tool === 'firmware_codegen');
  console.log('\n--- codegen 输出 ---');
  console.log((cg && cg.output || '').split('\n').slice(0, 5).join('\n'));
  console.log('--- 生成的文件 ---');
  console.log((cg && cg.files || []).map(f => f.name).join(', '));
  console.log('--- codegen data ---');
  console.log(JSON.stringify(cg && cg.data || {}).slice(0, 300));

  const comp = (t.steps || []).find(s => s.tool === 'compile_invoker');
  const lvl = comp && comp.data ? comp.data.level : null;
  console.log('\n编译验证等级 =', lvl, '  错误 =', (comp && comp.data && comp.data.error || '').slice(0, 120));

  const files = (cg && cg.files || []).map(f => f.name);
  const scaffoldOk = files.some(n => /\.c$/.test(n)) && files.some(n => /\.h$/.test(n)) &&
                     files.includes('README.md') && files.includes('wiring.md');
  const statusOk = t.status === 'done';
  pass = scaffoldOk && statusOk;
  console.log('\n骨架完整(有.c/.h/README/wiring):', scaffoldOk ? 'PASS' : 'FAIL');
  console.log('任务未判死(done):', statusOk ? 'PASS' : 'FAIL');
} finally {
  srv.kill('SIGKILL');
}
console.log(pass ? '\n[PASS] 复杂需求在无 LLM 时也能交付可用骨架' : '\n[FAIL]');
process.exit(pass ? 0 : 1);
