/* ============================================================
   ide.js — Monaco 驱动的真 IDE 层
     · 可编辑代码区（替换原来的只读高亮表格）
     · Ctrl+S / 工具栏保存，未保存文件在标签上打点
     · 打开真实本地文件夹（/api/fs/list|read|write），新建/重命名/删除
     · 没有绑定磁盘目录时（纯生成任务）保存只写会话内存，不误导用户
   依赖：core.js（API/store/$）、editor.js（Editor 树与标签）、
        /static/vendor/monaco/vs（本地 vendor，离线可用）
   ============================================================ */
'use strict';

const IDE = {
  ready: false,
  booting: null,
  monaco: null,
  editor: null,
  fileMap: new Map(),      // 相对路径 -> 绝对路径（本地文件夹模式）
  meta: new Map(),         // 相对路径 -> { mtime }
  dirty: new Set(),        // 有未保存改动的相对路径
  pickerPath: '',

  /* ---------------- 启动 ---------------- */
  boot() {
    if (this.booting) return this.booting;
    this.booting = new Promise(resolve => {
      if (typeof require === 'undefined' || typeof require.config !== 'function') {
        console.warn('[IDE] Monaco loader 未加载，编辑器退回只读模式');
        resolve(false);
        return;
      }
      // Monaco 的 worker 用本地文件，保证离线也能正常编辑（不带 worker 会降级到主线程）
      window.MonacoEnvironment = {
        getWorkerUrl: function () {
          return '/static/vendor/monaco/vs/assets/editor.worker-Dpo8bqBT.js';
        }
      };
      require.config({ paths: { vs: '/static/vendor/monaco/vs' } });
      require(['vs/editor/editor.main'], () => {
        try {
          this.monaco = window.monaco;
          this.mount();
          this.patch();
          this.ready = true;
        } catch (e) {
          console.error('[IDE] Monaco 初始化失败', e);
          resolve(false);
          return;
        }
        resolve(true);
      }, err => {
        console.error('[IDE] Monaco 加载失败', err);
        resolve(false);
      });
    });
    return this.booting;
  },

  mount() {
    const host = $('#editor');
    if (!host) return;
    let box = document.getElementById('monaco-host');
    if (!box) {
      host.innerHTML = '<div id="monaco-host"></div>';
      box = document.getElementById('monaco-host');
    }
    if (this.editor) { this.editor.layout(); return; }   // 已有实例直接复用
    const light = document.documentElement.getAttribute('data-theme') === 'light';
    this.editor = this.monaco.editor.create($('#monaco-host'), {
      value: '',
      language: 'cpp',
      theme: light ? 'vs' : 'vs-dark',
      automaticLayout: true,
      fontSize: 13,
      tabSize: 4,
      insertSpaces: true,
      minimap: { enabled: true, renderCharacters: false, maxColumn: 90 },
      scrollBeyondLastLine: false,
      renderWhitespace: 'selection',
      fixedOverflowWidgets: true,
      smoothScrolling: true,
      fontFamily: "'Cascadia Mono','Consolas','JetBrains Mono',monospace"
    });
    this.editor.addCommand(this.monaco.KeyMod.CtrlCmd | this.monaco.KeyCode.KeyS, () => this.save());
    this.editor.addCommand(this.monaco.KeyMod.CtrlCmd | this.monaco.KeyCode.KeyF, () => {
      this.editor.getAction('actions.find').run();
    });
    this.editor.onDidChangeModelContent(() => {
      const path = store.activeFile;
      if (!path) return;
      if (this.editor.getValue() !== (store.files.get(path) || '')) this.dirty.add(path);
      else this.dirty.delete(path);
      Editor.renderTabs();
    });
    this.editor.onDidChangeCursorPosition(e => { Editor.cursorLine = e.position.lineNumber; });
  },

  /* ---------------- 接管 Editor 的渲染与标签 ---------------- */
  patch() {
    const self = this;
    // 0) 空状态不能销毁 Monaco 的容器：原来 showEmpty 直接改 #editor.innerHTML，
    //    会把 #monaco-host 一起清掉，之后打开文件虽然读到了内容（工具栏有行数）却显示空白。
    Editor.showEmpty = function (msg) {
      const host = $('#editor');
      if (!host) return;
      let ov = document.getElementById('editor-empty-overlay');
      if (!ov) {
        ov = document.createElement('div');
        ov.id = 'editor-empty-overlay';
        ov.className = 'editor-empty';
        host.appendChild(ov);
      }
      ov.innerHTML = '<div class="empty-icon">⌘</div><p>' +
        esc(msg || '从左侧打开文件，或在右侧 Agent 中提交一个任务') + '</p>';
      ov.style.display = 'flex';
    };
    // 1) 代码渲染改用 Monaco
    Editor.renderContent = function (code) { self.show(code); };
    // 2) 标签上显示未保存圆点
    const rawTabs = Editor.renderTabs.bind(Editor);
    Editor.renderTabs = function () {
      rawTabs();
      $$('#file-tabs .ftab').forEach(tab => {
        const p = tab.dataset.path;
        if (self.dirty.has(p)) {
          tab.classList.add('dirty');
          if (!tab.querySelector('.dot')) {
            const d = document.createElement('span');
            d.className = 'dot';
            tab.insertBefore(d, tab.querySelector('.x'));
          }
        }
      });
    };
    // 3) 关标签前提示未保存
    const rawClose = Editor.closeTab.bind(Editor);
    Editor.closeTab = function (path) {
      if (self.dirty.has(path) && !confirm('「' + path + '」有未保存的修改，仍要关闭吗？')) return;
      self.dirty.delete(path);
      rawClose(path);
    };
    // 4) 文件树右键菜单
    const rawTree = Editor.renderTree.bind(Editor);
    Editor.renderTree = function () {
      rawTree();
      $$('#file-tree .row.file').forEach(row => {
        row.oncontextmenu = ev => {
          ev.preventDefault();
          self.contextMenu(ev.clientX, ev.clientY, row.dataset.path);
        };
      });
    };
    // 5) 行级操作改为 Monaco 实现（诊断跳转、AI 讲解仍可用）
    Editor.gotoLine = function (file, line) {
      const n = Math.max(1, Number(line) || 1);
      if (file && file !== store.activeFile) Editor.open(file).then(() => self.reveal(n));
      else self.reveal(n);
    };
    Editor.markLine = function () { /* Monaco 自带高亮，无需手工标记 */ };
    Editor.currentLineText = function () { return self.lineText(); };
  },

  reveal(line) {
    if (!this.ready || !this.editor) return;
    this.editor.revealLineInCenter(line);
    this.editor.setPosition({ lineNumber: line, column: 1 });
    this.editor.focus();
  },

  lineText() {
    if (!this.ready || !this.editor) return '';
    const pos = this.editor.getPosition();
    const model = this.editor.getModel();
    if (!pos || !model) return '';
    return model.getLineContent(pos.lineNumber) || '';
  },

  mapLanguage(path) {
    if (/\.ino$/i.test(path)) return 'cpp';
    if (/\.(c|h)$/i.test(path)) return 'c';
    if (/\.(cpp|cxx|cc|hpp|hxx)$/i.test(path)) return 'cpp';
    if (/\.md$/i.test(path)) return 'markdown';
    if (/\.json$/i.test(path)) return 'json';
    if (/\.(py)$/i.test(path)) return 'python';
    if (/\.(ps1)$/i.test(path)) return 'powershell';
    if (/\.(html?|css|js|ts|shell|sh)$/i.test(path)) return 'plaintext';
    if (/\.(s|asm|ld|inc)$/i.test(path)) return 'plaintext';
    return 'plaintext';
  },

  /* ---------------- 显示文件 ---------------- */
  show(code) {
    if (!this.ready || !this.monaco) return;
    // 容器若被旧版空状态渲染清空过，重建编辑器，否则内容读到了却看不见
    if (!document.getElementById('monaco-host')) {
      try { if (this.editor) this.editor.dispose(); } catch (e) { /* ignore */ }
      this.editor = null;
      this.mount();
    }
    const ov = document.getElementById('editor-empty-overlay');
    if (ov) ov.style.display = 'none';
    const path = store.activeFile || '';
    const desired = String(code == null ? '' : code).replace(/\r\n?/g, '\n');
    const uri = this.monaco.Uri.parse('inmemory://mwb/' + encodeURI(path));
    let model = this.monaco.editor.getModel(uri);
    if (!model) model = this.monaco.editor.createModel(desired, this.mapLanguage(path), uri);
    if (this.editor.getModel() !== model) this.editor.setModel(model);
    // 已保存到磁盘的内容同步到 store，供工具栏/AI 讲解读取
    store.files.set(path, model.getValue());
    if (typeof Editor.renderToolbar === 'function') {
      try { Editor.renderToolbar(path, model.getValue(), Editor.language(path)); } catch (e) { /* 工具栏非关键 */ }
    }
    const hint = $('#center-hint');
    if (hint) hint.textContent = path + (this.dirty.has(path) ? ' •' : '');
    this.editor.focus();
  },

  /* ---------------- 保存 ---------------- */
  async save() {
    const path = store.activeFile;
    if (!path || !this.ready) return;
    const content = this.editor.getValue();
    const root = store.fsRoot;
    store.files.set(path, content);
    if (!root) {
      this.dirty.delete(path);
      Editor.renderTabs();
      toast('已保存到当前会话（未绑定本地目录）', 'ok');
      return;
    }
    const abs = this.absOf(path);
    const meta = this.meta.get(path) || {};
    try {
      const r = await API.post('/api/fs/write', { root: root, path: abs, content: content, mtime: meta.mtime });
      this.meta.set(path, { mtime: r.mtime });
      this.dirty.delete(path);
      Editor.renderTabs();
      toast('已保存 ' + path, 'ok');
    } catch (e) {
      if (e.status === 409) {
        if (!confirm('文件已被其它程序修改：\n' + path + '\n\n用编辑器里的内容覆盖磁盘吗？')) return;
        try {
          const r2 = await API.post('/api/fs/write', { root: root, path: abs, content: content });
          this.meta.set(path, { mtime: r2.mtime });
          this.dirty.delete(path);
          Editor.renderTabs();
          toast('已强制保存 ' + path, 'ok');
        } catch (e2) { toast('保存失败：' + e2.message, 'err'); }
      } else {
        toast('保存失败：' + e.message, 'err');
      }
    }
  },

  absOf(rel) {
    const hit = this.fileMap.get(rel);
    if (hit) return hit;
    const root = store.fsRoot || '';
    return root.replace(/[\\/]+$/, '') + '\\' + String(rel).replace(/\//g, '\\');
  },

  // 解除「任务产物绑定磁盘」：切到导入工程 / 改工程任务时必须调用，
  // 否则读文件会继续走上一个任务的工作区根目录，导致「文件不存在」
  unbindDisk() {
    store.fsRoot = null;
    store.boundTaskId = null;
    this.fileMap.clear();
    this.meta.clear();
    if (typeof loadFileContent === 'function') Editor.loader = loadFileContent;
  },

  /* ---------------- 打开本地文件夹 ---------------- */
  async openFolder(abs) {
    abs = String(abs || '').replace(/[\\/]+$/, '');
    if (!abs) return;
    store.fsRoot = abs;
    this.fileMap.clear();
    this.meta.clear();
    this.dirty.clear();
    const list = [];
    try {
      await this.walk(abs, '', list, 0);
    } catch (e) {
      toast('读取目录失败：' + e.message, 'err');
      store.fsRoot = null;
      return;
    }
    Editor.diags = [];
    Editor.loader = p => this.loadFromDisk(p);
    store.openTabs = [];
    store.activeFile = null;
    store.files = new Map();
    Editor.setTreeFiles(list);
    Editor.renderTabs();
    switchTab && switchTab('code');
    toast('已打开文件夹：' + abs + '（' + list.length + ' 个文件）', 'ok');
  },

  async walk(abs, rel, out, depth) {
    if (depth > 6 || out.length > 3000) return;
    const data = await API.get('/api/fs/list?path=' + encodeURIComponent(abs));
    for (const e of (data.entries || [])) {
      const name = e.name;
      if (!name) continue;
      if (name === '.git' || name === '.mwb-trash' || name === 'node_modules') continue;
      const childRel = rel ? rel + '/' + name : name;
      if (e.dir) await this.walk(e.path, childRel, out, depth + 1);
      else {
        out.push({ path: childRel, size: e.size || 0 });
        this.fileMap.set(childRel, e.path);
      }
    }
  },

  async loadFromDisk(rel) {
    const abs = this.absOf(rel);
    let data;
    try {
      data = await API.get('/api/fs/read?path=' + encodeURIComponent(abs));
    } catch (e) {
      // 该文件不在当前绑定的工作区里（例如树已经切到导入工程），退回常规读取通道
      if (typeof loadFileContent === 'function') return loadFileContent(rel);
      throw e;
    }
    this.meta.set(rel, { mtime: data.mtime });
    if (data.binary) return '/* 二进制文件，无法以文本方式编辑 */';
    if (data.truncated) toast('文件超过 4MB，已截断显示', 'err');
    return data.content == null ? '' : data.content;
  },

  /* ---------------- 文件夹选择器 ---------------- */
  async openFolderDialog() {
    let cur = this.pickerPath || (store.fsRoot || '');
    if (!cur) {
      try {
        const r = await API.get('/api/fs/roots');
        cur = r.cwd || (r.roots && r.roots[0] && r.roots[0].path) || '';
      } catch (e) { cur = ''; }
    }
    this.pickerPath = cur;
    this.renderPicker();
  },

  async renderPicker() {
    const path = this.pickerPath;
    let data = null;
    let err = '';
    try { data = await API.get('/api/fs/list?path=' + encodeURIComponent(path)); }
    catch (e) { err = e.message; }

    const old = $('#ide-picker');
    if (old) old.remove();
    const mask = document.createElement('div');
    mask.id = 'ide-picker';
    mask.className = 'ide-picker-mask';
    const dirs = data ? (data.entries || []).filter(e => e.dir) : [];
    const parent = data ? (data.parent || '') : '';
    mask.innerHTML =
      '<div class="ide-picker">' +
        '<div class="ip-head">选择本地文件夹</div>' +
        '<div class="ip-path"><input id="ip-input" spellcheck="false" value="' + esc(path) + '"></div>' +
        '<div class="ip-list">' +
          (parent ? '<div class="ip-item" data-go="' + esc(parent) + '">⬆ 上一级</div>' : '') +
          (err ? '<div class="ip-err">' + esc(err) + '</div>' : '') +
          dirs.map(d => '<div class="ip-item" data-go="' + esc(d.path) + '">📁 ' + esc(d.name) + '</div>').join('') +
          (!err && !dirs.length ? '<div class="ip-empty">该目录下没有子文件夹</div>' : '') +
        '</div>' +
        '<div class="ip-foot">' +
          '<span class="muted">' + (data ? (dirs.length + ' 个子文件夹') : '') + '</span>' +
          '<span class="spacer"></span>' +
          '<button class="btn small ghost" id="ip-cancel">取消</button>' +
          '<button class="btn small primary" id="ip-ok">使用此文件夹</button>' +
        '</div>' +
      '</div>';
    document.body.appendChild(mask);
    const go = p => { this.pickerPath = p; this.renderPicker(); };
    $$('#ide-picker .ip-item').forEach(el => { el.onclick = () => go(el.dataset.go); });
    $('#ip-cancel').onclick = () => mask.remove();
    mask.onclick = e => { if (e.target === mask) mask.remove(); };
    $('#ip-ok').onclick = () => {
      const v = $('#ip-input').value.trim();
      mask.remove();
      if (v) this.openFolder(v);
    };
    const input = $('#ip-input');
    input.onkeydown = e => {
      if (e.key === 'Enter') { const v = input.value.trim(); if (v) go(v); }
    };
  },

  /* ---------------- 文件树右键菜单 ---------------- */
  contextMenu(x, y, rel) {
    const old = $('#ide-menu');
    if (old) old.remove();
    const menu = document.createElement('div');
    menu.id = 'ide-menu';
    menu.className = 'ide-menu';
    menu.style.left = Math.min(x, window.innerWidth - 170) + 'px';
    menu.style.top = Math.min(y, window.innerHeight - 170) + 'px';
    const items = [
      ['新建文件', () => this.createFile(rel)],
      ['新建文件夹', () => this.createDir(rel)],
      ['重命名', () => this.rename(rel)],
      ['删除', () => this.remove(rel)],
      ['—', null],
      ['刷新', () => this.openFolder(store.fsRoot)]
    ];
    menu.innerHTML = items.map(([label], i) =>
      label === '—' ? '<div class="ide-menu-sep"></div>'
                    : '<div class="ide-menu-item" data-i="' + i + '">' + label + '</div>').join('');
    document.body.appendChild(menu);
    $$('#ide-menu .ide-menu-item').forEach(el => {
      el.onclick = () => { menu.remove(); const fn = items[Number(el.dataset.i)][1]; if (fn) fn(); };
    });
    setTimeout(() => document.addEventListener('mousedown', function off(ev) {
      if (!menu.contains(ev.target)) { menu.remove(); document.removeEventListener('mousedown', off); }
    }), 0);
  },

  dirOf(rel) {
    const i = String(rel || '').lastIndexOf('/');
    return i < 0 ? '' : String(rel).slice(0, i);
  },

  async createFile(nearRel) {
    if (!store.fsRoot) { toast('请先打开一个本地文件夹', 'err'); return; }
    const dir = nearRel ? this.dirOf(nearRel) : '';
    const name = prompt('新建文件名（可含子目录，如 src/app.c）：', dir ? dir + '/untitled.c' : 'untitled.c');
    if (!name) return;
    const abs = this.absOf(name.replace(/^\/+/, ''));
    try {
      await API.post('/api/fs/write', { root: store.fsRoot, path: abs, content: '' });
      await this.openFolder(store.fsRoot);
      Editor.open(name.replace(/^\/+/, ''));
    } catch (e) { toast('新建失败：' + e.message, 'err'); }
  },

  async createDir(nearRel) {
    if (!store.fsRoot) { toast('请先打开一个本地文件夹', 'err'); return; }
    const dir = nearRel ? this.dirOf(nearRel) : '';
    const name = prompt('新建文件夹名（可含子目录）：', dir);
    if (!name) return;
    try {
      await API.post('/api/fs/mkdir', { root: store.fsRoot, path: this.absOf(name.replace(/^\/+/, '')) });
      await this.openFolder(store.fsRoot);
      toast('已创建目录 ' + name, 'ok');
    } catch (e) { toast('创建失败：' + e.message, 'err'); }
  },

  async rename(rel) {
    if (!store.fsRoot || !rel) return;
    const to = prompt('重命名 / 移动到（相对路径）：', rel);
    if (!to || to === rel) return;
    try {
      await API.post('/api/fs/rename', {
        root: store.fsRoot, from: this.absOf(rel), to: this.absOf(to.replace(/^\/+/, ''))
      });
      if (this.dirty.has(rel)) this.dirty.delete(rel);
      await this.openFolder(store.fsRoot);
      toast('已重命名为 ' + to, 'ok');
    } catch (e) { toast('重命名失败：' + e.message, 'err'); }
  },

  async remove(rel) {
    if (!store.fsRoot || !rel) return;
    if (!confirm('删除「' + rel + '」？\n（会移到 .mwb-trash，可手动找回）')) return;
    try {
      await API.post('/api/fs/delete', { root: store.fsRoot, path: this.absOf(rel), recursive: true });
      this.dirty.delete(rel);
      store.openTabs = store.openTabs.filter(p => p !== rel);
      if (store.activeFile === rel) store.activeFile = null;
      await this.openFolder(store.fsRoot);
      toast('已删除 ' + rel, 'ok');
    } catch (e) { toast('删除失败：' + e.message, 'err'); }
  },

  /* ---------------- 主题联动 ---------------- */
  syncTheme() {
    if (!this.ready || !this.monaco) return;
    const light = document.documentElement.getAttribute('data-theme') === 'light';
    this.monaco.editor.setTheme(light ? 'vs' : 'vs-dark');
  }
};

/* 启动：脚本加载完立刻引导 Monaco（加载失败时编辑器保持原有只读渲染，不会白屏） */
(function () {
  function wire() {
    const folder = $('#btn-open-folder');
    if (folder) folder.onclick = () => IDE.openFolderDialog();
    const save = $('#btn-save');
    if (save) save.onclick = () => IDE.save();
    // 主题切换后同步 Monaco 主题
    const theme = $('#btn-theme');
    if (theme) theme.addEventListener('click', () => setTimeout(() => IDE.syncTheme(), 30));
    // 有未保存文件时拦截误关页面
    window.addEventListener('beforeunload', e => {
      if (IDE.dirty.size) { e.preventDefault(); e.returnValue = ''; }
    });
  }

  const start = () => {
    wire();
    IDE.boot().then(ok => {
      if (!ok) console.warn('[IDE] Monaco 不可用，代码区保持只读模式');
    });
  };
  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', start);
  else start();
})();
