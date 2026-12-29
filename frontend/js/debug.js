/* Evidence first: collect a reproducible symptom, inspect observations,
 * then verify one hypothesis at a time. No probe access or firmware execution. */
'use strict';

const DebugDesk = {
  draft: { platform: 'auto', category: 'auto', symptom: '', log: '', code: '' },
  result: null,
  reportInput: null,
  checks: new Set(),
  running: false,
  requestId: 0,

  open() {
    this.injectStyle();
    const d = this.draft;
    openModal({
      title: '调试诊断工作台',
      body: `<div class="debug-intro"><b>先收集证据，再一步步定位。</b><div>粘贴现象、首次报错或故障寄存器，即使离线也能使用。这里分析文本，不连接硬件，不烧录，不将候选原因当作根因。</div></div>
        <div class="debug-form">
          <div><label for="debug-platform">目标平台</label><select id="debug-platform"><option value="auto">自动识别</option><option value="stm32">STM32 / Cortex-M</option><option value="arduino">Arduino Uno / Nano / Mega</option><option value="esp32">ESP32</option></select></div>
          <div><label for="debug-category">问题类型</label><select id="debug-category"><option value="auto">从现象自动识别</option><option value="build">编译 / 链接</option><option value="fault">异常 / 死机</option><option value="flash">连接 / 下载</option><option value="uart">串口 / 乱码</option><option value="i2c">I²C / NACK</option><option value="interrupt">定时器 / 中断</option><option value="gpio">GPIO / LED</option><option value="sensor">传感器读取</option><option value="general">不确定，从基础开始</option></select></div>
          <div class="debug-wide"><label for="debug-symptom">预期行为与实际现象 <span class="muted">· 何时出现？能否稳定复现？</span></label><textarea id="debug-symptom" rows="3" maxlength="2000" placeholder="例如：STM32F103 标准库工程，USART1 115200，预期每秒输出 OK，实际一直乱码；复位后仍然复现。">${esc(d.symptom)}</textarea></div>
          <div class="debug-wide"><div class="debug-label-row"><label for="debug-log">日志 / 错误 / 寄存器现场</label><button class="btn small ghost" id="debug-use-build">填入当前构建日志</button></div><textarea class="debug-mono" id="debug-log" rows="5" maxlength="12000" placeholder="粘贴第一条编译错误附近的日志，或 CFSR=0x00008200 HFSR=0x40000000 BFAR=0x20000004 ...">${esc(d.log)}</textarea></div>
          <details class="debug-wide" ${d.code ? 'open' : ''}><summary>补充相关代码 <span class="muted">· 可选，保留初始化与出错位置</span></summary><div class="debug-label-row"><label for="debug-code">代码片段</label><button class="btn small ghost" id="debug-use-code">填入当前打开的文件</button></div><textarea class="debug-mono" id="debug-code" rows="5" maxlength="10000" placeholder="粘贴相关的 .c / .h / .ino 代码，无需整个工程。">${esc(d.code)}</textarea></details>
        </div>
        <div class="debug-samples"><span class="muted">试用样例</span><button class="btn small ghost" data-debug-sample="fault">HardFault 现场</button><button class="btn small ghost" data-debug-sample="build">Keil 链接错误</button><button class="btn small ghost" data-debug-sample="uart">串口乱码</button></div>
        <div class="debug-toolbar"><button class="btn primary" id="debug-run">分析并生成排查清单</button><span class="muted">Ctrl + Enter 开始 · 草稿在本次页面内保留</span></div>
        <div id="debug-notice" role="status" aria-live="polite"></div>
        <div id="debug-result" aria-live="polite"></div>`,
      buttons: [{ label: '关闭', cls: 'btn ghost' }],
      onMount: () => {
        $('#modal .modal').classList.add('debug-modal');
        $('#debug-platform').value = d.platform;
        $('#debug-category').value = d.category;
        ['platform', 'category', 'symptom', 'log', 'code'].forEach(name => {
          $('#debug-' + name).oninput = () => this.readDraft();
        });
        $('#debug-run').onclick = () => this.run();
        $('#debug-use-code').onclick = () => {
          if (!store.activeFile || !store.files.has(store.activeFile)) { this.notice('先在代码区打开一个文件，再填入代码。', true); return; }
          $('#debug-code').value = (store.files.get(store.activeFile) || '').slice(0, 10000);
          this.readDraft();
          this.notice('已填入 ' + store.activeFile + '，请保留与问题相关的片段。');
        };
        $('#debug-use-build').onclick = () => {
          const log = store.buildLog || (store.build && store.build.log_tail) || '';
          if (!log) { this.notice('当前没有构建日志。可在「构建验证」中先获取日志，或直接粘贴错误信息。', true); return; }
          $('#debug-log').value = log.slice(0, 12000);
          $('#debug-category').value = 'build';
          this.readDraft(); this.notice('已填入构建日志，优先分析第一条错误。');
        };
        $$('[data-debug-sample]').forEach(btn => btn.onclick = () => this.sample(btn.dataset.debugSample));
        $('#modal .modal-body').addEventListener('keydown', e => {
          if ((e.ctrlKey || e.metaKey) && e.key === 'Enter') { e.preventDefault(); this.run(); }
        });
        if (this.result) this.render();
        $('#debug-run').disabled = this.running;
      }
    });
  },

  readDraft() {
    for (const name of ['platform', 'category', 'symptom', 'log', 'code']) {
      const el = $('#debug-' + name);
      if (el) this.draft[name] = el.value;
    }
    return { ...this.draft };
  },

  sample(type) {
    if (this.running) return;
    const samples = {
      fault: { platform: 'stm32', category: 'fault', symptom: 'STM32F103 访问数组后进入 HardFault。以下为异常现场的寄存器读数，尚未确认根因。', log: 'CFSR=0x00008200\nHFSR=0x40000000\nBFAR=0x20005000\nPC=0x08001234\nLR=0x08001101\nMSP=0x20004F80', code: '' },
      build: { platform: 'stm32', category: 'build', symptom: 'Keil 标准库工程新增 led.c / led.h 后，编译结束链接失败。', log: '.\\Objects\\app.axf: Error: L6218E: Undefined symbol LED_Init (referred from main.o).\nTarget not created.', code: '#include "led.h"\n\nint main(void)\n{\n    LED_Init();\n    while (1) { }\n}' },
      uart: { platform: 'stm32', category: 'uart', symptom: 'STM32F103 标准库工程，USART1 初始化为 115200，串口助手也设为 115200，预期输出 OK，实际一直乱码。', log: '', code: '' }
    };
    this.draft = { ...samples[type] };
    for (const [key, value] of Object.entries(this.draft)) $('#debug-' + key).value = value;
    this.result = null; this.checks.clear();
    $('#debug-result').innerHTML = '';
    this.notice('样例已填入，点击「分析并生成排查清单」。也可以替换成你的实际现场。');
  },

  notice(message, bad) {
    const el = $('#debug-notice');
    if (!el) return;
    el.className = message ? 'debug-notice' + (bad ? ' error' : '') : '';
    el.textContent = message;
  },

  async run() {
    if (this.running) return;
    const input = this.readDraft();
    if (!input.symptom.trim() && !input.log.trim()) { this.notice('先写下实际现象，或粘贴错误日志。', true); $('#debug-symptom').focus(); return; }
    this.running = true;
    const serial = ++this.requestId;
    const button = $('#debug-run');
    button.disabled = true; button.textContent = '正在分析证据…';
    this.notice('正在解析现象与现场值，不会连接硬件或执行代码。');
    const controller = new AbortController();
    const timeout = setTimeout(() => controller.abort(), 20000);
    try {
      const result = await API.request('/api/debug', { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(input), signal: controller.signal });
      if (!result || !result.ok || !result.data) throw new Error((result && result.error) || '诊断服务没有返回完整结果');
      if (serial !== this.requestId) return;
      this.result = result; this.reportInput = input; this.checks.clear();
      if ($('#debug-result')) {
        this.render();
        this.notice('排查清单已生成。按顺序验证并勾选完成项，再补充新证据重新分析。');
        $('#debug-result').scrollIntoView({ behavior: 'smooth', block: 'start' });
      }
    } catch (error) {
      this.notice(error.name === 'AbortError' ? '诊断请求超时，草稿已保留。确认服务器运行后重试。' : '分析失败：' + error.message, true);
    } finally {
      clearTimeout(timeout); this.running = false;
      const btn = $('#debug-run');
      if (btn) { btn.disabled = false; btn.textContent = '分析并生成排查清单'; }
    }
  },

  render() {
    const host = $('#debug-result');
    if (!host || !this.result) return;
    const d = this.result.data;
    const list = value => Array.isArray(value) ? value : [];
    const causes = list(d.likely_causes), steps = list(d.steps), registers = list(d.registers), flags = list(d.fault_flags);
    host.innerHTML = `<section class="debug-summary"><div><span class="badge">本地证据分析</span> <span class="badge">${esc(d.matched_fault)}</span> <span class="badge">${esc(d.platform)}</span></div><h3>诊断线索与验证计划</h3><p>${esc(d.summary)}</p><div class="debug-toolbar"><button class="btn small" id="debug-copy">复制诊断报告</button><button class="btn small" id="debug-export">导出 .md</button><span class="muted" id="debug-progress"></span></div></section>
      <details class="debug-section" open><summary>1 · 当前证据</summary><dl class="debug-evidence">${list(d.evidence).map(e => `<dt>${esc(e.label)}</dt><dd>${esc(e.value)}</dd>`).join('')}</dl></details>
      ${registers.length ? `<details class="debug-section" open><summary>寄存器现场与有效性</summary><div class="debug-table"><table class="tbl"><thead><tr><th>寄存器</th><th>现场值</th><th>解释</th></tr></thead><tbody>${registers.map(r => `<tr><td>${esc(r.name)}</td><td><code>${esc(r.value)}</code></td><td>${esc(r.note)}</td></tr>`).join('')}</tbody></table></div>${flags.length ? '<div class="debug-flags">' + flags.map(f => `<div><code>${esc(f.register)}[${f.bit}] · ${esc(f.name)}</code><span>${esc(f.meaning)}</span></div>`).join('') + '</div>' : '<p class="muted">未检测到已定义的非零故障标记，不代表没有问题。</p>'}</details>` : ''}
      <section class="debug-section"><h4>2 · 需要验证的原因</h4><div class="debug-causes">${causes.map((c, i) => `<article><b>${i + 1}. ${esc(c.reason)}</b><span class="debug-confidence">${esc(c.confidence || '待验证')}</span><p>依据：${esc(c.evidence)}</p><p class="muted">${esc(c.explanation)}</p></article>`).join('')}</div></section>
      <section class="debug-section"><h4>3 · 按顺序验证</h4><p class="muted">每步写明操作、预期和下一步。勾选表示你已完成此验证，不代表故障已修好。</p><div class="debug-steps">${steps.map((s, i) => `<article><label class="debug-step-title"><input type="checkbox" data-debug-check="${i}" ${this.checks.has(i) ? 'checked' : ''}><b>${i + 1}. ${esc(s.step)}</b></label><div class="debug-step-body"><p><strong>操作</strong>${esc(s.method)}</p><p><strong>预期</strong>${esc(s.expected)}</p><p><strong>不符合时</strong>${esc(s.if_failed)}</p></div></article>`).join('')}</div></section>
      ${list(d.missing_info).length ? `<section class="debug-section debug-missing"><h4>4 · 补充这些信息会更准确</h4><ul>${list(d.missing_info).map(m => `<li>${esc(m)}</li>`).join('')}</ul><p class="muted">在上方补充日志/代码，再次分析即可；不会自动修改你的工程。</p></section>` : ''}
      <section class="debug-section"><h4>修复方向</h4><ul>${list(d.suggestions).map(s => `<li>${esc(s)}</li>`).join('')}</ul></section>
      <p class="muted debug-references">工作流参考 <a href="https://github.com/memfault/interrupt/tree/master/example/cortex-m-fault-debug" target="_blank" rel="noopener">Memfault</a> 与 <a href="https://github.com/cvra/arm-cortex-tools/blob/master/fault.c" target="_blank" rel="noopener">CVRA</a> 的异常现场捕获和寄存器解释方式。此工具分析的是你提供的文本，未读取实机寄存器。</p>`;
    $$('[data-debug-check]').forEach(box => box.onchange = () => {
      const index = Number(box.dataset.debugCheck);
      box.checked ? this.checks.add(index) : this.checks.delete(index);
      this.progress();
    });
    $('#debug-copy').onclick = async () => {
      try { await Editor.copyText(this.markdown()); toast('诊断报告已复制', 'ok'); }
      catch (_) { this.notice('自动复制失败，可使用「导出 .md」保存诊断报告。', true); }
    };
    $('#debug-export').onclick = () => {
      const filename = 'debug-report-' + new Date().toISOString().slice(0, 10) + '.md';
      Editor.download(filename, this.markdown());
      toast('已导出诊断报告', 'ok');
    };
    this.progress();
  },

  progress() {
    const el = $('#debug-progress');
    if (el && this.result) el.textContent = `已验证 ${this.checks.size} / ${(this.result.data.steps || []).length} 项`;
  },

  markdown() {
    if (!this.result) return '';
    const d = this.result.data, input = this.reportInput || {};
    let md = this.result.report_markdown || this.result.output || '';
    md += '\n## 本次验证进度\n\n';
    (d.steps || []).forEach((s, i) => { md += '- [' + (this.checks.has(i) ? 'x' : ' ') + '] ' + s.step + '\n'; });
    const fence = text => '`'.repeat(Math.max(3, ...((text.match(/`+/g) || []).map(s => s.length + 1))));
    if (input.log) { const f = fence(input.log); md += '\n## 原始日志\n\n' + f + 'text\n' + input.log + '\n' + f + '\n'; }
    if (input.code) { const f = fence(input.code); md += '\n## 相关代码\n\n' + f + 'c\n' + input.code + '\n' + f + '\n'; }
    return md;
  },

  injectStyle() {
    if ($('#debug-style')) return;
    const style = document.createElement('style'); style.id = 'debug-style';
    style.textContent = `.debug-modal{width:min(1060px,96vw);max-height:92vh}.debug-modal .modal-head{position:sticky;top:0;background:var(--panel);z-index:2}.debug-intro{background:var(--accent-soft);border:1px solid var(--border-2);padding:14px;border-radius:10px;color:var(--text-2);line-height:1.8}.debug-intro b{color:var(--text)}.debug-form{display:grid;grid-template-columns:1fr 1fr;gap:4px 16px;margin-top:10px}.debug-wide{grid-column:1/-1}.debug-mono{font-family:var(--mono)!important;font-size:12px;tab-size:4;white-space:pre;overflow:auto}.debug-form textarea{line-height:1.6;resize:vertical;max-height:400px}.debug-form summary{cursor:pointer;padding:10px 0;color:var(--text-2)}.debug-label-row,.debug-toolbar,.debug-samples{display:flex;flex-wrap:wrap;gap:8px;align-items:center}.debug-label-row{justify-content:space-between;margin:8px 0 4px}.debug-label-row label{margin:0}.debug-toolbar{margin:14px 0}.debug-samples{margin-top:12px}.debug-notice{border-left:3px solid var(--accent);background:var(--accent-soft);padding:10px 12px;margin:10px 0}.debug-notice.error{border-color:var(--red);background:var(--red-soft)}.debug-summary{border-top:1px solid var(--border-2);padding-top:20px;margin-top:18px}.debug-summary h3{margin:14px 0 5px}.debug-summary p{color:var(--text-2)}.debug-section{margin-top:14px;border:1px solid var(--border);border-radius:10px;padding:14px}.debug-section summary{cursor:pointer;font-weight:600}.debug-section h4{margin:0 0 10px;font-size:13px}.debug-evidence{display:grid;grid-template-columns:95px 1fr;gap:8px;margin:12px 0 0}.debug-evidence dt{color:var(--text-3)}.debug-evidence dd{margin:0;overflow-wrap:anywhere;white-space:pre-wrap}.debug-causes{display:grid;gap:10px}.debug-causes article{padding:10px;background:var(--panel-2);border-radius:7px}.debug-confidence{font-size:10px;color:var(--amber);display:block;margin-top:3px}.debug-causes p{margin:5px 0}.debug-steps article+article{margin-top:12px;padding-top:10px;border-top:1px solid var(--border)}.debug-step-title{display:flex!important;align-items:center;gap:9px;color:var(--text)!important;font-size:13px!important;cursor:pointer}.debug-step-title input{accent-color:var(--accent);width:17px;height:17px}.debug-step-body{padding-left:26px}.debug-step-body p{display:grid;grid-template-columns:62px 1fr;gap:10px;margin:7px 0;color:var(--text-2)}.debug-step-body strong{color:var(--text-3);font-size:11px}.debug-missing{border-color:var(--border-2);background:var(--panel-2)}.debug-missing li{padding:3px 0}.debug-table{overflow:auto}.debug-flags{display:grid;gap:6px;margin-top:12px}.debug-flags div{padding:8px;background:var(--amber-soft);border-radius:6px;display:flex;flex-wrap:wrap;gap:10px}.debug-flags code{color:var(--amber)}.debug-references{margin:15px 0;font-size:11px;line-height:1.8}.debug-references a{color:var(--accent)}@media(max-width:650px){.debug-form{grid-template-columns:1fr}.debug-wide{grid-column:auto}.debug-step-body{padding-left:0}.debug-evidence{grid-template-columns:70px 1fr}.debug-summary .debug-toolbar .btn{flex:1}}`;
    document.head.appendChild(style);
  }
};
