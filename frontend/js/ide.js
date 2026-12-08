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
  workspaceVersion: 0,
  models: new Map(),

  mayLeave() {
    return !this.dirty.size || confirm('工程中有 ' + this.dirty.size + ' 个文件尚未保存。放弃这些修改并切换吗？');
  },

  recent() {
    try { return JSON.parse(localStorage.getItem('mwb-local-projects') || '[]').filter(p => typeof p.path === 'string' && p.project_id === 'local:' + p.path); }
    catch (_) { return []; }
  },

  remember(path, count) {
    const item = { project_id: 'local:' + path, path, name: path.split(/[\\/]/).filter(Boolean).pop() || path, files: count };
    const recent = [item, ...this.recent().filter(p => p.project_id !== item.project_id)].slice(0, 12);
    try { localStorage.setItem('mwb-local-projects', JSON.stringify(recent)); } catch (_) { /* session only */ }
    return item;
  },

  resetModels() {
    ++Editor.openRequest;
    if (this.editor) this.editor.setModel(null);
    for (const model of this.models.values()) model.dispose();
    this.models.clear();
    this.dirty.clear();
  },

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
          if (store.activeFile && store.files.has(store.activeFile)) this.show(store.files.get(store.activeFile));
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
      if (!path || this.models.get(path) !== this.editor.getModel()) return;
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
      const model = self.models.get(path);
      if (model) { self.models.delete(path); model.dispose(); }
      if (store.fsRoot) { store.files.delete(path); self.meta.delete(path); }
      rawClose(path);
    };
    // 4) 文件树右键菜单
    const rawTree = Editor.renderTree.bind(Editor);
    Editor.renderTree = function () {
      rawTree();
      $$('#file-tree .row').forEach(row => {
        row.oncontextmenu = ev => {
          if (!store.fsRoot) return;
          ev.preventDefault();
          self.contextMenu(ev.clientX, ev.clientY, row.dataset.path || row.dataset.dir);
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
    let model = this.models.get(path);
    if (!model) {
      model = this.monaco.editor.createModel(desired, this.mapLanguage(path));
      this.models.set(path, model);
    }
    if (this.editor.getModel() !== model) this.editor.setModel(model);
    this.editor.updateOptions({ fontSize: Editor.fontSize, wordWrap: Editor.wrap ? 'on' : 'off' });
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
    if (!path || !this.ready) { toast('请先打开可编辑的文本文件', 'err'); return; }
    const model = this.models.get(path);
    if (!model || this.editor.getModel() !== model) return;
    const content = model.getValue();
    const root = store.fsRoot;
    if (!root) {
      store.files.set(path, content);
      this.dirty.delete(path);
      Editor.renderTabs();
      toast('已保存到当前会话（未绑定本地目录）', 'ok');
      return;
    }
    const abs = this.absOf(path);
    const meta = this.meta.get(path) || {};
    if (!meta.revision) { toast('请关闭并重新打开文件，再保存到磁盘', 'err'); return; }
    const version = this.workspaceVersion;
    const output = (meta.bom ? '\uFEFF' : '') + (meta.crlf ? content.replace(/\r?\n/g, '\r\n') : content);
    const saved = r => {
      if (this.workspaceVersion !== version || this.models.get(path) !== model) return;
      this.meta.set(path, { ...meta, mtime: r.mtime, revision: r.revision });
      store.files.set(path, content);
      if (model.getValue() === content) this.dirty.delete(path);
      Editor.renderTabs();
      toast('已保存 ' + path, 'ok');
    };
    try {
      saved(await API.post('/api/fs/write', { root, path: abs, content: output, revision: meta.revision }));
    } catch (e) {
      if (e.status === 409) {
        if (!confirm('文件已被其它程序修改：\n' + path + '\n\n用编辑器里的内容覆盖磁盘吗？')) return;
        try {
          saved(await API.post('/api/fs/write', { root, path: abs, content: output }));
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
    return root.replace(/[\\/]+$/, '') + '/' + String(rel).replace(/\\/g, '/');
  },

  // 解除「任务产物绑定磁盘」：切到导入工程 / 改工程任务时必须调用，
  // 否则读文件会继续走上一个任务的工作区根目录，导致「文件不存在」
  unbindDisk() {
    ++this.workspaceVersion;
    this.resetModels();
    store.fsRoot = null;
    store.boundTaskId = null;
    this.fileMap.clear();
    this.meta.clear();
    if (typeof loadFileContent === 'function') Editor.loader = loadFileContent;
  },

  /* ---------------- 打开本地文件夹 ---------------- */
  async openFolder(abs, options = {}) {
    if (!abs || (!options.checked && !this.mayLeave())) return false;
    const version = ++this.workspaceVersion;
    const map = new Map();
    const list = [];
    try {
      const root = await API.get('/api/fs/list?path=' + encodeURIComponent(abs));
      abs = root.path;
      await this.walk(root, '', list, map, 0);
    } catch (e) {
      toast('读取目录失败：' + e.message, 'err');
      return false;
    }
    if (version !== this.workspaceVersion) return false;
    this.resetModels();
    store.fsRoot = abs;
    this.fileMap = map;
    this.meta.clear();
    if (!options.task) {
      clearPoll();
      store.task = null;
      store.taskId = null;
      store.boundTaskId = null;
      const project = options.project || this.remember(abs, list.filter(f => !f.dir).length);
      store.projectId = project.project_id;
      history.replaceState(null, '', '#project=' + encodeURIComponent(project.project_id));
      Agent.setMode('modify');
      $$('#agent-mode button').forEach(b => b.classList.toggle('active', b.dataset.mode === 'modify'));
      refreshWorkspace();
      setTaskBadge(project.name || abs, '');
      $('#btn-cancel-task').style.display = 'none';
      $('#btn-open-zip').style.display = 'none';
    }
    Editor.diags = [];
    Editor.loader = p => this.loadFromDisk(p);
    store.openTabs = [];
    store.activeFile = null;
    store.files = new Map();
    Editor.setTreeFiles(list);
    Editor.renderTabs();
    if (!options.task && typeof switchTab === 'function') switchTab('code');
    const files = list.filter(f => !f.dir);
    const first = options.entry || (files.find(f => /(^|\/)main\.(c|cpp)$/i.test(f.path) || /\.ino$/i.test(f.path)) || files.find(f => /readme\.md$/i.test(f.path)) || {}).path;
    if (first) await Editor.open(first);
    else Editor.showEmpty(files.length ? '从左侧选择文件' : '空工程已打开。点击文件树上的「新建文件」开始编写代码。');
    toast('已打开 ' + abs, 'ok');
    return true;
  },

  async walk(data, rel, out, map, depth) {
    if (depth > 32 || data.truncated) throw new Error('目录层级或文件数量过多，请选择更具体的工程目录');
    for (const e of (data.entries || [])) {
      const name = e.name;
      if (!name) continue;
      if (e.link || name === '.git' || name === '.mwb-trash' || name === 'node_modules') continue;
      const childRel = rel ? rel + '/' + name : name;
      if (out.length >= 10000) throw new Error('工程超过 10000 个条目，请选择更具体的目录');
      out.push({ path: childRel, size: e.size || 0, dir: !!e.dir });
      map.set(childRel, e.path);
      if (e.dir) await this.walk(await API.get('/api/fs/list?path=' + encodeURIComponent(e.path)), childRel, out, map, depth + 1);
    }
  },

  async refreshTree() {
    const root = store.fsRoot, version = this.workspaceVersion;
    if (!root) return;
    const list = [], map = new Map();
    const data = await API.get('/api/fs/list?path=' + encodeURIComponent(root));
    await this.walk(data, '', list, map, 0);
    if (version !== this.workspaceVersion) return;
    this.fileMap = map;
    Editor.setTreeFiles(list, true);
  },

  async loadFromDisk(rel) {
    const abs = this.absOf(rel);
    const version = this.workspaceVersion;
    const data = await API.get('/api/fs/read?path=' + encodeURIComponent(abs));
    if (version !== this.workspaceVersion) throw new Error('已切换工程');
    if (data.binary || data.encoding_error || data.truncated)
      throw new Error('编辑器支持 4 MB 以内的 UTF-8 文本文件');
    let content = data.content || '';
    const bom = content.startsWith('\uFEFF'), crlf = content.includes('\r\n');
    this.meta.set(rel, { mtime: data.mtime, revision: data.revision, bom, crlf });
    return content.replace(/^\uFEFF/, '').replace(/\r\n/g, '\n');
  },

  /* ---------------- 文件夹选择器 ---------------- */
  async openFolderDialog(onSelect, title) {
    this.pickerOpener = document.activeElement;
    this.pickerSelect = onSelect || (p => this.openFolder(p));
    this.pickerTitle = title || '打开本地工程文件夹';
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
    mask.setAttribute('role', 'dialog');
    mask.setAttribute('aria-modal', 'true');
    mask.setAttribute('aria-label', this.pickerTitle);
    const dirs = data ? (data.entries || []).filter(e => e.dir) : [];
    const parent = data ? (data.parent || '') : '';
    mask.innerHTML =
      '<div class="ide-picker">' +
        '<div class="ip-head">' + esc(this.pickerTitle) + '</div>' +
        '<div class="ip-path"><input id="ip-input" spellcheck="false" value="' + esc(path) + '"></div>' +
        '<div class="ip-list">' +
          (path ? '<button class="ip-item" data-go="' + esc(parent === path ? '' : parent) + '">⬆ 上一级</button>' : '') +
          (err ? '<div class="ip-err">' + esc(err) + '</div>' : '') +
          dirs.map(d => '<button class="ip-item" data-go="' + esc(d.path) + '">📁 ' + esc(d.name) + '</button>').join('') +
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
    const dismiss = () => { mask.remove(); this.pickerOpener?.focus(); };
    const go = p => { this.pickerPath = p; this.renderPicker(); };
    $$('#ide-picker .ip-item').forEach(el => { el.onclick = () => go(el.dataset.go); });
    $('#ip-cancel').onclick = dismiss;
    mask.onclick = e => { if (e.target === mask) dismiss(); };
    $('#ip-ok').onclick = () => {
      const v = $('#ip-input').value.trim();
      dismiss();
      if (v) this.pickerSelect(v);
    };
    const input = $('#ip-input');
    input.focus();
    mask.onkeydown = e => {
      if (e.key === 'Escape') { e.preventDefault(); e.stopPropagation(); dismiss(); }
      if (e.key === 'Tab') {
        const controls = $$('button,input', mask);
        if (e.shiftKey && document.activeElement === controls[0]) { e.preventDefault(); controls[controls.length - 1].focus(); }
        else if (!e.shiftKey && document.activeElement === controls[controls.length - 1]) { e.preventDefault(); controls[0].focus(); }
      }
    };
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
      ['刷新', () => this.refreshTree().catch(e => toast(e.message, 'err'))]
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
    if (store.treeFiles && store.treeFiles.get(rel)?.dir) return rel;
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
      await API.post('/api/fs/write', { root: store.fsRoot, path: abs, content: '', create_only: true });
      await this.refreshTree();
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
      await this.refreshTree();
      toast('已创建目录 ' + name, 'ok');
    } catch (e) { toast('创建失败：' + e.message, 'err'); }
  },

  async rename(rel) {
    if (!store.fsRoot || !rel) return;
    const to = prompt('重命名 / 移动到（相对路径）：', rel);
    if (!to || to === rel) return;
    if (this.hasDirtyUnder(rel)) { toast('请先保存该文件或目录中的修改，再重命名', 'err'); return; }
    try {
      await API.post('/api/fs/rename', {
        root: store.fsRoot, from: this.absOf(rel), to: this.absOf(to.replace(/^\/+/, ''))
      });
      this.dropTabsUnder(rel);
      await this.refreshTree();
      if (!store.treeFiles.get(to)?.dir) await Editor.open(to);
      toast('已重命名为 ' + to, 'ok');
    } catch (e) { toast('重命名失败：' + e.message, 'err'); }
  },

  async remove(rel) {
    if (!store.fsRoot || !rel) return;
    if (this.hasDirtyUnder(rel)) { toast('请先保存该文件或目录中的修改，再删除', 'err'); return; }
    if (!confirm('删除「' + rel + '」？\n（会移到 .mwb-trash，可手动找回）')) return;
    try {
      await API.post('/api/fs/delete', { root: store.fsRoot, path: this.absOf(rel), recursive: true });
      this.dropTabsUnder(rel);
      await this.refreshTree();
      toast('已删除 ' + rel, 'ok');
    } catch (e) { toast('删除失败：' + e.message, 'err'); }
  },

  hasDirtyUnder(rel) {
    return [...this.dirty].some(p => p === rel || p.startsWith(rel + '/'));
  },

  dropTabsUnder(rel) {
    for (const path of [...store.openTabs]) {
      if (path === rel || path.startsWith(rel + '/')) Editor.closeTab(path);
    }
  },

  newProject() {
    openModal({
      title: '新建本地工程',
      body: '<label for="np-name">工程名称</label><input id="np-name" type="text" placeholder="例如 MotorControl">' +
        '<label for="np-template">起始模板</label><select id="np-template"><option value="stm32">STM32F103C8T6 · Keil 标准库 LED 工程</option><option value="arduino">Arduino · Blink 示例</option><option value="empty">空工程</option></select>' +
        '<label for="np-parent">保存位置</label><input id="np-parent" type="text" placeholder="选择或输入父目录"><button type="button" class="btn small" id="np-pick">选择目录…</button>' +
        '<p class="muted" id="np-result" role="status"></p>',
      onMount() {
        const parent = $('#np-parent'), name = $('#np-name'), result = $('#np-result');
        const preview = () => { result.textContent = parent.value && name.value ? '将创建 ' + parent.value.replace(/[\\/]+$/, '') + '/' + name.value : '工程将保存在该位置下的同名新文件夹中。'; };
        parent.value = IDE.pickerPath || '';
        parent.oninput = name.oninput = preview;
        $('#np-pick').onclick = () => IDE.openFolderDialog(p => { parent.value = p; preview(); }, '选择新工程的保存位置');
        preview();
        name.focus();
      },
      buttons: [{ label: '取消', cls: 'btn ghost' }, {
        label: '创建并打开', cls: 'btn primary', keepOpen: true, onClick: async () => {
          const msg = $('#np-result'), name = $('#np-name').value.trim(), root = $('#np-parent').value.trim();
          if (!name || !root) { msg.textContent = '请填写工程名称并选择保存位置'; return; }
          if (!IDE.mayLeave()) return;
          const button = $('#modal-foot .primary');
          button.disabled = true;
          try {
            const r = await API.post('/api/fs/project', { root, name, template: $('#np-template').value });
            closeModal();
            await IDE.openFolder(r.path, { checked: true, entry: r.entry });
          } catch (e) { msg.textContent = e.message; }
          finally { button.disabled = false; }
        }
      }]
    });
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
    const newProject = $('#btn-new-project');
    if (newProject) newProject.onclick = () => IDE.newProject();
    const createFile = $('#btn-create-file'), createDir = $('#btn-create-dir');
    if (createFile) createFile.onclick = () => IDE.createFile('');
    if (createDir) createDir.onclick = () => IDE.createDir('');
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
