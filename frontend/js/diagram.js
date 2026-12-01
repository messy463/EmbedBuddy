/* ============================================================
   diagram.js — 在成品/接线区展示 hardware_doc_generator 产出的 SVG
   图由后端根据 assigns 生成，这里只负责查找与渲染，不重新解析需求。
   ============================================================ */
'use strict';

const DiagramView = {
  pick(task, filesMap) {
    const fromMap = (name) => {
      if (filesMap && typeof filesMap.get === 'function' && filesMap.has(name))
        return filesMap.get(name) || '';
      return '';
    };
    const fromSteps = (name) => {
      const steps = (task && task.steps) || [];
      let found = '';
      steps.forEach(step => {
        (step.files || []).forEach(f => {
          if (f && f.name === name && typeof f.content === 'string') found = f.content;
        });
      });
      return found;
    };
    const one = (name) => fromMap(name) || fromSteps(name);
    return {
      wiringMd: one('wiring.md'),
      wiringSvg: one('wiring.svg'),
      circuitSvg: one('circuit.svg')
    };
  },

  svgImg(svg, alt) {
    const img = document.createElement('img');
    img.className = 'diagram-img';
    img.alt = alt;
    img.src = 'data:image/svg+xml;charset=utf-8,' + encodeURIComponent(svg);
    return img;
  },

  figureHtml(title, svg, emptyText) {
    if (svg && svg.indexOf('<svg') !== -1) {
      const src = 'data:image/svg+xml;charset=utf-8,' + encodeURIComponent(svg);
      return `<div class="diagram-fig"><div class="diagram-cap">${title}</div>` +
        `<div class="diagram-frame"><img class="diagram-img" alt="${title}" src="${src}"></div></div>`;
    }
    return `<div class="diagram-fig"><div class="diagram-cap">${title}</div>` +
      `<div class="empty">${emptyText}</div></div>`;
  },

  panelHtml(arts) {
    const hasMd = !!(arts && arts.wiringMd);
    const hasSvg = !!(arts && (arts.wiringSvg || arts.circuitSvg));
    if (!hasMd && !hasSvg) return '';
    let html = `<div class="card" id="wiring-panel"><div class="card-head"><h3>接线说明与图纸</h3></div><div class="card-body">`;
    html += `<div class="diagram-row">`;
    html += this.figureHtml('接线图 wiring.svg', arts.wiringSvg || '', '未生成接线图（可能没有引脚分配）');
    html += this.figureHtml('电路图 circuit.svg', arts.circuitSvg || '', '未生成电路图（可能没有引脚分配）');
    html += `</div>`;
    if (hasMd) {
      // 保留原始 wiring.md 文本，不用图片替代
      const esc = (typeof window.esc === 'function')
        ? window.esc
        : (s) => String(s ?? '').replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
      html += `<div class="diagram-md"><b>接线说明（wiring.md）</b>` +
        `<pre class="diagram-md-text">${esc(arts.wiringMd)}</pre></div>`;
    }
    html += `</div></div>`;
    return html;
  }
};

if (typeof window !== 'undefined') window.DiagramView = DiagramView;
