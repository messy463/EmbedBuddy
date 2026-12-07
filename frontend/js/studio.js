'use strict';

const StudioExport = {
  zip(name, files) {
    const enc = new TextEncoder(), chunks = [], directory = [];
    let offset = 0;
    const table = Array.from({length: 256}, (_, n) => {
      for (let bit = 0; bit < 8; ++bit) n = n & 1 ? 0xedb88320 ^ (n >>> 1) : n >>> 1;
      return n >>> 0;
    });
    const header = (size, fields) => {
      const bytes = new Uint8Array(size), view = new DataView(bytes.buffer);
      for (const [pos, value, width] of fields) {
        if (width === 4) view.setUint32(pos, value, true);
        else view.setUint16(pos, value, true);
      }
      return bytes;
    };
    for (const file of files) {
      const path = String(file.name).replace(/\\/g, '/');
      if (!path || path.startsWith('/') || path.split('/').some(p => p === '..' || !p) || path.includes(':'))
        throw new Error('导出文件路径无效');
      const filename = enc.encode(path);
      const bytes = file.encoding === 'base64'
        ? Uint8Array.from(atob(file.content), c => c.charCodeAt(0)) : enc.encode(file.content);
      let crc = 0xffffffff;
      for (const b of bytes) crc = table[(crc ^ b) & 255] ^ (crc >>> 8);
      crc = (crc ^ 0xffffffff) >>> 0;
      const local = header(30, [[0,0x04034b50,4],[4,20,2],[6,0x800,2],[14,crc,4],
        [18,bytes.length,4],[22,bytes.length,4],[26,filename.length,2]]);
      chunks.push(local, filename, bytes);
      directory.push(header(46, [[0,0x02014b50,4],[4,20,2],[6,20,2],[8,0x800,2],
        [16,crc,4],[20,bytes.length,4],[24,bytes.length,4],[28,filename.length,2],[42,offset,4]]), filename);
      offset += local.length + filename.length + bytes.length;
    }
    const length = directory.reduce((sum, b) => sum + b.length, 0);
    const end = header(22, [[0,0x06054b50,4],[8,files.length,2],[10,files.length,2],[12,length,4],[16,offset,4]]);
    const link = document.createElement('a');
    link.href = URL.createObjectURL(new Blob([...chunks, ...directory, end], {type:'application/zip'}));
    link.download = name; link.click();
    setTimeout(() => URL.revokeObjectURL(link.href), 1000);
  }
};

const SummaryEditor = {
  open({title, content, summary = '', save, files = []}) {
    let persisted = summary, busy = false;
    openModal({
      title: title + ' · 总结',
      beforeClose: () => !busy && ($('#summary-text').value === persisted || confirm('放弃尚未保存的总结？')),
      body: '<p>生成后可继续编辑，保存后可再次打开查看。</p><textarea id="summary-text" rows="16"></textarea>' +
        '<div id="summary-status" role="status"></div>',
      buttons: [
        {label:'关闭',cls:'btn ghost'},
        {label:'AI 生成总结',keepOpen:true,onClick: async () => {
          if (busy) return;
          if ($('#summary-text').value && !confirm('用新生成的总结替换当前草稿？')) return;
          busy = true; $('#summary-status').textContent = '正在生成总结…';
          try {
            const r = await API.post('/api/studio/summary', {content});
            $('#summary-text').value = r.summary; $('#summary-status').textContent = '已生成，请检查后保存';
          } catch(e) { $('#summary-status').textContent = e.message; }
          finally { busy = false; }
        }},
        {label:'保存总结',cls:'btn primary',keepOpen:true,onClick: async () => {
          if (busy) return;
          busy = true;
          try { await save($('#summary-text').value); persisted = $('#summary-text').value; $('#summary-status').textContent = '已保存到本机'; }
          catch(e) { $('#summary-status').textContent = e.message; }
          finally { busy = false; }
        }},
        {label:'导出 Markdown',keepOpen:true,onClick: () => Editor.download('总结.md', $('#summary-text').value)},
        {label:'导出源码和总结 ZIP',keepOpen:true,onClick: () => {
          try { StudioExport.zip('工程资料.zip', [...files.filter(f => f.name !== '总结.md'), {name:'总结.md',content:$('#summary-text').value}]); }
          catch(e) { $('#summary-status').textContent = e.message; }
        }}
      ],
      onMount: () => { $('#summary-text').value = summary; }
    });
  }
};

const Conversations = {
  active: null,
  queue: Promise.resolve(),
  plain(messages) {
    return messages.map(m => {
      const div = document.createElement('div');
      div.innerHTML = m.html ? m.text : '';
      return {role:m.role, text:m.html ? div.textContent : m.text, time:m.time, task_id:m.task_id || null};
    });
  },
  capture() {
    const messages = this.plain(Agent.messages);
    this.queue = this.queue.then(async () => {
      if (!this.active) this.active = await API.post('/api/sessions', {title:messages.find(m => m.role === 'user')?.text.slice(0,60) || '开发会话'});
      this.active = await API.request('/api/sessions/' + this.active.id, {
        method:'PUT',headers:{'Content-Type':'application/json'},
        body:JSON.stringify({revision:this.active.revision,messages})
      });
      localStorage.setItem('mwb-session', this.active.id);
    }).catch(e => { toast('会话保存失败，请保留当前页面并重试。' + e.message, 'err'); });
    return this.queue;
  },
  async resume(item) {
    if (store.busy) { toast('请等待当前任务结束'); return; }
    await this.queue;
    const latest = await API.get('/api/sessions/' + item.id);
    if (latest.revision !== item.revision) {
      const branch = await API.post('/api/sessions',{title:item.title + ' · 历史版本续写'});
      item = await API.request('/api/sessions/' + branch.id,{method:'PUT',headers:{'Content-Type':'application/json'},
        body:JSON.stringify({revision:branch.revision,messages:item.messages,summary:item.summary || ''})});
    }
    this.active = item;
    Agent.messages = item.messages.map(m => ({...m,html:false}));
    Agent.render();
    localStorage.setItem('mwb-session', item.id);
    $('#prompt').focus();
  },
  async open() {
    await this.queue;
    let dirty = false, busy = false, selected = null, latest = null;
    const leave = () => !busy && (!dirty || confirm('放弃尚未保存的会话编辑？'));
    openModal({
      title:'完整会话历史',beforeClose:leave,
      body:'<div class="library-shell"><aside class="library-browser"><input id="session-search" placeholder="搜索会话"><div id="session-list"></div></aside>' +
        '<section class="library-page" id="session-detail">选择会话查看完整记录</section></div>',
      onMount: async mask => {
        mask.querySelector('.modal').classList.add('library-dialog');
        const pane = $('#session-detail');
        async function select(id, revision) {
          if (!leave()) return;
          try {
            latest = await API.get('/api/sessions/' + id);
            selected = revision ? await API.get('/api/sessions/' + id + '?revision=' + revision) : latest;
            dirty = false;
            pane.innerHTML = '<label>会话标题<input id="session-title"></label><label>历史版本<select id="session-version"></select></label>' +
              '<div id="session-messages"></div><div class="library-actions"><button class="btn primary" id="session-save">保存为新版本</button>' +
              '<button class="btn" id="session-resume">继续此会话</button><button class="btn" id="session-summary">总结与导出</button>' +
              '<button class="btn" id="session-export">导出会话全文</button></div><div id="session-state" role="status"></div>';
            $('#session-title').value = selected.title;
            for (let n = latest.revision; n > 0; --n) $('#session-version').add(new Option('版本 ' + n, n));
            $('#session-version').value = selected.revision;
            $('#session-version').onchange = e => select(id, Number(e.target.value));
            for (const m of selected.messages) {
              const label = document.createElement('label');
              label.textContent = m.role === 'user' ? '用户' : '助手';
              const field = document.createElement('textarea'); field.rows = 4; field.value = m.text;
              label.appendChild(field); $('#session-messages').appendChild(label);
            }
            pane.oninput = e => { if (e.target.id !== 'session-version') dirty = true; };
            $('#session-save').onclick = async () => {
              busy = true;
              try {
                const messages = selected.messages.map((m,i) => ({...m,text:$('#session-messages').querySelectorAll('textarea')[i].value}));
                const saved = await API.request('/api/sessions/' + id, {method:'PUT',headers:{'Content-Type':'application/json'},
                  body:JSON.stringify({revision:latest.revision,title:$('#session-title').value,messages})});
                if (Conversations.active?.id === id) {
                  Conversations.active = saved;
                  Agent.messages = saved.messages.map(m => ({...m,html:false})); Agent.render();
                }
                dirty = false; busy = false; await select(id); $('#session-state').textContent = '已保存';
              } catch(e) { $('#session-state').textContent = e.message; }
              finally { busy = false; }
            };
            $('#session-resume').onclick = async () => {
              if (dirty) { $('#session-state').textContent = '请先保存修改'; return; }
              if (closeModal()) await Conversations.resume(selected);
            };
            const transcript = () => selected.messages.map(m => '## ' + m.role + '\n\n' + m.text).join('\n\n');
            $('#session-export').onclick = () => Editor.download('会话.md', '# ' + selected.title + '\n\n' + transcript());
            $('#session-summary').onclick = async () => {
              if (dirty) { $('#session-state').textContent = '请先保存修改'; return; }
              let record = latest;
              const taskId = selected.messages.filter(m => m.task_id).slice(-1)[0]?.task_id;
              const files = [{name:'会话.md',content:transcript()}];
              if (taskId) {
                try {
                  const info = await API.get('/api/task/' + taskId + '/files');
                  for (const file of info.files) {
                    if (/\.(c|h|cpp|hpp|ino|md|txt|json|uvprojx|sct|s|ld|ini|ps1)$/i.test(file.path))
                      files.push({name:'源码/' + file.path,content:await API.text('/api/task/' + taskId + '/file?path=' + encodeURIComponent(file.path))});
                  }
                } catch(e) { $('#session-state').textContent = '源码读取失败 ' + e.message; return; }
              }
              SummaryEditor.open({title:record.title,content:transcript(),summary:record.summary,files,save:async summary => {
                record = await API.request('/api/sessions/' + id,{method:'PUT',headers:{'Content-Type':'application/json'},
                  body:JSON.stringify({revision:record.revision,summary})});
                if (Conversations.active?.id === id) Conversations.active = record;
              }});
            };
          } catch(e) { pane.textContent = e.message; }
        }
        try {
          const rows = await API.get('/api/sessions');
          const render = () => {
            $('#session-list').innerHTML = '';
            for (const row of rows.slice().reverse().filter(r => r.title.includes($('#session-search').value))) {
              const b = document.createElement('button'); b.className = 'library-item'; b.textContent = row.title;
              b.onclick = () => select(row.id); $('#session-list').appendChild(b);
            }
          };
          $('#session-search').oninput = render; render();
          if (rows.length) await select(rows[rows.length - 1].id);
        } catch(e) { pane.textContent = e.message; }
      }
    });
  }
};

const ProjectDelivery = {
  roots: new Map(),
  async preview(task, root) {
    if (!root) { IDE.openFolderDialog(p => this.preview(task,p),'选择源码写入的本地工程文件夹'); return; }
    try {
      const info = await API.get('/api/task/' + task.id + '/files');
      const changes = [];
      for (const f of info.files) {
        if (f.path.split(/[\\/]/).some(p => p === '..' || !p) || /^[\\/]|:/.test(f.path)) throw new Error('源码路径无效');
        const content = await API.text('/api/task/' + task.id + '/file?path=' + encodeURIComponent(f.path));
        const path = root.replace(/[\\/]+$/,'') + '/' + f.path;
        let old = null;
        try { old = await API.get('/api/fs/read?path=' + encodeURIComponent(path)); }
        catch(e) { if (e.status !== 404) throw e; }
        if (old && (old.binary || old.encoding_error || old.truncated)) throw new Error('不能覆盖非UTF-8或过大的文件 ' + f.path);
        if (old?.content !== content) changes.push({name:f.path,path,content,old});
      }
      let busy = false;
      openModal({title:'预览写入本地工程',beforeClose:() => !busy,
        body:'<p>目标文件夹 ' + esc(root) + '</p>' + changes.map(f =>
          '<details><summary>' + esc((f.old ? '修改 ' : '新增 ') + f.name) +
          '</summary><b>原内容</b><pre>' + esc(f.old?.content || '') + '</pre><b>新内容</b><pre>' + esc(f.content) + '</pre></details>').join('') +
          '<p id="delivery-state">' + changes.length + ' 个文件等待确认</p>',
        buttons:[{label:'取消',cls:'btn ghost'},{label:'确认写入文件夹',cls:'btn primary',keepOpen:true,onClick:async () => {
          if (busy) return;
          busy = true;
          const written = [];
          try {
            for (const f of changes) {
              const result = await API.post('/api/fs/write',{root,path:f.path,content:f.content,
                ...(f.old ? {revision:f.old.revision} : {create_only:true})});
              written.push({...f,revision:result.revision});
            }
            busy = false; closeModal(); await IDE.openFolder(root);
            toast('源码已写入本地工程文件夹','ok');
          } catch(e) {
            const failed = [];
            for (const f of written.reverse()) {
              try {
                if (f.old) await API.post('/api/fs/write',{root,path:f.path,content:f.old.content,revision:f.revision});
                else {
                  const current = await API.get('/api/fs/read?path=' + encodeURIComponent(f.path));
                  if (current.revision !== f.revision) throw new Error('文件已被外部修改');
                  await API.post('/api/fs/delete',{root,path:f.path});
                }
              } catch(_) { failed.push(f.name); }
            }
            $('#delivery-state').textContent = e.message + (failed.length ? '。以下文件需要人工核对 ' + failed.join('、') : '。已回滚本次写入');
            busy = false;
          }
        }}]});
    } catch(e) { toast('无法准备写入预览 ' + e.message,'err'); }
  }
};

document.addEventListener('DOMContentLoaded', () => setTimeout(() => {
  const button = document.createElement('button');
  button.className = 'mini-btn'; button.textContent = '完整会话';
  button.onclick = () => Conversations.open(); $('.side-foot').prepend(button);
  const originalNew = $('#btn-new-task').onclick;
  $('#btn-new-task').onclick = async () => {
    await Conversations.queue;
    Conversations.active = null; Agent.messages = []; Agent.render();
    localStorage.removeItem('mwb-session');
    if (originalNew) originalNew();
  };
  const last = localStorage.getItem('mwb-session');
  if (last) API.get('/api/sessions/' + last).then(item => {
    if (!Agent.messages.length) Conversations.resume(item);
  }).catch(e => logConsole('会话恢复失败 ' + e.message,'err'));
  let refreshing = false;
  setInterval(async () => {
    if (refreshing || document.hidden || !store.fsRoot || store.taskId) return;
    refreshing = true;
    const root = store.fsRoot, version = IDE.workspaceVersion;
    try {
      await IDE.refreshTree();
      if (root !== store.fsRoot || version !== IDE.workspaceVersion) return;
      const file = store.activeFile;
      if (file && !IDE.dirty.has(file)) {
        const previous = IDE.meta.get(file);
        const model = IDE.models.get(file);
        const content = await IDE.loadFromDisk(file);
        if (root === store.fsRoot && version === IDE.workspaceVersion && model && !IDE.dirty.has(file) &&
            previous?.revision !== IDE.meta.get(file)?.revision) {
          store.files.set(file,content); model.setValue(content); IDE.dirty.delete(file); Editor.renderTabs();
        }
      }
    } catch(_) { /* Directory may be temporarily unavailable. Manual refresh reports details. */ }
    finally { refreshing = false; }
  }, 4000);
}, 0));
