/* Firmware development workflow. Every phase maps to backend steps/files. */
'use strict';

const DAG = {
  expanded: new Set(),
  statusText: { done: '已完成', running: '进行中', failed: '需处理', pending: '待开始', skipped: '已跳过', cancelled: '已取消' },

  phases(task) {
    if (task.project_mode) return [
      { id: 'understand', title: '理解现有工程与修改目标', tools: ['require_parse', 'project_scan'], goal: '识别入口、驱动、头文件与调用关系，明确要保留的框架。' },
      { id: 'design', title: '规划驱动接口与跨文件修改', tools: ['project_plan'], goal: '列出要修改的 .c/.h、接口依赖和业务调用，审核 Diff 后再应用。' },
      { id: 'implement', title: '修改驱动与业务代码', tools: ['project_apply'], goal: '在工作副本中应用已确认的修改，保持驱动与头文件接口一致。' },
      { id: 'verify', title: '编译、定位问题与修复', tools: ['compile_invoker', 'build_error_analyze'], goal: '检查编译器诊断，定位文件和行号；是否真实编译以验证结果为准。' },
      { id: 'deliver', title: '交付源码与修改说明', tools: ['project_export'], goal: '导出完整工程 ZIP、修改报告与变更清单，便于本地继续开发。' }
    ];
    return [
      { id: 'understand', title: '明确功能、芯片与开发环境', tools: ['require_parse', 'board_info_query', 'file_reader'], goal: '确认 MCU、外设功能、时序参数，以及 Keil 标准库或 Arduino IDE 目标。' },
      { id: 'resources', title: '规划引脚、时钟与中断资源', tools: ['pin_validate'], goal: '检查 GPIO 复用、供电电平、定时器/串口资源与中断冲突。' },
      { id: 'drivers', title: '编写独立驱动与头文件接口', tools: ['firmware_codegen'], kind: 'drivers', goal: '把外设初始化、读写和中断处理拆成独立模块，提供 .h 接口供主程序调用。' },
      { id: 'application', title: '编写 main 与业务控制逻辑', tools: ['firmware_codegen'], kind: 'application', goal: '在主程序中调用驱动，实现按键、采样、串口输出和控制时序。' },
      { id: 'docs', title: '整理接线、模块说明与使用步骤', tools: ['hardware_doc_generator', 'bom_generator'], kind: 'docs', goal: '记录接线、器件清单、模块职责和在本地 IDE 中使用的方法。' },
      { id: 'verify', title: '编译检查、定位错误与修复', tools: ['compile_invoker'], goal: '区分源码检查与真实目标编译，不把生成文件当作可烧录固件。' },
      { id: 'deliver', title: '导出代码文件与 Markdown 说明', tools: ['project_assemble', 'file_writer', 'report_exporter'], goal: '交付独立 .c/.h 或 Arduino sketch，以及 .md 说明；ZIP 保留目录结构。' }
    ];
  },

  phaseStatus(steps) {
    if (!steps.length) return 'pending';
    if (steps.some(s => s.status === 'failed')) return 'failed';
    if (steps.some(s => s.status === 'running')) return 'running';
    if (steps.every(s => s.status === 'done')) return 'done';
    if (steps.every(s => s.status === 'done' || s.status === 'skipped')) return 'skipped';
    if (steps.some(s => s.status === 'cancelled')) return 'cancelled';
    return 'pending';
  },

  filesFor(phase, steps) {
    const unique = new Map();
    steps.forEach(s => (s.files || []).forEach(f => {
      const name = f.name || f.path;
      if (name) unique.set(name, f);
    }));
    let files = Array.from(unique.keys());
    if (phase.kind === 'drivers') files = files.filter(p => /\.(c|cpp|h|hpp)$/i.test(p) && !/(^|\/)main\.(c|cpp)$/i.test(p));
    if (phase.kind === 'application') files = files.filter(p => /(^|\/)(main\.(c|cpp)|[^/]+\.ino)$/i.test(p));
    if (phase.kind === 'docs') files = files.filter(p => /\.(md|csv|svg)$/i.test(p));
    return files;
  },

  render(steps, host) {
    host = host || $('#dag-view');
    if (!host) return;
    const task = store.task || {};
    steps = steps || [];
    if (!steps.length) {
      host.innerHTML = '<div class="empty">提交需求后展示引脚规划、驱动拆分、业务代码、编译验证与文件交付</div>';
      return;
    }
    const phases = this.phases(task).map(phase => {
      const related = steps.filter(s => phase.tools.includes(s.tool));
      return { ...phase, steps: related, status: this.phaseStatus(related), files: this.filesFor(phase, related) };
    });
    const done = phases.filter(p => p.status === 'done').length;
    const active = phases.find(p => p.status === 'failed') || phases.find(p => p.status === 'running');
    const spec = task.spec || {};
    const target = task.project_mode ? '保留导入工程框架' : spec.code_framework === 'spl' ? 'STM32 标准外设库 · Keil'
      : task.platform === 'arduino' ? 'Arduino IDE' : task.platform === 'esp32' ? 'ESP32 · Arduino' : task.mcu || '固件工程';
    let html = `<div class="dev-summary"><div><span class="dev-eyebrow">FIRMWARE WORKFLOW</span>` +
      `<h3>${task.project_mode ? '从需求到跨文件修改' : '从功能需求到可维护源码'}</h3><p>${escapeXml(target)}</p></div>` +
      `<div class="dev-count"><b>${done}<small> / ${phases.length}</small></b><span>开发阶段已完成</span></div></div>` +
      `<div class="dev-progress" aria-label="开发阶段进度"><span style="width:${100 * done / phases.length}%"></span></div>` +
      `<div class="dev-current">${active ? '当前：' + escapeXml(active.title) : done === phases.length ? '源码与说明已整理，请查看交付文件和验证结果。' : '按实际执行结果更新；未开始的阶段不会提前显示完成。'}</div>`;
    html += '<div class="dev-phases">' + phases.map((p, index) => this.renderPhase(p, index)).join('') + '</div>';
    html += `<details class="dev-evidence" ${this.expanded.has('all-steps') ? 'open' : ''} data-expand="all-steps"><summary>底层执行记录 · ${steps.length} 步</summary><div class="dev-step-list">` +
      steps.map(s => `<button class="dev-step" data-step="${escapeXml(s.id)}"><span class="dev-state ${escapeXml(s.status)}">${escapeXml(this.statusText[s.status] || s.status)}</span>` +
        `<span>${escapeXml(s.title || s.tool)}</span><code>${escapeXml(s.tool)}</code></button>`).join('') + '</div></details>';
    host.innerHTML = html;
    host.querySelectorAll('[data-expand]').forEach(el => {
      el.ontoggle = () => { if (el.open) this.expanded.add(el.dataset.expand); else this.expanded.delete(el.dataset.expand); };
    });
    host.querySelectorAll('[data-step]').forEach(el => {
      el.onclick = () => { const step = steps.find(s => String(s.id) === el.dataset.step); if (step) showStepDetail(step); };
    });
    host.querySelectorAll('[data-source]').forEach(el => {
      el.onclick = () => { if (typeof switchTab === 'function') switchTab('code'); Editor.open(el.dataset.source); };
    });
  },

  renderPhase(phase, index) {
    const status = this.statusText[phase.status] || phase.status;
    const symbol = phase.status === 'done' ? '✓' : phase.status === 'failed' ? '!' : String(index + 1).padStart(2, '0');
    let detail = '';
    const fw = phase.steps.find(s => s.tool === 'firmware_codegen');
    if (phase.kind === 'drivers' || phase.kind === 'application')
      detail += '<p class="dev-note">驱动和主程序由同一次代码生成步骤产出；这里按开发职责展示，不代表两个独立进度。</p>';
    if (fw && fw.status === 'done' && !phase.files.length && phase.kind === 'drivers')
      detail += '<p class="dev-note">此任务未产生独立驱动文件；简单 Arduino sketch 可以不拆分模块。</p>';
    const compile = phase.steps.find(s => s.tool === 'compile_invoker');
    if (compile && compile.data) {
      const d = compile.data;
      const description = d.level_label || d.level || '待验证';
      detail += `<p class="dev-note">验证结果：${escapeXml(description)}${d.success ? ' · 已通过' : ' · 尚未通过目标编译'}` +
        `${d.attempts ? ' · ' + escapeXml(d.attempts) + ' 次尝试' : ''}${d.fix_rounds ? ' · ' + escapeXml(d.fix_rounds) + ' 轮修复' : ''}</p>`;
    }
    if (phase.files.length) detail += '<div class="dev-files">' + phase.files.map(p =>
      `<button class="dev-file" data-source="${escapeXml(p)}" title="打开 ${escapeXml(p)}">${escapeXml(p)}</button>`).join('') + '</div>';
    const failed = phase.steps.filter(s => s.status === 'failed');
    if (failed.length) detail += '<p class="dev-failure">' + failed.map(s => escapeXml(s.last_error || s.output || s.title)).join('<br>') + '</p>';
    const evidence = phase.steps.map(s => `<button class="dev-step" data-step="${escapeXml(s.id)}">${escapeXml(s.title || s.tool)}` +
      `<span class="dev-state ${escapeXml(s.status)}">${escapeXml(this.statusText[s.status] || s.status)}</span></button>`).join('');
    return `<article class="dev-phase ${escapeXml(phase.status)}"><div class="dev-index">${symbol}</div><div class="dev-phase-body">` +
      `<div class="dev-phase-head"><h4>${escapeXml(phase.title)}</h4><span class="dev-state ${escapeXml(phase.status)}">${escapeXml(status)}</span></div>` +
      `<p class="dev-goal">${escapeXml(phase.goal)}</p>${detail}` +
      `<details data-expand="${phase.id}" ${this.expanded.has(phase.id) ? 'open' : ''}><summary>查看执行证据</summary>` +
      `<div class="dev-step-list">${evidence || '<span class="muted">当前计划没有对应步骤</span>'}</div></details></div></article>`;
  }
};

function escapeXml(s) {
  return String(s === undefined || s === null ? '' : s)
    .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;').replace(/'/g, '&#39;');
}

function showStepDetail(step) {
  const out = (step.output || '').trim();
  const files = (step.files || []).map(f => f.name).join(', ');
  const detail = [
    '步骤 #' + step.id + ' ' + (step.title || ''),
    '工具: ' + (step.tool || ''),
    '状态: ' + (DAG.statusText[step.status] || step.status || ''),
    step.last_error ? '错误: ' + step.last_error : '',
    files ? '文件: ' + files : '',
    out ? '\n' + out : '\n(无输出)'
  ].filter(Boolean).join('\n');
  store.termTab = 'console';
  store.console = store.console || [];
  store.console.push({ t: Date.now(), text: detail, cls: step.status === 'failed' ? 'err' : '' });
  setTermTab('console');
}
