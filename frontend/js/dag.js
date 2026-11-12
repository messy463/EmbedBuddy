/* ============================================================
   dag.js — Agent 执行流程可视化（数据来自后端真实 steps）
   ============================================================ */
'use strict';

const DAG = {
  COLORS: {
    done: { stroke: '#22c55e', fill: 'rgba(34,197,94,.14)', text: '#d8e2ee' },
    running: { stroke: '#f59e0b', fill: 'rgba(245,158,11,.18)', text: '#fde68a' },
    failed: { stroke: '#ef4444', fill: 'rgba(239,68,68,.16)', text: '#fecaca' },
    pending: { stroke: '#2b3d55', fill: 'rgba(20,33,51,.6)', text: '#9db0c6' },
    skipped: { stroke: '#2b3d55', fill: 'rgba(20,33,51,.35)', text: '#64788f' }
  },

  render(steps, host) {
    host = host || $('#dag-view');
    if (!host) return;
    if (!steps || !steps.length) {
      host.innerHTML = '<div class="empty">提交任务后展示 Agent 执行流程</div>';
      return;
    }
    const layers = new Map();
    steps.forEach((s, idx) => {
      const l = Number.isInteger(s.layer) ? s.layer : 0;
      if (!layers.has(l)) layers.set(l, []);
      layers.get(l).push({ ...s, _idx: idx });
    });
    const keys = Array.from(layers.keys()).sort((a, b) => a - b);
    const NW = 172, NH = 54, GX = 26, GY = 82, PAD = 26;
    const maxRow = Math.max.apply(null, keys.map(k => layers.get(k).length));
    const width = Math.max(560, PAD * 2 + maxRow * NW + Math.max(0, maxRow - 1) * GX);
    const height = PAD * 2 + keys.length * NH + Math.max(0, keys.length - 1) * GY;
    const pos = new Map();

    keys.forEach((l, li) => {
      const nodes = layers.get(l);
      const total = nodes.length * NW + (nodes.length - 1) * GX;
      const startX = Math.max(PAD, (width - total) / 2);
      nodes.forEach((n, i) => {
        pos.set(n.id, { x: startX + i * (NW + GX), y: PAD + li * (NH + GY) });
      });
    });

    let svg = `<svg viewBox="0 0 ${width} ${height}" width="${Math.max(320, Math.min(width, (host.clientWidth || width) - 8))}" height="${height}" style="max-width:100%">`;
    svg += '<defs><marker id="arw" viewBox="0 0 10 10" refX="8" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse">' +
      '<path d="M1 1L8 5L1 9" fill="none" stroke="#3b587a" stroke-width="1.6"/></marker></defs>';

    // 连线
    steps.forEach(s => {
      (s.deps || []).forEach(dep => {
        const a = pos.get(dep), b = pos.get(s.id);
        if (!a || !b) return;
        const x1 = a.x + NW / 2, y1 = a.y + NH;
        const x2 = b.x + NW / 2, y2 = b.y;
        const my = (y1 + y2) / 2;
        const active = s.status !== 'pending';
        svg += `<path d="M${x1},${y1} C${x1},${my} ${x2},${my} ${x2},${y2}" fill="none" ` +
          `stroke="${active ? '#38bdf8' : '#2b3d55'}" stroke-width="1.4" ` +
          `${active ? 'stroke-dasharray="5 4"' : ''} marker-end="url(#arw)" opacity="${active ? 0.85 : 0.7}"/>`;
      });
    });

    // 节点
    steps.forEach(s => {
      const p = pos.get(s.id);
      if (!p) return;
      const c = this.COLORS[s.status] || this.COLORS.pending;
      const title = (s.title || s.tool || '').slice(0, 18);
      const tool = (s.tool || '').slice(0, 22);
      const statusText = ({ done: '完成', running: '执行中', failed: '失败', skipped: '跳过', pending: '等待' })[s.status] || s.status;
      svg += `<g class="dag-node ${s.status}" data-id="${s.id}" style="cursor:pointer">`;
      svg += `<rect x="${p.x}" y="${p.y}" width="${NW}" height="${NH}" rx="9" fill="${c.fill}" stroke="${c.stroke}" stroke-width="1.4"/>`;
      svg += `<text x="${p.x + 12}" y="${p.y + 21}" font-size="12.5" font-weight="600" fill="${c.text}">${escapeXml(title)}</text>`;
      svg += `<text x="${p.x + 12}" y="${p.y + 38}" font-size="10.5" fill="#7d8fa6" font-family="JetBrains Mono,Consolas,monospace">${escapeXml(tool)}</text>`;
      svg += `<text x="${p.x + NW - 10}" y="${p.y + 21}" text-anchor="end" font-size="10" fill="${c.stroke}">${escapeXml(statusText)}</text>`;
      if (s.retries > 0) svg += `<text x="${p.x + NW - 10}" y="${p.y + 38}" text-anchor="end" font-size="9.5" fill="#f59e0b">retry ${s.retries}</text>`;
      svg += `<title>${escapeXml((s.title || '') + ' · ' + (s.tool || '') + ' · ' + statusText)}</title>`;
      svg += '</g>';
    });

    svg += '</svg>';
    host.innerHTML = svg;
    $$('#dag-view .dag-node').forEach(node => {
      node.onclick = () => {
        const id = Number(node.dataset.id);
        const step = steps.find(x => x.id === id);
        if (step) showStepDetail(step);
      };
    });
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
    '状态: ' + (step.status || ''),
    step.last_error ? '错误: ' + step.last_error : '',
    files ? '文件: ' + files : '',
    out ? '\n' + out : '\n(无输出)'
  ].filter(Boolean).join('\n');
  store.termTab = 'console';
  store.console = store.console || [];
  store.console.push({ t: Date.now(), text: detail, cls: step.status === 'failed' ? 'err' : '' });
  setTermTab('console');
}
