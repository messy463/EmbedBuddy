/* ============================================================
   editor.js — 资源管理器树 / C/C++ 编辑器（高亮·行号·错误定位）/ Diff
   ============================================================ */
'use strict';

const Editor = {
  diags: [],
  collapsed: new Set(),
  loader: null,          // async (path) => content
  hintEl: null,
  cursorLine: 1,
  openRequest: 0,
  tabSize: 4,
  fontSize: 13,
  wrap: false,

  /* ---------------- 文件树 ---------------- */
  setTreeFiles(list, keepOpen) {
    store.treeFiles = new Map();
    (list || []).forEach(f => store.treeFiles.set(f.path, { size: f.size || 0, dir: !!f.dir }));
    this.renderTree();
    if (!keepOpen) {
      store.openTabs = [];
      store.activeFile = null;
      this.renderTabs();
      this.showEmpty('从左侧打开文件，或在右侧 Agent 中提交一个任务');
    }
  },

  renderTree() {
    const host = $('#file-tree');
    if (!host) return;
    const files = Array.from((store.treeFiles || new Map()).keys()).sort();
    if (!files.length) {
      host.innerHTML = '<div class="empty">尚未加载工程或任务产物</div>';
      return;
    }
    const root = { dirs: new Map(), files: [] };
    files.forEach(p => {
      const parts = p.split('/');
      let node = root;
      const isDir = store.treeFiles.get(p).dir;
      for (let i = 0; i < parts.length - (isDir ? 0 : 1); i++) {
        const key = parts[i];
        if (!node.dirs.has(key)) node.dirs.set(key, { dirs: new Map(), files: [] });
        node = node.dirs.get(key);
      }
      if (!isDir) node.files.push({ name: parts[parts.length - 1], path: p });
    });
    const errFiles = new Set(this.diags.filter(d => d.severity !== 'warning' && d.file).map(d => normalizePath(d.file)));
    host.innerHTML = this.renderNode(root, '', 0, errFiles);
    $$('#file-tree .row[data-path]').forEach(row => {
      row.onclick = () => { this.open(row.dataset.path); };
    });
    $$('#file-tree .row[data-dir]').forEach(row => {
      row.onclick = () => {
        const dir = row.dataset.dir;
        if (this.collapsed.has(dir)) this.collapsed.delete(dir); else this.collapsed.add(dir);
        this.renderTree();
      };
    });
  },

  renderNode(node, prefix, depth, errFiles) {
    let html = '';
    const dirs = Array.from(node.dirs.keys()).sort();
    dirs.forEach(d => {
      const full = prefix ? prefix + '/' + d : d;
      const isCollapsed = this.collapsed.has(full);
      html += `<div class="folder"><div class="row" data-dir="${esc(full)}"><span class="ico">${isCollapsed ? '▸' : '▾'}</span><span>${esc(d)}</span></div>`;
      if (!isCollapsed) {
        html += '<div class="children">' + this.renderNode(node.dirs.get(d), full, depth + 1, errFiles) + '</div>';
      }
      html += '</div>';
    });
    node.files.forEach(f => {
      const active = store.activeFile === f.path ? ' active' : '';
      const bad = errFiles.has(normalizePath(f.path)) ? ' err' : '';
      html += `<div class="row file${active}${bad}" data-path="${esc(f.path)}" title="${esc(f.path)}"><span class="ico">≡</span><span>${esc(f.name)}</span></div>`;
    });
    return html;
  },

  /* ---------------- 文件标签页 ---------------- */
  renderTabs() {
    const host = $('#file-tabs');
    if (!host) return;
    host.innerHTML = store.openTabs.map(p => {
      const name = p.split('/').pop();
      const active = p === store.activeFile ? ' active' : '';
      return `<div class="ftab${active}" data-path="${esc(p)}"><span>${esc(name)}</span><span class="x" data-close="${esc(p)}">✕</span></div>`;
    }).join('');
    $$('#file-tabs .ftab').forEach(tab => {
      tab.onclick = e => {
        if (e.target.dataset.close) { this.closeTab(e.target.dataset.close); return; }
        this.open(tab.dataset.path);
      };
    });
  },

  closeTab(path) {
    const i = store.openTabs.indexOf(path);
    if (i < 0) return;
    store.openTabs.splice(i, 1);
    if (store.activeFile === path) {
      store.activeFile = store.openTabs[Math.max(0, i - 1)] || null;
    }
    this.renderTabs();
    if (store.activeFile) this.open(store.activeFile, null, true);
    else this.showEmpty('没有打开的文件');
  },

  async open(path, content, silent) {
    if (!path) return;
    const request = ++this.openRequest;
    const workspaceFiles = store.files;
    if ((content === undefined || content === null) && store.files.has(path)) content = store.files.get(path);
    if (content === undefined || content === null) {
      if (store.files.has(path)) content = store.files.get(path);
      else if (this.loader) {
        try { content = await this.loader(path); }
        catch (e) { toast('打开文件失败：' + e.message, 'err'); return; }
      } else {
        content = '';
      }
    }
    if (workspaceFiles !== store.files) return;
    store.files.set(path, content);
    if (request !== this.openRequest) return;
    if (!store.openTabs.includes(path)) store.openTabs.push(path);
    if (store.activeFile !== path) this.cursorLine = 1;
    store.activeFile = path;
    this.renderTabs();
    this.renderContent(content);
    this.renderTree();
    if (!silent) {
      const hint = $('#center-hint');
      if (hint) hint.textContent = path;
    }
  },

  renderContent(code) {
    const host = $('#editor');
    if (!host) return;
    code = String(code).replace(/\r\n?/g, '\n');
    const top = host.scrollTop, left = host.scrollLeft;
    const lines = code.split('\n');
    const path = store.activeFile || '';
    const language = this.language(path);
    this.renderToolbar(path, code, language);
    const errLines = {}, warnLines = {};
    this.diags.forEach(d => {
      if (normalizePath(d.file) !== normalizePath(path)) return;
      if (!d.line) return;
      if (d.severity === 'warning') warnLines[d.line] = true; else errLines[d.line] = true;
    });
    const numberLines = lines.map((_, i) => {
      const n = i + 1;
      const cls = errLines[n] ? ' err' : (warnLines[n] ? ' warn' : '');
      return `<span class="ln${cls}">${n}</span>`;
    });
    const highlighted = language === 'C' || language === 'C++' || language === 'Arduino'
      ? this.highlightC(code) : esc(code);
    const codeLines = highlighted.split('\n').map((ln, i) => {
      const n = i + 1;
      const cls = errLines[n] ? ' errline' : '';
      return `<span class="line${cls}" data-line="${n}">${ln || ' '}</span>`;
    });
    host.classList.toggle('wrap-lines', this.wrap);
    host.style.setProperty('--code-size', this.fontSize + 'px');
    host.style.setProperty('--code-tabs', this.tabSize);
    // A single table row per source line keeps gutter, wrapped code and diagnostics aligned.
    host.innerHTML = `<div class="code-wrap" role="region" aria-label="${esc(path)} 源码"><table class="source-table"><tbody>` +
      lines.map((_, i) => `<tr><td class="gutter">${numberLines[i]}</td><td class="code">${codeLines[i]}</td></tr>`).join('') + '</tbody></table></div>';
    host.scrollTop = top;
    host.scrollLeft = left;
    // 点击行号：定位并记录当前行（供 AI 讲解使用）
    $$('#editor .gutter .ln').forEach((g, i) => {
      g.onclick = () => { this.cursorLine = i + 1; this.markLine(i + 1); this.gotoLine(path, i + 1); };
    });
    $$('#editor .line').forEach(line => {
      line.onclick = () => {
        const n = Number(line.dataset.line);
        if (n) { this.cursorLine = n; this.markLine(n); }
      };
    });
  },

  language(path) {
    if (/\.ino$/i.test(path)) return 'Arduino';
    if (/\.(cpp|cxx|cc|hpp|hxx)$/i.test(path)) return 'C++';
    if (/\.(c|h)$/i.test(path)) return 'C';
    if (/\.md$/i.test(path)) return 'Markdown';
    if (/\.json$/i.test(path)) return 'JSON';
    if (/\.(s|asm)$/i.test(path)) return '汇编';
    return '文本';
  },

  renderToolbar(path, code, language) {
    const bar = $('#code-toolbar');
    if (!bar) return;
    const task = store.task || {};
    const spec = task.spec || {};
    const target = language === 'Arduino' ? 'Arduino IDE · sketch'
      : spec.code_framework === 'spl' ? 'STM32 标准外设库 · Keil'
      : /stm32f10x\.h/.test(code) ? 'STM32 标准外设库 · Keil'
      : /stm32\w*_hal\.h/.test(code) ? 'STM32 HAL · 保留原工程框架' : language;
    const canExport = !!task.id && (task.has_zip || task.status === 'done' || task.status === 'archived');
    bar.innerHTML = `<div class="code-meta"><b>${esc(language)}</b><span>${esc(target)}</span>` +
      `<span>${code.split('\n').length} 行 · UTF-8 · ${this.tabSize} 列 Tab</span></div>` +
      '<div class="code-actions">' +
      `<button class="btn small ghost" id="code-wrap" aria-pressed="${this.wrap}" title="切换长行自动换行">${this.wrap ? '取消换行' : '自动换行'}</button>` +
      '<button class="btn small ghost" id="code-smaller" aria-label="缩小代码字号">A−</button>' +
      '<button class="btn small ghost" id="code-larger" aria-label="放大代码字号">A+</button>' +
      '<button class="btn small" id="code-download">下载当前文件</button>' +
      '<button class="btn small primary" id="code-copy">复制当前文件</button>' +
      (canExport ? `<a class="btn small" href="/api/zip/${encodeURIComponent(task.id)}" title="导出独立源码文件和 Markdown 说明">导出工程 + .md</a>` : '') + '</div>';
    bar.hidden = false;
    const currentText = () => {
      const model = typeof IDE !== 'undefined' && IDE.ready && IDE.models.get(path);
      return model ? model.getValue() : store.files.get(path) || '';
    };
    $('#code-copy').onclick = async () => {
      const button = $('#code-copy');
      try {
        await this.copyText(currentText());
        if (button && button.isConnected) button.textContent = '已复制 ✓';
        toast('已复制 ' + path + '（不含行号）', 'ok');
      } catch (e) { toast('复制失败：请选中源码后按 Ctrl+C', 'err'); }
    };
    $('#code-download').onclick = () => this.download(path, currentText());
    $('#code-wrap').onclick = () => { this.wrap = !this.wrap; this.renderContent(code); };
    $('#code-smaller').onclick = () => { this.fontSize = Math.max(10, this.fontSize - 1); this.renderContent(code); };
    $('#code-larger').onclick = () => { this.fontSize = Math.min(22, this.fontSize + 1); this.renderContent(code); };
  },

  async copyText(text) {
    if (navigator.clipboard && window.isSecureContext) {
      try { await navigator.clipboard.writeText(String(text)); return; } catch (_) { /* use selection fallback */ }
    }
    const field = document.createElement('textarea');
    field.value = String(text);
    field.style.cssText = 'position:fixed;left:-9999px;top:0';
    document.body.appendChild(field);
    const active = document.activeElement;
    try {
      field.focus(); field.select();
      if (!document.execCommand('copy')) throw new Error('copy unavailable');
    } finally { field.remove(); if (active && active.focus) active.focus(); }
  },

  download(path, text) {
    const url = URL.createObjectURL(new Blob([String(text)], { type: 'text/plain;charset=utf-8' }));
    const link = document.createElement('a');
    link.href = url;
    link.download = path.split('/').pop();
    document.body.appendChild(link); link.click(); link.remove();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
    toast('已导出 ' + path, 'ok');
  },

  markLine(n) {
    $$('#editor .line.hl').forEach(el => el.classList.remove('hl'));
    const el = $(`#editor .line[data-line="${n}"]`);
    if (el) el.classList.add('hl');
    const hint = $('#center-hint');
    if (hint && store.activeFile) hint.textContent = store.activeFile + ':' + n;
  },

  currentLineText() {
    const code = store.files.get(store.activeFile) || '';
    return code.split('\n')[this.cursorLine - 1] || '';
  },

  showEmpty(msg) {
    const host = $('#editor');
    if (!host) return;
    const hint = $('#center-hint');
    if (hint) hint.textContent = msg || '未打开文件';
    const bar = $('#code-toolbar');
    if (bar) { bar.hidden = true; bar.innerHTML = ''; }
    host.innerHTML = `<div class="editor-empty"><div class="empty-icon">⌘</div><p>${esc(msg || '未打开文件')}</p></div>`;
  },

  /* ---------------- 诊断 ---------------- */
  setDiagnostics(list) {
    this.diags = Array.isArray(list) ? list.slice() : [];
    this.renderTree();
    if (store.activeFile) this.renderContent(store.files.get(store.activeFile) || '');
  },

  gotoLine(file, line) {
    if (!file) return;
    const target = normalizePath(file);
    const known = Array.from((store.treeFiles || new Map()).keys()).find(p => normalizePath(p) === target || p.endsWith(target));
    const path = known || file;
    this.open(path).then(() => {
      this.cursorLine = Math.max(1, Number(line) || 1);
      const el = $(`#editor .line[data-line="${line}"]`);
      if (el) {
        el.classList.add('hl');
        el.scrollIntoView({ block: 'center', behavior: 'smooth' });
        setTimeout(() => el.classList.remove('hl'), 1800);
      }
      const hint = $('#center-hint');
      if (hint) hint.textContent = path + ':' + line;
    });
  },

  /* ---------------- C/C++ 语法高亮 ---------------- */
  highlightC(code) {
    const KEYWORDS = new Set(('if else for while do return switch case break continue default ' +
      'static const volatile extern inline sizeof typedef struct union enum goto void ' +
      'register unsigned signed short long class public private protected virtual override ' +
      'namespace using template typename auto new delete nullptr true false constexpr ' +
      'alignas alignof restrict __IO __I __O __weak __irq __asm __inline').split(' '));
    const TYPES = new Set(('uint8_t uint16_t uint32_t uint64_t int8_t int16_t int32_t int64_t ' +
      'size_t char int float double bool HAL_StatusTypeDef GPIO_InitTypeDef GPIO_PinState ' +
      'UART_HandleTypeDef TIM_HandleTypeDef RCC_OscInitTypeDef RCC_ClkInitTypeDef ' +
      'TIM_OC_InitTypeDef TIM_Base_InitTypeDef IRQn_Type FunctionalState BitAction ' +
      'FlagStatus ITStatus ErrorStatus NVIC_InitTypeDef EXTI_InitTypeDef ' +
      'USART_InitTypeDef TIM_TimeBaseInitTypeDef TIM_OCInitTypeDef ' +
      'ADC_InitTypeDef DMA_InitTypeDef I2C_InitTypeDef SPI_InitTypeDef String byte boolean word').split(' '));
    let inBlock = false;
    const lines = String(code).split('\n');
    return lines.map(line => {
      let out = '';
      let i = 0;
      const n = line.length;
      const firstNonSpace = line.search(/\S/);
      if (!inBlock && firstNonSpace >= 0 && line[firstNonSpace] === '#') {
        // 预处理指令：整行指令标记 + 宏名
        let j = firstNonSpace;
        out += esc(line.slice(0, j));
        out += '<span class="tok-pre">#';
        j++;
        const m = /^[ \t]*[A-Za-z_]+/.exec(line.slice(j));
        if (m) { out += esc(m[0]); j += m[0].length; }
        out += '</span>';
        const rest = line.slice(j);
        out += this._hlCode(rest, () => inBlock, v => { inBlock = v; }, KEYWORDS, TYPES);
        return out;
      }
      return this._hlCode(line, () => inBlock, v => { inBlock = v; }, KEYWORDS, TYPES);
    }).join('\n');
  },

  _hlCode(line, getBlock, setBlock, KEYWORDS, TYPES) {
    let out = '';
    let i = 0;
    const n = line.length;
    while (i < n) {
      if (getBlock()) {
        const end = line.indexOf('*/', i);
        if (end < 0) { out += '<span class="tok-com">' + esc(line.slice(i)) + '</span>'; return out; }
        out += '<span class="tok-com">' + esc(line.slice(i, end + 2)) + '</span>';
        setBlock(false);
        i = end + 2;
        continue;
      }
      const c = line[i];
      if (c === '/' && line[i + 1] === '/') {
        out += '<span class="tok-com">' + esc(line.slice(i)) + '</span>';
        return out;
      }
      if (c === '/' && line[i + 1] === '*') {
        const end = line.indexOf('*/', i + 2);
        if (end < 0) { out += '<span class="tok-com">' + esc(line.slice(i)) + '</span>'; setBlock(true); return out; }
        out += '<span class="tok-com">' + esc(line.slice(i, end + 2)) + '</span>';
        i = end + 2;
        continue;
      }
      if (c === '"' || c === "'") {
        let j = i + 1;
        while (j < n) {
          if (line[j] === '\\') { j += 2; continue; }
          if (line[j] === c) { j++; break; }
          j++;
        }
        out += '<span class="tok-str">' + esc(line.slice(i, j)) + '</span>';
        i = j;
        continue;
      }
      if (/[0-9]/.test(c)) {
        const m = /^(0[xX][0-9a-fA-F]+|[0-9]+(\.[0-9]+)?([uUlLfF]+)?)/.exec(line.slice(i));
        if (m) { out += '<span class="tok-num">' + esc(m[0]) + '</span>'; i += m[0].length; continue; }
      }
      if (/[A-Za-z_]/.test(c)) {
        const m = /^[A-Za-z_][A-Za-z0-9_]*/.exec(line.slice(i));
        const word = m[0];
        const rest = line.slice(i + word.length);
        const isCall = /^\s*\(/.test(rest);
        let cls = '';
        if (KEYWORDS.has(word)) cls = 'tok-kw';
        else if (TYPES.has(word) || /^[A-Z][A-Z0-9_]+$/.test(word)) cls = 'tok-type';
        else if (!isCall && /^(HAL_|__HAL_|GPIO_|USART|TIM_|RCC_)/.test(word)) cls = 'tok-type';
        else if (isCall) cls = 'tok-fn';
        out += cls ? `<span class="${cls}">${esc(word)}</span>` : esc(word);
        i += word.length;
        continue;
      }
      out += esc(c);
      i++;
    }
    return out;
  },

  /* ---------------- Diff 渲染 ---------------- */
  renderDiff(text, host) {
    host = host || $('#diff-view');
    if (!host) return;
    const src = String(text || '');
    if (!src.trim()) {
      host.innerHTML = '<div class="empty">没有可展示的 Diff（生成任务不涉及现有工程修改）</div>';
      return;
    }
    const lines = src.split('\n');
    const files = [];
    let cur = null;
    lines.forEach(line => {
      if (line.startsWith('--- a/')) {
        cur = { path: line.slice(6), lines: [] };
        files.push(cur);
      } else if (line.startsWith('+++ b/')) {
        if (cur) cur.path = line.slice(6);
      } else if (cur) {
        cur.lines.push(line);
      }
    });
    let html = '<div class="diff-actions">' +
      '<span class="badge">' + files.length + ' 个文件</span>' +
      '<button class="btn small" id="diff-copy">复制 Diff</button></div>';
    files.forEach(f => {
      const added = f.lines.filter(l => l.startsWith('+')).length;
      const removed = f.lines.filter(l => l.startsWith('-')).length;
      html += `<div class="diff-file"><div class="head"><span>${esc(f.path)}</span>` +
        `<span class="tag" style="color:var(--green)">+${added}</span>` +
        `<span class="tag" style="color:var(--red)">-${removed}</span></div>`;
      let oldNo = 0, newNo = 0;
      f.lines.forEach(l => {
        if (l.startsWith('@@')) {
          const m = /@@ -(\d+)(?:,\d+)? \+(\d+)(?:,\d+)? @@/.exec(l);
          if (m) { oldNo = parseInt(m[1], 10); newNo = parseInt(m[2], 10); }
          html += `<div class="diff-line hunk"><span class="n"></span><span>${esc(l)}</span></div>`;
          return;
        }
        if (l.startsWith('+')) {
          html += `<div class="diff-line add"><span class="n">${newNo++}</span><span>${esc(l.slice(1))}</span></div>`;
        } else if (l.startsWith('-')) {
          html += `<div class="diff-line del"><span class="n">${oldNo++}</span><span>${esc(l.slice(1))}</span></div>`;
        } else if (l.startsWith(' ')) {
          html += `<div class="diff-line"><span class="n">${newNo++}</span><span>${esc(l.slice(1))}</span></div>`;
          oldNo++;
        }
      });
      html += '</div>';
    });
    host.innerHTML = html;
    const cp = $('#diff-copy');
    if (cp) cp.onclick = () => {
      this.copyText(src).then(() => toast('Diff 已复制', 'ok')).catch(() => toast('复制 Diff 失败', 'err'));
    };
  }
};

function normalizePath(p) {
  return String(p || '').replace(/\\/g, '/').replace(/^\.\//, '');
}
