/* Source-backed wiring and circuit views. SVG stays in an image, never active inline markup. */
'use strict';
const DiagramView = {
  zoom: new Map(),
  names: ['wiring.svg', 'circuit.svg', 'wiring.md', 'hardware_connections.json'],
  pick(task, filesMap) {
    const one = name => {
      if (filesMap?.has(name)) return filesMap.get(name) || '';
      let value = '';
      for (const step of task?.steps || []) for (const file of step.files || [])
        if (file?.name === name && typeof file.content === 'string') value = file.content;
      return value;
    };
    return { wiringSvg: one('wiring.svg'), circuitSvg: one('circuit.svg'), wiringMd: one('wiring.md'), connections: one('hardware_connections.json') };
  },
  async load(task) {
    if (!task?.id || typeof API === 'undefined') return;
    const files = store.files, id = task.id;
    await Promise.all(this.names.map(async name => {
      if (store.files.has(name) || !store.treeFiles?.has(name)) return;
      try {
        const value = await API.text('/api/task/' + id + '/file?path=' + encodeURIComponent(name));
        if (store.taskId === id && store.files === files && value) files.set(name, value);
      } catch (_) { /* Render the available artifacts; retry on next refresh. */ }
    }));
  },
  escape(value) {
    return String(value ?? '').replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
  },
  figureHtml(title, name, svg) {
    const zoom = this.zoom.get(name) || 100;
    if (!svg?.includes('<svg')) return `<div class="diagram-fig"><div class="diagram-cap">${title}</div><div class="empty">尚未生成${title}，请查看下方连接说明。</div></div>`;
    const src = 'data:image/svg+xml;charset=utf-8,' + encodeURIComponent(svg);
    return `<div class="diagram-fig" data-diagram="${name}"><div class="diagram-cap"><b>${title}</b><span class="spacer"></span>
      <button class="mini" data-diagram-action="out" title="缩小">−</button><button class="mini" data-diagram-action="fit" title="适应窗口">适应</button>
      <button class="mini" data-diagram-action="in" title="放大">＋</button><button class="mini" data-diagram-action="download">下载 SVG</button></div>
      <div class="diagram-frame"><img class="diagram-img" alt="${title}" src="${src}" style="width:${zoom}%"></div></div>`;
  },
  panelHtml(arts, always = false) {
    if (!arts || (!always && !arts.wiringMd && !arts.wiringSvg && !arts.circuitSvg)) return '';
    let html = '<div class="card wiring-panel"><div class="card-head"><h3>电路图与接线图</h3><span class="muted">支持缩放、滚动查看及 SVG 下载</span></div><div class="card-body">';
    html += '<div class="diagram-row">' + this.figureHtml('接线图', 'wiring.svg', arts.wiringSvg) + this.figureHtml('电路图', 'circuit.svg', arts.circuitSvg) + '</div>';
    let connections;
    try { connections = JSON.parse(arts.connections || '{}'); } catch (_) { connections = {}; }
    if (Array.isArray(connections.warnings) && connections.warnings.length)
      html += '<div class="diagram-notes">' + connections.warnings.map(x => '<p>' + this.escape(x) + '</p>').join('') + '</div>';
    if (Array.isArray(connections.assigns) && connections.assigns.length) {
      html += '<details class="diagram-connections"><summary>查看完整连接表（' + connections.assigns.length + ' 条）</summary><table class="tbl"><thead><tr><th>器件</th><th>器件端子</th><th>MCU / 网络</th><th>依据</th></tr></thead><tbody>';
      html += connections.assigns.map(x => '<tr><td>' + this.escape(x.name) + '</td><td>' + this.escape(x.device_pin) + '</td><td>' + this.escape(x.pin) + '</td><td>' + this.escape(({code:'源码配置', assigned:'已分配', reference:'参考供电/负载'})[x.source] || x.source || '已分配') + '</td></tr>').join('');
      html += '</tbody></table></details>';
    }
    if (arts.wiringMd) html += '<details class="diagram-md"><summary>接线说明 wiring.md</summary><pre class="diagram-md-text">' + this.escape(arts.wiringMd) + '</pre></details>';
    else if (!arts.wiringSvg && !arts.circuitSvg) html += '<p class="muted">工程生成到硬件文档阶段后，两张图会在这里显示；无法确认的连接会在说明中列出。</p>';
    return html + '</div></div>';
  },
  download(name, content) {
    const blob = new Blob([content], { type: 'image/svg+xml;charset=utf-8' });
    const url = URL.createObjectURL(blob), link = document.createElement('a');
    link.href = url; link.download = name; document.body.appendChild(link); link.click(); link.remove();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
  },
  bind(host, arts) {
    if (!host) return;
    const sources = { 'wiring.svg': arts.wiringSvg, 'circuit.svg': arts.circuitSvg };
    host.querySelectorAll('[data-diagram]').forEach(figure => {
      const name = figure.dataset.diagram, img = figure.querySelector('img');
      figure.querySelectorAll('[data-diagram-action]').forEach(button => {
        button.onclick = () => {
          const action = button.dataset.diagramAction;
          if (action === 'download') return this.download(name, sources[name]);
          let zoom = this.zoom.get(name) || 100;
          zoom = action === 'fit' ? 100 : Math.max(50, Math.min(600, zoom + (action === 'in' ? 50 : -50)));
          this.zoom.set(name, zoom); img.style.width = zoom + '%';
        };
      });
    });
  },
  render(task) {
    const host = document.querySelector('#hardware-view');
    if (!host) return;
    const arts = this.pick(task, store.files);
    host.innerHTML = this.panelHtml(arts, true); this.bind(host, arts);
  },
  svgImg(svg, alt) {
    const img = document.createElement('img'); img.className = 'diagram-img'; img.alt = alt;
    img.src = 'data:image/svg+xml;charset=utf-8,' + encodeURIComponent(svg); return img;
  }
};
if (typeof window !== 'undefined') window.DiagramView = DiagramView;
