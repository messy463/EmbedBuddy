/* ============================================================
   core.js — API 客户端 / 全局状态 / 通用工具
   ============================================================ */
'use strict';

const $ = (sel, root) => (root || document).querySelector(sel);
const $$ = (sel, root) => Array.from((root || document).querySelectorAll(sel));

const LLM_KEY_STORAGE = 'mwb-llm-key';

// 线上模式：Key 只存在浏览器本地，随请求头透传给后端（不落盘、不进服务器 config.json）
function localLlmKey() {
  try { return localStorage.getItem(LLM_KEY_STORAGE) || ''; } catch (e) { return ''; }
}

const API = {
  async request(url, opts) {
    opts = opts || {};
    const key = store.online ? localLlmKey() : '';
    if (key) {
      opts.headers = Object.assign({}, opts.headers || {}, { 'X-LLM-Key': key });
    }
    const res = await fetch(url, opts);
    const text = await res.text();
    let data = null;
    try { data = text ? JSON.parse(text) : null; } catch (e) { data = text; }
    if (!res.ok) {
      const msg = (data && data.error) ? data.error : (typeof data === 'string' ? data : ('HTTP ' + res.status));
      const err = new Error(msg);
      err.status = res.status;
      err.data = data;
      throw err;
    }
    return data;
  },
  get(url) { return this.request(url, { method: 'GET' }); },
  post(url, body) {
    return this.request(url, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: body === undefined ? undefined : JSON.stringify(body)
    });
  },
  async text(url) {
    const res = await fetch(url);
    if (!res.ok) throw new Error('HTTP ' + res.status);
    return res.text();
  },
  async upload(url, file) {
    const fd = new FormData();
    fd.append('file', file);
    return this.request(url, { method: 'POST', body: fd });
  }
};

const store = {
  taskId: null,
  task: null,
  mode: 'generate',
  projectId: null,
  projectBase: 'work',
  fsRoot: null,            // 当前绑定的本地工作区根目录（IDE 保存用）
  online: false,           // 线上模式（服务端 MINIBUDDY_ONLINE=1）：Key 走浏览器、文件 API 关闭
  boundTaskId: null,       // 已把哪个任务的产物目录绑定成工作区
  files: new Map(),        // path -> content
  fileSizes: new Map(),
  openTabs: [],
  activeFile: null,
  diagnostics: [],
  build: null,
  pollTimer: null,
  lastEventCount: 0,
  chatSeen: new Set(),
  workspace: { tasks: [], projects: [] },
  busy: false,
  termTab: 'events',
  buildLog: '',
  lastDiff: '',
  perf: { startedAt: 0 }
};

const bus = {
  map: {},
  on(evt, fn) { (this.map[evt] = this.map[evt] || []).push(fn); },
  emit(evt, data) { (this.map[evt] || []).forEach(fn => { try { fn(data); } catch (e) { console.error(e); } }); }
};

/* ---------------- 工具函数 ---------------- */
function esc(v) {
  return String(v === undefined || v === null ? '' : v)
    .replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;').replace(/'/g, '&#39;');
}

function fmtBytes(n) {
  n = Number(n) || 0;
  if (n < 1024) return n + ' B';
  if (n < 1024 * 1024) return (n / 1024).toFixed(1) + ' KB';
  return (n / 1024 / 1024).toFixed(2) + ' MB';
}

function fmtTime(ts) {
  const d = ts ? new Date(ts) : new Date();
  const p = n => String(n).padStart(2, '0');
  return p(d.getHours()) + ':' + p(d.getMinutes()) + ':' + p(d.getSeconds());
}

function shortId(id) {
  return String(id || '').replace('task_', 'T').replace('proj_', 'P');
}

function kvText(obj) {
  if (!obj || typeof obj !== 'object') return '';
  return Object.keys(obj).map(k => {
    let v = obj[k];
    if (v && typeof v === 'object') v = JSON.stringify(v);
    return k + '=' + v;
  }).join(', ');
}

/* ---------------- Toast / 终端 ---------------- */
function toast(msg, type) {
  let box = $('#toasts');
  if (!box) {
    box = document.createElement('div');
    box.id = 'toasts';
    document.body.appendChild(box);
  }
  const el = document.createElement('div');
  el.className = 'toast ' + (type || '');
  el.textContent = msg;
  box.appendChild(el);
  setTimeout(() => { el.style.opacity = '0'; el.style.transition = 'opacity .3s'; }, 3200);
  setTimeout(() => el.remove(), 3600);
  logConsole(msg, type === 'err' ? 'err' : (type === 'ok' ? 'ok' : ''));
}

function logConsole(text, cls) {
  store.console = store.console || [];
  store.console.push({ t: Date.now(), text, cls: cls || '' });
  if (store.console.length > 500) store.console.shift();
  if (store.termTab === 'console') bus.emit('terminal', 'console');
}

/* ---------------- 模态框 ---------------- */
function openModal(opt) {
  const mask = $('#modal');
  if (mask.classList.contains('show') && mask.beforeClose && mask.beforeClose() === false) return null;
  if (!mask.classList.contains('show')) mask.opener = document.activeElement;
  mask.beforeClose = opt.beforeClose;
  mask.innerHTML = `
    <div class="modal" role="dialog" aria-modal="true" aria-labelledby="modal-title">
      <div class="modal-head">
        <h3 id="modal-title">${esc(opt.title || '')}</h3>
        <button type="button" class="close" id="modal-close" aria-label="关闭对话框">✕</button>
      </div>
      <div class="modal-body">${opt.body || ''}</div>
      <div class="modal-foot" id="modal-foot"></div>
    </div>`;
  const foot = $('#modal-foot');
  (opt.buttons || [{ label: '关闭', cls: 'btn ghost' }]).forEach(b => {
    const btn = document.createElement('button');
    btn.className = b.cls || 'btn';
    btn.textContent = b.label;
    btn.onclick = () => { if (b.onClick) b.onClick(); if (b.keepOpen !== true) closeModal(); };
    foot.appendChild(btn);
  });
  $('#modal-close').onclick = closeModal;
  mask.classList.add('show');
  mask.onclick = e => { if (e.target === mask) closeModal(); };
  if (opt.onMount) opt.onMount(mask);
  if (!mask.contains(document.activeElement)) $('#modal-close').focus();
  return mask;
}

function closeModal() {
  const mask = $('#modal');
  if (!mask.classList.contains('show')) return true;
  if (mask.beforeClose && mask.beforeClose() === false) return false;
  mask.classList.remove('show');
  mask.innerHTML = '';
  mask.beforeClose = null;
  if (mask.opener && mask.opener.isConnected) mask.opener.focus();
  mask.opener = null;
  return true;
}

document.addEventListener('keydown', e => {
  const mask = $('#modal');
  if ($('#ide-picker')) return;
  if (!mask || !mask.classList.contains('show')) return;
  if (e.key === 'Escape') {
    e.preventDefault();
    closeModal();
  } else if (e.key === 'Tab') {
    const controls = $$('button:not(:disabled), input:not(:disabled), select:not(:disabled), textarea:not(:disabled), a[href], [tabindex="0"]', mask)
      .filter(el => el.tabIndex >= 0 && el.getClientRects().length);
    const first = controls[0], last = controls[controls.length - 1];
    if (first && e.shiftKey && (document.activeElement === first || !mask.contains(document.activeElement))) {
      e.preventDefault();
      last.focus();
    } else if (first && !e.shiftKey && (document.activeElement === last || !mask.contains(document.activeElement))) {
      e.preventDefault();
      first.focus();
    }
  }
});
