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
      edges.push({ s, t, label: e.label || '', dash: !!e.dash, die: !!e.die });
    }
    let nodes = [...byId.values()];
    const total = nodes.length;
    let es = edges;
    if (nodes.length > max) {
      nodes = nodes.slice().sort((a, b) => b.deg - a.deg || (a.id < b.id ? -1 : 1)).slice(0, max);
      const keep = new Set(nodes);
      es = edges.filter((e) => keep.has(e.s) && keep.has(e.t));
    }
    nodes.forEach((p, i) => { p.i = i; if (!p.r) p.r = (p.lit ? 4 : 5) + Math.min(6, Math.sqrt(p.deg) * 1.6); });
    return { nodes, edges: es, total, totalEdges: data.edges.length };
  }

  function lay(N, es, aspect) {
    const L = 70, X = new Float64Array(N), Y = new Float64Array(N), out = new Float64Array(N * 2);
    for (let i = 0; i < N; i++) { const r = L * 0.8 * Math.sqrt(i + 0.5), a = i * 2.399963229728653; X[i] = r * Math.cos(a); Y[i] = r * Math.sin(a); }
    if (N >= 2) {
      const iters = N < 300 ? 320 : N < 1200 ? 170 : 90;
      const cell = L * 3, c2 = cell * cell;
      const ax = aspect >= 1 ? 1 / aspect : 1, ay = aspect >= 1 ? 1 : aspect;
      const g = 0.035, E = es.length;
      const fx = new Float64Array(N), fy = new Float64Array(N);
      for (let it = 0; it < iters; it++) {
        fx.fill(0); fy.fill(0);
        const grid = new Map();
        for (let i = 0; i < N; i++) {
          const k = Math.floor(X[i] / cell) * 65536 + Math.floor(Y[i] / cell);
          let a = grid.get(k);
          if (!a) grid.set(k, (a = []));
          a.push(i);
        }
        for (let p = 0; p < N; p++) {
          const cx = Math.floor(X[p] / cell), cy = Math.floor(Y[p] / cell);
          for (let dx = -1; dx <= 1; dx++) for (let dy = -1; dy <= 1; dy++) {
            const a = grid.get((cx + dx) * 65536 + cy + dy);
            if (!a) continue;
            for (let j = 0; j < a.length; j++) {
              const q = a[j];
              if (q <= p) continue;
              let ddx = X[p] - X[q], ddy = Y[p] - Y[q];
              let d2 = ddx * ddx + ddy * ddy;
              if (d2 > c2) continue;
              if (d2 < 0.01) { ddx = (p - q) * 0.1; ddy = 0.1; d2 = ddx * ddx + ddy * ddy; }
              const f = (L * L) / d2;
              fx[p] += ddx * f; fy[p] += ddy * f;
              fx[q] -= ddx * f; fy[q] -= ddy * f;
            }
          }
        }
        for (let k = 0; k < E; k += 2) {
          const s = es[k], t = es[k + 1];
          if (s === t) continue;
          const ddx = X[t] - X[s], ddy = Y[t] - Y[s];
          const d = Math.sqrt(ddx * ddx + ddy * ddy) || 0.01;
          const f = d / L;
          fx[s] += ddx * f; fy[s] += ddy * f;
          fx[t] -= ddx * f; fy[t] -= ddy * f;
        }
        const temp = L * 1.5 * (1 - it / iters) + 0.5;
        for (let p = 0; p < N; p++) {
          const FX = fx[p] - X[p] * g * L * ax / 10, FY = fy[p] - Y[p] * g * L * ay / 10;
          const d = Math.sqrt(FX * FX + FY * FY);
          if (d > 0) { const st = Math.min(d, temp); X[p] += (FX / d) * st; Y[p] += (FY / d) * st; }
        }
      }
    }
    for (let i = 0; i < N; i++) { out[i * 2] = X[i]; out[i * 2 + 1] = Y[i]; }
    return out;
  }

  if (typeof window === 'undefined') {
    self.onmessage = (e) => { const xy = lay(e.data.n, e.data.es, e.data.aspect); self.postMessage({ id: e.data.id, xy }, [xy.buffer]); };
    return;
  }

  const SRC = (document.currentScript && document.currentScript.src) || '/web/graph.js';
  const ASYNC = 150;
  const LJ = new Map();
  let LW = null, LN = 0;
  function edgeIdx(nodes, edges) {
    const ix = new Map(nodes.map((p, i) => [p, i]));
    const es = new Int32Array(edges.length * 2);
    edges.forEach((e, k) => { es[k * 2] = ix.get(e.s); es[k * 2 + 1] = ix.get(e.t); });
    return es;
  }
  function place(nodes, xy) { nodes.forEach((p, i) => { p.x = xy[i * 2]; p.y = xy[i * 2 + 1]; }); }
  function layout(nodes, edges, aspect) { place(nodes, lay(nodes.length, edgeIdx(nodes, edges), aspect)); }
  function post(id, j) { LW.postMessage({ id, n: j.n, es: j.es, aspect: j.aspect }); }
  function spawn() {
    if (LW) return LW;
    if (typeof Worker === 'undefined') return null;
    try { LW = new Worker(SRC); } catch (e) { return null; }
    LW.onmessage = (e) => { const j = LJ.get(e.data.id); if (!j) return; LJ.delete(e.data.id); j.ok(e.data.xy); };
    LW.onerror = (e) => {
      if (e.preventDefault) e.preventDefault();
      LW.terminate(); LW = null;
      const js = [...LJ.values()];
      LJ.clear();
      js.forEach((j) => j.ok(lay(j.n, j.es, j.aspect)));
    };
    return LW;
  }
  function layOff(n, es, aspect) {
    if (!spawn()) return null;
    const id = ++LN;
    let ok;
    const p = new Promise((r) => { ok = r; });
    const j = { n, es, aspect, ok };
    LJ.set(id, j);
    post(id, j);
    return {
      p,
      cancel() {
        if (!LJ.has(id)) return;
        LJ.delete(id);
        LW.terminate(); LW = null;
        if (LJ.size && spawn()) for (const [k, q] of LJ) post(k, q);
        ok(null);
      },
    };
  }

  function mount(host, data, opts) {
    opts = opts || {};
    if (host.__qg) host.__qg.destroy();
    const G = prepare(data, opts.max || 2000);
    const groups = data.groups || [];
    host.innerHTML = `<div class="qg"><canvas></canvas><div class="qg-ctl"${opts.controls === false ? ' hidden' : ''}><button type="button" data-z="in" aria-label="Zoom in">+</button><button type="button" data-z="out" aria-label="Zoom out">−</button><button type="button" data-z="fit">Fit</button></div><div class="qg-key">${groups.map((g, i) => `<span><i style="background:var(${PAL[g.c != null ? g.c : i] || '--faint'})"></i>${esc(g.label)}</span>`).join('')}</div><div class="qg-cnt mono"${opts.controls === false ? ' hidden' : ''}>${G.total > G.nodes.length ? `${fmt(G.nodes.length)} of ${fmt(G.total)} nodes` : `${fmt(G.nodes.length)} node${G.nodes.length === 1 ? '' : 's'} · ${fmt(G.edges.length)} edge${G.edges.length === 1 ? '' : 's'}`}</div><div class="qg-sel" hidden></div></div>`;
    const root = host.firstChild;
    const cv = root.querySelector('canvas');
    const cx = cv.getContext('2d');
    const selEl = root.querySelector('.qg-sel');
    const S = { k: 1, tx: 0, ty: 0, W: 0, H: 0, moved: false, hover: null, sel: null, laid: !!opts.fixed, nodeLabels: 0, edgeLabels: 0 };
    S.ready = new Promise((ok) => { S.done = ok; });
    if (S.laid) S.done();
    if (opts.sel) S.sel = G.nodes.find((p) => p.id === opts.sel) || null;
    const adj = new Map(G.nodes.map((p) => [p, new Set()]));
    G.edges.forEach((e) => { adj.get(e.s).add(e.t); adj.get(e.t).add(e.s); });

    function colors() {
      const cs = getComputedStyle(root);
      const v = (n) => cs.getPropertyValue(n).trim();
      const vars = {};
      G.nodes.forEach((p) => { if (p.color && !(p.color in vars)) vars[p.color] = v(p.color); });
      return { line: v('--line-strong'), text: v('--text'), muted: v('--muted'), halo: v(opts.halo || '--panel'), accent: v('--accent'), faint: v('--faint'), pal: PAL.map(v), lit: v('--faint'), vars, raised: v('--raised'), sub: v('--sub') };
    }
    function size() {
      const r = root.getBoundingClientRect();
      const dpr = window.devicePixelRatio || 1;
      S.W = Math.max(1, r.width); S.H = Math.max(1, r.height);
      cv.width = Math.round(S.W * dpr); cv.height = Math.round(S.H * dpr);
      cv.style.width = S.W + 'px'; cv.style.height = S.H + 'px';
      cx.setTransform(dpr, 0, 0, dpr, 0, 0);
      if (!S.laid && !S.job) {
        const n = G.nodes.length, es = n >= ASYNC ? edgeIdx(G.nodes, G.edges) : null, job = es && layOff(n, es, S.W / S.H);
        if (job) {
          S.job = job;
          root.dataset.lay = '';
          G.nodes.forEach((p, i) => { const r = 56 * Math.sqrt(i + 0.5), a = i * 2.399963229728653; p.x = r * Math.cos(a); p.y = r * Math.sin(a); });
          job.p.then((xy) => { S.job = null; if (!xy || S.dead) return; place(G.nodes, xy); S.laid = true; delete root.dataset.lay; S.done(); size(); });
        } else { layout(G.nodes, G.edges, S.W / S.H); S.laid = true; S.done(); }
      }
      if (!S.laid) { draw(); return; }
      if (opts.view && !S.restored) { S.restored = true; S.k = opts.view.k; S.tx = opts.view.tx + (S.W - opts.view.w) / 2; S.ty = opts.view.ty + (S.H - opts.view.h) / 2; S.moved = true; draw(); return; }
      if (!S.moved) fit(); else draw();
    }
    function fit() {
      if (!G.nodes.length) { draw(); return; }
      let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
      for (const p of G.nodes) { const hw = p.chip ? (p.cw || 120) / 2 : 0; x0 = Math.min(x0, p.x - hw); y0 = Math.min(y0, p.y); x1 = Math.max(x1, p.x + hw); y1 = Math.max(y1, p.y); }
      const lw = G.nodes.length <= 300 ? Math.min(120, S.W * 0.15) : 0;
      const bw = Math.max(x1 - x0, 1), bh = Math.max(y1 - y0, 1);
      const k = Math.max(KMIN, Math.min(2.5, (S.W - PAD * 2 - lw) / bw, (S.H - PAD * 2 - 24) / bh));
      S.k = k;
      S.tx = (S.W - lw) / 2 - ((x0 + x1) / 2) * k;
      S.ty = (S.H - 24) / 2 + 4 - ((y0 + y1) / 2) * k;
      S.moved = false;
      draw();
    }
    const sx = (p) => p.x * S.k + S.tx + (p.ox || 0), sy = (p) => p.y * S.k + S.ty + (p.oy || 0);
    function zoomAt(px, py, k) {
      if (!S.laid) return;
      k = Math.max(KMIN, Math.min(KMAX, k));
      S.tx = px - ((px - S.tx) / S.k) * k;
      S.ty = py - ((py - S.ty) / S.k) * k;
      S.k = k; S.moved = true;
      draw();
    }
    function hit(px, py) {
      if (!S.laid) return null;
      let best = null, bd = Infinity;
      for (const p of G.nodes) {
        if (p.die) continue;
        if (p.chip) { const w = p.cw || 60; if (Math.abs(sx(p) - px) <= w / 2 + 2 && Math.abs(sy(p) - py) <= 13) return p; continue; }
        const dx = sx(p) - px, dy = sy(p) - py, d = dx * dx + dy * dy, r = p.r + 6;
        if (d <= r * r && d < bd) { best = p; bd = d; }
      }
      return best;
    }
    function drawChip(p, x, y, c, col, cbox, nbox) {
      cx.font = `600 12px ${SANS}`;
      const a = p.chip;
      const wa = cx.measureText(a).width;
      cx.font = `400 12px ${SANS}`;
      const h = 24;
      let b = '', w = wa + 34;
      for (const t of [p.chip2, p.chip3]) {
        const bt = t ? fitw(t, 220) : '';
        if (!bt) continue;
        const wt = wa + cx.measureText(bt).width + 40;
        const r = [x - wt / 2 - 4, y - h / 2 - 4, x + wt / 2 + 4, y + h / 2 + 4];
        if (![...[...cbox].filter(([q]) => q !== p).map(([, bq]) => bq), ...nbox].some((bq) => r[0] < bq[2] && r[2] > bq[0] && r[1] < bq[3] && r[3] > bq[1])) { b = bt; w = wt; break; }
      }
      p.cw = w;
      cbox.set(p, [x - w / 2, y - h / 2, x + w / 2, y + h / 2]);
      const x0 = x - w / 2, y0 = y - h / 2;
      cx.beginPath();
      cx.roundRect ? cx.roundRect(x0, y0, w, h, 12) : cx.rect(x0, y0, w, h);
      cx.fillStyle = c.raised; cx.fill();
      cx.strokeStyle = p === S.sel || p === S.hover ? c.accent : c.line; cx.lineWidth = 1;
      if (p.dash) cx.setLineDash([3, 3]);
      cx.stroke(); cx.setLineDash([]);
      cx.fillStyle = col;
      cx.beginPath(); cx.roundRect ? cx.roundRect(x0 + 10, y - 4, 8, 8, 2) : cx.rect(x0 + 10, y - 4, 8, 8); cx.fill();
      cx.textBaseline = 'middle'; cx.textAlign = 'left';
      cx.font = `600 12px ${SANS}`;
      cx.fillStyle = c.text; cx.fillText(a, x0 + 24, y);
      if (b) { cx.font = `400 12px ${SANS}`; cx.fillStyle = c.sub; cx.fillText(b, x0 + 30 + wa, y); }
    }
    const SANS = getComputedStyle(document.documentElement).getPropertyValue('--sans').trim() || 'system-ui, sans-serif';
    const SEPS = /[\s\-_/:.#·,;]/;
    function toks(s) { return String(s).match(/[^\s\-_/:.#·,;]+[\s\-_/:.#·,;]*|[\s\-_/:.#·,;]+/g) || []; }
    function fitw(s, w) {
      s = String(s || '');
      if (cx.measureText(s).width <= w) return s;
      let acc = '';
      for (const t of toks(s)) { const nx = (acc + t).replace(/[\s\-_/:.#·,;]+$/, ''); if (cx.measureText(nx + '…').width > w) break; acc += t; }
      acc = acc.replace(/[\s\-_/:.#·,;]+$/, '');
      return acc ? acc + '…' : '';
    }
    function wrapw(s, w, max) {
      const out = [];
      let cur = '';
      const ts = toks(s);
      for (let i = 0; i < ts.length; i++) {
        if (out.length === max - 1) { const rest = (cur + ts.slice(i).join('')).trim(); out.push(fitw(rest, w) || rest.slice(0, 12) + '…'); return out; }
        if (cx.measureText((cur + ts[i]).trimEnd()).width <= w || !cur.trim()) { cur += ts[i]; continue; }
        out.push(cur.trimEnd()); cur = ''; i--;
      }
      if (cur.trim()) out.push(cur.trimEnd());
      return out;
    }
    const al = (p) => (p.a == null ? 1 : p.a);
    function animate(an) {
      const v0 = { k: S.k, tx: S.tx, ty: S.ty };
      let v1 = v0;
      if (!an.hold) {
        const lw = G.nodes.length <= 300 ? Math.min(120, S.W * 0.15) : 0;
        fit();
        const cxw = ((S.W - lw) / 2 - S.tx) / S.k, cyw = ((S.H - 24) / 2 + 4 - S.ty) / S.k;
        const k1 = Math.min(v0.k, S.k);
        v1 = { k: k1, tx: (S.W - lw) / 2 - cxw * k1, ty: (S.H - 24) / 2 + 4 - cyw * k1 };
      }
      const ps = G.nodes.map((p) => { const f = an.from[p.id] || [p.x, p.y]; return [p, f[0], f[1], p.x, p.y, !!(an.born && an.born[p.id])]; });
      const gone = () => {
        if (!G.nodes.some((p) => p.die) && !G.edges.some((e) => e.die)) return;
        G.nodes = G.nodes.filter((p) => !p.die);
        G.edges = G.edges.filter((e) => !e.die && !e.s.die && !e.t.die);
        adj.clear();
        G.nodes.forEach((p) => adj.set(p, new Set()));
        G.edges.forEach((e) => { adj.get(e.s).add(e.t); adj.get(e.t).add(e.s); });
        if (S.sel && S.sel.die) S.sel = null;
      };
      const ease = (t) => (t < 0.5 ? 4 * t * t * t : 1 - Math.pow(-2 * t + 2, 3) / 2);
      const t0 = performance.now();
      S.cut = false;
      return new Promise((ok) => {
        const step = () => {
          const t = an.dur > 0 && !S.cut && host.contains(root) ? Math.min(1, (performance.now() - t0) / an.dur) : 1, e = ease(t);
          for (const [p, x0, y0, x1, y1, b] of ps) { p.x = x0 + (x1 - x0) * e; p.y = y0 + (y1 - y0) * e; p.a = p.die ? 1 - e : b && t < 1 ? e : null; }
          S.dieA = 1 - e;
          if (!S.cut) { S.k = v0.k + (v1.k - v0.k) * e; S.tx = v0.tx + (v1.tx - v0.tx) * e; S.ty = v0.ty + (v1.ty - v0.ty) * e; }
          if (t >= 1) { gone(); S.moved = an.hold ? true : !!S.cut; draw(); ok(); return; }
          draw();
          requestAnimationFrame(step);
        };
        S.k = v0.k; S.tx = v0.tx; S.ty = v0.ty;
        step();
      });
    }
    function draw() {
      const c = colors();
      const W = S.W, H = S.H;
      cx.clearRect(0, 0, W, H);
      if (!S.laid) { S.boxes = []; S.nodeLabels = 0; S.edgeLabels = 0; return; }
      const focus = S.sel || S.hover;
      const near = focus ? adj.get(focus) : null;
      const on = (p) => opts.flat || !focus || p === focus || near.has(p);
      const vis = (x, y, m) => x > -m && y > -m && x < W + m && y < H + m;
      const cbox = new Map();
      cx.font = `600 12px ${SANS}`;
      const hub = G.nodes.find((p) => p.big);
      const nbox = G.nodes.filter((p) => !p.chip && vis(sx(p), sy(p), 40)).map((p) => { const rr = p.r + (p.big ? 6 : 2); return [sx(p) - rr, sy(p) - rr, sx(p) + rr, sy(p) + rr]; });
      for (const p of G.nodes) {
        if (!p.chip) continue;
        p.ox = 0; p.oy = 0;
        const w = cx.measureText(p.chip).width + 34;
        const x = sx(p), y = sy(p);
        if (!vis(x, y, 40)) continue;
        let dx = x - (hub ? sx(hub) : W / 2), dy = y - (hub ? sy(hub) : H / 2);
        const dl = Math.hypot(dx, dy) || 1;
        dx /= dl; dy /= dl;
        let r = null;
        for (let i = 0; i < 8; i++) {
          const q = [x + dx * i * 26 - w / 2 - 3, y + dy * i * 26 - 15, x + dx * i * 26 + w / 2 + 3, y + dy * i * 26 + 15];
          if (![...cbox.values(), ...nbox].some((o) => q[0] < o[2] && q[2] > o[0] && q[1] < o[3] && q[3] > o[1])) { r = q; p.ox = dx * i * 26; p.oy = dy * i * 26; break; }
        }
        cbox.set(p, r || [x - w / 2 - 3, y - 15, x + w / 2 + 3, y + 15]);
      }
      const shown = G.nodes.filter((p) => vis(sx(p), sy(p), 40));
      cx.lineCap = 'round';
      for (const pass of [0, 1]) {
        for (const e of G.edges) {
          const hot = focus && (e.s === focus || e.t === focus);
          if ((pass === 1) !== !!hot) continue;
          const x1 = sx(e.s), y1 = sy(e.s), x2 = sx(e.t), y2 = sy(e.t);
          if (Math.max(x1, x2) < 0 || Math.min(x1, x2) > W || Math.max(y1, y2) < 0 || Math.min(y1, y2) > H) continue;
          cx.globalAlpha = (focus && !hot && !opts.flat ? 0.22 : 1) * Math.min(al(e.s), al(e.t)) * (e.die ? (S.dieA == null ? 0 : S.dieA) : 1);
          cx.strokeStyle = hot ? c.accent : c.line;
          cx.fillStyle = cx.strokeStyle;
          cx.lineWidth = hot ? 1.8 : 1.2;
          const dx = x2 - x1, dy = y2 - y1, d = Math.sqrt(dx * dx + dy * dy);
          if (d < 1) continue;
          const ux = dx / d, uy = dy / d;
          const ex = x2 - ux * (e.t.r + 3), ey = y2 - uy * (e.t.r + 3);
          if (e.dash) cx.setLineDash([4, 4]);
          cx.beginPath(); cx.moveTo(x1 + ux * e.s.r, y1 + uy * e.s.r); cx.lineTo(ex, ey); cx.stroke();
          cx.setLineDash([]);
          if (d > e.t.r * 3 && !e.t.chip && !opts.noArrows) {
            cx.beginPath(); cx.moveTo(ex, ey); cx.lineTo(ex - ux * 7 - uy * 3.5, ey - uy * 7 + ux * 3.5); cx.lineTo(ex - ux * 7 + uy * 3.5, ey - uy * 7 - ux * 3.5); cx.closePath(); cx.fill();
          }
        }
      }
      cx.globalAlpha = 1;
      for (const p of G.nodes) {
        const x = sx(p), y = sy(p);
        if (!vis(x, y, 20)) continue;
        cx.globalAlpha = (on(p) ? 1 : 0.3) * al(p);
        const col = p.color ? c.vars[p.color] : p.lit ? c.lit : c.pal[p.g % c.pal.length];
        if (p.chip) { drawChip(p, x, y, c, col, cbox, nbox); continue; }
        cx.fillStyle = col;
        cx.strokeStyle = c.halo;
        cx.lineWidth = 2;
        cx.beginPath();
        const sh = p.shape || (p.lit ? 'square' : 'circle');
        if (sh === 'square') { const r = p.r * 0.9; cx.roundRect ? cx.roundRect(x - r, y - r, r * 2, r * 2, 2) : cx.rect(x - r, y - r, r * 2, r * 2); }
        else if (sh === 'diamond') { const r = p.r * 1.15; cx.moveTo(x, y - r); cx.lineTo(x + r, y); cx.lineTo(x, y + r); cx.lineTo(x - r, y); cx.closePath(); }
        else cx.arc(x, y, sh === 'ring' ? p.r * 0.85 : p.r, 0, Math.PI * 2);
        if (sh === 'ring') { cx.strokeStyle = col; cx.lineWidth = 2.5; cx.stroke(); } else { cx.fill(); cx.stroke(); }
        if (p.big) { cx.strokeStyle = col; cx.lineWidth = 2; cx.beginPath(); cx.arc(x, y, p.r + 5, 0, Math.PI * 2); cx.stroke(); }
        if (p === S.sel || p === S.hover) { cx.strokeStyle = c.accent; cx.lineWidth = 2; cx.beginPath(); if (sh === 'square' || sh === 'diamond') { const r = p.r + 5; cx.roundRect ? cx.roundRect(x - r, y - r, r * 2, r * 2, 4) : cx.rect(x - r, y - r, r * 2, r * 2); } else cx.arc(x, y, (p.big ? p.r + 9 : p.r + 4), 0, Math.PI * 2); cx.stroke(); }
      }
      cx.globalAlpha = 1;
      const placed = [];
      const free = (r) => !placed.some((q) => r[0] < q[2] && r[2] > q[0] && r[1] < q[3] && r[3] > q[1]);
      cx.textBaseline = 'middle';
      cx.lineJoin = 'round';
      const font = (w, px = 12) => `${w} ${px}px ${SANS}`;
      const boxes = [...cbox.values(), ...nbox].map((r) => r.map((v) => Math.round(v)));
      for (const p of shown) {
        if (p.chip) { const w = p.cw || 60; placed.push([sx(p) - w / 2, sy(p) - 12, sx(p) + w / 2, sy(p) + 12]); continue; }
        const rr = p.r + (p.big ? 9 : 2);
        placed.push([sx(p) - rr, sy(p) - rr, sx(p) + rr, sy(p) + rr]);
      }
      const label = (txt, x, y, color, align, force) => {
        if (!txt) return false;
        cx.textAlign = align;
        const w = cx.measureText(txt).width;
        const x0 = align === 'center' ? x - w / 2 : x;
        const r = [x0 - 3, y - 8, x0 + w + 3, y + 8];
        if (!force && !free(r)) return false;
        placed.push(r);
        boxes.push(r.map((v) => Math.round(v)));
        cx.strokeStyle = c.halo; cx.lineWidth = 4; cx.strokeText(txt, x, y);
        cx.fillStyle = color; cx.fillText(txt, x, y);
        return true;
      };
      S.nodeLabels = 0; S.edgeLabels = 0;
      const crowd = shown.length > 400 || S.k < 0.3;
      const order = shown.slice().sort((a, b) => (b === focus) - (a === focus) || (near ? near.has(b) - near.has(a) : 0) || b.deg - a.deg || a.i - b.i);
      cx.font = font(500);
      for (const p of order) {
        if (p.chip) continue;
        if (crowd && !(p === focus || (near && near.has(p)))) continue;
        if (!on(p) && !opts.keepLabels) continue;
        cx.globalAlpha = (on(p) ? 1 : 0.45) * al(p);
        if (p.big) {
          cx.font = font(600, 14);
          let y = sy(p) + p.r + 20;
          const tw0 = Math.min(260, W * 0.6);
          const fits = (ls) => { let yy = y; return ls.every((ln) => { const w = cx.measureText(ln).width, r = [sx(p) - w / 2 - 3, yy - 8, sx(p) + w / 2 + 3, yy + 8]; yy += 18; return free(r); }); };
          let ls = wrapw(p.label || '', tw0, 3);
          if (!fits(ls)) ls = [fitw(p.label || '', Math.min(tw0, 180))];
          if (!ls[0] || !fits(ls)) ls = [];
          ls.forEach((ln, i) => { if (label(ln, sx(p), y, c.text, 'center', true) && i === 0) S.nodeLabels++; y += 18; });
          if (ls.length && p.sub) { cx.font = font(400, 12); if (label(fitw(p.sub, tw0), sx(p), y, c.muted, 'center')) y += 17; }
          if (ls.length && p.tag) { cx.font = font(500, 11); label(fitw(p.tag, 200), sx(p), y, c.muted, 'center'); }
          cx.font = font(500);
          continue;
        }
        const lt = p === focus ? p.label : fitw(p.label, 240);
        if (label(lt, sx(p) + p.r + 6, sy(p), p === S.sel ? c.text : opts.labelColor ? c.sub : c.text, 'left', p === focus)) {
          S.nodeLabels++;
          if (p.tag) { const w = cx.measureText(lt).width; cx.font = font(400, 10.5); label(fitw(p.tag, 140), sx(p) + p.r + 12 + w, sy(p), c.muted, 'left'); cx.font = font(500); }
        }
      }
      cx.globalAlpha = 1;
      const elab = G.edges.filter((e) => e.label && (opts.allEdgeLabels || (focus ? e.s === focus || e.t === focus : true)));
      if (S.k >= 0.55 && (focus || elab.length <= 160)) {
        cx.font = font(400, 11);
        for (const e of elab) {
          const mx = (sx(e.s) + sx(e.t)) / 2, my = (sy(e.s) + sy(e.t)) / 2;
          if (!vis(mx, my, 0)) continue;
          if (Math.hypot(sx(e.s) - sx(e.t), sy(e.s) - sy(e.t)) < 36) continue;
          if (label(fitw(e.label, 200), mx, my, focus ? c.accent : c.muted, 'center')) S.edgeLabels++;
        }
      }
      S.boxes = boxes;
    }
    function showSel() {
      const p = S.sel;
      if (opts.onSelect) { selEl.hidden = true; return; }
      selEl.hidden = !p;
      if (!p) { selEl.innerHTML = ''; return; }
      selEl.innerHTML = `<span class="mono" title="${esc(p.label)}">${esc(p.label)}</span><span class="n mono">${fmt(adj.get(p).size)}</span>${p.href ? `<a href="${esc(p.href)}" data-nav>Open</a>` : ''}${p.ghref ? `<a href="${esc(p.ghref)}" data-nav>Graph</a>` : ''}`;
    }

    const ptrs = new Map();
    let drag = null, pinch = null;
    const pt = (e) => { const r = cv.getBoundingClientRect(); return [e.clientX - r.left, e.clientY - r.top]; };
    cv.addEventListener('pointerdown', (e) => {
      S.cut = true;
      if (!S.laid) return;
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
        const was = S.sel;
        S.sel = drag.node && (drag.node !== S.sel || opts.onSelect) ? drag.node : null;
        if (opts.onSelect && !drag.node && !opts.clearOnBg) S.sel = was;
        showSel();
        draw();
        if (opts.onSelect && (S.sel !== was || drag.node)) opts.onSelect(S.sel ? S.sel.id : null, S.sel);
      }
      drag = null;
    };
    cv.addEventListener('pointerup', end);
    cv.addEventListener('pointercancel', end);
    cv.addEventListener('pointerleave', (e) => { if (e.pointerType === 'mouse' && !drag && S.hover) { S.hover = null; draw(); } });
    cv.addEventListener('wheel', (e) => {
      e.preventDefault();
      S.cut = true;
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
      get ready() { return S.ready; },
      select(id) { S.sel = G.nodes.find((p) => p.id === id) || null; showSel(); draw(); },
      view() { return { k: S.k, tx: S.tx, ty: S.ty, w: S.W, h: S.H }; },
      world(all) { return Object.fromEntries(G.nodes.filter((p) => (all || !p.chip) && !p.die).map((p) => [p.id, [p.x, p.y]])); },
      snap() { const drop = new Set(['i', 'deg', 'a', 'ox', 'oy']); return { nodes: G.nodes.filter((p) => !p.die).map((p) => Object.fromEntries(Object.entries(p).filter(([k]) => !drop.has(k)))), edges: G.edges.filter((e) => !e.die && !e.s.die && !e.t.die).map((e) => Object.assign({}, e, { s: e.s.id, t: e.t.id })) }; },
      nodes() { return G.nodes.filter((p) => !p.chip && !p.die).map((p) => ({ id: p.id, label: p.label, tag: p.tag, cls: p.cls, color: p.color, shape: p.shape, lit: p.lit, r: p.big ? 9 : p.r, x: p.x, y: p.y, gen: p.gen })); },
      edges() { return G.edges.filter((e) => !e.s.chip && !e.t.chip && !e.die && !e.s.die && !e.t.die).map((e) => ({ s: e.s.id, t: e.t.id })); },
      anim: null,
      screen(id) { const p = G.nodes.find((q) => q.id === id); return p ? [sx(p), sy(p)] : null; },
      zoomBy(f) { zoomAt(S.W / 2, S.H / 2, S.k * f); },
      state() {
        const nodes = {};
        G.nodes.forEach((p) => { nodes[p.id] = [Math.round(sx(p) * 10) / 10, Math.round(sy(p) * 10) / 10]; });
        let x0 = Infinity, y0 = Infinity, x1 = -Infinity, y1 = -Infinity;
        Object.values(nodes).forEach(([x, y]) => { x0 = Math.min(x0, x); y0 = Math.min(y0, y); x1 = Math.max(x1, x); y1 = Math.max(y1, y); });
        return { k: S.k, tx: S.tx, ty: S.ty, w: S.W, h: S.H, moved: S.moved, shown: G.nodes.length, total: G.total, edges: G.edges.length, labels: [...new Set(G.edges.map((e) => e.label))], nodeLabels: S.nodeLabels, edgeLabels: S.edgeLabels, boxes: S.boxes || [], sel: S.sel ? S.sel.id : null, nodes, text: Object.fromEntries(G.nodes.filter((p) => !p.chip).map((p) => [p.id, [p.label || '', p.tag || '']])), box: [x0, y0, x1, y1] };
      },
      destroy() { S.dead = true; if (S.job) { S.job.cancel(); S.job = null; } ro.disconnect(); mo.disconnect(); if (host.__qg === api) host.__qg = null; },
    };
    host.__qg = api;
    ro.observe(root);
    mo.observe(document.documentElement, { attributes: true, attributeFilter: ['data-theme'] });
    size();
    if (opts.anim) api.anim = S.laid ? animate(opts.anim) : S.ready.then(() => animate(opts.anim));
    return api;
  }

  function esc(s) { return String(s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c])); }
  function fmt(n) { return Number(n).toLocaleString('en-US'); }

  window.QuadraGraph = { mount, layout };
})();
