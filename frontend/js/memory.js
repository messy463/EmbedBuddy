'use strict';

const MemoryDesk = {
  open() {
    let rows = [], current = null, editing = false, saving = false, loadEpoch = 0;
    let host, list, pane, query, state, budgetBox, summaryBox, contextState = null;
    let longTermBox, longTermState = null, activeTab = 'session';
    const clean = () => !editing || !current ||
      JSON.stringify(draft()) === JSON.stringify(fields(current));
    const leave = () => !saving && (clean() || window.confirm('要放弃尚未保存的记忆修改吗？'));
    const fields = item => ({ input: item.input, mcu: item.mcu, features: item.features, enabled: item.enabled });
    const labels = {STM32F103C8T6: 'STM32F103C8T6 · Blue Pill', ATmega328P: 'ATmega328P · Arduino Uno', 'Arduino Nano': 'Arduino Nano · ATmega328P', ATmega2560: 'ATmega2560 · Arduino Mega 2560', ESP32: 'ESP32 · DevKit'};
    function draft() {
      return {
        input: $('#mem-input', pane).value, mcu: $('#mem-board', pane).value,
        features: [...new Set($('#mem-features', pane).value.split(/[,，、]/).map(x => x.trim()).filter(Boolean))],
        enabled: $('#mem-enabled', pane).checked
      };
    }
    function tagList(items, cls) {
      return (items || []).map(x => `<span class="mem-tag ${cls || ''}">${esc(x)}</span>`).join('') || '<span class="muted">无</span>';
    }
    function renderBudget() {
      if (!budgetBox) return;
      const b = (contextState && contextState.budget) || {};
      const pct = Math.min(100, Math.round(100 * (b.tokens || 0) / Math.max(1, b.token_limit || 1)));
      budgetBox.innerHTML = `<div class="mem-budget-head"><strong>上下文预算</strong>
        <span>${b.over_budget ? '已超限，较早记忆已滚动压缩' : '未超限'}</span></div>
        <div class="mem-budget-bar" aria-hidden="true"><i style="width:${pct}%"></i></div>
        <dl class="mem-budget-grid">
          <div><dt>已启用记忆</dt><dd>${b.enabled_count || 0} 条</dd></div>
          <div><dt>已压缩 / 未压缩</dt><dd>${b.compressed_count || 0} / ${b.uncompressed_count || 0}</dd></div>
          <div><dt>字符占用</dt><dd>${b.bytes || 0} / ${b.byte_limit || 0}</dd></div>
          <div><dt>估算 token</dt><dd>${b.tokens || 0} / ${b.token_limit || 0}</dd></div>
          <div><dt>轮次阈值</dt><dd>${b.round_limit || 0}（保留最近 ${b.keep_recent || 0} 条原文）</dd></div>
        </dl>`;
    }
    function renderSummary() {
      if (!summaryBox) return;
      const summary = contextState && contextState.summary;
      if (!summary) {
        summaryBox.innerHTML = '<div class="mem-summary-card muted">尚未生成滚动摘要。记忆条数或长度超过预算后会自动压缩较早记录，原文仍保留在任务目录中。</div>';
        return;
      }
      const entities = summary.entities || {};
      summaryBox.innerHTML = `<article class="mem-summary-card">
        <div class="mem-budget-head"><strong>滚动摘要</strong>
          <span>版本 ${esc(String(summary.revision || 1))} · ${esc(summary.mode || 'rule')} · 覆盖 ${(summary.covered_task_ids || []).join('、') || '无'}</span></div>
        <div class="mem-text">${esc(summary.summary || '')}</div>
        <div class="mem-tags"><span class="muted">芯片</span>${tagList(entities.mcus, 'mcu')}
          <span class="muted">引脚</span>${tagList(entities.pins, 'pin')}
          <span class="muted">外设</span>${tagList(entities.peripherals, 'feat')}
          <span class="muted">报错</span>${tagList(entities.errors, 'err')}</div>
        <div class="mem-actions">
          <button type="button" class="btn" id="mem-summary-edit">编辑滚动摘要</button>
          <button type="button" class="btn ghost" id="mem-summary-history">查看 / 回滚历史版本</button>
        </div></article>`;
      $('#mem-summary-edit', summaryBox).onclick = editSummary;
      $('#mem-summary-history', summaryBox).onclick = showSummaryHistory;
    }
    async function refreshContext() {
      try {
        contextState = await API.get('/api/memory/context');
      } catch (e) {
        contextState = null;
      }
      renderBudget();
      renderSummary();
    }
    function itemCard(item, kind) {
      return `<article class="mem-lt-item" data-id="${esc(item.id)}" data-kind="${kind}">
        <div class="mem-budget-head"><strong>${esc(item.title || '未命名条目')}</strong>
          <span>${item.enabled ? '已启用' : '已停用'}</span></div>
        <div class="mem-text">${esc(item.content || '')}</div>
        <div class="mem-actions">
          <button type="button" class="btn ghost" data-act="edit">编辑</button>
          <button type="button" class="btn ghost" data-act="toggle">${item.enabled ? '停用' : '启用'}</button>
          <button type="button" class="btn ghost" data-act="delete">删除</button>
        </div></article>`;
    }
    function renderLongTerm() {
      if (!longTermBox) return;
      const merge = (longTermState && longTermState.merge) || {};
      const prefs = (longTermState && longTermState.preferences) || [];
      const exps = (longTermState && longTermState.experiences) || [];
      const last = merge.last_merged_at ? new Date(merge.last_merged_at).toLocaleString() : '尚未整理';
      longTermBox.innerHTML = `<section class="mem-lt">
        <div class="mem-budget">
          <div class="mem-budget-head"><strong>自动归并状态</strong>
            <button type="button" class="btn" id="mem-consolidate">立即整理 / 压缩</button></div>
          <dl class="mem-budget-grid">
            <div><dt>归并周期</dt><dd>每 ${merge.interval || 5} 个新任务</dd></div>
            <div><dt>已归并任务</dt><dd>${merge.merged_count || 0} 个</dd></div>
            <div><dt>下次自动归并</dt><dd>还剩 ${merge.tasks_until_next ?? (merge.interval || 5)} 个任务</dd></div>
            <div><dt>上次整理</dt><dd>${esc(last)} · ${esc(merge.mode || '未执行')}</dd></div>
          </dl>
        </div>
        <h4>硬件与开发偏好</h4>
        <div class="mem-lt-list">${prefs.map(x => itemCard(x, 'preference')).join('') || '<div class="muted">尚未提炼偏好。完成若干任务或点击立即整理后会出现。</div>'}</div>
        <h4>排错与编译经验</h4>
        <div class="mem-lt-list">${exps.map(x => itemCard(x, 'experience')).join('') || '<div class="muted">尚未提炼排错经验。</div>'}</div>
        <div class="mem-actions"><button type="button" class="btn ghost" id="mem-lt-history">查看 / 回滚长期记忆历史</button></div>
      </section>`;
      $('#mem-consolidate', longTermBox).onclick = consolidateNow;
      $('#mem-lt-history', longTermBox).onclick = showLongTermHistory;
      longTermBox.querySelectorAll('.mem-lt-item').forEach(card => {
        card.querySelectorAll('button[data-act]').forEach(btn => {
          btn.onclick = () => mutateLongTerm(card.dataset.kind, card.dataset.id, btn.dataset.act, card);
        });
      });
    }
    async function refreshLongTerm() {
      try { longTermState = await API.get('/api/memory/long_term'); }
      catch (e) { longTermState = null; }
      renderLongTerm();
    }
    async function consolidateNow() {
      try {
        await API.post('/api/memory/consolidate', {});
        await refreshContext();
        await refreshLongTerm();
        toast('已完成记忆整理与压缩', 'ok');
      } catch (e) { toast(e.message, 'err'); }
    }
    async function mutateLongTerm(kind, id, act, card) {
      if (!longTermState) return;
      try {
        if (act === 'edit') {
          const title = card.querySelector('strong').textContent;
          const content = card.querySelector('.mem-text').textContent;
          openModal({
            title: '编辑长期记忆',
            body: `<form class="mem-form" id="mem-lt-form">
              <label>标题</label><input id="mem-lt-title" type="text">
              <label>内容</label><textarea id="mem-lt-content" rows="6"></textarea>
              <div class="mem-error" role="alert"></div>
              <div class="mem-actions"><button class="btn" type="submit">保存</button></div></form>`,
            onMount(mask) {
              $('#mem-lt-title', mask).value = title;
              $('#mem-lt-content', mask).value = content;
              $('#mem-lt-form', mask).onsubmit = async e => {
                e.preventDefault();
                try {
                  longTermState = await API.post('/api/memory/long_term', {
                    revision: longTermState.revision, action: 'update', kind, id,
                    title: $('#mem-lt-title', mask).value, content: $('#mem-lt-content', mask).value
                  });
                  closeModal();
                  MemoryDesk.open();
                  toast('长期记忆已保存', 'ok');
                } catch (err) { $('.mem-error', mask).textContent = err.message; }
              };
            }
          });
          return;
        }
        longTermState = await API.post('/api/memory/long_term', {
          revision: longTermState.revision, action: act, kind, id
        });
        renderLongTerm();
      } catch (e) { toast(e.message, 'err'); }
    }
    function showLongTermHistory() {
      const history = (longTermState && longTermState.history) || [];
      openModal({
        title: '长期记忆历史版本',
        body: history.length ? history.map(v => `<details class="mem-history-item">
            <summary>版本 ${esc(String(v.revision))}</summary>
            <pre>${esc(JSON.stringify({preferences: v.preferences, experiences: v.experiences}, null, 2))}</pre>
            <button type="button" class="btn" data-rev="${esc(String(v.revision))}">回滚到此版本</button>
          </details>`).join('') : '尚无修改历史',
        onMount(mask) {
          mask.querySelectorAll('button[data-rev]').forEach(btn => {
            btn.onclick = async () => {
              try {
                await API.post('/api/memory/long_term/rollback', {
                  revision: longTermState.revision, target_revision: Number(btn.dataset.rev)
                });
                closeModal();
                MemoryDesk.open();
                toast('已回滚长期记忆', 'ok');
              } catch (err) { toast(err.message, 'err'); }
            };
          });
        }
      });
    }
    function switchTab(tab) {
      activeTab = tab;
      const session = tab === 'session';
      if (budgetBox) budgetBox.parentElement.style.display = session ? '' : 'none';
      if (host) host.style.display = session ? '' : 'none';
      if (longTermBox) {
        longTermBox.hidden = session;
        longTermBox.style.display = session ? 'none' : '';
      }
      document.querySelectorAll('.mem-tab').forEach(btn => {
        btn.setAttribute('aria-selected', btn.dataset.tab === tab ? 'true' : 'false');
      });
      if (!session) refreshLongTerm();
    }
    function editSummary() {
      const summary = contextState && contextState.summary;
      if (!summary) return;
      openModal({
        title: '编辑滚动摘要',
        body: `<form class="mem-form" id="mem-summary-form">
          <label for="mem-summary-text">滚动摘要</label>
          <textarea id="mem-summary-text" rows="10" required></textarea>
          <p class="muted">保存后会生成新版本。芯片、引脚、外设和报错等关键约束仍会从原文中保留。</p>
          <div class="mem-error" role="alert"></div>
          <div class="mem-actions"><button type="submit" class="btn">保存摘要</button></div></form>`,
        onMount(mask) {
          $('#mem-summary-text', mask).value = summary.summary || '';
          $('#mem-summary-form', mask).onsubmit = async e => {
            e.preventDefault();
            const error = $('.mem-error', mask);
            error.textContent = '正在保存…';
            try {
              await API.post('/api/memory/summary', {
                revision: summary.revision,
                summary: $('#mem-summary-text', mask).value
              });
              closeModal();
              MemoryDesk.open();
              toast('滚动摘要已保存', 'ok');
            } catch (err) {
              error.textContent = err.message;
            }
          };
        }
      });
    }
    function showSummaryHistory() {
      const summary = contextState && contextState.summary;
      const history = (summary && summary.history) || [];
      openModal({
        title: '滚动摘要历史版本',
        body: history.length ? history.map(v => `<details class="mem-history-item">
            <summary>版本 ${esc(String(v.revision))} · ${esc(v.mode || '')}</summary>
            <pre>${esc(v.summary || '')}</pre>
            <button type="button" class="btn" data-rev="${esc(String(v.revision))}">回滚到此版本</button>
          </details>`).join('') : '尚无修改历史',
        onMount(mask) {
          mask.querySelectorAll('button[data-rev]').forEach(btn => {
            btn.onclick = async () => {
              try {
                await API.post('/api/memory/summary/rollback', {
                  revision: summary.revision,
                  target_revision: Number(btn.dataset.rev)
                });
                closeModal();
                MemoryDesk.open();
                toast('已回滚滚动摘要', 'ok');
              } catch (err) {
                toast(err.message, 'err');
              }
            };
          });
        }
      });
    }
    function showList() {
      const key = query.value.trim().toLowerCase();
      const filtered = rows.filter(r => [r.id, r.input, r.mcu, ...(r.features || [])].join(' ').toLowerCase().includes(key));
      list.innerHTML = filtered.map(r => `<button type="button" class="mem-item" data-id="${esc(r.id)}" aria-current="${current && r.id === current.id ? 'true' : 'false'}">
        <strong>${esc(r.input)}</strong><small>${esc(r.mcu || r.platform)} · ${r.enabled ? '已启用' : '已暂停'}</small></button>`).join('') ||
        '<div class="muted">没有匹配的记忆</div>';
      list.querySelectorAll('button').forEach(b => b.onclick = () => select(b.dataset.id));
    }
    function detail() {
      const m = current, original = m.source;
      editing = false;
      const time = m.updated_at ? ' · ' + new Date(m.updated_at).toLocaleString() : '';
      pane.innerHTML = `<div class="mem-meta">${esc(m.id)} · ${m.archived ? '历史导出' : '已完成任务'}${esc(time)}</div>
        <h4>记忆内容</h4><div class="mem-text">${esc(m.input)}</div>
        <dl class="mem-fields"><dt>目标芯片</dt><dd>${esc(m.mcu)}</dd>
        <dt>外设</dt><dd>${esc(m.features.join('、') || '未记录')}</dd>
        <dt>后续上下文</dt><dd>${m.enabled ? '已启用' : '已暂停'}</dd></dl>
        <div class="mem-actions"><button type="button" class="btn" id="mem-edit">编辑记忆</button>
        <button type="button" class="btn ghost" id="mem-reuse">填入需求框</button></div>
        <details class="mem-source"><summary>原始任务记录</summary>
        <div class="mem-text">${esc(original.input)}</div><p>${esc(original.mcu)} · ${esc(original.platform)}</p>
        <p>${esc((original.features || []).join('、'))}</p><p>${esc(original.summary || '')}</p></details>`;
      $('#mem-edit', pane).onclick = edit;
      const actions = document.createElement('div');
      actions.className = 'mem-actions';
      actions.innerHTML = '<button class="btn" id="mem-sessions">完整聊天历史</button><button class="btn" id="mem-summary">总结与导出</button><button class="btn" id="mem-history">记忆历史版本</button>';
      pane.appendChild(actions);
      $('#mem-sessions', pane).onclick = () => Conversations.open();
      $('#mem-summary', pane).onclick = () => {
        let record = m;
        SummaryEditor.open({title:m.id,content:JSON.stringify(m.source) + '\n' + m.input,summary:m.summary || '',save:async summary => {
          record = await API.post('/api/memory/' + m.id,{...fields(record),revision:record.revision,summary});
        }});
      };
      $('#mem-history', pane).onclick = () => {
        openModal({title:'记忆历史版本',body:(m.history || []).map(v =>
          '<details><summary>版本 ' + v.revision + '</summary><pre>' + esc(JSON.stringify(v,null,2)) + '</pre></details>').join('') || '尚无修改历史'});
      };
      $('#mem-reuse', pane).onclick = () => {
        const prompt = $('#prompt');
        if (!prompt) return;
        const text = [m.input, '目标芯片 ' + m.mcu, m.features.length ? '外设 ' + m.features.join('、') : ''].filter(Boolean).join('\n');
        prompt.value = prompt.value.trim() ? prompt.value.trimEnd() + '\n' + text : text;
        prompt.dispatchEvent(new Event('input', {bubbles: true}));
        closeModal();
        prompt.focus();
        toast('记忆已填入需求框，可继续修改');
      };
      showList();
    }
    async function select(id, force = false) {
      if (!force && current && id === current.id) return;
      if (!leave()) return;
      const generation = ++loadEpoch;
      editing = false;
      current = null;
      pane.textContent = '正在读取记忆…';
      try {
        const result = await API.get('/api/memory/' + encodeURIComponent(id));
        if (generation !== loadEpoch || !pane.isConnected) return;
        current = result;
        detail();
      } catch (e) {
        if (generation !== loadEpoch || !pane.isConnected) return;
        pane.innerHTML = `<div role="alert">${esc(e.message)}</div><button class="btn ghost">重新读取</button>`;
        $('button', pane).onclick = () => select(id, true);
      }
    }
    function edit() {
      const m = current;
      pane.innerHTML = `<form class="mem-form"><label for="mem-input">记忆内容</label>
        <textarea id="mem-input" rows="5" required></textarea>
        <label for="mem-board">目标芯片</label><select id="mem-board"></select>
        <label for="mem-features">外设标签（逗号分隔）</label><input id="mem-features" type="text">
        <label><input type="checkbox" id="mem-enabled"> 用于后续任务上下文</label>
        <p class="muted">工作台会按上下文预算组装「滚动摘要 + 最近未压缩原文」。未指定板型时，默认沿用其中最新的板型。</p>
        <div class="mem-actions"><button type="submit" class="btn">保存修改</button>
        <button type="button" class="btn ghost" id="mem-cancel">取消</button></div>
        <div class="mem-error" role="alert"></div></form>`;
      const boards = {...labels};
      if (!Object.hasOwn(boards, m.mcu)) boards[m.mcu] = m.mcu;
      const board = $('#mem-board', pane);
      for (const [value, label] of Object.entries(boards)) board.add(new Option(label, value));
      board.value = m.mcu;
      $('#mem-input', pane).value = m.input;
      $('#mem-features', pane).value = m.features.join(', ');
      $('#mem-enabled', pane).checked = m.enabled;
      editing = true;
      $('#mem-input', pane).focus();
      $('#mem-cancel', pane).onclick = () => { if (leave()) detail(); };
      $('form', pane).onsubmit = async e => {
        e.preventDefault();
        if (saving) return;
        const body = { ...draft(), revision: m.revision };
        const error = $('.mem-error', pane);
        const inputs = Array.from(e.target.elements);
        saving = true;
        inputs.forEach(x => x.disabled = true);
        error.textContent = '正在保存…';
        try {
          const result = await API.post('/api/memory/' + encodeURIComponent(m.id), body);
          current = result;
          rows = rows.map(row => row.id === m.id ? result : row);
          detail();
          state.textContent = '已保存';
        } catch (err) {
          error.textContent = err.message;
          if (err.status === 409) {
            const button = document.createElement('button');
            button.type = 'button'; button.className = 'btn ghost'; button.textContent = '读取最新版本';
            button.onclick = () => select(m.id, true);
            error.appendChild(button);
          }
        } finally {
          saving = false;
          inputs.forEach(x => x.disabled = false);
        }
      };
    }
    async function load() {
      try {
        await refreshContext();
        rows = (await API.get('/api/memory')).reverse();
        if (!host.isConnected) return;
        state.textContent = rows.length + ' 条记忆';
        if (!rows.length) {
          pane.textContent = '完成一个任务后，可以在这里查看和修改工作台记住的内容。';
          showList(); return;
        }
        showList();
        await select(rows[0].id);
      } catch (e) {
        pane.innerHTML = `<div role="alert">${esc(e.message)}</div><button type="button" class="btn ghost">重试</button>`;
        $('button', pane).onclick = load;
      }
    }
    openModal({
      title: '会话记忆', beforeClose: leave,
      body: `<div class="mem-tabs" role="tablist">
          <button type="button" class="mem-tab" data-tab="session" aria-selected="true">会话与滚动摘要</button>
          <button type="button" class="mem-tab" data-tab="longterm" aria-selected="false">长期记忆</button>
        </div>
        <section class="mem-overview"><div class="mem-budget"></div><div class="mem-summary"></div>
          <div class="mem-recall"><div class="mem-budget-head"><strong>相关性召回</strong><span>按当前需求的芯片、外设和引脚匹配，而不是只取最近几条</span></div>
          <div class="mem-actions"><input id="mem-recall-input" type="text" placeholder="例如：STM32F103C8T6 LED 接 PC13">
          <button type="button" class="btn" id="mem-recall-run">召回相关记忆</button></div>
          <div class="mem-recall-result muted">输入当前需求后可查看召回结果。</div></div></section>
        <section class="mem-desk"><aside><input type="search" aria-label="搜索记忆" placeholder="搜索需求、芯片或外设">
        <div class="mem-count muted" role="status"></div><nav aria-label="记忆列表"></nav></aside>
        <article aria-label="记忆详情">正在读取记忆…</article></section>
        <section class="mem-longterm" hidden></section>`,
      onMount(mask) {
        const sessions = document.createElement('button');
        sessions.className = 'btn'; sessions.textContent = '查看完整聊天历史';
        sessions.onclick = () => Conversations.open();
        $('.modal-body',mask).prepend(sessions);
        host = $('.mem-desk', mask); list = $('nav', host); pane = $('article', host);
        state = $('.mem-count', host); query = $('input[type=search]', host);
        budgetBox = $('.mem-budget', mask); summaryBox = $('.mem-summary', mask);
        longTermBox = $('.mem-longterm', mask);
        query.oninput = showList;
        mask.querySelectorAll('.mem-tab').forEach(btn => btn.onclick = () => switchTab(btn.dataset.tab));
        $('#mem-recall-run', mask).onclick = async () => {
          const box = $('.mem-recall-result', mask);
          box.textContent = '正在召回…';
          try {
            const result = await API.post('/api/memory/recall', {
              input: $('#mem-recall-input', mask).value,
              purpose: 'codegen'
            });
            const tasks = (result.tasks || []).map(t => `${t.id || ''} · ${t.mcu || ''} · 得分 ${t.score || 0} · ${t.input || ''}`);
            const prefs = (result.preferences || []).map(t => `${t.title || ''}：${t.content || ''}`);
            const exps = (result.experiences || []).map(t => `${t.title || ''}：${t.content || ''}`);
            box.innerHTML = `<div><strong>相关历史任务</strong><pre>${esc(tasks.join('\n') || '无')}</pre></div>
              <div><strong>相关偏好</strong><pre>${esc(prefs.join('\n') || '无')}</pre></div>
              <div><strong>相关排错经验</strong><pre>${esc(exps.join('\n') || '无')}</pre></div>
              <div class="muted">组装后约 ${result.budget?.assembled_tokens || 0} / ${result.budget?.token_limit || 0} token</div>`;
          } catch (e) { box.textContent = e.message; }
        };
        load();
      }
    });
  }
};
