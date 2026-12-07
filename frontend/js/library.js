/* Personal learning library. Project snapshots retain their original sources and wiring. */
'use strict';

const LearningLibrary = (() => {
  const array = value => Array.isArray(value) ? value : [];
  const text = value => typeof value === 'string' ? value : value == null ? '' : JSON.stringify(value, null, 2);
  const tagsOf = item => array(item.tags).map(text).filter(Boolean);
  const unique = values => Array.from(new Set(values.filter(Boolean))).sort((a, b) => a.localeCompare(b, 'zh-CN'));
  const url = id => '/api/library/' + encodeURIComponent(id);
  const option = value => '<option value="' + esc(value) + '">' + esc(value) + '</option>';
  const pinLines = item => array(item.pin_config).map(p => typeof p === 'object' && p
    ? [p.name, p.pin, p.device_pin, p.desc].filter(Boolean).join(' · ') : text(p)).join('\n');
  const fileList = item => array(item.files).filter(f => f && typeof f.name === 'string' && typeof f.content === 'string');

  function explanation(item) {
    const e = item.code_explanation;
    if (!e || typeof e !== 'object' || Array.isArray(e)) return text(e);
    return Object.entries(e).map(([k, v]) => k === 'overview' ? text(v) : k + '\n' + text(v)).join('\n\n');
  }

  function markdown(item) {
    const parts = ['# ' + item.title, [item.collection, item.platform, item.mcu, ...tagsOf(item)].filter(Boolean).join(' · ')];
    const sections = [['笔记', item.notes], ['原始需求', item.input], ['功能', array(item.features).map(text).join('、')],
      ['引脚配置', pinLines(item)], ['接线说明', item.wiring], ['代码讲解', explanation(item)]];
    for (const [name, content] of sections) if (content) parts.push('## ' + name + '\n\n' + content);
    for (const f of fileList(item)) {
      let length = 3;
      for (const match of f.content.matchAll(/`+/g)) length = Math.max(length, match[0].length + 1);
      const fence = '`'.repeat(length);
      parts.push('## ' + f.name + '\n\n' + fence + '\n' + f.content + '\n' + fence);
    }
    return parts.filter(Boolean).join('\n\n') + '\n';
  }

  function open() {
    let all = [], results = [], current = null, dirty = false, busy = false, searchSeq = 0, detailSeq = 0, timer;
    let shell, page, browser;
    const leave = () => !busy && (!dirty || window.confirm('放弃尚未保存的资料修改？'));
    const error = msg => {
      const target = shell.querySelector('[data-lib-error]');
      target.textContent = msg;
      if (msg) target.scrollIntoView({block: 'nearest'});
    };

    function choices() {
      for (const [name, label, values] of [
        ['collection', '全部资料夹', all.map(it => it.collection)],
        ['tag', '全部标签', all.flatMap(tagsOf)]
      ]) {
        const select = browser.querySelector('[name=' + name + ']');
        const previous = select.value;
        const available = unique(values.filter(v => typeof v === 'string'));
        select.innerHTML = '<option value="">' + label + '</option>' + available.map(option).join('');
        select.value = available.includes(previous) ? previous : '';
      }
    }

    function renderRows() {
      const field = name => browser.querySelector('[name=' + name + ']');
      const collection = field('collection').value, tag = field('tag').value, favorite = field('favorite').checked;
      const rows = results.filter(it => (!collection || it.collection === collection) &&
        (!tag || tagsOf(it).includes(tag)) && (!favorite || it.favorite));
      rows.sort((a, b) => (b.updated_at || b.created_at || 0) - (a.updated_at || a.created_at || 0));
      browser.querySelector('[data-count]').textContent = rows.length + ' 条资料';
      browser.querySelector('.library-items').innerHTML = rows.map(it =>
        '<button type="button" class="library-item" data-id="' + esc(it.id) + '" aria-current="' + (it.id === current?.id) + '">' +
        '<strong>' + (it.favorite ? '★ ' : '') + esc(it.title) + '</strong><small>' +
        esc([it.collection || '未归档', it.mcu || it.platform, ...tagsOf(it)].filter(Boolean).join(' · ')) + '</small></button>'
      ).join('') || '<div class="empty">' + (all.length ? '没有符合条件的资料' : '点击「新建笔记」开始记录') + '</div>';
      return rows;
    }

    async function search(refresh = false) {
      const seq = ++searchSeq;
      const query = browser.querySelector('[name=q]').value.trim();
      try {
        const entries = refresh ? await API.get('/api/library') : all;
        const hits = query ? await API.get('/api/library?q=' + encodeURIComponent(query)) : entries;
        if (seq !== searchSeq || !shell.isConnected) return [];
        all = entries;
        results = hits;
        if (refresh) choices();
        return renderRows();
      } catch (e) {
        if (seq === searchSeq && shell.isConnected) {
          browser.querySelector('.library-items').textContent = '读取失败，请点击「刷新」重试';
          error(e.message);
        }
        return [];
      }
    }

    function renderDetail(item) {
      current = item;
      dirty = false;
      renderRows();
      const section = (label, content) => content ? '<details><summary>' + label +
        '</summary><pre>' + esc(content) + '</pre></details>' : '';
      const files = fileList(item);
      page.innerHTML = '<h4>' + esc(item.title) + '</h4><div class="library-meta">' +
        esc([item.collection || '未归档', item.platform, item.mcu, ...tagsOf(item).map(t => '#' + t)].filter(Boolean).join(' · ')) +
        '</div><div class="library-actions"><button class="btn primary" data-edit>编辑资料</button>' +
        '<button class="btn" data-reuse>引用到需求</button><button class="btn" data-export>导出 Markdown</button>' +
        '<button class="btn ghost" data-delete>删除</button></div>' +
        '<div class="library-actions"><button class="btn" data-summary>总结与导出 ZIP</button><label class="btn">导入文件或附件<input type="file" multiple data-attach hidden></label></div>' +
        (item.notes ? '<strong>笔记</strong><pre>' + esc(item.notes) + '</pre>' : '') +
        section('原始需求', item.input) + section('功能', array(item.features).map(text).join('、')) +
        section('引脚配置', pinLines(item)) + section('接线说明', item.wiring) + section('代码讲解', explanation(item)) +
        (files.length ? '<label>工程源码<select data-files>' + files.map((f, i) =>
          '<option value="' + i + '">' + esc(f.name) + '</option>').join('') +
          '</select></label><button class="btn small" data-copy>复制当前文件</button><pre class="library-code"></pre>' : '') +
        (!item.notes && !item.source_task && !item.input && !files.length ? '<div class="muted">编辑资料即可补充学习笔记。</div>' : '');
      page.querySelector('[data-edit]').onclick = () => edit(item);
      page.querySelector('[data-summary]').onclick = () => {
        let record = item;
        SummaryEditor.open({title:item.title,content:markdown(item),summary:item.summary || '',files:fileList(item),save:async summary => {
          record = await API.request(url(item.id), {method:'PUT',headers:{'Content-Type':'application/json'},
            body:JSON.stringify({revision:record.revision,summary})});
        }});
      };
      page.querySelector('[data-attach]').onchange = async e => {
        busy = true;
        try {
          const files = [...fileList(item)];
          for (const f of e.target.files) {
            if (f.size > 2 * 1024 * 1024) throw new Error('单个附件最大2MB');
            if (files.some(x => x.name === f.name)) throw new Error('已存在同名附件，请先更换文件名');
            if (/\.(c|h|cpp|hpp|ino|md|txt|json|csv)$/i.test(f.name))
              files.push({name:f.name,content:await f.text()});
            else {
              const data = new Uint8Array(await f.arrayBuffer());
              let binary = '';
              for (const byte of data) binary += String.fromCharCode(byte);
              files.push({name:f.name,content:btoa(binary),encoding:'base64'});
            }
          }
          const saved = await API.request(url(item.id),{method:'PUT',headers:{'Content-Type':'application/json'},
            body:JSON.stringify({revision:item.revision,files})});
          renderDetail(saved); toast('附件已保存', 'ok');
        } catch(e) { error(e.message); } finally { busy = false; }
      };
      page.querySelector('[data-reuse]').onclick = () => {
        if (!closeModal()) return;
        const prompt = $('#prompt');
        const excerpt = [item.title, item.input, item.notes].filter(Boolean).join('\n');
        prompt.value = [prompt.value, excerpt].filter(Boolean).join('\n\n');
        prompt.dispatchEvent(new Event('input', {bubbles: true}));
        prompt.focus();
        toast('已添加到需求草稿', 'ok');
      };
      page.querySelector('[data-export]').onclick = () => {
        const name = String(item.title).replace(/[\\/:*?"<>|\x00-\x1F]/g, '_').slice(0, 100) || '学习笔记';
        Editor.download(name + '.md', markdown(item));
      };
      page.querySelector('[data-delete]').onclick = async () => {
        if (busy || !window.confirm('删除「' + item.title + '」？')) return;
        busy = true;
        try {
          await API.request(url(item.id) + '?revision=' + item.revision, {method: 'DELETE'});
          current = null;
          page.textContent = '从列表选择资料，或新建笔记。';
          await search(true); toast('资料已删除', 'ok');
        } catch (e) { error(e.message); }
        finally { busy = false; }
      };
      if (files.length) {
        const select = page.querySelector('[data-files]');
        const editFile = document.createElement('button');
        editFile.className = 'btn small'; editFile.textContent = '编辑当前文件';
        select.parentElement.appendChild(editFile);
        editFile.onclick = () => {
          const file = files[Number(select.value)];
          if (file.encoding === 'base64') { error('二进制附件可通过 ZIP 导出后编辑'); return; }
          let saved = file.content, revision = item.revision, pending = false;
          openModal({title:'编辑 ' + file.name,beforeClose:() => !pending && ($('#library-file-editor').value === saved || confirm('放弃文件修改？')),
            body:'<textarea id="library-file-editor" rows="20" spellcheck="false"></textarea><div id="library-file-status" role="status"></div>',
            onMount:() => { $('#library-file-editor').value = file.content; },
            buttons:[{label:'关闭',cls:'btn ghost'},{label:'保存文件',cls:'btn primary',keepOpen:true,onClick:async () => {
              if (pending) return;
              pending = true;
              try {
                const value = $('#library-file-editor').value;
                const updated = await API.request(url(item.id),{method:'PUT',headers:{'Content-Type':'application/json'},
                  body:JSON.stringify({revision,files:files.map(f => f.name === file.name ? {...f,content:value} : f)})});
                revision = updated.revision; saved = value; $('#library-file-status').textContent = '已保存到学习库';
              } catch(e) { $('#library-file-status').textContent = e.message; } finally { pending = false; }
            }}]});
        };
        const code = () => {
          const file = files[Number(select.value)];
          return file.encoding === 'base64' ? '二进制附件 ' + file.name + '，可从 ZIP 导出。' : file.content;
        };
        select.onchange = () => { page.querySelector('.library-code').textContent = code(); };
        select.onchange();
        page.querySelector('[data-copy]').onclick = async () => {
          try { await Editor.copyText(code()); toast('源码已复制', 'ok'); } catch (e) { error(e.message); }
        };
      }
    }

    async function select(id) {
      if (!leave()) return;
      const seq = ++detailSeq;
      dirty = false;
      error('');
      page.textContent = '正在读取资料…';
      try {
        const item = await API.get(url(id));
        if (seq === detailSeq && shell.isConnected) renderDetail(item);
      } catch (e) {
        if (seq === detailSeq) { page.textContent = '资料读取失败'; error(e.message); }
      }
    }

    function edit(item = {}) {
      if (!leave()) return;
      ++detailSeq;
      current = item.id ? item : null;
      dirty = false;
      error('');
      renderRows();
      const input = (label, name, value, extra = '') => '<label>' + label +
        '<input type="text" name="' + name + '" value="' + esc(value) + '" ' + extra + '></label>';
      page.innerHTML = '<h4>' + (item.id ? '编辑资料' : '新建学习笔记') + '</h4><form class="library-form">' +
        input('标题', 'title', item.title, 'required') + '<div class="library-fields">' +
        input('资料夹', 'collection', item.collection, 'list="lib-folders" placeholder="可新建或选择"') +
        input('标签（逗号分隔）', 'tags', tagsOf(item).join(', ')) +
        input('平台', 'platform', item.platform, 'placeholder="如 STM32"') + input('芯片', 'mcu', item.mcu, 'placeholder="如 STM32F103C8T6"') +
        '</div><datalist id="lib-folders">' + unique(all.map(it => it.collection)).map(option).join('') +
        '</datalist><label>笔记<textarea name="notes" placeholder="记录接线经验、调试步骤或代码片段">' +
        esc(item.notes) + '</textarea></label><label class="library-check"><input name="favorite" type="checkbox"' +
        (item.favorite ? ' checked' : '') + '>收藏</label><div class="library-actions"><button type="submit" class="btn primary">保存</button>' +
        '<button type="button" class="btn" data-cancel>取消</button></div></form>';
      const form = page.querySelector('form');
      form.oninput = () => { dirty = true; };
      form.querySelector('[name=title]').focus();
      form.querySelector('[data-cancel]').onclick = () => {
        if (!leave()) return;
        dirty = false; error('');
        if (item.id) select(item.id); else page.textContent = '从列表选择资料，或新建笔记。';
      };
      form.onsubmit = async event => {
        event.preventDefault();
        if (busy) return;
        const payload = {};
        for (const key of ['title', 'collection', 'platform', 'mcu']) payload[key] = form.elements[key].value.trim();
        payload.notes = form.elements.notes.value;
        payload.tags = unique(form.elements.tags.value.split(/[,，]/).map(t => t.trim()));
        payload.favorite = form.elements.favorite.checked;
        if (!payload.title) { error('请填写标题'); form.elements.title.focus(); return; }
        busy = true; error('');
        for (const el of form.elements) el.disabled = true;
        try {
          const saved = item.id ? await API.request(url(item.id), {method: 'PUT', headers: {'Content-Type': 'application/json'},
            body: JSON.stringify({...payload, revision: item.revision})}) : await API.post('/api/library', payload);
          dirty = false;
          for (const name of ['q','collection','tag']) browser.querySelector('[name=' + name + ']').value = '';
          browser.querySelector('[name=favorite]').checked = false;
          await search(true); renderDetail(saved); toast('学习资料已保存', 'ok');
        } catch (e) { error(e.message); }
        finally { busy = false; for (const el of form.elements) el.disabled = false; }
      };
    }

    openModal({
      title: '学习库', beforeClose: leave,
      body: '<div class="library-shell"><aside class="library-browser"><div class="library-tools"><strong data-count>我的资料</strong>' +
        '<button class="btn small" data-reload>刷新</button><button class="btn primary small" data-new>新建笔记</button></div>' +
        '<input name="q" type="text" aria-label="搜索学习资料" placeholder="搜索标题、正文、源码…">' +
        '<div class="library-filter"><select name="collection" aria-label="筛选资料夹"></select><select name="tag" aria-label="筛选标签"></select>' +
        '<label class="library-check"><input type="checkbox" name="favorite">仅收藏</label></div><div class="library-items"></div></aside>' +
        '<section class="library-page">从列表选择资料，或新建笔记。</section><div data-lib-error role="alert"></div></div>',
      onMount: mask => {
        shell = mask.querySelector('.library-shell');
        shell.closest('.modal').classList.add('library-dialog');
        browser = shell.querySelector('.library-browser'); page = shell.querySelector('.library-page');
        choices();
        browser.querySelector('[data-new]').onclick = () => edit();
        browser.querySelector('[data-reload]').onclick = () => { error(''); search(true); };
        browser.querySelector('[name=q]').oninput = () => {
          ++searchSeq; clearTimeout(timer); timer = setTimeout(() => search(!all.length), 200);
        };
        browser.querySelector('.library-filter').onchange = renderRows;
        browser.querySelector('.library-items').onclick = e => {
          const row = e.target.closest('[data-id]'); if (row) select(row.dataset.id);
        };
        search(true).then(rows => { if (rows.length && !detailSeq && shell.isConnected) select(rows[0].id); });
      }
    });
  }

  return {open};
})();
