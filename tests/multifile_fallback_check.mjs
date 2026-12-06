/* 回归测试：AI 多文件生成的「显式降级」与「产物工程树」
   1) 以 MINIBUDDY_NO_MULTIFILE=1 启动，强制走模板兜底
   2) 提交一个 STM32 任务，等待完成
   3) 断言 firmware_codegen 输出里写明【已回退到内置模板】且 data.llm_fallback 有原因（不允许静默降级）
   4) 断言 /api/task/:id/files 能返回产物工程树（base=project），即阶段0 修的 no work copy
   用法：node tests/multifile_fallback_check.mjs
   不需要外网；跑完自动关服务。 */
import { spawn } from 'node:child_process';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const WD = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const BASE = 'http://127.0.0.1:8080';
const sleep = ms => new Promise(r => setTimeout(r, ms));

async function waitHealth(tries = 60) {
  for (let i = 0; i < tries; i++) {
    try {
      const r = await fetch(BASE + '/api/health');
      if (r.ok) return true;
    } catch (_) {}
    await sleep(300);
  }
  return false;
}

async function main() {
  const srv = spawn(path.join(WD, 'minibuddy.exe'), [], {
    cwd: WD, stdio: 'ignore', env: { ...process.env, MINIBUDDY_NO_MULTIFILE: '1' }
  });
  let failed = false;
  try {
    if (!await waitHealth()) throw new Error('服务未就绪（端口 8080 被占用？请先关闭 Studio 的窗口）');

    const post = await fetch(BASE + '/api/task', {
      method: 'POST', headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ input: '使用 STM32F103C8T6，读取 DHT11 温湿度，大于 35℃ 开启蜂鸣器报警，输出完整 HAL 工程' })
    });
    const { task_id: id } = await post.json();
    if (!id) throw new Error('提交任务失败');
    console.log('task =', id);

    let t = null;
    const t0 = Date.now();
    while (Date.now() - t0 < 240000) {
      const r = await fetch(`${BASE}/api/task/${id}`);
      t = await r.json();
      if (['done', 'failed', 'cancelled'].includes(t.status)) break;
      await sleep(700);
    }
    console.log('status =', t && t.status);
    if (!t || t.status !== 'done') throw new Error('任务未完成: ' + (t && t.status));

    const cg = (t.steps || []).find(s => s.tool === 'firmware_codegen');
    const out = (cg && cg.output) || '';
    const data = (cg && cg.data) || {};
    console.log('--- codegen 输出首行 ---');
    console.log(out.split('\n').slice(0, 2).join('\n'));
    console.log('--- codegen data ---');
    console.log(JSON.stringify(data));

    const hasNotice = out.includes('已回退到内置模板');
    const hasReason = typeof data.llm_fallback === 'string' && data.llm_fallback.length > 0;
    console.log('显式降级提示   :', hasNotice ? 'PASS' : 'FAIL');
    console.log('降级原因留痕   :', hasReason ? 'PASS (' + data.llm_fallback + ')' : 'FAIL');

    const filesResp = await fetch(`${BASE}/api/task/${id}/files`);
    const files = await filesResp.json();
    const filesOk = files.ok === true && files.base === 'project' && (files.files || []).length > 0;
    console.log('--- /api/task/:id/files ---');
    console.log('ok=%s base=%s count=%d', files.ok, files.base, (files.files || []).length);
    console.log('产物工程树     :', filesOk ? 'PASS' : 'FAIL (' + JSON.stringify(files).slice(0, 160) + ')');

    failed = !(hasNotice && hasReason && filesOk);
  } finally {
    srv.kill('SIGKILL');
  }
  console.log(failed ? '\n[FAIL]' : '\n[PASS] 降级提示与产物工程树均符合预期');
  process.exit(failed ? 1 : 0);
}

main().catch(async e => {
  console.error('[ERROR]', e && e.message || e);
  try {
    const { execSync } = await import('node:child_process');
    execSync('taskkill /IM minibuddy.exe /F', { stdio: 'ignore' });
  } catch (_) {}
  process.exit(2);
});
