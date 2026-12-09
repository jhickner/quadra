(function () {
  const PAL = ['--accent', '--ic-pred', '--ic-prop', '--ic-ind', '--violet', '--ic-class', '--green', '--red'];
  const KMIN = 0.05, KMAX = 6, PAD = 36;

  function prepare(data, max) {
    const byId = new Map();
    data.nodes.forEach((n) => byId.set(n.id, Object.assign({ deg: 0 }, n)));
    const edges = [];
    for (const e of data.edges) {
      const s = byId.get(e.s), t = byId.get(e.t);
      if (!s || !t) continue;
      s.deg++; t.deg++;
      edges.push({ s, t, label: e.label || '' });
    }
    let nodes = [...byId.values()];
    const total = nodes.length;
    let es = edges;
    if (nodes.length > max) {
      nodes = nodes.slice().sort((a, b) => b.deg - a.deg || (a.id < b.id ? -1 : 1)).slice(0, max);
      const keep = new Set(nodes);
      es = edges.filter((e) => keep.has(e.s) && keep.has(e.t));
    }
    nodes.forEach((p, i) => { p.i = i; p.r = (p.lit ? 4 : 5) + Math.min(6, Math.sqrt(p.deg) * 1.6); });
    return { nodes, edges: es, total, totalEdges: data.edges.length };
  }

  function layout(nodes, edges, aspect) {
    const N = nodes.length, L = 70;
    nodes.forEach((p, i) => { const r = L * 0.8 * Math.sqrt(i + 0.5), a = i * 2.399963229728653; p.x = r * Math.cos(a); p.y = r * Math.sin(a); });
    if (N < 2) return;
    const iters = N < 300 ? 320 : N < 1200 ? 170 : 90;
    const cell = L * 3, c2 = cell * cell;
    const ax = aspect >= 1 ? 1 / aspect : 1, ay = aspect >= 1 ? 1 : aspect;
    const g = 0.035;
    const fx = new Float64Array(N), fy = new Float64Array(N);
    for (let it = 0; it < iters; it++) {
      fx.fill(0); fy.fill(0);
      const grid = new Map();
      for (const p of nodes) {
        const k = Math.floor(p.x / cell) * 65536 + Math.floor(p.y / cell);
        let a = grid.get(k);
        if (!a) grid.set(k, (a = []));
        a.push(p);
      }
      for (const p of nodes) {
        const cx = Math.floor(p.x / cell), cy = Math.floor(p.y / cell);
        for (let dx = -1; dx <= 1; dx++) for (let dy = -1; dy <= 1; dy++) {
          const a = grid.get((cx + dx) * 65536 + cy + dy);
          if (!a) continue;
          for (const q of a) {
            if (q.i <= p.i) continue;
            let ddx = p.x - q.x, ddy = p.y - q.y;
            let d2 = ddx * ddx + ddy * ddy;
            if (d2 > c2) continue;
            if (d2 < 0.01) { ddx = (p.i - q.i) * 0.1; ddy = 0.1; d2 = ddx * ddx + ddy * ddy; }
            const f = (L * L) / d2;
            fx[p.i] += ddx * f; fy[p.i] += ddy * f;
            fx[q.i] -= ddx * f; fy[q.i] -= ddy * f;
          }
        }
      }
      for (const e of edges) {
        if (e.s === e.t) continue;
        const ddx = e.t.x - e.s.x, ddy = e.t.y - e.s.y;
        const d = Math.sqrt(ddx * ddx + ddy * ddy) || 0.01;
        const f = d / L;
        fx[e.s.i] += ddx * f; fy[e.s.i] += ddy * f;
        fx[e.t.i] -= ddx * f; fy[e.t.i] -= ddy * f;
      }
      const temp = L * 1.5 * (1 - it / iters) + 0.5;
      for (const p of nodes) {
        const X = fx[p.i] - p.x * g * L * ax / 10, Y = fy[p.i] - p.y * g * L * ay / 10;
        const d = Math.sqrt(X * X + Y * Y);
        if (d > 0) { const st = Math.min(d, temp); p.x += (X / d) * st; p.y += (Y / d) * st; }
      }
    }
  }

  function mount(host, data, opts) {
    opts = opts || {};
    if (host.__qg) host.__qg.destroy();
    const G = prepare(data, opts.max || 2000);
    const groups = data.groups || [];
    host.innerHTML = `<div class="qg"><canvas></canvas><div class="qg-ctl"><button type="button" data-z="in" aria-label="Zoom in">+</button><button type="button" data-z="out" aria-label="Zoom out">−</button><button type="button" data-z="fit">Fit</button></div><div class="qg-key">${groups.map((g, i) => `<span><i style="background:var(${PAL[g.c != null ? g.c : i] || '--faint'})"></i>${esc(g.label)}</span>`).join('')}</div><div class="qg-cnt mono">${G.total > G.nodes.length ? `${fmt(G.nodes.length)} of ${fmt(G.total)} nodes` : `${fmt(G.nodes.length)} node${G.nodes.length === 1 ? '' : 's'} · ${fmt(G.edges.length)} edge${G.edges.length === 1 ? '' : 's'}`}</div><div class="qg-sel" hidden></div></div>`;
    const root = host.firstChild;
    const cv = root.querySelector('canvas');
    const cx = cv.getContext('2d');
    const selEl = root.querySelector('.qg-sel');
    const S = { k: 1, tx: 0, ty: 0, W: 0, H: 0, moved: false, hover: null, sel: null, laid: false, nodeLabels: 0, edgeLabels: 0 };
    const adj = new Map(G.nodes.map((p) => [p, new Set()]));
    G.edges.forEach((e) => { adj.get(e.s).add(e.t); adj.get(e.t).add(e.s); });

    function colors() {
      const cs = getComputedStyle(root);
      const v = (n) => cs.getPropertyValue(n).trim();
      return { line: v('--line-strong'), text: v('--text'), muted: v('--muted'), halo: v('--panel'), accent: v('--accent'), faint: v('--faint'), pal: PAL.map(v), lit: v('--faint') };
    }
    function size() {
      const r = root.getBoundingClientRect();
      const dpr = window.devicePixelRatio || 1;
      S.W = Math.max(1, r.width); S.H = Math.max(1, r.height);
      cv.width = Math.round(S.W * dpr); cv.height = Math.round(S.H * dpr);
      cv.style.width = S.W + 'px'; cv.style.height = S.H + 'px';
      cx.setTransform(dpr, 0, 0, dpr, 0, 0);
      if (!S.laid) { layout(G.nodes, G.edges, S.W / S.H); S.laid = true; }
      if (!S.moved) fit(); else draw();
    }
    function fit() {
      if (!G.nodes.length) { draw(); return; }
      let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
      for (const p of G.nodes) { x0 = Math.min(x0, p.x); y0 = Math.min(y0, p.y); x1 = Math.max(x1, p.x); y1 = Math.max(y1, p.y); }
      const lw = G.nodes.length <= 300 ? Math.min(120, S.W * 0.15) : 0;
      const bw = Math.max(x1 - x0, 1), bh = Math.max(y1 - y0, 1);
      const k = Math.max(KMIN, Math.min(2.5, (S.W - PAD * 2 - lw) / bw, (S.H - PAD * 2 - 24) / bh));
      S.k = k;
      S.tx = (S.W - lw) / 2 - ((x0 + x1) / 2) * k;
      S.ty = (S.H - 24) / 2 + 4 - ((y0 + y1) / 2) * k;
      S.moved = false;
      draw();
    }
    const sx = (p) => p.x * S.k + S.tx, sy = (p) => p.y * S.k + S.ty;
    function zoomAt(px, py, k) {
      k = Math.max(KMIN, Math.min(KMAX, k));
      S.tx = px - ((px - S.tx) / S.k) * k;
      S.ty = py - ((py - S.ty) / S.k) * k;
      S.k = k; S.moved = true;
      draw();
    }
    function hit(px, py) {
      let best = null, bd = Infinity;
      for (const p of G.nodes) {
        const dx = sx(p) - px, dy = sy(p) - py, d = dx * dx + dy * dy, r = p.r + 6;
        if (d <= r * r && d < bd) { best = p; bd = d; }
      }
      return best;
    }
    function trunc(s, n) { return s.length > n ? s.slice(0, n - 1) + '…' : s; }
    function draw() {
      const c = colors();
      const W = S.W, H = S.H;
      cx.clearRect(0, 0, W, H);
      const focus = S.sel || S.hover;
      const near = focus ? adj.get(focus) : null;
      const on = (p) => !focus || p === focus || near.has(p);
      const vis = (x, y, m) => x > -m && y > -m && x < W + m && y < H + m;
      const shown = G.nodes.filter((p) => vis(sx(p), sy(p), 40));
      cx.lineCap = 'round';
      for (const pass of [0, 1]) {
        for (const e of G.edges) {
          const hot = focus && (e.s === focus || e.t === focus);
          if ((pass === 1) !== !!hot) continue;
          const x1 = sx(e.s), y1 = sy(e.s), x2 = sx(e.t), y2 = sy(e.t);
          if (Math.max(x1, x2) < 0 || Math.min(x1, x2) > W || Math.max(y1, y2) < 0 || Math.min(y1, y2) > H) continue;
          cx.globalAlpha = focus && !hot ? 0.22 : 1;
          cx.strokeStyle = hot ? c.accent : c.line;
          cx.fillStyle = cx.strokeStyle;
          cx.lineWidth = hot ? 1.8 : 1.2;
          const dx = x2 - x1, dy = y2 - y1, d = Math.sqrt(dx * dx + dy * dy);
          if (d < 1) continue;
          const ux = dx / d, uy = dy / d;
          const ex = x2 - ux * (e.t.r + 3), ey = y2 - uy * (e.t.r + 3);
          cx.beginPath(); cx.moveTo(x1 + ux * e.s.r, y1 + uy * e.s.r); cx.lineTo(ex, ey); cx.stroke();
          if (d > e.t.r * 3) {
            cx.beginPath(); cx.moveTo(ex, ey); cx.lineTo(ex - ux * 7 - uy * 3.5, ey - uy * 7 + ux * 3.5); cx.lineTo(ex - ux * 7 + uy * 3.5, ey - uy * 7 - ux * 3.5); cx.closePath(); cx.fill();
          }
        }
      }
      cx.globalAlpha = 1;
      for (const p of G.nodes) {
        const x = sx(p), y = sy(p);
        if (!vis(x, y, 20)) continue;
        cx.globalAlpha = on(p) ? 1 : 0.3;
        cx.fillStyle = p.lit ? c.lit : c.pal[p.g % c.pal.length];
        cx.strokeStyle = c.halo;
        cx.lineWidth = 2;
        cx.beginPath();
        if (p.lit) { const r = p.r * 0.9; cx.rect(x - r, y - r, r * 2, r * 2); } else cx.arc(x, y, p.r, 0, Math.PI * 2);
        cx.fill(); cx.stroke();
        if (p === S.sel || p === S.hover) { cx.strokeStyle = c.accent; cx.lineWidth = 2; cx.beginPath(); cx.arc(x, y, p.r + 4, 0, Math.PI * 2); cx.stroke(); }
      }
      cx.globalAlpha = 1;
      const placed = [];
      const free = (r) => !placed.some((q) => r[0] < q[2] && r[2] > q[0] && r[1] < q[3] && r[3] > q[1]);
      cx.textBaseline = 'middle';
      cx.lineJoin = 'round';
      const font = (w) => `${w} 12px "JetBrains Mono", ui-monospace, monospace`;
      const label = (txt, x, y, color, align, force) => {
        cx.textAlign = align;
        const w = cx.measureText(txt).width;
        const x0 = align === 'center' ? x - w / 2 : x;
        const r = [x0 - 3, y - 9, x0 + w + 3, y + 9];
        if (!force && !free(r)) return false;
        placed.push(r);
        cx.strokeStyle = c.halo; cx.lineWidth = 4; cx.strokeText(txt, x, y);
        cx.fillStyle = color; cx.fillText(txt, x, y);
        return true;
      };
      S.nodeLabels = 0; S.edgeLabels = 0;
      const crowd = shown.length > 400 || S.k < 0.3;
      const order = shown.slice().sort((a, b) => (b === focus) - (a === focus) || (near ? near.has(b) - near.has(a) : 0) || b.deg - a.deg || a.i - b.i);
      cx.font = font(500);
      for (const p of order) {
        if (crowd && !(p === focus || (near && near.has(p)))) continue;
        if (!on(p)) continue;
        if (label(trunc(p.label, 40), sx(p) + p.r + 6, sy(p), c.text, 'left', p === focus)) S.nodeLabels++;
      }
      const elab = G.edges.filter((e) => e.label && (focus ? e.s === focus || e.t === focus : true));
      if (S.k >= 0.55 && (focus || elab.length <= 160)) {
        cx.font = font(400);
        for (const e of elab) {
          const mx = (sx(e.s) + sx(e.t)) / 2, my = (sy(e.s) + sy(e.t)) / 2;
          if (!vis(mx, my, 0)) continue;
          if (Math.hypot(sx(e.s) - sx(e.t), sy(e.s) - sy(e.t)) < 36) continue;
          if (label(trunc(e.label, 32), mx, my, focus ? c.accent : c.muted, 'center')) S.edgeLabels++;
        }
      }
    }
    function showSel() {
      const p = S.sel;
      selEl.hidden = !p;
      if (!p) { selEl.innerHTML = ''; return; }
      selEl.innerHTML = `<span class="mono">${esc(trunc(p.label, 60))}</span><span class="n mono">${fmt(adj.get(p).size)}</span>${p.href ? `<a href="${esc(p.href)}" data-nav>Open</a>` : ''}`;
    }

    const ptrs = new Map();
    let drag = null, pinch = null;
    const pt = (e) => { const r = cv.getBoundingClientRect(); return [e.clientX - r.left, e.clientY - r.top]; };
    cv.addEventListener('pointerdown', (e) => {
      if (e.button !== 0 && e.pointerType === 'mouse') return;
      cv.setPointerCapture(e.pointerId);
      const [x, y] = pt(e);
      ptrs.set(e.pointerId, [x, y]);
      if (ptrs.size === 2) {
        const [a, b] = [...ptrs.values()];
        pinch = { d: Math.hypot(a[0] - b[0], a[1] - b[1]) || 1, k: S.k, mx: (a[0] + b[0]) / 2, my: (a[1] + b[1]) / 2, tx: S.tx, ty: S.ty };
        drag = null;
        return;
      }
      const n = hit(x, y);
      drag = n ? { node: n, x, y, ox: n.x, oy: n.y, travel: 0 } : { x, y, tx: S.tx, ty: S.ty, travel: 0 };
      root.classList.add('grab');
    });
    cv.addEventListener('pointermove', (e) => {
      const [x, y] = pt(e);
      if (ptrs.has(e.pointerId)) ptrs.set(e.pointerId, [x, y]);
      if (pinch && ptrs.size >= 2) {
        const [a, b] = [...ptrs.values()];
        const d = Math.hypot(a[0] - b[0], a[1] - b[1]) || 1;
        const mx = (a[0] + b[0]) / 2, my = (a[1] + b[1]) / 2;
        const k = Math.max(KMIN, Math.min(KMAX, pinch.k * (d / pinch.d)));
        const wx = (pinch.mx - pinch.tx) / pinch.k, wy = (pinch.my - pinch.ty) / pinch.k;
        S.k = k; S.tx = mx - wx * k; S.ty = my - wy * k; S.moved = true;
        draw();
        return;
      }
      if (drag) {
        drag.travel = Math.max(drag.travel, Math.hypot(x - drag.x, y - drag.y));
        if (drag.node) { drag.node.x = drag.ox + (x - drag.x) / S.k; drag.node.y = drag.oy + (y - drag.y) / S.k; }
        else { S.tx = drag.tx + (x - drag.x); S.ty = drag.ty + (y - drag.y); }
        if (drag.travel > 3) S.moved = true;
        draw();
        return;
      }
      if (e.pointerType === 'mouse') {
        const n = hit(x, y);
        if (n !== S.hover) { S.hover = n; cv.style.cursor = n ? 'pointer' : ''; draw(); }
      }
    });
    const end = (e) => {
      ptrs.delete(e.pointerId);
      if (ptrs.size < 2) pinch = null;
      root.classList.remove('grab');
      if (drag && drag.travel <= 3 && e.type === 'pointerup') {
        S.sel = drag.node && drag.node !== S.sel ? drag.node : null;
        showSel();
        draw();
      }
      drag = null;
    };
    cv.addEventListener('pointerup', end);
    cv.addEventListener('pointercancel', end);
    cv.addEventListener('pointerleave', (e) => { if (e.pointerType === 'mouse' && !drag && S.hover) { S.hover = null; draw(); } });
    cv.addEventListener('wheel', (e) => {
      e.preventDefault();
      const [x, y] = pt(e);
      const dy = e.deltaMode === 1 ? e.deltaY * 16 : e.deltaY;
      zoomAt(x, y, S.k * Math.exp(-dy * (e.ctrlKey ? 0.01 : 0.0015)));
    }, { passive: false });
    root.querySelector('.qg-ctl').addEventListener('click', (e) => {
      const b = e.target.closest('[data-z]');
      if (!b) return;
      if (b.dataset.z === 'fit') fit();
      else zoomAt(S.W / 2, S.H / 2, S.k * (b.dataset.z === 'in' ? 1.4 : 1 / 1.4));
    });
    const ro = new ResizeObserver(() => { if (!host.contains(root)) { api.destroy(); return; } size(); });
    const mo = new MutationObserver(() => { if (!host.contains(root)) { api.destroy(); return; } draw(); });
    const api = {
      fit, draw,
      zoomBy(f) { zoomAt(S.W / 2, S.H / 2, S.k * f); },
      state() {
        const nodes = {};
        G.nodes.forEach((p) => { nodes[p.id] = [Math.round(sx(p) * 10) / 10, Math.round(sy(p) * 10) / 10]; });
        let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
        Object.values(nodes).forEach(([x, y]) => { x0 = Math.min(x0, x); y0 = Math.min(y0, y); x1 = Math.max(x1, x); y1 = Math.max(y1, y); });
        return { k: S.k, tx: S.tx, ty: S.ty, w: S.W, h: S.H, moved: S.moved, shown: G.nodes.length, total: G.total, edges: G.edges.length, labels: [...new Set(G.edges.map((e) => e.label))], nodeLabels: S.nodeLabels, edgeLabels: S.edgeLabels, sel: S.sel ? S.sel.id : null, nodes, box: [x0, y0, x1, y1] };
      },
      destroy() { ro.disconnect(); mo.disconnect(); if (host.__qg === api) host.__qg = null; },
    };
    host.__qg = api;
    ro.observe(root);
    mo.observe(document.documentElement, { attributes: true, attributeFilter: ['data-theme'] });
    size();
    return api;
  }

  function esc(s) { return String(s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c])); }
  function fmt(n) { return Number(n).toLocaleString('en-US'); }

  window.QuadraGraph = { mount, layout };
})();
