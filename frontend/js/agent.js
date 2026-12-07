/* ============================================================
   agent.js — AI Agent 工作区：对话 / 任务状态 / 修改计划确认
   ============================================================ */
'use strict';

const Agent = {
  messages: [],
  taskId: null,
  lastStepCount: 0,
  lastStatus: null,
  lastBuildKey: null,
  lastPlanKey: null,

  bind() {
    const sendBtn = $('#btn-send');
    if (sendBtn) sendBtn.onclick = () => this.send();
    const ta = $('#prompt');
    if (ta) {
      ta.addEventListener('keydown', e => {
        if (e.key === 'Enter' && (e.ctrlKey || e.metaKey)) { e.preventDefault(); this.send(); }
      });
    }
    $$('#agent-mode button').forEach(b => {
      b.onclick = () => {
        $$('#agent-mode button').forEach(x => x.classList.remove('active'));
        b.classList.add('active');
        this.setMode(b.dataset.mode);
      };
    });
    const sel = $('#project-select');
    if (sel) {
      sel.onchange = async () => {
        if (sel.value && !await loadProject(sel.value)) sel.value = store.projectId || '';
      };
    }
    this.setMode('generate');
  },

  setMode(mode) {
    store.mode = mode;
    const sel = $('#project-select');
    const ta = $('#prompt');
    if (sel) sel.style.display = mode === 'modify' ? '' : 'none';
    if (ta) {
      ta.placeholder = mode === 'modify'
        ? '描述要如何修改现有工程，例如：增加按键控制 LED，按下翻转状态并通过串口输出'
        : '描述需求，例如：使用 STM32F103C8T6 实现按键控制 LED，并通过 USART1 输出状态';
    }
    if (mode === 'modify' && !store.projectId && store.workspace.projects.length) {
      const first = store.workspace.projects[0];
      store.projectId = first.project_id;
      if (sel) sel.value = first.project_id;
    }
  },

  updateProjects(list) {
    const sel = $('#project-select');
    if (!sel) return;
    const cur = store.projectId || sel.value;
    sel.innerHTML = '<option value="">选择已导入工程…</option>' +
      (list || []).map(p => `<option value="${esc(p.project_id)}">${esc(p.name || p.project_id)} · ${esc(p.mcu || '')}</option>`).join('');
    if (cur) sel.value = cur;
  },

  add(role, text, opts) {
    this.messages.push({ role, text: String(text || ''), time: Date.now(), html: opts && opts.html, task_id:this.taskId });
    this.render();
    if (typeof Conversations !== 'undefined') Conversations.capture();
  },

  render() {
    const host = $('#chat');
    if (!host) return;
    host.innerHTML = this.messages.map(m => {
      const body = m.html ? m.text : esc(m.text).replace(/\n/g, '<br>');
      return `<div class="msg ${m.role === 'user' ? 'user' : 'agent'}">
        <div class="bubble">${body}<div class="time">${fmtTime(m.time)}</div></div>
      </div>`;
    }).join('') || '<div class="empty">开始对话吧</div>';
    host.scrollTop = host.scrollHeight;
  },

  resetTask() {
    this.taskId = null;
    this.lastStepCount = 0;
    this.lastStatus = null;
    this.lastBuildKey = null;
    this.lastPlanKey = null;
    this.clearPlan();
  },

  async send() {
    const ta = $('#prompt');
    const text = (ta.value || '').trim();
    if (!text) { toast('请输入需求描述', 'err'); ta.focus(); return; }
    if (store.busy) { toast('当前任务仍在执行，请稍候或取消任务', 'err'); return; }
    if (typeof IDE !== 'undefined' && IDE.dirty.size) { toast('请先保存已修改的文件，再提交开发任务', 'err'); return; }
    if (store.mode === 'modify' && !store.projectId) {
      toast('请先在顶部打开工程，并选择要修改的工程', 'err');
      return;
    }
    this.add('user', text);
    ta.value = '';
    try {
      let res;
      const destination = store.fsRoot;
      if (store.mode === 'generate') {
        res = await API.post('/api/task', { input: text, conversation:Conversations.plain(this.messages).slice(0,-1).slice(-16) });
      } else {
        let projectId = store.projectId;
        if (projectId.startsWith('local:')) {
          const item = IDE.recent().find(p => p.project_id === projectId);
          if (!item) throw new Error('请重新选择本地工程文件夹');
          const snapshot = await API.post('/api/project/import', { path: item.path });
          projectId = snapshot.project_id;
        }
        res = await API.post('/api/project/' + projectId + '/task', { instruction: text });
      }
      this.resetTask();
      this.taskId = res.task_id;
      const lastUser = this.messages.filter(m => m.role === 'user').slice(-1)[0];
      if (lastUser) lastUser.task_id = res.task_id;
      if (destination) ProjectDelivery.roots.set(res.task_id,destination);
      this.add('agent', '已创建任务 <b>' + shortId(res.task_id) + '</b>，开始' +
        (store.mode === 'generate' ? '解析需求并生成工程…' : '扫描工程并生成修改计划…'), { html: true });
      startTask(res.task_id);
    } catch (e) {
      this.add('agent', '提交失败：' + e.message);
      toast('提交失败：' + e.message, 'err');
    }
  },

  /* ---------------- 根据真实任务状态更新对话 ---------------- */
  onTask(task) {
    if (!task) return;
    const isNew = this.taskId !== task.id;
    if (isNew) {
      this.taskId = task.id;
      this.lastStepCount = 0;
      this.lastStatus = null;
      this.lastBuildKey = null;
      this.lastPlanKey = null;
    }

    // 计划
    if (task.steps && task.steps.length && this.lastStepCount === 0) {
      this.lastStepCount = task.steps.length;
      const planner = (task.spec && task.spec.planner) === 'llm' ? 'LLM 动态规划' : '规则引擎';
      this.add('agent', '已确认开发计划（' + planner + '）：规划引脚与时钟资源、拆分驱动接口、编写主程序、检查编译并导出代码与说明。可在「任务流程」查看实际模块和文件。');
    }

    // 等待确认（工程修改）
    if (task.status === 'waiting_confirm' && task.project_mode) {
      const plan = (task.spec && task.spec.edit_plan) || {};
      const key = 'plan:' + (plan.patch_count || 0) + ':' + (plan.new_file_count || 0) + ':' + (plan.files || []).join(',');
      if (this.lastPlanKey !== key) {
        this.lastPlanKey = key;
        const files = plan.files || [];
        this.add('agent', '修改计划已生成：涉及 <b>' + files.length + '</b> 个文件（补丁 ' +
          (plan.patch_count || 0) + ' 处，新增 ' + (plan.new_file_count || 0) + ' 个）。\n方案：' +
          (plan.analysis || '—') + '\n请审核 Diff 后确认应用。', { html: true });
        this.showPlan(task);
        switchTab('diff');
      }
    } else if (task.status !== 'waiting_confirm') {
      this.clearPlan();
    }

    // 编译结果
    const comp = (task.steps || []).find(s => s.tool === 'compile_invoker');
    if (comp && comp.data && comp.data.verification) {
      const bkey = task.id + ':' + (comp.data.level || '') + ':' + (comp.data.attempts || 0) + ':' + (comp.data.success ? 1 : 0);
      if (this.lastBuildKey !== bkey) {
        this.lastBuildKey = bkey;
        const d = comp.data;
        const ok = d.success;
        let msg = '编译验证：<b>' + esc(d.level_label || '') + '</b>（尝试 ' + (d.attempts || 0) + ' 次' +
          (d.fix_rounds ? '，AI 修复 ' + d.fix_rounds + ' 轮' : '') + '）';
        if (d.flash && d.flash.used !== undefined) msg += '\nFlash ' + fmtBytes(d.flash.used) + ' / RAM ' + fmtBytes(d.ram && d.ram.used);
        if (!ok && d.error) msg += '\n失败原因：' + esc(d.error);
        this.add('agent', msg, { html: true });
      }
    }

    // 终态
    if (task.status !== this.lastStatus) {
      this.lastStatus = task.status;
      if (task.status === 'done') {
        const changed = task.spec && task.spec.apply_result && task.spec.apply_result.changed_files;
        this.add('agent', '任务完成：' + esc(task.summary || '') +
          (changed && changed.length ? '\n修改文件：' + changed.map(esc).join('、') : ''));
      } else if (task.status === 'failed') {
        this.add('agent', '任务失败：' + esc(task.summary || '未提供原因') + '\n工程没有被破坏，可调整需求后重试。');
      } else if (task.status === 'cancelled') {
        this.add('agent', '任务已取消。');
      }
    }
  },

  showPlan(task) {
    const plan = (task.spec && task.spec.edit_plan) || {};
    const host = $('#plan-actions');
    if (!host) return;
    const files = plan.files || [];
    host.innerHTML = `<div class="plan-card">
      <div><b>修改计划待确认</b> <span class="meta">${files.length} 文件 · ${plan.patch_count || 0} 补丁 · ${plan.new_file_count || 0} 新增</span></div>
      <div class="meta">${esc(plan.analysis || '')}</div>
      <div class="files">${files.map(esc).join('<br>')}</div>
      <div class="row">
        <button class="btn small primary" id="plan-apply">确认应用并编译</button>
        <button class="btn small" id="plan-view-diff">查看 Diff</button>
        <button class="btn small ghost" id="plan-cancel">取消</button>
      </div>
    </div>`;
    $('#plan-apply').onclick = () => confirmCurrentTask();
    $('#plan-view-diff').onclick = () => switchTab('diff');
    $('#plan-cancel').onclick = () => cancelCurrentTask();
  },

  clearPlan() {
    const host = $('#plan-actions');
    if (host) host.innerHTML = '';
  }
};
