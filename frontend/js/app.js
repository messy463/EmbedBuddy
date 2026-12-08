/* ============================================================
   app.js — Studio 主逻辑：工作区 / 任务轮询 / 面板 / 导入 / 工具
   ============================================================ */
'use strict';

let pollTimer = null;
let pollBusy = false;

/* ================= 启动 ================= */
document.addEventListener('DOMContentLoaded', () => {
  initTheme();
  bindLayout();
  bindTopbar();
  bindSidebarTools();
  bindTerminal();
  bindImport();
  Agent.bind();
  Editor.loader = loadFileContent;
  refreshConfig();
  refreshWorkspace();
  refreshPeripherals();
  ensureToolchain();
  // 深链接：#task=task_12 / #project=proj_1
  const hash = new URLSearchParams(String(location.hash || '').replace(/^#/, ''));
  const requestedTab = hash.get('tab');
  const openRequestedTab = () => {
    if (['code','dag','hardware','diff','build','result'].includes(requestedTab)) switchTab(requestedTab);
  };
  if (hash.get('task')) {
    setTimeout(async () => { await loadTask(hash.get('task')); openRequestedTab(); }, 300);
  } else if (hash.get('project')) {
    store.projectId = hash.get('project');
    setTimeout(async () => { await loadProject(store.projectId); openRequestedTab(); }, 300);
  } else openRequestedTab();
  window.addEventListener('error', e => {
    logConsole('前端错误: ' + (e.message || e.error), 'err');
  });
  logConsole('嵌入式单片机工程辅助Agent 已加载', 'ok');
});

/* ================= 主题 ================= */
function initTheme() {
  const saved = localStorage.getItem('mwb-theme');
  if (saved) document.documentElement.setAttribute('data-theme', saved);
  const btn = $('#btn-theme');
  if (btn) btn.onclick = () => {
    const cur = document.documentElement.getAttribute('data-theme') === 'light' ? 'dark' : 'light';
    document.documentElement.setAttribute('data-theme', cur);
    localStorage.setItem('mwb-theme', cur);
  };
}

/* ================= 布局与标签 ================= */
function bindLayout() {
  // 小屏侧栏开关
  const btn = document.createElement('button');
  btn.id = 'btn-sidebar';
  btn.className = 'icon-btn';
  btn.textContent = '☰';
  btn.title = '显示/隐藏资源管理器';
  btn.onclick = () => $('#sidebar').classList.toggle('open');
  $('.top-actions').prepend(btn);

  $$('.side-tabs button').forEach(b => {
    b.onclick = () => {
      $$('.side-tabs button').forEach(x => x.classList.remove('active'));
      b.classList.add('active');
      $$('.side-pane').forEach(p => p.classList.remove('active'));
      const pane = $('#side-' + b.dataset.side);
      if (pane) pane.classList.add('active');
    };
  });

  $$('#center-tabs button[data-tab]').forEach(b => {
    b.onclick = () => switchTab(b.dataset.tab);
  });

  $$('.term-tabs button[data-term]').forEach(b => {
    b.onclick = () => setTermTab(b.dataset.term);
  });
}

function switchTab(name) {
  $$('#center-tabs button[data-tab]').forEach(b => b.classList.toggle('active', b.dataset.tab === name));
  $$('.tab-pane').forEach(p => p.classList.toggle('active', p.id === 'tab-' + name));
  if (name === 'dag' && store.task) DAG.render(store.task.steps || []);
  if (name === 'build' && store.task) {
    ensureToolchain().then(() => { if (store.task) renderBuildPanel(store.task); });
    renderBuildPanel(store.task);
  }
  if (name === 'result' && store.task) renderResultPanel(store.task);
  if (name === 'hardware' && store.task && typeof DiagramView !== 'undefined') DiagramView.render(store.task);
  if (name === 'diff') showDiffForCurrent();
}

function setTermTab(name) {
  store.termTab = name;
  $$('.term-tabs button[data-term]').forEach(b => b.classList.toggle('active', b.dataset.term === name));
  renderTerminal();
}

/* ================= 顶部栏 ================= */
function bindTopbar() {
  $('#btn-new-task').onclick = () => {
    Agent.setMode('generate');
    $$('#agent-mode button').forEach(b => b.classList.toggle('active', b.dataset.mode === 'generate'));
    $('#prompt').focus();
    if (store.taskId) { store.taskId = null; store.task = null; }
  };
  $('#btn-api').onclick = openLlmConfig;
  $('#btn-explain').onclick = explainCurrentLine;
  $('#btn-refresh-ws').onclick = async () => {
    if (store.fsRoot) {
      try { await IDE.refreshTree(); } catch (e) { toast(e.message, 'err'); }
    }
    await refreshWorkspace();
  };
  $('#btn-refresh-tasks').onclick = refreshWorkspace;
}

/* ================= 侧栏工具（保留原有能力） ================= */
function bindSidebarTools() {
  $('#btn-datasheet').onclick = openDatasheet;
  $('#btn-debug').onclick = openDebug;
  $('#btn-library').onclick = openLibrary;
  $('#btn-resources').onclick = openResources;
  $('#btn-memory').onclick = openMemory;
  $('#btn-tools').onclick = openTools;
  $('#btn-deps').onclick = openDeps;
}

/* ================= 终端 ================= */
function bindTerminal() {
  $('#term-clear').onclick = () => {
    if (store.termTab === 'console') store.console = [];
    if (store.termTab === 'events') store.eventsView = [];
    if (store.termTab === 'build') store.buildLog = '';
    renderTerminal();
  };
}

function renderTerminal() {
  const body = $('#term-body');
  if (!body) return;
  const hint = $('#term-hint');
  let html = '';
  if (store.termTab === 'events') {
    const task = store.task;
    if (hint) hint.textContent = task ? '任务 ' + task.id + ' 事件流' : '实时任务事件';
    const evs = (task && task.events) || [];
    if (!evs.length) html = '<span class="muted">暂无事件</span>';
    evs.forEach(e => {
      const cls = /fail|error|cancel|limit|stall/.test(e.type) ? 'err'
        : /done|ok/.test(e.type) ? 'ok' : (/retry|skip|replan|await/.test(e.type) ? 'warn' : '');
      html += `<span class="term-line ${cls}"><span class="t">${fmtTime(e.ts)}</span>` +
        `<span class="tag">[${esc(e.type)}]</span>${esc(e.message || '')}</span>`;
    });
  } else if (store.termTab === 'build') {
    if (hint) hint.textContent = '真实编译日志';
    html = store.buildLog ? esc(store.buildLog) : '<span class="muted">暂无编译日志（任务执行编译后显示）</span>';
  } else {
    if (hint) hint.textContent = 'Studio 输出';
    const items = store.console || [];
    if (!items.length) html = '<span class="muted">暂无输出</span>';
    items.forEach(c => {
      html += `<span class="term-line ${c.cls || ''}"><span class="t">${fmtTime(c.t)}</span>${esc(c.text)}</span>`;
    });
  }
  body.innerHTML = html;
  body.scrollTop = body.scrollHeight;
}

/* ================= 配置 / 工作区 / 组件 ================= */
async function refreshConfig() {
  const pill = $('#llm-status');
  try {
    const cfg = await API.get('/api/config');
    store.online = !!cfg.online;
    const localKey = (typeof localLlmKey === 'function') ? localLlmKey() : '';
    const on = cfg.online ? !!localKey : (cfg.enabled && cfg.has_key);
    pill.innerHTML = `<i class="dot ${on ? '' : 'off'}"></i>` +
      (cfg.online
        ? (localKey ? '自带 Key · 已配置' : '请填你的 Key')
        : (on ? (cfg.model + ' · 已连接') : '规则引擎'));
    pill.title = cfg.online
      ? '线上版：Key 只存在你的浏览器，不会上传服务器'
      : (cfg.enabled ? ('模型：' + cfg.model + (cfg.has_key ? '' : '（未配置 Key）')) : '未启用大模型');
    // 线上模式关闭了本地文件 API，隐藏「打开文件夹」入口
    const fb = $('#btn-open-folder');
    if (fb) fb.style.display = cfg.online ? 'none' : '';
    if (cfg.online && !localKey) {
      const chip = $('#online-hint');
      if (chip) chip.style.display = '';
    }
  } catch (e) {
    pill.innerHTML = '<i class="dot warn"></i>配置未知';
  }
}

async function refreshWorkspace() {
  try {
    const ws = await API.get('/api/workspace');
    if (typeof IDE !== 'undefined') ws.projects = [...IDE.recent(), ...(ws.projects || [])];
    store.workspace = ws;
    renderTaskList(ws.tasks || []);
    renderProjectList(ws.projects || []);
    Agent.updateProjects(ws.projects || []);
    renderComponentChips();
  } catch (e) {
    toast('加载工作区失败：' + e.message, 'err');
  }
}

function renderTaskList(tasks) {
  const host = $('#task-list');
  if (!host) return;
  if (!tasks.length) { host.innerHTML = '<div class="empty">暂无任务</div>'; return; }
  host.innerHTML = tasks.slice(0, 40).map(t => {
    const st = t.status || '';
    const cls = st === 'done' ? 'ok' : (st === 'failed' ? 'fail' : (st === 'running' || st === 'waiting_confirm' ? 'warn' : ''));
    return `<div class="item" data-task="${esc(t.id)}">
      <b>${esc(t.id)} ${t.project_mode ? '· 工程修改' : ''}</b>
      <div class="meta"><span class="badge ${cls}">${esc(st || 'unknown')}</span>
      ${t.has_zip ? '<span>ZIP</span>' : ''}${t.has_build ? '<span>构建</span>' : ''}</div>
    </div>`;
  }).join('');
  $$('#task-list .item').forEach(el => {
    el.onclick = () => loadTask(el.dataset.task);
  });
}

function renderProjectList(projects) {
  const host = $('#project-list');
  if (!host) return;
  if (!projects.length) { host.innerHTML = '<div class="empty">打开或新建工程后会显示在这里</div>'; return; }
  host.innerHTML = projects.map(p => `<div class="item" data-project="${esc(p.project_id)}">
      <b>${esc(p.name && p.name !== 'input' ? p.name : p.project_id)}</b>
      <div class="meta"><span>${esc(p.path || p.project_id)}</span><span>${esc(p.mcu || '')}</span><span>${esc(p.build_system || '')}</span><span>${p.files} 文件</span></div>
    </div>`).join('');
  $$('#project-list .item').forEach(el => {
    el.onclick = () => {
      loadProject(el.dataset.project);
    };
  });
}

async function refreshPeripherals() {
  try {
    const per = await API.get('/api/peripherals');
    store.peripherals = per;
    const list = $('#periph-list');
    if (list) {
      const comps = per.components || [];
      list.innerHTML = comps.map(c => `<div class="item"><b>${esc(c.name)}</b>
        <div class="meta"><span>${esc(c.id)}</span><span>${esc(c.category || '')}</span></div>
        <div class="meta">${esc((c.resources || []).join(' / '))}</div></div>`).join('') ||
        '<div class="empty">后端未返回组件</div>';
    }
    renderComponentChips();
  } catch (e) {
    logConsole('加载外设组件失败: ' + e.message, 'err');
  }
}

function renderComponentChips() {
  const host = $('#component-list');
  if (!host) return;
  const task = store.task;
  let comps = (task && task.spec && task.spec.components) || [];
  if (!comps.length && store.peripherals) comps = (store.peripherals.components || []).slice(0, 8);
  host.innerHTML = comps.map(c => `<span class="chip">${esc(c.name || c.id)}</span>`).join('') ||
    '<span class="empty">暂无组件</span>';
}

/* ================= 任务加载 / 轮询 ================= */
function startTask(taskId) {
  if (typeof IDE !== 'undefined') IDE.unbindDisk();
  store.taskId = taskId;
  history.replaceState(null, '', '#task=' + encodeURIComponent(taskId));
  store.task = null;
  store.files = new Map();
  store.openTabs = [];
  store.activeFile = null;
  store.diffKey = '';
  store.lastDiff = '';
  store.diffMissing = {};
  Editor.setTreeFiles([]);
  store.diagnostics = [];
  store.buildLog = '';
  store.lastDiff = '';
  store.eventsSeen = 0;
  $('#btn-cancel-task').style.display = '';
  $('#btn-open-zip').style.display = 'none';
  setTaskBadge('执行中', 'run');
  $('#build-status').innerHTML = '<i class="dot warn"></i>执行中';
  clearPoll();
  pollTask();
}

function clearPoll() {
  if (pollTimer) { clearTimeout(pollTimer); pollTimer = null; }
}

async function pollTask() {
  if (!store.taskId || pollBusy) return;
  pollBusy = true;
  try {
    const task = await API.get('/api/task/' + store.taskId);
    if (task.id !== store.taskId) return;
    store.task = task;
    await applyTask(task);
    if (task.id !== store.taskId) return;
    const terminal = ['done', 'failed', 'cancelled'].includes(task.status);
    const waiting = task.status === 'waiting_confirm';
    if (!terminal && !waiting) {
      pollTimer = setTimeout(pollTask, 600);
    } else if (waiting) {
      setTaskBadge('待确认', 'run');
      $('#btn-cancel-task').style.display = '';
      pollTimer = setTimeout(pollTask, 1500);
    } else {
      finalizeTask(task);
    }
  } catch (e) {
    logConsole('轮询失败: ' + e.message, 'err');
    pollTimer = setTimeout(pollTask, 1500);
  } finally {
    pollBusy = false;
  }
}

async function finalizeTask(task) {
  clearPoll();
  setTaskBadge(task.status === 'done' ? '已完成' : (task.status === 'failed' ? '失败' : '已取消'),
    task.status === 'done' ? 'done' : 'fail');
  $('#build-status').innerHTML = task.status === 'done'
    ? '<i class="dot"></i>' + (task.spec && task.spec.delivery === 'source_export' ? '源码已交付' : '任务完成')
    : '<i class="dot warn"></i>' + (task.status === 'failed' ? '任务失败' : '已取消');
  $('#btn-cancel-task').style.display = 'none';
  if (task.status === 'done') $('#btn-open-zip').style.display = '';
  await loadBuildLog(task.id);
  renderTerminal();
  if (store.activeFile && store.files.has(store.activeFile)) {
    Editor.renderContent(store.files.get(store.activeFile));
  }
  refreshWorkspace();
}

function setTaskBadge(text, cls) {
  const el = $('#task-badge');
  if (!el) return;
  el.textContent = text;
  el.className = 'task-badge ' + (cls || '');
}

async function applyTask(task) {
  // 状态
  const stMap = { pending: '排队中', running: '执行中', waiting_confirm: '待确认', done: '已完成', failed: '失败', cancelled: '已取消', archived: '历史产物' };
  setTaskBadge(stMap[task.status] || task.status, task.status === 'done' ? 'done' : (task.status === 'failed' ? 'fail' : 'run'));
  $('#agent-dot').className = 'live-dot ' + (task.status === 'failed' ? 'err' : (['done', 'cancelled', 'archived'].includes(task.status) ? '' : 'on'));
  $('#btn-cancel-task').style.display = ['done', 'failed', 'cancelled', 'archived'].includes(task.status) ? 'none' : '';
  const generationStatus = $('#generation-status');
  if (generationStatus) {
    const progress=task.generation_progress;
    generationStatus.hidden=!progress;
    if (progress) {
      const stage={planning:'正在设计模块与公共接口',generating:'正在逐文件生成',validating:'正在检查代码和接口',failed:'生成阶段出现错误'}[progress.stage] || progress.stage;
      generationStatus.textContent=(task.status==='done' ? '文件已生成并交付' : stage) +
        (progress.total ? ' '+progress.completed+'/'+progress.total : '') +
        (progress.file ? ' · '+progress.file : '') +
        (progress.error?.message ? ' · '+progress.error.message : '');
    }
  }

  // 文件树（工程修改任务需要等待工程文件列表）
  await loadTaskFiles(task);
  if (task.id !== store.taskId) return;
  if (typeof DiagramView !== 'undefined') {
    await DiagramView.load(task);
    if (task.id !== store.taskId) return;
    DiagramView.render(task);
  }
  // 流程 / 构建 / 成品
  DAG.render(task.steps || []);
  renderBuildPanel(task);
  renderResultPanel(task);
  renderTerminal();
  renderComponentChips();
  Agent.onTask(task);
  if (task.project_mode) showDiffForCurrent();
  if (task.status === 'waiting_confirm' && !task.project_mode) showDangerConfirm(task);
  updateDiagnostics(task);
}

function updateDiagnostics(task) {
  const comp = (task.steps || []).find(s => s.tool === 'compile_invoker');
  const list = (comp && comp.data && comp.data.diagnostics) || [];
  store.diagnostics = list;
  Editor.setDiagnostics(list);
}

async function loadTaskFiles(task) {
  const files = new Map();
  (task.steps || []).forEach(step => {
    (step.files || []).forEach(f => {
      if (f && typeof f.name === 'string' && typeof f.content === 'string') files.set(f.name, f.content);
    });
    const data = step.data || {};
    if (Array.isArray(data.scaffold)) {
      data.scaffold.forEach(f => { if (f && f.name && f.content !== undefined) files.set(f.name, f.content); });
    }
  });
  if (task.project_mode) {
    // 工程修改任务：文件来自该任务的 work 工作副本
    try {
      if (store.fsRoot && typeof IDE !== 'undefined') IDE.unbindDisk();
      const info = await API.get('/api/task/' + task.id + '/files');
      if (task.id !== store.taskId) return;
      store.projectBase = info.base || 'work';
      const list = (info.files || []).map(f => ({ path: f.path, size: f.size }));
      store.treeFiles = new Map(list.map(f => [f.path, { size: f.size }]));
      if (!store.openTabs.length) {
        const preferred = list.find(f => f.path.endsWith('main.c')) || list.find(f => f.path.endsWith('.md')) || list[0];
        if (preferred) await Editor.open(preferred.path);
      }
      Editor.renderTree();
      return;
    } catch (e) { /* 回退到步骤文件 */ }
  }
  // 生成任务：产物已落盘到 output/<task>/project，绑定为可编辑工作区
  // （只绑一次，避免 400ms 轮询反复拉目录；目录不存在时保持内存视图）
  if (task.status === 'done' && typeof IDE !== 'undefined' && IDE.ready &&
      store.boundTaskId !== task.id) {
    store.boundTaskId = task.id;
    try {
      const h = await API.get('/api/health');
      if (task.id !== store.taskId) return;
      const base = String(h.cwd || '').replace(/\\/g, '/').replace(/\/+$/, '');
      if (base) {
        if (await IDE.openFolder(base + '/output/' + task.id + '/project', { task: true })) return;
        store.boundTaskId = null;
      }
    } catch (e) {
      store.boundTaskId = null;   // 绑定失败，下次再试
    }
  }
  if (files.size) {
    const before = store.treeFiles ? store.treeFiles.size : 0;
    store.files = files;
    store.treeFiles = new Map(Array.from(files.keys()).map(p => [p, { size: files.get(p).length }]));
    Editor.renderTree();
    if (!store.openTabs.length) {
      const list = Array.from(files.keys());
      const preferred = list.find(p => /(^|\/)main\.(c|cpp|ino)$/.test(p)) ||
        list.find(p => /mwb_periph\.c$/.test(p)) || list.find(p => /\.(c|h|ino)$/.test(p)) || list[0];
      if (preferred) await Editor.open(preferred);
    } else if (before === 0 && store.activeFile) {
      Editor.open(store.activeFile, store.files.get(store.activeFile) || '');
    }
  }
}

async function loadFileContent(path) {
  if (store.files.has(path)) return store.files.get(path);
  const task = store.task;
  if (task && task.project_mode) {
    const text = await API.text('/api/task/' + task.id + '/file?path=' + encodeURIComponent(path));
    store.files.set(path, text);
    return text;
  }
  if (store.projectId) {
    const text = await API.text('/api/project/' + store.projectId + '/file?path=' +
      encodeURIComponent(path) + '&base=' + encodeURIComponent(store.projectBase || 'input'));
    store.files.set(path, text);
    return text;
  }
  return '';
}

/* ================= 构建日志 ================= */
async function loadBuildLog(taskId) {
  try {
    const log = await API.text('/api/build/' + taskId + '/log');
    store.buildLog = log || '';
  } catch (e) {
    store.buildLog = '';
  }
}

/* ================= 构建面板 ================= */
function renderBuildPanel(task) {
  const host = $('#build-view');
  if (!host) return;
  let html = toolchainCard();
  const comp = (task.steps || []).find(s => s.tool === 'compile_invoker');
  if (!comp) {
    host.innerHTML = html + '<div class="empty">该任务还没有编译步骤</div>';
    return;
  }
  const d = comp.data || {};
  const ladder = (d.verification && d.verification.ladder) || [];
  const arts = d.artifacts || [];
  const diags = d.diagnostics || [];
  html += `<div class="card"><div class="card-head"><h3>编译验证</h3>
    ${verifyBadge(d)}<span class="spacer"></span>
    <a class="btn small ghost" href="/api/build/${task.id}/log" target="_blank">编译日志</a>
    ${d.report_path || true ? `<a class="btn small ghost" href="/api/build/${task.id}/report" target="_blank">验证报告</a>` : ''}
  </div><div class="card-body">`;
  html += `<div class="kv">
    <div>策略：<b>${esc(d.strategy || '-')}</b></div>
    <div>编译器：<b>${esc(d.compiler || '-')}</b></div>
    <div>目标：<b>${esc(d.target || task.mcu || '-')}</b></div>
    <div>构建尝试：<b>${d.attempts || 0}</b> 次 · AI 修复 <b>${d.fix_rounds || 0}</b> 轮</div>
    <div>错误 / 警告：<b>${d.errors || 0} / ${d.warnings || 0}</b></div>
    <div>等级：<b>${esc(d.level_label || d.level || '-')}</b></div>
  </div>`;
  if (ladder.length) {
    html += '<div style="margin-top:10px" class="ladder">' + ladder.map(x =>
      `<span class="step ${x.done ? 'done' : ''}" title="${esc(x.note || '')}">${x.done ? '✓' : (x.key === 'flash' || x.key === 'hardware' ? '—' : '✗')} ${esc(x.label)}</span>`
    ).join('') + '</div>';
    html += '<div class="muted" style="margin-top:6px;font-size:11.5px">本工具不执行烧录与真机验证，不会将其标记为成功。</div>';
  }
  if (d.flash && d.flash.limit) html += meterHtml('Flash', d.flash) + meterHtml('RAM', d.ram);
  if (arts.length) {
    html += '<div class="artifact-list" style="margin-top:10px">' + arts.map(a =>
      `<a class="artifact" href="/api/artifact/${task.id}/${esc(a.name)}">⬇ <b>${esc(a.name)}</b><small>${fmtBytes(a.size)}</small></a>`
    ).join('') + '</div>';
  }
  html += '</div></div>';

  if (diags.length) {
    html += `<div class="card"><div class="card-head"><h3>编译诊断（${diags.length}）</h3>
      <span class="muted" style="font-size:11.5px">点击定位到源码行</span></div><div class="card-body" style="padding:0">` +
      '<table class="tbl"><thead><tr><th style="width:70px">类型</th><th style="width:42%">位置 / 信息</th><th>上下文</th></tr></thead><tbody>' +
      diags.slice(0, 40).map((x, i) => `<tr class="diag" data-diag="${i}">
        <td class="sev-${esc(x.severity || 'note')}">${esc(x.severity || '')}</td>
        <td><div>${x.file ? esc(x.file) + ':' + x.line : '—'}</div>
        <div class="muted">${esc((x.message || '').slice(0, 220))}</div></td>
        <td><pre style="margin:0;font-size:10.5px;max-height:90px;overflow:auto">${esc((x.context || '').slice(0, 400))}</pre></td>
      </tr>`).join('') + '</tbody></table></div></div>';
  }
  if (d.log_tail) {
    html += `<div class="card"><div class="card-head"><h3>编译输出（尾部）</h3></div>
      <div class="card-body"><pre style="margin:0;max-height:280px;overflow:auto;font-size:11px;white-space:pre-wrap">${esc(d.log_tail)}</pre></div></div>`;
  }
  host.innerHTML = html;
  $$('#build-view .diag').forEach(row => {
    row.onclick = () => {
      const dg = diags[Number(row.dataset.diag)];
      if (!dg || !dg.file) return;
      switchTab('code');
      Editor.gotoLine(dg.file, dg.line || 1);
    };
  });
}

function toolchainCard() {
  const tc = store.toolchain;
  if (!tc) {
    if (!store.toolchainLoading) {
      store.toolchainLoading = true;
      ensureToolchain().then(() => {
        store.toolchainLoading = false;
        if (store.task) renderBuildPanel(store.task);
      });
    }
    return '<div class="card"><div class="card-body muted">正在检测构建环境…</div></div>';
  }
  const arm = !!tc.arm_available;
  const splTask = store.task && !store.task.project_mode && store.task.spec && store.task.spec.code_framework === 'spl';
  if (splTask) return `<div class="card"><div class="card-head"><h3>STM32 标准库 · Keil 验证环境</h3></div><div class="card-body">
    <p>新建工程使用 SPL；STM32CubeF1/HAL 包不能代替标准库。下载 ZIP 后按 README.md 接入 ST STM32F10x SPL 并使用 Keil 编译。</p>
    <div class="kv"><div>Arm GCC：<b>${esc(tc.arm_gcc || '未检测到')}</b></div><div>本地 SPL 检查路径：<code>MINIBUDDY_SPL_F1</code></div></div>
    <p class="muted">源码导出独立于本机编译器。未完成链接时不会提供或宣称生成了可烧录 HEX。</p>
    </div></div>`;
  const fw = tc.firmware || {};
  const fwOk = !!fw.valid;
  return `<div class="card"><div class="card-head"><h3>构建环境</h3>
      <span class="badge ${arm ? 'ok' : 'fail'}">${arm ? '✓ Arm GNU Toolchain' : '✗ 缺少工具链'}</span>
      <span class="badge ${fwOk ? 'ok' : 'fail'}">${fwOk ? '✓ STM32CubeF1' : '✗ 缺少固件包'}</span>
    </div><div class="card-body"><div class="kv">
      <div>编译器：<b>${esc(tc.arm_gcc || '未检测到')}</b></div>
      <div>版本：<b>${esc((tc.arm_version || '-').split('\n')[0])}</b></div>
      <div>固件包：<b>${esc(fw.path || fw.dir || '未检测到')}</b></div>
      <div>CMake：<b>${esc(tc.cmake || '未检测到')}</b></div>
    </div></div></div>`;
}

async function ensureToolchain() {
  if (store.toolchain) return store.toolchain;
  try { store.toolchain = await API.get('/api/toolchain'); }
  catch (e) { store.toolchain = { arm_available: false, firmware: { valid: false }, error: e.message }; }
  return store.toolchain;
}

function verifyBadge(d) {
  if (!d) return '<span class="badge">未验证</span>';
  if (d.source_export && !d.success && !d.errors)
    return '<span class="badge warn">源码已交付 · 待 IDE 编译验证</span>';
  if (d.success && (d.level === 'artifacts' || d.level === 'linked'))
    return '<span class="badge ok">✓ 真实构建通过</span>';
  if (d.success) return '<span class="badge warn">⚠ ' + esc(d.level_label || '已通过') + '</span>';
  return '<span class="badge fail">✗ 构建失败' + (d.errors ? '（' + d.errors + '）' : '') + '</span>';
}

function meterHtml(label, m) {
  if (!m || !m.limit) return '';
  const pct = Math.max(0, Math.min(100, Number(m.pct) || 0));
  return `<div class="meter"><div class="top"><span>${esc(label)}</span><span>${fmtBytes(m.used)} / ${fmtBytes(m.limit)} · ${pct.toFixed(1)}%</span></div>
    <div class="track"><div class="fill" style="width:${pct}%"></div></div></div>`;
}

/* ================= 成品面板 ================= */
function renderResultPanel(task) {
  const host = $('#result-view');
  if (!host) return;
  const spec = task.spec || {};
  const comp = (task.steps || []).find(s => s.tool === 'compile_invoker');
  const data = comp && comp.data;
  const canZip = !!task.has_zip || task.status === 'done';
  const files = Array.from((store.treeFiles || new Map()).keys()).sort();
  let html = `<div class="card"><div class="card-head"><h3>交付成品</h3>
    ${data ? verifyBadge(data) : ''}<span class="spacer"></span>
    ${task.status === 'done' ? '<button class="btn small ghost" id="btn-save-lib">保存到学习库</button>' : ''}
    ${canZip ? `<a class="btn small primary" href="/api/zip/${task.id}">⬇ 下载工程 ZIP</a>` : ''}
    ${canZip && task.project_mode ? `<a class="btn small ghost" href="/api/task/${task.id}/report" target="_blank">修改报告</a>` : ''}
    ${canZip && task.project_mode ? `<a class="btn small ghost" href="/api/task/${task.id}/changes" target="_blank">变更清单</a>` : ''}
  </div><div class="card-body">`;
  html += `<div class="kv">
    <div>任务：<b>${esc(task.id)}</b></div>
    <div>状态：<b>${esc(task.status)}</b></div>
    <div>平台 / MCU：<b>${esc(task.platform || '-')} / ${esc(task.mcu || '-')}</b></div>
    <div>工程文件：<b>${files.length}</b> 个</div>
  </div>`;
  if (task.summary) html += `<div style="margin-top:8px;font-size:12.5px;line-height:1.7">${esc(task.summary)}</div>`;
  if (spec.delivery === 'source_export') {
    const spl = task.platform === 'stm32';
    html += `<div class="card" style="margin-top:12px"><div class="card-body">
      <b>${spl ? 'Keil · STM32 标准外设库（SPL）' : 'Arduino IDE · 同名 Sketch'}</b>
      <p>${spl ? '下载 ZIP 后先读 README.md：按芯片型号准备 ST 标准库，将独立驱动及头文件加入 Keil 工程。已导入的 HAL 工程保持原框架。' : '下载 ZIP 后打开 Arduino/MiniEmbedBuddy/MiniEmbedBuddy.ino，选择开发板和串口，安装 README.md 中列出的依赖库后编译上传。'}</p>
      <p class="muted">${data && data.success ? '当前环境编译检查结果见上方验证标记；烧录及真机测试仍需在目标 IDE 完成。' : '当前交付为源码和 .md 说明，尚未通过完整目标板编译，不包含已验证的可烧录固件。'}</p>
    </div></div>`;
  }
  if (spec.components && spec.components.length) {
    html += '<div style="margin-top:10px"><b style="font-size:12.5px">外设组件</b><table class="tbl"><thead><tr><th>组件</th><th>引脚</th><th>参数</th></tr></thead><tbody>' +
      spec.components.map(c => `<tr><td>${esc(c.name || c.id)}</td><td style="font-family:var(--mono)">${esc(kvText(c.pins))}</td><td>${esc(kvText(c.params))}</td></tr>`).join('') +
      '</tbody></table></div>';
  }
  html += '</div></div>';

  if (typeof DiagramView !== 'undefined') {
    html += DiagramView.panelHtml(DiagramView.pick(task, store.files));
  }

  html += `<div class="card"><div class="card-head"><h3>工程文件</h3><span class="spacer"></span>
    <span class="muted" style="font-size:11.5px">点击打开</span></div><div class="card-body">`;
  if (!files.length) html += '<div class="empty">暂无文件</div>';
  else {
    html += '<div class="tree">' + files.map(p =>
      `<div class="row file" data-open="${esc(p)}"><span class="ico">≡</span><span>${esc(p)}</span></div>`
    ).join('') + '</div>';
  }
  html += '</div></div>';
  if (task.project_mode) {
    html += `<div class="card"><div class="card-body" style="display:flex;gap:8px;align-items:center">
      <span class="muted">不满意？可以撤销本次修改，工程将恢复为导入快照。</span><span class="spacer"></span>
      <button class="btn small" id="btn-revert">撤销修改</button></div></div>`;
  }
  host.innerHTML = html;
  if (typeof DiagramView !== 'undefined') DiagramView.bind(host, DiagramView.pick(task, store.files));
  $$('#result-view .row[data-open]').forEach(row => {
    row.onclick = () => { switchTab('code'); Editor.open(row.dataset.open); };
  });
  const rv = $('#btn-revert');
  if (rv) rv.onclick = async () => {
    if (!confirm('确认撤销本次修改？工程将恢复为导入时的快照。')) return;
    try {
      const r = await API.post('/api/task/' + task.id + '/revert');
      toast(r.ok ? '已撤销修改，工程恢复为导入快照' : '撤销失败', r.ok ? 'ok' : 'err');
      await loadTask(task.id);
    } catch (e) { toast('撤销失败：' + e.message, 'err'); }
  };
  const saveLib = $('#btn-save-lib');
  if (task.status === 'done') {
    const deliver = document.createElement('button');
    deliver.className = 'btn small primary'; deliver.textContent = '预览并写入本地工程';
    deliver.onclick = () => ProjectDelivery.preview(task,ProjectDelivery.roots.get(task.id));
    host.querySelector('.card-head').appendChild(deliver);
  }
  if (saveLib) saveLib.onclick = async () => {
    saveLib.disabled = true;
    try {
      const entry = await API.post('/api/library/save/' + task.id);
      toast('已保存到学习库：' + (entry.title || task.id), 'ok');
      saveLib.textContent = '已保存';
    } catch (e) {
      toast('保存失败：' + e.message, 'err');
      saveLib.disabled = false;
    }
  };
}

/* ================= Diff ================= */
async function showDiffForCurrent() {
  const host = $('#diff-view');
  const hint = $('#diff-hint');
  const task = store.task;
  if (!host) return;
  if (!task) {
    host.innerHTML = '<div class="empty">提交任务后展示代码修改对比</div>';
    return;
  }
  if (!task.project_mode) {
    host.innerHTML = '<div class="empty">生成类任务不涉及现有工程修改，Diff 仅用于「改工程」任务</div>';
    if (hint) hint.textContent = '生成任务无 Diff';
    return;
  }
  const plan = (task.spec && task.spec.edit_plan) || {};
  const hasPlan = !!(plan.patch_count || plan.new_file_count || (plan.files && plan.files.length));
  if (!hasPlan && task.status !== 'archived' && task.status !== 'done') {
    host.innerHTML = '<div class="empty">Agent 正在分析工程，修改计划生成后展示 Diff…</div>';
    if (hint) hint.textContent = '等待计划';
    return;
  }
  const key = task.id + ':' + task.status + ':' + (plan.patch_count || 0) + ':' + (plan.new_file_count || 0);
  if (store.diffKey === key && store.lastDiff) {
    Editor.renderDiff(store.lastDiff, host);
    if (hint) hint.textContent = task.status === 'waiting_confirm' ? '待确认：审核后应用' : '修改前后对比';
    return;
  }
  if (store.diffMissing && store.diffMissing[task.id]) {
    host.innerHTML = '<div class="empty">该任务没有 Diff（可能已撤销或未产生修改）</div>';
    return;
  }
  try {
    const diff = await API.text('/api/task/' + task.id + '/diff');
    store.lastDiff = diff;
    store.diffKey = key;
    Editor.renderDiff(diff, host);
    if (hint) hint.textContent = task.status === 'waiting_confirm' ? '待确认：审核后应用' : '修改前后对比';
  } catch (e) {
    store.diffMissing = store.diffMissing || {};
    store.diffMissing[task.id] = true;
    host.innerHTML = '<div class="empty">暂无 Diff（计划尚未生成或已撤销）</div>';
    if (hint) hint.textContent = '暂无 Diff';
  }
}

/* ================= 确认 / 取消 / 加载历史 ================= */
async function confirmCurrentTask() {
  if (!store.taskId) return;
  try {
    await API.post('/api/confirm/' + store.taskId);
    Agent.add('agent', '已确认修改计划，开始应用补丁并编译…');
    Agent.clearPlan();
    setTaskBadge('执行中', 'run');
    clearPoll();
    pollTask();
  } catch (e) {
    toast('确认失败：' + e.message, 'err');
  }
}

async function cancelCurrentTask() {
  if (!store.taskId) return;
  try {
    await API.post('/api/cancel/' + store.taskId);
    Agent.add('agent', '已提交取消请求。');
    clearPoll();
    pollTask();
  } catch (e) {
    toast('取消失败：' + e.message, 'err');
  }
}

function showDangerConfirm(task) {
  openModal({
    title: '危险操作确认',
    body: `<p>${esc(task.summary || '检测到危险操作，请确认是否继续')}</p>
      <p class="muted">任务 ${esc(task.id)} 已暂停，确认后将继续执行。</p>`,
    buttons: [
      { label: '取消任务', cls: 'btn ghost', onClick: () => API.post('/api/cancel/' + task.id).then(() => pollTask()) },
      { label: '确认继续', cls: 'btn primary', onClick: () => API.post('/api/confirm/' + task.id).then(() => pollTask()) }
    ]
  });
}

async function loadTask(taskId) {
  if (!taskId) return;
  if (typeof IDE !== 'undefined' && !IDE.mayLeave()) return;
  try {
    clearPoll();
    const task = await API.get('/api/task/' + taskId);
    if (typeof IDE !== 'undefined') IDE.unbindDisk();
    history.replaceState(null, '', '#task=' + encodeURIComponent(taskId));
    store.taskId = task.id;
    store.task = task;
    store.files = new Map();
    store.openTabs = [];
    store.activeFile = null;
    store.buildLog = '';
    Agent.messages = [];
    Agent.resetTask();
    Agent.add('system', '载入任务 <b>' + esc(task.id) + '</b>：' + esc((task.input || '').slice(0, 120)), { html: true });
    if (task.project_mode) {
      Agent.setMode('modify');
      $$('#agent-mode button').forEach(b => b.classList.toggle('active', b.dataset.mode === 'modify'));
      if (task.project_id) {
        store.projectId = task.project_id;
        const sel = $('#project-select');
        if (sel) sel.value = task.project_id;
      }
    }
    await applyTask(task);
    await loadBuildLog(task.id);
    renderTerminal();
    if (task.status === 'archived') {
      switchTab('result');
      return;
    }
    if (['done', 'failed', 'cancelled'].includes(task.status)) {
      finalizeTask(task);
      switchTab('result');
    } else {
      startTask(task.id);
    }
  } catch (e) {
    toast('加载任务失败：' + e.message, 'err');
  }
}

/* ================= 工程导入 ================= */
function bindImport() {
  $('#btn-import').onclick = () => {
    openModal({
      title: '打开或导入工程',
      body: `
        <label for="import-path">本地工程文件夹</label>
        <input type="text" id="import-path" placeholder="例如 data/sample_project 或 D:\\work\\my_stm32_project">
        <button class="btn small" id="import-browse">浏览目录…</button>
        <p class="muted">打开后，Ctrl+S 直接写回这个文件夹。</p>
        <label for="import-zip">或导入 ZIP 压缩包</label>
        <input type="file" id="import-zip" accept=".zip">
        <p class="muted">ZIP 将解压到本机工作区，编辑保存到解压后的工程。</p>
        <div id="import-msg" class="muted" role="status"></div>`,
      onMount() {
        $('#import-browse').onclick = () => IDE.openFolderDialog(path => { $('#import-path').value = path; $('#import-zip').value = ''; });
      },
      buttons: [
        { label: '取消', cls: 'btn ghost' },
        {
          label: '导入', cls: 'btn primary', keepOpen: true, onClick: async () => {
            const msg = $('#import-msg');
            const path = ($('#import-path').value || '').trim();
            const file = ($('#import-zip').files || [])[0];
            if (!path && !file) { msg.textContent = '请选择文件夹或 ZIP'; return; }
            if (path && file) { msg.textContent = '请只选择一个来源：本地文件夹或 ZIP'; return; }
            if (!IDE.mayLeave()) return;
            if (path) {
              if (await IDE.openFolder(path, { checked: true })) closeModal();
              else msg.textContent = '无法打开此目录，请核对位置与访问权限。';
              return;
            }
            msg.textContent = '正在导入并分析工程…';
            try {
              let res;
              if (file) res = await API.upload('/api/project/import', file);
              else { msg.textContent = '请输入目录路径或选择 ZIP'; return; }
              if (!res.ok) { msg.textContent = '导入失败：' + (res.error || ''); return; }
              closeModal();
              toast('工程导入成功：' + (res.info.name || res.project_id), 'ok');
              Agent.add('agent', '已导入工程 <b>' + esc(res.info.name || res.project_id) + '</b>（' +
                esc(res.info.mcu || '') + '，' + esc(res.info.build_system || '') + '，' +
                ((res.info.files || []).length) + ' 个文件）。可切换到「改工程」模式描述修改需求。', { html: true });
              await refreshWorkspace();
              store.projectId = res.project_id;
              Agent.setMode('modify');
              $$('#agent-mode button').forEach(b => b.classList.toggle('active', b.dataset.mode === 'modify'));
              await loadProject(res.project_id, true);
            } catch (e) {
              msg.textContent = '导入失败：' + e.message;
            }
          }
        }
      ]
    });
  };
}

async function loadProject(projectId, checked = false) {
  if (!checked && !IDE.mayLeave()) return false;
  if (projectId.startsWith('local:')) {
    const item = IDE.recent().find(p => p.project_id === projectId);
    if (!item) { toast('请使用「打开文件夹」重新选择此本地工程', 'err'); return false; }
    return IDE.openFolder(item.path, { checked: true });
  }
  try {
    const info = await API.get('/api/project/' + projectId + '/files');
    store.projectBase = info.base || 'work';
    return await IDE.openFolder('output/' + projectId + '/' + store.projectBase, { checked: true, project: info });
  } catch (e) {
    toast('加载工程失败：' + e.message, 'err');
    return false;
  }
}

/* ================= 大模型配置 ================= */
async function openLlmConfig() {
  let cfg = {};
  try { cfg = await API.get('/api/llm'); } catch (e) {}
  openModal({
    title: '大模型 API 配置（OpenAI 兼容）',
    body: `
      ${store.online ? '<p class="muted">线上版：Key 只保存在你自己的浏览器（localStorage），不会上传服务器，也不会写进服务器配置。</p>' : ''}
      <label>服务地址</label><input type="text" id="llm-host" value="${esc(cfg.host || 'https://api.deepseek.com')}">
      <label>接口路径</label><input type="text" id="llm-path" value="${esc(cfg.path || '/chat/completions')}">
      <label>模型</label><input type="text" id="llm-model" value="${esc(cfg.model || 'deepseek-chat')}">
      <label>API Key${store.online ? '' : '（留空表示不修改）'}</label><input type="password" id="llm-key" value="${store.online ? esc((typeof localLlmKey === 'function' ? localLlmKey() : '')) : ''}" placeholder="${store.online ? '填写你自己的 API Key（如 sk-...）' : (cfg.has_key ? '已配置，留空保持不变' : '请输入 API Key')}">
      <div id="llm-test-result" style="margin-top:10px"></div>`,
    buttons: [
      { label: '关闭', cls: 'btn ghost' },
      {
        label: '测试连接', cls: 'btn', keepOpen: true,
        onClick: async () => {
          const box = $('#llm-test-result');
          box.textContent = '测试中…';
          try {
            // 线上模式：先把输入框里的 Key 临时存进 localStorage，测试请求才能带上它
            if (store.online) {
              const k = ($('#llm-key').value || '').trim();
              if (k) { try { localStorage.setItem(LLM_KEY_STORAGE, k); } catch (e) {} }
            }
            const r = await API.post('/api/llm/test');
            box.innerHTML = (r.ok ? '<span class="badge ok">✓ ' : '<span class="badge fail">✗ ') + esc(r.message) + '</span>';
          } catch (e) { box.innerHTML = '<span class="badge fail">✗ ' + esc(e.message) + '</span>'; }
        }
      },
      {
        label: '保存', cls: 'btn primary', keepOpen: true,
        onClick: async () => {
          try {
            const key = $('#llm-key').value.trim();
            if (store.online) {
              // 线上模式：只写浏览器本地，绝不发到服务器
              if (!key) { toast('请填写你自己的 API Key', 'err'); return; }
              try { localStorage.setItem(LLM_KEY_STORAGE, key); } catch (e) {}
              toast('已保存到你的浏览器（不会上传服务器）', 'ok');
              await refreshConfig();
              closeModal();
              return;
            }
            const body = {
              host: $('#llm-host').value.trim(),
              path: $('#llm-path').value.trim(),
              model: $('#llm-model').value.trim(),
              enabled: true
            };
            if (key) body.api_key = key;
            await API.post('/api/llm', body);
            toast('配置已保存', 'ok');
            await refreshConfig();
            closeModal();
          } catch (e) { toast('保存失败：' + e.message, 'err'); }
        }
      }
    ]
  });
}

/* ================= 原有工具：原理图 / 诊断 / 学习库 / 资源 ================= */
function openDatasheet() {
  openModal({
    title: '原理图助手（PDF 芯片手册解析）',
    body: `<label>选择芯片手册 PDF</label><input type="file" id="ds-file" accept="application/pdf">
      <p class="muted">上传后由后端提取文本并调用大模型总结电气参数与典型电路。</p>
      <div id="ds-result" style="margin-top:10px"></div>`,
    buttons: [
      { label: '关闭', cls: 'btn ghost' },
      {
        label: '解析', cls: 'btn primary', keepOpen: true, onClick: async () => {
          const f = ($('#ds-file').files || [])[0];
          const box = $('#ds-result');
          if (!f) { box.textContent = '请选择 PDF 文件'; return; }
          box.innerHTML = '<span class="muted">检查运行环境…</span>';
          try {
            const d = await API.get('/api/deps');
            if (!d.pypdf.ok) { showPypdfInstall(f, box); return; }
          } catch (e) { /* 探测失败时继续尝试解析 */ }
          parseDatasheet(f, box);
        }
      }
    ]
  });
}

async function parseDatasheet(file, box) {
  box.innerHTML = '<span class="muted">解析中…（首次使用可能需要安装 PDF 组件）</span>';
  try {
    const res = await API.upload('/api/datasheet', file);
    const s = res.summary || {};
    const elec = (s.electrical || []).map(e => typeof e === 'object'
      ? `${e.param || ''}：${e.value || ''}${e.note ? '（' + e.note + '）' : ''}`
      : String(e));
    const apps = (s.app_circuits || []).map(a => typeof a === 'object'
      ? `${a.name || '参考电路'}${a.description ? ' — ' + a.description : ''}${a.pins ? '（' + a.pins + '）' : ''}`
      : String(a));
    box.innerHTML = `<div class="result-list">
      <div class="row"><b>概要</b><div>${esc(s.summary || '')}</div></div>
      <div class="row"><b>电气特性</b><div>${elec.map(esc).join('<br>') || '-'}</div></div>
      <div class="row"><b>典型应用</b><div>${apps.map(esc).join('<br>') || '-'}</div></div>
      <div class="row"><b>要点</b><div>${(s.key_points || []).map(esc).join('<br>') || '-'}</div></div>
      <div class="row"><b>解析方式</b><div>${res.parsed_by_llm ? '大模型' : '文本提取'} · ${res.text_chars || 0} 字符</div></div>
    </div>`;
  } catch (e) {
    const msg = e.message || '';
    if (/pypdf|pip install|文本提取失败/i.test(msg)) {
      showPypdfInstall(file, box);
      return;
    }
    box.textContent = '解析失败：' + msg;
  }
}

function showPypdfInstall(file, box) {
  box.innerHTML = `<div class="badge warn">缺少 PDF 解析组件 pypdf</div>
    <p class="muted">pypdf 是纯 Python 库（约 1 MB）。授权后由后端执行
    <code>python -m pip install --user pypdf</code> 自动安装，无需手动操作。</p>
    <button class="btn primary" id="ds-install">授权自动安装 pypdf</button>
    <div id="ds-install-log" class="muted" style="margin-top:8px"></div>`;
  const btn = $('#ds-install');
  btn.onclick = async () => {
    btn.disabled = true;
    btn.textContent = '安装中（可能需要 10–60 秒）…';
    const r = await installPypdf();
    if (r.ok) {
      toast('pypdf 安装成功，正在重新解析 PDF…', 'ok');
      parseDatasheet(file, box);
    } else {
      btn.disabled = false;
      btn.textContent = '重试安装';
      const log = $('#ds-install-log');
      if (log) log.innerHTML = `<pre style="white-space:pre-wrap;max-height:160px;overflow:auto;font-size:11px">${esc(r.output || r.error || '安装失败')}</pre>`;
    }
  };
}

async function installPypdf() {
  try {
    const r = await API.post('/api/deps/install', { name: 'pypdf' });
    if (r.ok) toast('依赖 pypdf 已安装（' + (r.version || 'ok') + '）', 'ok');
    return r;
  } catch (e) {
    return { ok: false, error: e.message, output: '' };
  }
}

async function openDeps() {
  openModal({
    title: '运行环境与依赖（授权自动安装）',
    body: '<div id="deps-body" class="muted">检测中…</div>',
    buttons: [{ label: '关闭', cls: 'btn ghost' }]
  });
  await renderDeps();
}

async function renderDeps() {
  const box = $('#deps-body');
  if (!box) return;
  try {
    const d = await API.get('/api/deps');
    const badge = ok => `<span class="badge ${ok ? 'ok' : 'warn'}">${ok ? '可用' : '缺失'}</span>`;
    let html = '<div class="result-list">';
    html += `<div class="row"><b>Python</b> ${badge(d.python.ok)}
      <div class="muted">${esc(d.python.version || d.python.path || d.python.error || '')}</div></div>`;
    html += `<div class="row"><b>PDF 解析 pypdf</b> ${badge(d.pypdf.ok)}
      <div class="muted">${esc(d.pypdf.version || d.pypdf.error || '')}</div>
      ${d.pypdf.ok ? '' : '<button class="btn small primary" id="deps-install-pypdf">授权自动安装 pypdf</button>'}
      <div id="deps-log" class="muted" style="margin-top:6px"></div></div>`;
    html += `<div class="row"><b>Arm GNU Toolchain</b> ${badge(d.toolchain.ok)}
      <div class="muted">${esc(d.toolchain.detail || '未检测到')}</div>
      ${d.toolchain.ok ? '' : '<a class="btn small" target="_blank" href="https://www.st.com/en/development-tools/stm32cubeclt.html">打开 ST 下载页</a>'}</div>`;
    html += `<div class="row"><b>STM32CubeF1 固件包</b> ${badge(d.firmware.ok)}
      <div class="muted">${esc(d.firmware.detail || '未检测到')}</div>
      ${d.firmware.ok ? '' : '<a class="btn small" target="_blank" href="https://www.st.com/en/embedded-software/stm32cubef1.html">下载固件包</a>'}</div>`;
    html += '</div><div style="margin-top:10px"><button class="btn small" id="deps-refresh">重新检测</button></div>';
    box.innerHTML = html;
    const installBtn = $('#deps-install-pypdf');
    if (installBtn) installBtn.onclick = async () => {
      installBtn.disabled = true;
      installBtn.textContent = '安装中（可能需要 10–60 秒）…';
      const r = await installPypdf();
      await renderDeps();
      if (!r.ok) {
        const log = $('#deps-log');
        if (log) log.textContent = r.error || '安装失败';
      }
    };
    const refresh = $('#deps-refresh');
    if (refresh) refresh.onclick = () => renderDeps();
  } catch (e) {
    box.textContent = '检测失败：' + e.message;
  }
}

function openDebug() {
  DebugDesk.open();
}

function openLibrary() {
  return LearningLibrary.open();
}

function openResources() {
  openModal({
    title: '外部资源导航',
    body: `
      <div class="result-list">
        <div class="row"><b>在线仿真</b><div>
          <a class="artifact" href="https://wokwi.com" target="_blank">Wokwi</a>
          <a class="artifact" href="https://www.tinkercad.com/circuits" target="_blank">Tinkercad</a>
          <a class="artifact" href="https://pro.lceda.cn" target="_blank">嘉立创 EDA</a>
          <a class="artifact" href="https://www.falstad.com/circuit/" target="_blank">Falstad</a></div></div>
        <div class="row"><b>元器件采购</b><div>
          <a class="artifact" href="https://www.szlcsc.com" target="_blank">立创商城</a>
          <a class="artifact" href="https://www.digikey.cn" target="_blank">Digi-Key</a>
          <a class="artifact" href="https://www.mouser.cn" target="_blank">Mouser</a></div></div>
        <div class="row"><b>芯片官网</b><div>
          <a class="artifact" href="https://www.st.com" target="_blank">ST</a>
          <a class="artifact" href="https://www.ti.com" target="_blank">TI</a>
          <a class="artifact" href="https://www.espressif.com" target="_blank">乐鑫</a>
          <a class="artifact" href="https://www.nxp.com" target="_blank">NXP</a></div></div>
      </div>`,
    buttons: [{ label: '关闭', cls: 'btn ghost' }]
  });
}

/* ================= AI 代码行级讲解 ================= */
async function explainCurrentLine() {
  const path = store.activeFile;
  if (!path) { toast('请先在左侧打开一个代码文件', 'err'); return; }
  const code = store.files.get(path) || '';
  if (!code.trim()) { toast('当前文件内容为空', 'err'); return; }
  const line = Editor.cursorLine || 1;
  if (!Editor.currentLineText().trim()) {
    toast('当前行是空行，请点击一行代码再讲解', 'err');
    return;
  }
  openModal({
    title: 'AI 代码讲解 · ' + path + ':' + line,
    body: '<div id="explain-box" class="muted">正在请求大模型讲解…</div>',
    buttons: [{ label: '关闭', cls: 'btn ghost' }]
  });
  try {
    const r = await API.post('/api/explain', { code, line });
    $('#explain-box').innerHTML = `<div class="result-list">
      <div class="row"><b>代码（第 ${line} 行）</b><pre style="margin:4px 0 0;white-space:pre-wrap;font-size:11.5px">${esc(r.code || '')}</pre></div>
      <div class="row"><b>讲解</b><div>${esc(r.explanation || '')}</div></div>
      <div class="row"><b>为什么这样写</b><div>${esc(r.why || '')}</div></div>
    </div>`;
  } catch (e) {
    const box = $('#explain-box');
    if (box) box.textContent = '讲解失败：' + e.message + '（需要配置大模型 API Key）';
  }
}

/* ================= 会话记忆 / 工具清单 ================= */
async function openMemory() {
  return MemoryDesk.open();
}

async function openTools() {
  let tools = [];
  try { tools = await API.get('/api/tools'); } catch (e) {}
  openModal({
    title: '工具清单（' + tools.length + ' 个）',
    body: tools.length ? `<table class="tbl"><thead><tr><th style="width:180px">工具</th><th>说明</th></tr></thead><tbody>
      ${tools.map(t => `<tr><td style="font-family:var(--mono)">${esc(t.name)}</td><td>${esc(t.description || '')}</td></tr>`).join('')}
      </tbody></table>` : '<div class="empty">无法获取工具清单</div>',
    buttons: [{ label: '关闭', cls: 'btn ghost' }]
  });
}

/* ================= 兜底操作 ================= */
document.addEventListener('click', e => {
  const t = e.target;
  if (t && t.id === 'btn-open-zip' && store.taskId) {
    window.location.href = '/api/zip/' + store.taskId;
  }
});
$('#btn-cancel-task') && ($('#btn-cancel-task').onclick = cancelCurrentTask);
$('#btn-open-zip') && ($('#btn-open-zip').onclick = () => {
  if (store.taskId) window.location.href = '/api/zip/' + store.taskId;
});
