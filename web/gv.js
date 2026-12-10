(() => {
const KEY = 'quadra.gv';
const CKEY = 'quadra.gv.cls';
const WBKEY = 'quadra.wb';
const TYPE = 'http://www.w3.org/1999/02/22-rdf-syntax-ns#type';
const RDFS = 'http://www.w3.org/2000/01/rdf-schema#';
const MODES = [['a', 'Canvas'], ['b', 'Rings'], ['c', 'Columns']];
const PAL = ['--accent', '--ic-pred', '--amber', '--violet', '--green', '--sx-iri', '--ic-prop', '--red'];
const SHAPES = ['circle', 'square', 'ring', 'diamond'];
const DENSE = 24;
const CAP_A = 8;
const CAP_B = 10;
const MORE_MAX = 40;
const BIG = 5000;
const SPAGE = 5;
const UPAGE = 25;
const WKEY = 'quadra.gv.w';
const RZ = { c: [160, 900], p: [280, 900] };

const IC = {
  search: (s = 14) => `<svg width="${s}" height="${s}" viewBox="0 0 14 14" aria-hidden="true"><circle cx="6" cy="6" r="4.2" fill="none" stroke="currentColor" stroke-width="1.4"/><path d="M9.2 9.2L12.5 12.5" stroke="currentColor" stroke-width="1.4" stroke-linecap="round"/></svg>`,
  a: '<svg width="16" height="16" viewBox="0 0 16 16" aria-hidden="true"><circle cx="8" cy="8" r="2.4" fill="currentColor"/><circle cx="3" cy="3.5" r="1.6" fill="currentColor"/><circle cx="13" cy="4" r="1.6" fill="currentColor"/><circle cx="12.5" cy="12.5" r="1.6" fill="currentColor"/><path d="M8 8L3 3.5M8 8L13 4M8 8l4.5 4.5" stroke="currentColor" stroke-width="1.1"/></svg>',
  b: '<svg width="16" height="16" viewBox="0 0 16 16" aria-hidden="true"><circle cx="8" cy="8" r="2" fill="currentColor"/><circle cx="8" cy="8" r="4.6" fill="none" stroke="currentColor" stroke-width="1.2"/><circle cx="8" cy="8" r="7" fill="none" stroke="currentColor" stroke-width="1" stroke-dasharray="1.5 1.5"/></svg>',
  c: '<svg width="16" height="16" viewBox="0 0 16 16" aria-hidden="true"><rect x="1.5" y="2" width="3.4" height="12" rx="1" fill="none" stroke="currentColor" stroke-width="1.2"/><rect x="6.3" y="2" width="3.4" height="12" rx="1" fill="none" stroke="currentColor" stroke-width="1.2"/><rect x="11.1" y="2" width="3.4" height="12" rx="1" fill="none" stroke="currentColor" stroke-width="1.2"/></svg>',
  arrow: '<svg width="22" height="8" viewBox="0 0 22 8" aria-hidden="true"><path d="M1 4h18M16 1l3 3-3 3" fill="none" stroke="currentColor" stroke-width="1.1"/></svg>',
};

let C = null;
let V = null;

const $ = (s, el) => (el || V.el).querySelector(s);
const $$ = (s, el) => [...(el || V.el).querySelectorAll(s)];
const esc = (s) => String(s ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
const n = (x) => (x ?? 0).toLocaleString('en-US');
const iri = (u) => '<' + u + '>';
const local = (s) => String(s || '').replace(/[/#:]+$/, '').split(/[/#:]/).pop();
const compact = (x, cap) => (x >= 100000 ? Math.round(x / 1000) + 'k' : n(x)) + (cap ? '+' : '');
const hopText = (h) => { const c = V.S.focus ? V.hops[V.S.focus + ' ' + h] : { n: 0 }; return c === undefined ? (h === V.S.hops || h === 1 ? '…' : '') : c === null ? '—' : compact(c.n, c.capped); };

function readJ(k) { try { return JSON.parse(localStorage.getItem(k) || 'null'); } catch (_) { return null; } }
function writeJ(k, v) { try { localStorage.setItem(k, JSON.stringify(v)); } catch (_) {} }



function wbState() { return readJ(WBKEY) || {}; }
function ver() { return wbState().ver || null; }
function prefixes() { return (C.inst && C.inst.prefixes) || {}; }
function qname(u) {
  let best = '', bk = '';
  for (const [k, ns] of Object.entries(prefixes())) if (u.startsWith(ns) && ns.length > best.length) { best = ns; bk = k; }
  return best ? bk + ':' + u.slice(best.length) : u;
}
function nameOf(c) { return c ? (c.label || local(c.qname || qname(c.iri || ''))) : ''; }
function disp(x) { const nm = x.name || '', c = x.clsName || '', d = !!c && nm.startsWith(c + ' · '); return { t: d ? nm.slice(c.length + 3) : nm, ty: c, ln: d ? local(x.qname || qname(x.iri || '')) : '' }; }
function nmHtml(x, cl) { const d = disp(x); return `<span class="${cl}">${esc(d.t)}</span>${d.ln ? `<span class="gv-ln mono">${esc(d.ln)}</span>` : ''}${d.ty ? `<span class="gv-ty">${esc(d.ty)}</span>` : ''}`; }
function ringText(x, right) { const d = disp(x), t = d.t.length > 22 ? d.t.slice(0, 21) + '…' : d.t, ty = d.ty ? `<tspan class="ty">${esc(d.ty.length > 16 ? d.ty.slice(0, 15) + '…' : d.ty)}</tspan>` : ''; return right ? `${esc(t)}${ty ? ' ' + ty : ''}` : `${ty ? ty + ' ' : ''}${esc(t)}`; }

function clsMap() { return V.cmap || (V.cmap = readJ(CKEY) || {}); }
function clsIdx(u) {
  if (!u) return -1;
  const m = clsMap();
  if (m[u] == null) { m[u] = Object.keys(m).length; writeJ(CKEY, m); }
  return m[u];
}
function look(u) {
  const i = clsIdx(u);
  if (i < 0) return { color: '--faint', shape: 'circle' };
  return { color: PAL[i % PAL.length], shape: SHAPES[i % SHAPES.length] };
}
function swatch(u, cls) {
  const l = look(u);
  return `<i class="gv-sw ${l.shape}${cls ? ' ' + cls : ''}" style="--c:var(${l.color})"></i>`;
}

const DEF = { mode: 'a', focus: null, sel: null, hops: 1, dir: 'both', pred: {}, cls: {}, gr: {}, trail: [], exp: [], more: {}, cols: [], hidden: [], sort: 'deg' };
function loadS() { return Object.assign({}, DEF, readJ(KEY) || {}); }
function save() { writeJ(KEY, V.S); }

function put(k, fn) {
  if (!V.cache.has(k)) {
    const ac = V.ac;
    V.pend.set(k, ac);
    const p = fn().catch((e) => { if (V.cache.get(k) === p) V.cache.delete(k); throw e; });
    p.then(() => {}, () => {}).then(() => { if (V.pend.get(k) === ac) V.pend.delete(k); });
    V.cache.set(k, p);
  }
  return V.cache.get(k);
}
function memo(key, fn) { return put(key + '|' + (ver() || '') + '|' + JSON.stringify([V.S.cls, V.S.gr]), fn); }
function memo0(key, fn) { return put(key + '|' + (ver() || ''), fn); }
function newGen() {
  const old = V.ac;
  for (const [k, ac] of V.pend) if (ac === old) { V.pend.delete(k); V.cache.delete(k); }
  V.ac = new AbortController();
  if (old) old.abort();
  return V.ac;
}
function track(p) {
  V.busy++;
  busyUi();
  const end = () => { V.busy--; busyUi(); };
  p.then(end, end);
  return p;
}
function busyUi() {
  const el = V.el && V.el.querySelector('#gvbusy');
  if (!el) return;
  const on = V.busy > 0;
  el.classList.toggle('on', on);
  V.el.querySelector('.gv').setAttribute('aria-busy', String(on));
}

const offCls = () => Object.keys(V.S.cls).filter((k) => V.S.cls[k] === false);
const offGr = () => Object.keys(V.S.gr).filter((k) => V.S.gr[k] === false);
const filtered = () => offCls().length > 0 || offGr().length > 0;

function gq(path, params, signal) {
  const u = new URLSearchParams();
  for (const [k, v] of Object.entries(params || {})) {
    if (v == null || v === '') continue;
    if (Array.isArray(v)) v.forEach((x) => u.append(k, x)); else u.set(k, String(v));
  }
  const v = ver();
  if (v) u.set('version', v);
  return track(C.api('/api/graph/' + path + '?' + u, { signal: signal || (V.ac ? V.ac.signal : undefined) }));
}

function shapeNode(r) {
  const u = r.iri;
  const cls = [], props = [];
  let sub = '';
  for (const { p, o } of r.props || []) {
    if (p.iri === TYPE) { if (o.kind === 'iri') cls.push({ iri: o.iri, name: nameOf(o) }); continue; }
    if (p.iri === RDFS + 'label') continue;
    if (p.iri === RDFS + 'comment' && !sub && String(o.value).length <= 60) sub = o.value;
    props.push([p.qname || qname(p.iri), o.value]);
  }
  const groups = (r.groups || []).map((g) => ({ key: g.dir + ' ' + g.p.iri, p: g.p.iri, pq: g.p.qname || qname(g.p.iri), dir: g.dir, n: g.n, cls: g.cls ? g.cls.iri : null, clsName: g.cls ? nameOf(g.cls) : '' }));
  const gl = new Map(V.graphs.map((g) => [g.iri, g]));
  const gkey = (i, k) => k || (gl.get(i) || {}).key || local(i);
  const graphs = (r.graphs || []).map((g) => ({ iri: g.iri, key: gkey(g.iri, g.key), n: g.n }));
  const classes = (r.classes || []).map((c) => ({ iri: c.c.iri, name: nameOf(c.c), n: c.n }));
  cls.forEach((c) => clsIdx(c.iri));
  classes.forEach((c) => clsIdx(c.iri));
  return {
    iri: u, name: r.label || local(qname(u)), label: r.label, qname: qname(u), clsName: cls[0] ? cls[0].name : '', sub, cls, props, groups, graphs, classes,
    home: r.home ? gkey(r.home, r.home_key) : '', total: groups.reduce((a, g) => a + g.n, 0), hop1: r.hop1 || 0, capped: !!r.capped, uses: !!r.uses,
  };
}

function pathInfo(u, ex) {
  if (!ex || !ex.length) return info(u);
  return memo0('pinfo ' + u + ' ' + ex.slice().sort().join(' '), async () => shapeNode(await gq('node', { iri: u, ex })));
}

function info(u) {
  return memo0('info ' + u, async () => shapeNode(await gq('node', { iri: u })));
}

function hopCount(u, h) {
  return memo0('hop ' + h + ' ' + u, async () => {
    if (h === 1) { const f = await info(u); return { n: f.hop1, capped: f.capped }; }
    const [r, f] = await Promise.all([gq('reach', { iri: u, hops: h }), info(u)]);
    return { n: Math.max(r.n, f.hop1), capped: !!r.capped || f.capped };
  });
}

function rowNode(c, cls, extra) {
  return Object.assign({ iri: c.iri, name: nameOf(c), qname: c.qname || qname(c.iri), cls: cls ? cls.iri : null, clsName: cls ? nameOf(cls) : '' }, extra || {});
}

function nb(u, g, off, size, opt = {}) {
  const text = (opt.text || '').toLowerCase();
  const sort = g.n > BIG ? 'name' : (opt.sort || 'deg');
  const ex = opt.excl || [];
  return memo(`nb ${u} ${g.key} ${off} ${size} ${sort} ${text} ${ex.join(' ')}`, async () => {
    const r = await gq('nb', { iri: u, p: g.p, dir: g.dir, off, size, sort, text, ex, cls_off: offCls(), gr_off: offGr() });
    const rows = (r.rows || []).map((row) => rowNode(row.x, row.cls, { deg: row.deg != null ? +row.deg : null, key: g.key, pq: g.pq, dir: g.dir }));
    return { rows, total: filtered() || text ? r.total : g.n, sort };
  });
}

function nb2(u, limit, ex) {
  const off = Object.entries(V.S.pred).filter(([, v]) => v === 'off').map(([k]) => k.slice(k.indexOf(' ') + 1));
  const d = V.S.dir;
  return memo(`nb2 ${u} ${limit} ${d} ${off.join(' ')} ${(ex || []).join(' ')}`, async () => {
    const r = await gq('nb', { iri: u, dir: d, size: limit, ex: ex || [], pred_off: off, cls_off: offCls(), gr_off: offGr() });
    return (r.rows || []).map((row) => rowNode(row.x, row.cls, { key: row.dir + ' ' + row.p.iri, pq: row.p.qname || qname(row.p.iri), dir: row.dir }));
  });
}

function uses(u, page, text) { return memo0(`uses ${u} ${page} ${text}`, () => gq('uses', { iri: u, off: page * UPAGE, size: UPAGE, text })); }
function uvState(u) { if (!V.uv || V.uv.iri !== u) V.uv = { iri: u, page: 0, text: '' }; return V.uv; }
function valHtml(o) {
  if (!o) return '';
  if (o.kind === 'iri') return `<button class="gv-uo iri" data-upick="${esc(o.iri)}" title="${esc(o.qname || o.iri)}">${esc(nameOf(o))}</button>`;
  const dt = o.dt_short && o.dt_short !== 'xsd:string' ? o.dt_short : o.lang ? '@' + o.lang : '';
  return `<span class="gv-uo">${esc(o.value)}</span>${dt ? `<span class="gv-ty">${esc(dt)}</span>` : ''}`;
}
function usesRows(r) {
  if (r.err) return `<div class="wb-err mono">${esc(r.err)}</div>`;
  return r.rows.map((x) => {
    const sj = x.s && x.s.kind === 'iri' ? rowNode(x.s, x.cls) : null;
    const left = sj ? `<button class="gv-us" data-upick="${esc(sj.iri)}" title="${esc(sj.qname)}">${swatch(sj.cls)}${nmHtml(sj, x.s.label ? 'nm' : 'nm mono')}</button>` : `<span class="gv-us mono">${esc(x.s ? x.s.value : '')}</span>`;
    return `<div class="gv-uv">${left}<div class="gv-uw">${valHtml(x.o)}</div></div>`;
  }).join('') || '<div class="wb-none">0</div>';
}
function usesFoot(r, st) {
  if (r.err) return '<div class="gv-uf" data-uf></div>';
  const a = r.n ? st.page * UPAGE + 1 : 0, b = Math.min(r.n, st.page * UPAGE + r.rows.length);
  return `<div class="gv-uf" data-uf><span class="mono">${a ? n(a) + '–' + n(b) : 0} of ${n(r.n)}${r.capped ? '+' : ''}</span><span class="gv-pgs"><button class="wb-pg step" data-upg="${st.page - 1}" ${st.page <= 0 ? 'disabled' : ''} aria-label="Previous page">‹</button><button class="wb-pg step" data-upg="${st.page + 1}" ${b >= r.n ? 'disabled' : ''} aria-label="Next page">›</button></span></div>`;
}
const usesCount = (r) => r.err ? '' : n(r.n) + (r.capped ? '+' : '');
function usesHtml(u, r) {
  const st = uvState(u);
  return `<div class="gv-dsec gv-uses" data-uses="${esc(u)}"><div class="gv-sh"><span>Values</span><span class="mono" data-un>${usesCount(r)}</span></div><label class="gv-cf">${IC.search(12)}<input placeholder="Filter" data-ufilter value="${esc(st.text)}" autocomplete="off" spellcheck="false" aria-label="Filter values"></label><div class="gv-ul" data-ul>${usesRows(r)}</div>${usesFoot(r, st)}</div>`;
}
async function refreshUses(sec, u) {
  const st = uvState(u), my = (V.useq = (V.useq || 0) + 1);
  sec.dataset.pend = '1';
  const r = await uses(u, st.page, st.text).catch((e) => ({ err: e.message || String(e) }));
  if (my !== V.useq) return;
  delete sec.dataset.pend;
  if (!sec.isConnected) return;
  sec.querySelector('[data-un]').textContent = usesCount(r);
  sec.querySelector('[data-ul]').innerHTML = usesRows(r);
  sec.querySelector('[data-uf]').outerHTML = usesFoot(r, st);
  done();
}
function bindUses(sec, u) {
  sec.addEventListener('click', (e) => {
    const pk = e.target.closest('[data-upick]');
    if (pk) { setFocus(pk.dataset.upick); return; }
    const pg = e.target.closest('[data-upg]');
    if (pg && !pg.disabled) { uvState(u).page = +pg.dataset.upg; refreshUses(sec, u); }
  });
  const inp = sec.querySelector('[data-ufilter]');
  let t = null;
  inp.addEventListener('input', () => { clearTimeout(t); sec.dataset.pend = '1'; t = setTimeout(() => { const st = uvState(u); st.text = inp.value.trim(); st.page = 0; refreshUses(sec, u); }, 200); });
}

function widths() { return V.w || (V.w = Object.assign({ c: {}, p: null }, readJ(WKEY) || {})); }
const pMax = () => Math.max(RZ.p[0], Math.min(RZ.p[1], Math.round(innerWidth * 0.6)));
const clampW = (k, x) => Math.max(RZ[k][0], Math.min(k === 'p' ? pMax() : RZ[k][1], Math.round(x)));
function applyW() {
  const g = V.el.querySelector('.gv');
  if (!g) return;
  const w = widths();
  if (w.p) g.style.setProperty('--gvpw', clampW('p', w.p) + 'px'); else g.style.removeProperty('--gvpw');
}
function colW(i) { const w = widths().c[i]; return w && !narrow() ? ` style="width:${clampW('c', w)}px"` : ''; }
function rzHtml(k, i) { return `<div class="gv-rz${k === 'c' ? ' gv-rzc' : ' gv-rzp'}" data-rz="${k}"${i != null ? ` data-ri="${i}"` : ''} role="separator" aria-orientation="vertical" aria-label="${k === 'c' ? 'Resize column' : 'Resize panel'}" tabindex="0"></div>`; }
function rzTarget(h) { return h.dataset.rz === 'c' ? h.closest('.gv-col') : $('#gvpanel'); }
function setW(h, px, persist) {
  const w = widths();
  if (h.dataset.rz === 'c') { w.c[h.dataset.ri] = px; rzTarget(h).style.width = px + 'px'; } else { w.p = px; applyW(); }
  if (persist) writeJ(WKEY, w);
}
function bindResize() {
  V.el.addEventListener('pointerdown', (e) => {
    const h = e.target.closest('[data-rz]');
    if (!h || e.button !== 0) return;
    e.preventDefault();
    const k = h.dataset.rz, x0 = e.clientX, w0 = rzTarget(h).getBoundingClientRect().width;
    h.setPointerCapture(e.pointerId);
    h.classList.add('on');
    document.body.classList.add('gv-rzing');
    const mv = (ev) => setW(h, clampW(k, k === 'c' ? w0 + ev.clientX - x0 : w0 - (ev.clientX - x0)), false);
    const up = () => { h.removeEventListener('pointermove', mv); h.removeEventListener('pointerup', up); h.removeEventListener('pointercancel', up); h.classList.remove('on'); document.body.classList.remove('gv-rzing'); writeJ(WKEY, widths()); };
    h.addEventListener('pointermove', mv);
    h.addEventListener('pointerup', up);
    h.addEventListener('pointercancel', up);
  });
  V.el.addEventListener('keydown', (e) => {
    const h = e.target.closest && e.target.closest('[data-rz]');
    if (!h || (e.key !== 'ArrowLeft' && e.key !== 'ArrowRight')) return;
    e.preventDefault();
    const d = (e.key === 'ArrowRight' ? 24 : -24) * (h.dataset.rz === 'c' ? 1 : -1);
    setW(h, clampW(h.dataset.rz, rzTarget(h).getBoundingClientRect().width + d), true);
  });
  V.el.addEventListener('dblclick', (e) => {
    const h = e.target.closest('[data-rz]');
    if (!h) return;
    const w = widths();
    if (h.dataset.rz === 'c') { delete w.c[h.dataset.ri]; rzTarget(h).style.width = ''; } else { w.p = null; applyW(); }
    writeJ(WKEY, w);
  });
}

const settled = (ps, fb) => Promise.allSettled(ps).then((rs) => rs.map((r, i) => r.status === 'fulfilled' ? r.value : fb(i, r.reason)));

function gstate(g) {
  if (V.S.dir !== 'both' && g.dir !== V.S.dir) return 'off';
  return V.S.pred[g.key] || (g.n > DENSE ? 'count' : 'show');
}

async function model() {
  const S = V.S;
  const f = await info(S.focus);
  V.hops[S.focus + ' 1'] = { n: f.hop1, capped: f.capped };
  const cap = S.mode === 'b' ? CAP_B : CAP_A;
  const hidden = new Set(S.hidden);
  const groups = f.groups.map((g) => Object.assign({}, g, { state: gstate(g) }));
  const vis = groups.filter((g) => g.state !== 'off');
  const lists = await settled(vis.map((g) => g.state === 'show' ? nb(S.focus, g, 0, Math.min(g.n, S.more[g.key] || cap), { sort: 'deg' }) : (filtered() ? nb(S.focus, g, 0, 1) : Promise.resolve({ rows: [], total: g.n }))), (i) => ({ rows: [], total: vis[i].n, failed: true }));
  const nodes = new Map();
  const edges = [];
  nodes.set(S.focus, { iri: S.focus, name: f.name, qname: f.qname, cls: f.cls[0] ? f.cls[0].iri : null, clsName: f.cls[0] ? f.cls[0].name : '', hop: 0 });
  vis.forEach((g, i) => {
    g.total = lists[i].total;
    g.nodes = [];
    for (const r of lists[i].rows) {
      if (hidden.has(r.iri) || r.iri === S.focus) continue;
      if (!nodes.has(r.iri)) { nodes.set(r.iri, Object.assign({ hop: 1, parent: S.focus }, r)); g.nodes.push(nodes.get(r.iri)); }
      edges.push({ s: g.dir === 'out' ? S.focus : r.iri, t: g.dir === 'out' ? r.iri : S.focus, key: g.key, pq: g.pq });
    }
    if (lists[i].failed) g.state = 'count';
    g.rest = g.state === 'show' ? Math.max(0, g.total - lists[i].rows.length) : g.total;
  });
  const extra = [];
  const anc = (u) => { const a = []; let x = u; while (x && !a.includes(x)) { a.push(x); const nd = nodes.get(x); x = nd && nd.parent; } return a; };
  const addKids = (parent, rows, hop, key) => {
    const kids = [];
    const up = anc(parent);
    for (const r of rows) {
      if (hidden.has(r.iri) || up.includes(r.iri)) continue;
      const fresh = !nodes.has(r.iri);
      if (fresh) { nodes.set(r.iri, Object.assign({ hop, parent }, r)); kids.push(nodes.get(r.iri)); }
      edges.push({ s: r.dir === 'out' ? parent : r.iri, t: r.dir === 'out' ? r.iri : parent, key: r.key, pq: r.pq, hop });
    }
    extra.push({ parent, hop, key, nodes: kids, rows });
  };
  if (S.hops >= 2) {
    const h1 = [...nodes.values()].filter((x) => x.hop === 1).slice(0, 16);
    const res = await settled(h1.map((x) => nb2(x.iri, 6, anc(x.iri))), () => []);
    h1.forEach((x, i) => addKids(x.iri, res[i], 2));
    if (S.hops >= 3) {
      const h2 = [...nodes.values()].filter((x) => x.hop === 2).slice(0, 16);
      const r3 = await settled(h2.map((x) => nb2(x.iri, 3, anc(x.iri))), () => []);
      h2.forEach((x, i) => addKids(x.iri, r3[i], 3));
    }
  }
  let pend = S.exp.filter((e) => e.iri !== S.focus);
  for (;;) {
    const exps = pend.filter((e) => nodes.has(e.iri));
    if (!exps.length) break;
    pend = pend.filter((e) => !exps.includes(e));
    const er = await settled(exps.map(async (e) => {
      const ex = anc(e.iri);
      const fi = await pathInfo(e.iri, ex);
      if (!e.key) {
        const gs = fi.groups.filter((g) => gstate(g) !== 'off');
        const per = Math.max(2, Math.ceil(12 / Math.max(1, gs.length)));
        const rs = await settled(gs.map((g) => nb(e.iri, g, 0, Math.min(g.n, per), { sort: 'deg', excl: ex })), () => ({ rows: [] }));
        return rs.flatMap((r, i) => r.rows.map((x) => Object.assign({ key: gs[i].key, pq: gs[i].pq, dir: gs[i].dir }, x)));
      }
      const g = fi.groups.find((x) => x.key === e.key);
      return g ? (await nb(e.iri, g, 0, Math.min(g.n, 12), { sort: 'deg', excl: ex })).rows : [];
    }), () => []);
    exps.forEach((e, i) => addKids(e.iri, er[i], (nodes.get(e.iri).hop || 1) + 1, e.key || null));
  }
  return { f, groups, vis, nodes, edges, extra };
}

function shellHtml() {
  const inst = C.inst || {};
  return `<div class="wb gv" data-mode="${V.S.mode}">
  <header class="wb-top gv-top">
    <div class="wb-tl">
      <h1 class="wb-title"><svg width="24" height="24" viewBox="0 0 24 24" aria-hidden="true"><rect x="2" y="2" width="9" height="9" rx="2" style="fill:var(--accent)"/><rect x="13" y="2" width="9" height="9" rx="2" fill="none" style="stroke:var(--accent)" stroke-width="2"/><rect x="2" y="13" width="9" height="9" rx="2" fill="none" style="stroke:var(--accent)" stroke-width="2"/><rect x="13" y="13" width="9" height="9" rx="2" style="fill:var(--accent)"/></svg><span>Graph</span></h1>
      <button class="wb-ds" id="gvds" type="button"><i class="wb-dot"></i><span class="id mono">${esc(inst.server || inst.name || '')}</span><span class="at mono" id="gvat"></span></button>
      <span class="wb-stats mono" id="gvstats"></span>
    </div>
    <div class="wb-tr">
      <div class="gv-modes" role="tablist" aria-label="Layout">${MODES.map(([k, l]) => `<button type="button" role="tab" data-mode="${k}" aria-label="${l}" title="${l}">${IC[k]}<span>${l}</span></button>`).join('')}</div>
      <button class="wb-primary" id="gvnew" type="button">New query</button>
    </div>
  </header>
  <div class="gv-body" id="gvbody"></div>
  <div class="gv-busy" id="gvbusy" role="status" aria-label="Loading"><i class="gv-spin"></i><span>Loading</span></div>
</div>`;
}

function mount(el, ctx) {
  C = ctx;
  const p = new URLSearchParams(location.search);
  V = { el, S: loadS(), cache: new Map(), pend: new Map(), ac: new AbortController(), busy: 0, graphs: [], seq: 0, gq: null, hops: {}, menu: null };
  const want = p.get('iri') || p.get('focus');
  if (want) { const w = wbState(), pv = /^\d+$/.test(p.get('v') || '') ? +p.get('v') : null; if ((w.ver || null) !== pv) { w.ver = pv; writeJ(WBKEY, w); } }
  if (p.get('mode') && MODES.some((m) => m[0] === p.get('mode'))) V.S.mode = p.get('mode');
  if (want && want !== V.S.focus) setFocus(want, true);
  if (want && p.has('sel')) { V.S.sel = want; save(); }
  el.innerHTML = shellHtml();
  document.title = 'Quadra · Graph';
  applyW();
  bindResize();
  bindTop();
  return start();
}

async function start() {
  const mine = V;
  C.api('/api/graphs').then((g) => {
    if (V !== mine) return;
    V.graphs = g.items || [];
    const t = V.graphs.reduce((a, x) => a + (x.triples || 0), 0);
    const st = $('#gvstats');
    if (st) st.textContent = `${n(t)} triples · ${n(V.graphs.length)} graphs`;
    $$('[data-gtot]').forEach((e) => { e.textContent = n(V.graphs.length); });
  }, () => {});
  $('#gvat').textContent = '@ ' + (ver() ? 'v' + ver() : 'v' + C.head);
  if (!V.S.focus) {
    try {
      const r = await gq('node', {});
      if (r.iri) {
        V.cache.set('info ' + r.iri + '|' + (ver() || ''), Promise.resolve(shapeNode(r)));
        setFocus(r.iri, true);
      }
    } catch (_) {}
  }
  await render();
}

function bindTop() {
  $('#gvnew').addEventListener('click', () => toWorkbench('', 'SELECT ?s ?p ?o\nWHERE {\n  ?s ?p ?o .\n}\nLIMIT 100'));
  $('.gv-modes').addEventListener('click', (e) => { const b = e.target.closest('[data-mode]'); if (b) setMode(b.dataset.mode); });
  $('#gvds').addEventListener('click', (e) => { e.stopPropagation(); versionMenu(e.currentTarget); });
  modeTabs();
  if (!window.__gvBound) {
    window.__gvBound = true;
    document.addEventListener('quadra:theme', () => { if (V && V.qg && document.body.contains(V.el.querySelector('.gv'))) V.qg.draw(); });
    document.addEventListener('keydown', (e) => {
      if (!V || !document.body.contains(V.el.querySelector('.gv'))) return;
      if (e.key === '/' && !/INPUT|TEXTAREA|SELECT/.test(document.activeElement.tagName)) {
        const i = V.el.querySelector('.gv-search input');
        if (i) { e.preventDefault(); i.focus(); }
      }
      if (e.key === 'Escape') { closeMenu(); const r = V.el.querySelector('.gv-res.drop'); if (r) r.classList.add('hidden'); }
    });
    document.addEventListener('click', (e) => {
      if (!V || !V.menu || V.menu.contains(e.target)) return;
      closeMenu();
    });
    window.addEventListener('resize', () => { if (V && V.el.querySelector('.gv') && V.lastW !== innerWidth) { V.lastW = innerWidth; render(); } });
  }
  V.lastW = innerWidth;
}

function closeMenu() { if (V && V.menu) { V.menu.remove(); V.menu = null; } }

async function versionMenu(anchor) {
  if (V.menu) return closeMenu();
  const m = document.createElement('div');
  m.className = 'wb-menu ver';
  m.innerHTML = '<div class="wb-ml" data-vl></div>';
  document.body.appendChild(m);
  const r = anchor.getBoundingClientRect();
  m.style.left = Math.min(r.left, innerWidth - m.offsetWidth - 8) + 'px';
  m.style.top = r.bottom + 6 + 'px';
  V.menu = m;
  let items = [];
  try { items = (await track(C.api('/api/versions?size=50'))).items || []; } catch (_) {}
  const cur = ver();
  m.querySelector('[data-vl]').innerHTML = [`<button data-ver="" class="${!cur ? 'on' : ''}"><span class="mono">Latest</span><span class="wb-ms mono">v${C.head}</span></button>`]
    .concat(items.map((v) => `<button data-ver="${v.version}" class="${+cur === v.version ? 'on' : ''}"><span class="mono">v${v.version}</span><span class="t">${esc(v.title || '')}</span></button>`)).join('');
  m.addEventListener('click', (e) => {
    e.stopPropagation();
    const b = e.target.closest('[data-ver]');
    if (!b) return;
    const w = wbState();
    w.ver = b.dataset.ver ? +b.dataset.ver : null;
    writeJ(WBKEY, w);
    closeMenu();
    $('#gvat').textContent = '@ ' + (w.ver ? 'v' + w.ver : 'v' + C.head);
    syncUrl();
    V.cache.clear();
    render();
  });
}

function modeTabs() {
  $$('.gv-modes [data-mode]').forEach((b) => { const on = b.dataset.mode === V.S.mode; b.classList.toggle('on', on); b.setAttribute('aria-selected', String(on)); });
  $('.gv').dataset.mode = V.S.mode;
}
function setMode(m) {
  if (m === V.S.mode) return;
  if (V.qg) { V.view = V.qg.view(); }
  V.S.mode = m;
  save();
  modeTabs();
  render();
}

function setFocus(u, quiet) {
  const S = V.S;
  if (S.focus && S.focus !== u) { S.trail = S.trail.filter((x) => x !== u && x !== S.focus).concat([S.focus]).slice(-6); }
  S.focus = u;
  S.sel = null;
  S.exp = [];
  S.more = {};
  S.cols = [{ iri: u }];
  V.view = null;
  V.bview = null;
  save();
  syncUrl();
  if (!quiet) render();
}
function syncUrl() {
  if (!V.S.focus) return;
  const url = '/graph?' + new URLSearchParams(Object.assign({ iri: V.S.focus }, ver() ? { v: ver() } : {}));
  if (location.pathname + location.search !== url) history.replaceState({}, '', url);
}
function select(u) {
  V.S.sel = u;
  save();
  if (V.qg && V.S.mode === 'a') V.qg.select(u);
  if (V.S.mode === 'b') $$('.gv-ring [data-id]').forEach((g) => g.classList.toggle('sel', g.dataset.id === u));
  drawPanel().then(done, done);
}
function expand(u, key) {
  const S = V.S;
  if (S.mode === 'c') {
    const open = S.cols.some((c) => c.iri === u && !c.key);
    if (!key && open) { pathInfo(u, colEx(u)).then((f) => { if (f.groups[0]) openCol(u, f.groups[0].key); }); return; }
    openCol(u, key);
    return;
  }
  const i = S.exp.findIndex((e) => e.iri === u && (e.key || null) === (key || null));
  if (i >= 0) S.exp.splice(i, 1); else S.exp.push({ iri: u, key: key || null });
  save();
  render();
}
function isExp(u, key) { return V.S.exp.some((e) => e.iri === u && (e.key || null) === (key || null)); }
function more(g) {
  const S = V.S;
  if (g.n <= MORE_MAX) {
    S.pred[g.key] = 'show';
    S.more[g.key] = g.n;
    save();
    render();
    return;
  }
  S.cols = [{ iri: S.focus }, { iri: S.focus, key: g.key, page: 0 }];
  S.mode = 'c';
  save();
  modeTabs();
  render();
}

function nodeQuery(u) {
  const v = iri(u);
  return `SELECT ?subject ?predicate ?object\nWHERE {\n  { VALUES ?subject { ${v} } ?subject ?predicate ?object }\n  UNION\n  { VALUES ?object { ${v} } ?subject ?predicate ?object }\n}\nORDER BY ?predicate ?subject ?object`;
}
function toWorkbench(name, text, node) {
  const w = wbState();
  const tabs = Array.isArray(w.tabs) ? w.tabs : [];
  let k = tabs.length + 1;
  while (tabs.some((t) => t.name === 'Query ' + k)) k++;
  const nm = name || 'Query ' + k;
  const ex = tabs.find((t) => t.name === nm);
  const id = ex ? ex.id : Math.random().toString(36).slice(2, 10);
  if (ex) { ex.text = text; ex.ran = !!name; if (node) ex.node = node; } else tabs.push({ id, name: nm, text, ran: !!name, node: node || undefined });
  w.tabs = tabs;
  w.active = id;
  writeJ(WBKEY, w);
  C.go('/');
}
function queryNode(u) { toWorkbench('Node ' + qname(u), nodeQuery(u), u); }

function sheetPad() {
  const box = V.el.querySelector('.gv-a, .gv-b');
  if (!box) return;
  let h = 0;
  if (narrow()) for (const el of box.querySelectorAll('.gv-sht')) if (!el.hidden && !el.classList.contains('hidden') && el.offsetParent !== null) h = Math.max(h, el.offsetHeight);
  const was = box.style.getPropertyValue('--sh');
  box.style.setProperty('--sh', h + 'px');
  if (was !== h + 'px' && V.S.mode === 'b' && V.ring && !V.bview) V.ring.fit();
}

function done() {
  sheetPad();
  V.seq++;
  window.__gv = snapshot();
  C.ready('gv');
}
function snapshot() {
  const S = V.S;
  const m = V.model;
  return {
    mode: S.mode, focus: S.focus, sel: S.sel, hops: S.hops, dir: S.dir, pred: Object.assign({}, S.pred), cls: Object.assign({}, S.cls), gr: Object.assign({}, S.gr), exp: S.exp.slice(), cols: S.cols.map((c) => Object.assign({}, c)),
    drawn: m ? [...m.nodes.keys()] : [], groups: m ? m.groups.map((g) => ({ key: g.key, pq: g.pq, n: g.n, state: g.state, shown: g.nodes ? g.nodes.length : 0, rest: g.rest })) : [],
    seq: V.seq,
  };
}

async function render() {
  const S = V.S;
  const body = $('#gvbody');
  if (!body) return;
  const my = (V.rseq = (V.rseq || 0) + 1);
  newGen();
  if (!S.focus) {
    const E = { iri: null, name: '', qname: '', sub: '', cls: [], props: [], groups: [], graphs: [], classes: [], total: 0, home: '' };
    V.model = { f: E, groups: [], vis: [], nodes: new Map(), edges: [], extra: [] };
    V.drawn = 0;
    V.qg = null;
    body.innerHTML = layoutHtml();
    bindLayout();
    if (S.mode === 'a') countText();
    else if (S.mode === 'b') { $('#gvstage').querySelectorAll('svg').forEach((x) => x.remove()); $('#gvstage').insertAdjacentHTML('afterbegin', '<svg class="gv-ring"><g class="vp"><circle class="gv-r2" r="310"/><circle class="gv-r1" r="190"/></g></svg>'); V.ring = ringPan($('#gvstage').querySelector('svg'), 400); countText(); }
    else { $('#gvcols').innerHTML = ''; }
    if (S.mode !== 'c') drawRail(V.model);
    $$('[data-hn]').forEach((x) => { x.textContent = '0'; });
    if (V.spend) V.spend.then(done); else done();
    return;
  }
  body.classList.add('loading');
  let panel = null;
  try {
    if (S.mode === 'c') {
      V.model = null;
      const cols = await colData();
      if (my !== V.rseq) return;
      body.innerHTML = layoutHtml();
      bindLayout();
      drawCols(cols);
    } else {
      const m = await model();
      if (my !== V.rseq) return;
      V.model = m;
      body.innerHTML = layoutHtml();
      bindLayout();
      if (S.mode === 'a') drawA(m); else drawB(m);
      drawRail(m);
    }
    if (my !== V.rseq) return;
    panel = drawPanel();
    hopChips();
  } catch (e) {
    if (my !== V.rseq) return;
    body.innerHTML = `<div class="wb-err mono gv-fail">${esc(e.message || String(e))}</div>`;
  } finally {
    if (my === V.rseq) {
      body.classList.remove('loading');
      const wait = [panel, V.spend].filter(Boolean);
      if (wait.length) Promise.all(wait).then(() => { if (my === V.rseq) done(); }); else done();
    }
  }
}

const narrow = () => innerWidth < 820;

function searchHtml(inline) {
  return `<div class="gv-sbox${inline ? ' inline' : ''}"><label class="gv-search">${IC.search()}<input placeholder="Search nodes" autocomplete="off" spellcheck="false" aria-label="Search nodes" value="${esc(V.sq || '')}"><span class="wb-kbd mono">/</span></label><div class="gv-res${inline ? '' : ' drop'} hidden" role="listbox"></div></div>`;
}

function crumbs() {
  const S = V.S;
  if (!S.focus) return '<div class="gv-crumbs"></div>';
  const t = S.trail.slice(-2);
  const parts = t.map((u) => `<button class="gv-cr" data-go="${esc(u)}">${esc(V.names[u] || local(qname(u)))}</button>`);
  parts.push(`<span class="gv-cr on">${esc(V.names[S.focus] || local(qname(S.focus)))}</span>`);
  if (S.mode === 'b' && S.sel && S.sel !== S.focus) parts.push(`<span class="gv-cr sel mono">${esc(V.names[S.sel] || local(qname(S.sel)))}</span>`);
  return `<div class="gv-crumbs">${parts.join('<span class="gv-csep">›</span>')}</div>`;
}

function layoutHtml() {
  const S = V.S;
  V.names = V.names || {};
  if (V.model) for (const [k, x] of V.model.nodes) V.names[k] = x.name;
  const nw = narrow();
  if (S.mode === 'a') {
    return `<div class="gv-a">
      ${nw ? `<div class="gv-ntop">${searchHtml(false)}<div class="gv-fchips" id="gvfchips"></div></div>` : `<aside class="gv-rail wb-panel"><div class="gv-rs">${searchHtml(true)}</div><div class="gv-rf" id="gvrail"></div></aside>`}
      <section class="gv-canvas${nw ? '' : ' wb-panel'}">
        ${nw ? '' : `<div class="gv-ch">${crumbs()}<div class="gv-chr"><span class="gv-cnt mono" id="gvcnt"></span><div class="gv-zoom"><button data-z="out" aria-label="Zoom out">−</button><button data-z="fit">Fit</button><button data-z="in" aria-label="Zoom in">+</button></div></div></div>`}
        <div class="gv-stage" id="gvstage">${nw ? '<span class="gv-cnt float mono" id="gvcnt"></span><div class="gv-zoom v"><button data-z="in" aria-label="Zoom in">+</button><button data-z="out" aria-label="Zoom out">−</button></div>' : ''}</div>
      </section>
      ${nw ? '' : rzHtml('p')}<aside class="gv-panel${nw ? ' gv-sht' : ' wb-panel'}" id="gvpanel" hidden></aside>
      <div class="gv-sheet hidden" id="gvsheet"></div>
    </div>`;
  }
  if (S.mode === 'b') {
    return `<div class="gv-b${nw ? '' : ' wb-panel'}">
      <div class="gv-stage" id="gvstage">${nw ? '<span class="gv-cnt float mono" id="gvcnt"></span>' : ''}</div>
      <div class="gv-card gv-bs">${searchHtml(false)}${nw ? '' : crumbs()}<div class="gv-hops" id="gvhops">${[1, 2, 3].map((h) => `<button data-hop="${h}" class="${S.hops === h ? 'on' : ''}"><span>${h === 1 ? '1 hop' : nw ? h : h + ' hops'}</span><b class="mono" data-hn="${h}">${hopText(h)}</b></button>`).join('')}</div></div>
      <div class="gv-card gv-sectors${nw ? ' gv-sht' : ''}" id="gvrail"></div>
      ${nw ? '<aside class="gv-card gv-panel gv-sht" id="gvpanel" hidden></aside>' : `<div class="gv-pw">${rzHtml('p')}<aside class="gv-card gv-panel" id="gvpanel" hidden></aside></div>`}
      ${nw ? '' : '<div class="gv-card gv-zbar"><span class="mono" id="gvcnt"></span><div class="gv-zoom"><button data-z="out" aria-label="Zoom out">−</button><button data-z="fit">Fit</button><button data-z="in" aria-label="Zoom in">+</button></div></div>'}
    </div>`;
  }
  return `<div class="gv-c">
    <div class="gv-strip">${nw ? '' : searchHtml(false)}<div class="gv-path" id="gvpath"></div>${nw ? '' : '<div class="gv-sa"><button class="gv-btn" id="gvsave" type="button">Save path</button><button class="gv-btn" id="gvsparql" type="button">As SPARQL</button></div>'}</div>
    <div class="gv-cbody">
      <section class="gv-cols${nw ? '' : ' wb-panel'}" id="gvcols"></section>
      ${nw ? '' : rzHtml('p')}<aside class="gv-panel${nw ? ' hidden' : ' wb-panel'}" id="gvpanel" hidden></aside>
    </div>
  </div>`;
}

function bindLayout() {
  V.spend = null;
  const box = $('.gv-sbox');
  if (box) bindSearch(box);
  $$('.gv-zoom [data-z]').forEach((b) => b.addEventListener('click', () => zoom(b.dataset.z)));
  $$('[data-go]').forEach((b) => b.addEventListener('click', () => setFocus(b.dataset.go)));
  const hops = $('#gvhops');
  if (hops) hops.addEventListener('click', (e) => { const b = e.target.closest('[data-hop]'); if (b) setHops(+b.dataset.hop); });
  const sv = $('#gvsave'), sq = $('#gvsparql');
  if (sv) sv.addEventListener('click', savePath);
  if (sq) sq.addEventListener('click', () => toWorkbench('Path from ' + local(qname(V.S.focus)), pathQuery()));
}

function setHops(h) { V.S.hops = h; save(); render(); }

function zoom(z) {
  if (V.S.mode === 'a' && V.qg) { if (z === 'fit') V.qg.fit(); else V.qg.zoomBy(z === 'in' ? 1.4 : 1 / 1.4); done(); return; }
  if (V.S.mode === 'b' && V.ring) { if (z === 'fit') V.ring.fit(); else V.ring.zoomBy(z === 'in' ? 1.4 : 1 / 1.4); done(); }
}

function bindSearch(box) {
  const inp = box.querySelector('input');
  const res = box.querySelector('.gv-res');
  let t = null, ctl = null;
  const run = async (page, size, quiet) => {
    const s = inp.value.trim();
    V.sq = s;
    if (ctl) ctl.abort();
    if (!s) { ctl = null; delete res.dataset.pend; res.classList.add('hidden'); res.innerHTML = ''; return; }
    const mine = ctl = new AbortController();
    res.dataset.pend = '';
    try {
      const r = await track(C.api('/api/search?' + new URLSearchParams({ q: s, size: String(size), page: String(page) }), { signal: mine.signal }));
      if (mine !== ctl) return;
      const items = r.items || [];
      const total = r.total || 0;
      const shown = (page - 1) * size + items.length;
      res.innerHTML = items.map((it, i) => { const ty = (it.types || [])[0]; return `<button class="gv-ri${i === 0 && page === 1 ? ' first' : ''}" data-pick="${esc(it.iri)}" role="option">${swatch(ty ? ty.iri : null)}${nmHtml({ name: it.label || local(it.qname || it.iri), clsName: ty ? (ty.label || local(ty.iri)) : '', qname: it.qname, iri: it.iri }, 'nm' + (it.label ? '' : ' mono'))}</button>`; }).join('')
        + (total > shown || page > 1 ? `<div class="gv-rmore">${size === SPAGE ? `<button data-more>${n(total - shown)} more matches</button>` : `<span class="mono">${n((page - 1) * size + 1)}–${n(shown)} of ${n(total)}${r.total_capped ? '+' : ''}</span><span class="gv-pgs"><button class="wb-pg step" data-spg="${page - 1}" ${page <= 1 ? 'disabled' : ''} aria-label="Previous page">‹</button><button class="wb-pg step" data-spg="${page + 1}" ${shown >= total ? 'disabled' : ''} aria-label="Next page">›</button></span>`}</div>` : '')
        + (!items.length ? '<div class="wb-none">0 matches</div>' : '');
      res.classList.remove('hidden');
      res.dataset.size = size;
      res.dataset.page = page;
    } catch (e) {
      if (mine !== ctl) return;
      res.innerHTML = `<div class="wb-err mono">${esc(e.message)}</div>`; res.classList.remove('hidden');
    }
    if (mine !== ctl || t) return;
    delete res.dataset.pend;
    if (!quiet) done();
  };
  inp.addEventListener('input', () => { clearTimeout(t); res.dataset.pend = ''; t = setTimeout(() => { t = null; run(1, SPAGE); }, 120); });
  inp.addEventListener('focus', () => { if (inp.value.trim() && !res.innerHTML) run(1, SPAGE); else if (inp.value.trim()) res.classList.remove('hidden'); });
  inp.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') { const f = res.querySelector('[data-pick]'); if (f) pick(f.dataset.pick); }
    if (e.key === 'Escape') { inp.value = ''; V.sq = ''; res.classList.add('hidden'); res.innerHTML = ''; }
  });
  res.addEventListener('click', (e) => {
    e.stopPropagation();
    const p = e.target.closest('[data-pick]');
    if (p) { pick(p.dataset.pick); return; }
    if (e.target.closest('[data-more]')) { run(1, 20); return; }
    const g = e.target.closest('[data-spg]');
    if (g && !g.disabled) run(+g.dataset.spg, 20);
  });
  if (res.classList.contains('drop')) document.addEventListener('click', (e) => { if (!box.contains(e.target)) res.classList.add('hidden'); });
  if (V.sq && box.classList.contains('inline')) V.spend = run(1, SPAGE, true);
  const pick = (u) => { res.classList.add('hidden'); inp.blur(); setFocus(u); };
}

function railSections(m) {
  const S = V.S;
  const f = m.f;
  const g = m.groups;
  const vis = g.filter((x) => x.state !== 'off').length;
  const hopsHtml = `<div class="gv-hrow"><span class="gv-lab">Hops</span><div class="gv-seg mono" data-seg="hops">${[1, 2, 3].map((h) => `<button data-hop="${h}" class="${S.hops === h ? 'on acc' : ''}">${h}</button>`).join('')}</div><div class="gv-seg" data-seg="dir">${[['out', 'Out'], ['in', 'In'], ['both', 'Both']].map(([k, l]) => `<button data-dir="${k}" class="${S.dir === k ? 'on' : ''}">${l}</button>`).join('')}</div></div>`;
  const predHtml = `<div class="gv-sec"><div class="gv-sh"><span>Predicates</span><span class="mono">${n(g.length)}</span></div>${g.map((x) => `<button class="gv-row ${x.state}" data-pred="${esc(x.key)}" aria-pressed="${x.state === 'show'}" title="${esc(x.dir + ' ' + x.pq)}"><i class="gv-box${x.state === 'show' ? ' on' : ''}"></i><span class="nm mono">${x.dir === 'in' ? '<span class="gv-in">←</span>' : ''}${esc(x.pq)}</span><span class="n mono">${n(x.n)}</span></button>`).join('') || '<div class="wb-none">0</div>'}</div>`;
  const clsHtml = `<div class="gv-sec"><div class="gv-sh"><span>Classes</span><span class="mono">${n(f.classes.length)}</span></div>${f.classes.map((c) => `<button class="gv-row${S.cls[c.iri] === false ? ' off' : ''}" data-cls="${esc(c.iri)}" aria-pressed="${S.cls[c.iri] !== false}">${swatch(c.iri)}<span class="nm">${esc(c.name)}</span><span class="n mono">${n(c.n)}</span></button>`).join('') || '<div class="wb-none">0</div>'}</div>`;
  const on = f.graphs.filter((x) => S.gr[x.iri] !== false).length;
  const grHtml = `<div class="gv-sec"><div class="gv-sh"><span>Named graphs</span><span class="mono">${n(f.graphs.length)} of <span data-gtot>${n(V.graphs.length)}</span></span></div>${f.graphs.map((x) => `<button class="gv-row${S.gr[x.iri] === false ? ' off' : ''}" data-gr="${esc(x.iri)}" aria-pressed="${S.gr[x.iri] !== false}"><i class="gv-box${S.gr[x.iri] !== false ? ' on' : ''}"></i><span class="nm mono">${esc(x.key)}</span><span class="n mono">${n(x.n)}</span></button>`).join('') || '<div class="wb-none">0</div>'}</div>`;
  return { hopsHtml, predHtml, clsHtml, grHtml, vis, on };
}

function bindFilters(el) {
  el.addEventListener('click', (e) => {
    const S = V.S;
    const h = e.target.closest('[data-hop]');
    if (h) { setHops(+h.dataset.hop); return; }
    const d = e.target.closest('[data-dir]');
    if (d) { S.dir = d.dataset.dir; save(); render(); return; }
    const p = e.target.closest('[data-pred]');
    if (p) {
      const g = V.model.groups.find((x) => x.key === p.dataset.pred);
      const st = g.state;
      if (S.dir !== 'both' && g.dir !== S.dir) { S.dir = 'both'; S.pred[g.key] = 'show'; }
      else S.pred[g.key] = st === 'show' ? (g.n > DENSE ? 'count' : 'off') : 'show';
      save(); render(); return;
    }
    const c = e.target.closest('[data-cls]');
    if (c) { if (S.cls[c.dataset.cls] === false) delete S.cls[c.dataset.cls]; else S.cls[c.dataset.cls] = false; save(); render(); return; }
    const g = e.target.closest('[data-gr]');
    if (g) { if (S.gr[g.dataset.gr] === false) delete S.gr[g.dataset.gr]; else S.gr[g.dataset.gr] = false; save(); render(); return; }
    const st = e.target.closest('[data-state]');
    if (st) {
      const gg = V.model.groups.find((x) => x.key === st.dataset.state);
      const order = ['show', 'count', 'off'];
      S.pred[gg.key] = order[(order.indexOf(gg.state) + 1) % 3];
      if (S.dir !== 'both' && gg.dir !== S.dir) S.dir = 'both';
      save(); render(); return;
    }
    const sec = e.target.closest('[data-sec]');
    if (sec) { const g2 = V.model.groups.find((x) => x.key === sec.dataset.sec); if (g2) { if (g2.state === 'off') { S.pred[g2.key] = 'show'; save(); render(); } else more(g2); } }
  });
}

function drawRail(m) {
  const S = V.S;
  const host = $('#gvrail');
  const R = railSections(m);
  if (S.mode === 'a') {
    if (!narrow()) { host.innerHTML = R.hopsHtml + R.predHtml + R.clsHtml + R.grHtml; bindFilters(host); return; }
    const fc = $('#gvfchips');
    const cOn = m.f.classes.filter((c) => S.cls[c.iri] !== false).length;
    fc.innerHTML = `<button class="gv-fc acc" data-sheet="hops">${S.hops} hop${S.hops > 1 ? 's' : ''}</button><button class="gv-fc" data-sheet="pred">Predicates <b class="mono">${R.vis}/${m.groups.length}</b></button><button class="gv-fc" data-sheet="cls">Classes <b class="mono">${cOn}/${m.f.classes.length}</b></button><button class="gv-fc" data-sheet="gr">Graphs <b class="mono">${R.on}</b></button>`;
    fc.addEventListener('click', (e) => { const b = e.target.closest('[data-sheet]'); if (b) openSheet(b.dataset.sheet); });
    if (V.sheet) openSheet(V.sheet);
    return;
  }
  const grs = m.f.graphs;
  host.innerHTML = `<div class="gv-sech"><span class="gv-lab">Sectors</span><span class="gv-by">Group by <b>predicate</b></span>${narrow() ? '<button class="gv-handle" data-handle aria-label="Sectors"></button>' : ''}</div><div class="gv-secl">${m.groups.map((g) => {
    const l = look(g.cls);
    const lab = { show: 'Shown', count: 'Count', off: 'Off' }[g.state];
    return `<div class="gv-srow ${g.state}"><i class="gv-bar" style="--c:var(${l.color})"></i><button class="nm mono" data-sec="${esc(g.key)}" title="${esc(g.dir + ' ' + g.pq)}">${g.dir === 'in' ? '<span class="gv-in">←</span>' : ''}${esc(g.pq)}</button><span class="n mono">${n(g.n)}</span><button class="gv-st ${g.state}" data-state="${esc(g.key)}">${lab}</button></div>`;
  }).join('')}</div>${grs.length ? `<div class="gv-gchips">${grs.slice(0, 3).map((x) => `<button class="gv-gc${S.gr[x.iri] === false ? ' off' : ''}" data-gr="${esc(x.iri)}" aria-pressed="${S.gr[x.iri] !== false}">${esc(x.key)}</button>`).join('')}${grs.length > 3 ? `<button class="gv-gmore mono" data-gmore>+${grs.length - 3}</button>` : ''}</div>` : ''}`;
  bindFilters(host);
  const gm = host.querySelector('[data-gmore]');
  if (gm) gm.addEventListener('click', (e) => { e.stopPropagation(); gmenu(gm, grs); });
  const hd = host.querySelector('[data-handle]');
  if (hd) hd.addEventListener('click', () => host.classList.toggle('min'));
}

function gmenu(anchor, grs) {
  closeMenu();
  const m = document.createElement('div');
  m.className = 'wb-menu';
  m.innerHTML = `<div class="wb-ml">${grs.map((x) => `<button data-gr="${esc(x.iri)}" class="${V.S.gr[x.iri] === false ? '' : 'on'}"><span class="t mono">${esc(x.key)}</span><span class="wb-ms mono">${n(x.n)}</span></button>`).join('')}</div>`;
  document.body.appendChild(m);
  const r = anchor.getBoundingClientRect();
  m.style.left = Math.min(r.left, innerWidth - m.offsetWidth - 8) + 'px';
  m.style.top = Math.max(8, r.top - m.offsetHeight - 6) + 'px';
  V.menu = m;
  m.addEventListener('click', (e) => { e.stopPropagation(); const b = e.target.closest('[data-gr]'); if (!b) return; const S = V.S; if (S.gr[b.dataset.gr] === false) delete S.gr[b.dataset.gr]; else S.gr[b.dataset.gr] = false; closeMenu(); save(); render(); });
}

function openSheet(k) {
  const sh = $('#gvsheet');
  if (!sh || !V.model) return;
  V.sheet = k;
  const R = railSections(V.model);
  const body = { hops: R.hopsHtml, pred: R.predHtml, cls: R.clsHtml, gr: R.grHtml }[k];
  sh.innerHTML = `<div class="gv-shh"><button class="gv-handle" data-close aria-label="Close"></button></div><div class="gv-shb">${body}</div>`;
  sh.classList.remove('hidden');
  sh.querySelector('[data-close]').addEventListener('click', () => { V.sheet = null; sh.classList.add('hidden'); done(); });
  bindFilters(sh.querySelector('.gv-shb'));
}

function layoutA(m) {
  const S = V.S;
  const items = [];
  for (const g of m.vis) {
    const slots = [];
    if (g.state === 'show') { for (const x of g.nodes) slots.push({ node: x }); if (g.rest > 0) slots.push({ chip: g, kind: 'rest' }); }
    else if (g.total > 0) slots.push({ chip: g, kind: 'count' });
    if (slots.length) items.push({ g, slots });
  }
  const T = items.reduce((a, it) => a + it.slots.length, 0) || 1;
  const nw = narrow();
  const R1 = nw ? 150 : 230;
  const pos = new Map();
  const nodes = [], edges = [];
  const f = m.nodes.get(S.focus);
  const fl = look(f.cls);
  nodes.push({ id: S.focus, label: disp(f).t, tag: f.clsName, sub: m.f.sub, x: 0, y: 0, r: nw ? 22 : 28, big: true, color: fl.color, shape: 'circle' });
  pos.set(S.focus, [0, 0, -Math.PI / 2]);
  let a0 = -Math.PI / 2 - (Math.PI * 2 / T) * 0.5 * (items[0] ? Math.min(items[0].slots.length, 1) : 0);
  for (const it of items) {
    const span = (it.slots.length / T) * Math.PI * 2;
    it.slots.forEach((s, i) => {
      const th = a0 + span * ((i + 0.5) / it.slots.length);
      const stag = it.slots.length > 4 && i % 2 ? 46 : 0;
      const r = (s.chip ? R1 + 40 : R1 + stag) * (T <= 3 ? 0.8 : 1);
      const x = Math.cos(th) * r, y = Math.sin(th) * r;
      if (s.node) {
        const l = look(s.node.cls);
        nodes.push({ id: s.node.iri, label: disp(s.node).t, tag: s.node.clsName, x, y, r: 9, color: l.color, shape: l.shape });
        pos.set(s.node.iri, [x, y, th]);
      } else {
        const g = s.chip;
        const id = 'chip:' + g.key;
        const l = look(g.cls);
        nodes.push({ id, chip: s.kind === 'rest' ? '+' + n(g.rest) : n(g.total), chip2: s.kind === 'rest' ? g.clsName : `${g.clsName ? g.clsName + ' ' : ''}${g.pq}`, dash: s.kind === 'count', x, y, r: 10, color: l.color, key: g.key });
        edges.push({ s: S.focus, t: id, dash: s.kind === 'count' });
      }
    });
    a0 += span;
  }
  const byParent = new Map();
  for (const ex of m.extra) { if (!byParent.has(ex.parent)) byParent.set(ex.parent, []); byParent.get(ex.parent).push(...ex.nodes); }
  const place = (parent) => {
    const kids = byParent.get(parent) || [];
    const pp = pos.get(parent);
    if (!pp || !kids.length) return;
    const [px, py] = pp;
    const th = parent === S.focus ? 0 : Math.atan2(py, px);
    const spread = Math.min(1.2, 0.22 * kids.length);
    const r = nw ? 90 : 130;
    kids.forEach((k, i) => {
      if (pos.has(k.iri)) return;
      const a = th + (kids.length === 1 ? 0 : -spread / 2 + spread * (i / (kids.length - 1)));
      const x = px + Math.cos(a) * r, y = py + Math.sin(a) * r;
      const l = look(k.cls);
      nodes.push({ id: k.iri, label: disp(k).t, tag: k.clsName, x, y, r: 7, color: l.color, shape: l.shape });
      pos.set(k.iri, [x, y, a]);
    });
    kids.forEach((k) => place(k.iri));
  };
  for (const [k] of pos) if (k !== S.focus) place(k);
  place(S.focus);
  const firstOf = new Map();
  for (const it of items) if (it.g.state === 'show' && it.g.nodes.length) firstOf.set(it.g.key, it.g.nodes[Math.floor((it.g.nodes.length - 1) / 2)].iri);
  for (const e of m.edges) {
    if (!pos.has(e.s) || !pos.has(e.t)) continue;
    const mid = !e.hop && firstOf.get(e.key);
    const g = m.groups.find((x) => x.key === e.key);
    const lab = mid && (e.s === mid || e.t === mid) ? `${e.pq}${g && g.total > 1 ? ' ×' + n(g.total) : ''}` : (e.hop && V.S.exp.length && e.hop > 1 && !V.S.hops ? e.pq : '');
    edges.push({ s: e.s, t: e.t, label: lab });
  }
  return { nodes, edges };
}

function drawA(m) {
  const host = $('#gvstage');
  const d = layoutA(m);
  const box = document.createElement('div');
  box.className = 'gv-qg';
  host.prepend(box);
  V.qg = QuadraGraph.mount(box, { nodes: d.nodes, edges: d.edges, groups: [] }, {
    fixed: true, controls: false, keepLabels: true, sel: V.S.sel, view: V.view, labelColor: true, allEdgeLabels: true, halo: narrow() ? '--bg' : '--panel',
    onSelect: (id, p) => { if (!id) return; if (id.startsWith('chip:')) { const g = m.groups.find((x) => x.key === id.slice(5)); if (g) more(g); return; } select(id); },
    onOpen: (id) => { if (!id.startsWith('chip:')) setFocus(id); },
  });
  V.view = null;
  const drawn = d.nodes.filter((x) => !x.chip && x.id !== V.S.focus).length;
  V.drawn = drawn;
  countText();
}

function countText() {
  const el = $('#gvcnt');
  if (!el) return;
  const word = V.S.mode === 'b' ? 'drawn' : 'nodes';
  el.innerHTML = `<b>${n(V.drawn)}</b> of ${hopText(V.S.hops)} ${word}`;
}

async function hopChips() {
  const S = V.S;
  const u = S.focus;
  if (!u) return;
  const need = S.hops === 1 ? [1] : [1, S.hops];
  const gen = V.ac;
  await Promise.all(need.map(async (h) => {
    let r = null;
    try { r = await hopCount(u, h); } catch (_) {}
    if (gen !== V.ac) return;
    V.hops[u + ' ' + h] = r;
    if (u !== V.S.focus) return;
    const el = V.el.querySelector(`[data-hn="${h}"]`);
    if (el) el.textContent = hopText(h);
  }));
  if (gen === V.ac && u === V.S.focus) { countText(); done(); }
}

function svgShape(shape, r, cls) {
  if (shape === 'square') return `<rect class="${cls}" x="${-r}" y="${-r}" width="${2 * r}" height="${2 * r}" rx="2"/>`;
  if (shape === 'diamond') return `<path class="${cls}" d="M0 ${-r * 1.2}L${r * 1.2} 0L0 ${r * 1.2}L${-r * 1.2} 0Z"/>`;
  if (shape === 'ring') return `<circle class="${cls} ring" r="${r * 0.85}"/>`;
  return `<circle class="${cls}" r="${r}"/>`;
}
const pt = (r, a) => [Math.cos(a) * r, Math.sin(a) * r];
const f1 = (x) => Math.round(x * 10) / 10;
function arc(r, a0, a1) {
  const [x0, y0] = pt(r, a0), [x1, y1] = pt(r, a1);
  return `M${f1(x0)} ${f1(y0)}A${r} ${r} 0 ${a1 - a0 > Math.PI ? 1 : 0} 1 ${f1(x1)} ${f1(y1)}`;
}

function drawB(m) {
  const S = V.S;
  const nw = narrow();
  const R1 = 190, R2 = 310;
  const items = m.vis.map((g) => ({ g, k: g.state === 'show' ? g.nodes.length + (g.rest > 0 ? 1 : 0) : 3 })).filter((it) => it.k > 0 && (it.g.state === 'show' ? it.g.nodes.length || it.g.rest : it.g.total));
  const T = items.reduce((a, it) => a + it.k, 0) || 1;
  const gap = items.length > 1 ? 0.06 : 0;
  const parts = [];
  const nodesSvg = [];
  const pos = new Map();
  pos.set(S.focus, [0, 0, 0]);
  let a = -Math.PI / 2 - (items[0] ? (items[0].k / T) * Math.PI : 0);
  parts.push(`<circle class="gv-r2" r="${R2}"/><circle class="gv-r1" r="${R1}"/>`);
  let drawn = 0;
  for (const it of items) {
    const g = it.g;
    const span = (it.k / T) * Math.PI * 2 - gap;
    const a0 = a + gap / 2, a1 = a0 + span;
    const l = look(g.cls);
    const mid = (a0 + a1) / 2;
    const [lx, ly] = pt(R1 - 22, mid);
    const anchor = Math.cos(mid) > 0.3 ? 'end' : Math.cos(mid) < -0.3 ? 'start' : 'middle';
    if (g.state === 'show') {
      parts.push(`<path class="gv-arc" style="--c:var(${l.color})" d="${arc(R1, a0, a1)}"/>`);
      const slots = g.nodes.length + (g.rest > 0 ? 1 : 0);
      g.nodes.forEach((x, i) => {
        const th = a0 + span * ((i + 0.5) / slots);
        const [px, py] = pt(R1, th);
        pos.set(x.iri, [px, py, th]);
        const lk = look(x.cls);
        parts.push(`<line class="gv-sp" data-e="${esc(x.iri)}" x1="0" y1="0" x2="${f1(px)}" y2="${f1(py)}"/>`);
        nodesSvg.push(nodeSvg(x, px, py, th, lk, 8));
        drawn++;
      });
      if (g.rest > 0) {
        const [px, py] = pt(R1 + 22, a0 + span * ((slots - 0.5) / slots));
        nodesSvg.push(`<g class="gv-chip" data-chip="${esc(g.key)}" transform="translate(${f1(px)} ${f1(py)})"><rect x="-17" y="-10" width="34" height="20" rx="10"/><text class="mono" text-anchor="middle" dy="4">+${esc(compact(g.rest))}</text></g>`);
      }
    } else {
      const ticks = Math.min(60, Math.max(8, Math.round(span * 40)));
      let d = '';
      for (let i = 0; i < ticks; i++) { const th = a0 + span * ((i + 0.5) / ticks); const [x0, y0] = pt(R1 - 8, th), [x1, y1] = pt(R1 + 10, th); d += `M${f1(x0)} ${f1(y0)}L${f1(x1)} ${f1(y1)}`; }
      parts.push(`<path class="gv-band" style="--c:var(${l.color})" d="${d}"/>`);
      const [cx, cy] = pt(R1 + 62, mid);
      nodesSvg.push(`<g class="gv-chip wide" data-chip="${esc(g.key)}" transform="translate(${f1(cx)} ${f1(cy)})"><rect x="-80" y="-12" width="160" height="24" rx="12"/><text text-anchor="middle" dy="4"><tspan class="mono b">${esc(compact(g.total))}</tspan> ${esc(g.clsName)} <tspan class="mono f">${esc(nw ? '' : g.pq)}</tspan></text></g>`);
    }
    if (g.state === 'show') parts.push(`<text class="gv-slab mono" x="${f1(lx)}" y="${f1(ly)}" text-anchor="${anchor}">${esc(g.pq)} <tspan class="c" style="--c:var(${l.color})">${n(g.total)}</tspan></text>`);
    a += span + gap;
  }
  const byParent = new Map();
  for (const ex of m.extra) { if (!byParent.has(ex.parent)) byParent.set(ex.parent, []); byParent.get(ex.parent).push(ex); }
  for (const [parent, exs] of byParent) {
    const pp = pos.get(parent);
    if (!pp) continue;
    const kids = exs.flatMap((e) => e.nodes);
    if (!kids.length) continue;
    const th = pp[2];
    const ring = R2 + (exs[0].hop - 2) * 70;
    const step = Math.min(0.12, 1.4 / kids.length);
    const k0 = th - step * (kids.length - 1) / 2;
    const l = look(kids[0].cls);
    parts.push(`<path class="gv-arc o" style="--c:var(${l.color})" d="${arc(ring, k0 - step / 2, k0 + step * (kids.length - 0.5))}"/>`);
    kids.forEach((x, i) => {
      const t2 = k0 + step * i;
      const [px, py] = pt(ring, t2);
      pos.set(x.iri, [px, py, t2]);
      parts.push(`<line class="gv-sp o" data-e="${esc(parent)} ${esc(x.iri)}" x1="${f1(pp[0])}" y1="${f1(pp[1])}" x2="${f1(px)}" y2="${f1(py)}"/>`);
      nodesSvg.push(nodeSvg(x, px, py, t2, look(x.cls), 7));
      drawn++;
    });
    const [tx, ty] = pt(ring + 30, k0 + step * (kids.length - 1) + 0.08);
    const e0 = exs[0];
    const lab = e0.key ? (kids[0].pq || '') : kids.map((k) => local(k.pq)).filter((v, i, s) => s.indexOf(v) === i).slice(0, 2).join(', ');
    parts.push(`<text class="gv-slab mono" x="${f1(tx)}" y="${f1(ty)}" text-anchor="${Math.cos(th) >= 0 ? 'start' : 'end'}">${esc(lab)} <tspan class="c" style="--c:var(${l.color})">${n(kids.length)}</tspan></text>`);
  }
  const f = m.nodes.get(S.focus);
  const fl = look(f.cls);
  nodesSvg.push(`<g class="gv-n focus${S.sel === S.focus ? ' sel' : ''}" data-id="${esc(S.focus)}" style="--c:var(${fl.color})"><circle class="halo" r="40"/><circle class="fill" r="32"/><text class="fl" text-anchor="middle" y="58">${esc(disp(f).t)}</text>${m.f.sub ? `<text class="fs" text-anchor="middle" y="76">${esc(m.f.sub)}</text>` : ''}${f.clsName ? `<text class="fty" text-anchor="middle" y="${m.f.sub ? 93 : 76}">${esc(f.clsName)}</text>` : ''}</g>`);
  const host = $('#gvstage');
  host.querySelectorAll('svg').forEach((x) => x.remove());
  host.insertAdjacentHTML('afterbegin', `<svg class="gv-ring" role="img" aria-label="${esc(f.name)}"><g class="vp">${parts.join('')}${nodesSvg.join('')}</g></svg>`);
  V.drawn = drawn;
  countText();
  const svg = host.querySelector('svg');
  V.ring = ringPan(svg, R2 + 90);
  svg.addEventListener('click', (e) => {
    if (V.ring.dragged()) return;
    const c = e.target.closest('[data-chip]');
    if (c) { const g = m.groups.find((x) => x.key === c.dataset.chip); if (g) more(g); return; }
    const nd = e.target.closest('[data-id]');
    if (nd) select(nd.dataset.id);
  });
  svg.addEventListener('dblclick', (e) => { const nd = e.target.closest('[data-id]'); if (nd && nd.dataset.id !== S.focus) setFocus(nd.dataset.id); });
  if (S.sel) $$('.gv-ring [data-id]').forEach((g) => g.classList.toggle('sel', g.dataset.id === S.sel));
}

function nodeSvg(x, px, py, th, lk, r) {
  const right = Math.cos(th) >= 0;
  const deg = (th * 180 / Math.PI) + (right ? 0 : 180);
  return `<g class="gv-n" data-id="${esc(x.iri)}" transform="translate(${f1(px)} ${f1(py)})" style="--c:var(${lk.color})"><rect class="selbox" x="${-r - 5}" y="${-r - 5}" width="${2 * r + 10}" height="${2 * r + 10}" rx="5"/>${svgShape(lk.shape, r, 'fill')}<text class="nl mono" transform="rotate(${f1(deg)})" x="${right ? r + 8 : -r - 8}" dy="4" text-anchor="${right ? 'start' : 'end'}">${ringText(x, right)}</text></g>`;
}

function ringPan(svg, extent) {
  const vp = svg.querySelector('.vp');
  const S = { k: 1, tx: 0, ty: 0, drag: null, moved: false };
  const W = () => svg.clientWidth, H = () => svg.clientHeight;
  const apply = () => { vp.setAttribute('transform', `translate(${f1(S.tx)} ${f1(S.ty)}) scale(${S.k})`); svg.style.setProperty('--inv', String(Math.max(1, 0.85 / S.k))); };
  const fit = () => {
    const nw = narrow();
    const side = W() >= 1240 ? 2 * 372 : W() >= 820 ? 2 * 332 : 0;
    const avail = Math.min(W() - side * 0.75, H() - (nw ? 0 : 40));
    S.k = Math.max(0.2, Math.min(1.6, avail / (extent * 2)));
    S.tx = W() / 2;
    S.ty = H() / 2 + (nw ? 0 : 10);
    apply();
  };
  if (V.bview) Object.assign(S, V.bview); else fit();
  apply();
  const zoomAt = (px, py, k) => { k = Math.max(0.15, Math.min(6, k)); S.tx = px - ((px - S.tx) / S.k) * k; S.ty = py - ((py - S.ty) / S.k) * k; S.k = k; apply(); keep(); };
  const keep = () => { V.bview = { k: S.k, tx: S.tx, ty: S.ty }; };
  let travel = 0;
  svg.addEventListener('pointerdown', (e) => { if (e.button !== 0 && e.pointerType === 'mouse') return; S.drag = { x: e.clientX, y: e.clientY, tx: S.tx, ty: S.ty }; travel = 0; });
  svg.addEventListener('pointermove', (e) => { if (!S.drag) return; travel = Math.max(travel, Math.hypot(e.clientX - S.drag.x, e.clientY - S.drag.y)); if (travel > 3) { if (!svg.hasPointerCapture(e.pointerId)) svg.setPointerCapture(e.pointerId); S.tx = S.drag.tx + e.clientX - S.drag.x; S.ty = S.drag.ty + e.clientY - S.drag.y; apply(); } });
  const end = () => { if (S.drag && travel > 3) keep(); S.drag = null; };
  svg.addEventListener('pointerup', end);
  svg.addEventListener('pointercancel', end);
  svg.addEventListener('wheel', (e) => { e.preventDefault(); const r = svg.getBoundingClientRect(); zoomAt(e.clientX - r.left, e.clientY - r.top, S.k * Math.exp(-e.deltaY * 0.0015)); }, { passive: false });
  return { fit: () => { fit(); V.bview = null; }, zoomBy: (f) => zoomAt(W() / 2, H() / 2, S.k * f), dragged: () => travel > 3, state: () => ({ k: S.k, tx: S.tx, ty: S.ty }) };
}

async function colData() {
  const S = V.S;
  if (!S.cols.length || S.cols[0].iri !== S.focus || S.cols[0].key) S.cols = [{ iri: S.focus }];
  const out = [];
  const seen = [];
  const cut = (i) => { S.cols = S.cols.slice(0, i); if (!S.cols.some((c) => c.iri === S.sel)) S.sel = S.cols[S.cols.length - 1].iri; save(); };
  const pre = [];
  for (const c of S.cols) {
    if (c.key) continue;
    if (pre.includes(c.iri)) break;
    pre.push(c.iri);
    pathInfo(c.iri, pre.slice()).catch(() => {});
  }
  for (let i = 0; i < S.cols.length; i++) {
    const c = S.cols[i];
    if (!c.key) {
      if (seen.includes(c.iri)) { cut(i); break; }
      seen.push(c.iri);
      out.push({ c, f: await pathInfo(c.iri, seen.slice()) });
      continue;
    }
    const prev = out[i - 1];
    if (!prev || prev.c.key || prev.c.iri !== c.iri) { cut(i); break; }
    const f = prev.f;
    const g = f.groups.find((x) => x.key === c.key);
    if (!g) { cut(i); break; }
    const size = pageSize();
    const r = await nb(c.iri, g, (c.page || 0) * size, size, { sort: c.sort || 'deg', text: c.text || '', excl: seen.slice() });
    out.push({ c, f, g, r, size });
  }
  return out;
}
function pageSize() {
  const h = innerHeight - (narrow() ? 220 : 300);
  return Math.max(8, Math.floor(h / 32));
}

function colEx(u) {
  const a = [];
  for (const c of V.S.cols) {
    if (c.key) continue;
    if (!a.includes(c.iri)) a.push(c.iri);
    if (c.iri === u) return a;
  }
  return a.concat([u]);
}

function openCol(u, key) {
  const S = V.S;
  let i = S.cols.findIndex((c) => c.iri === u && !c.key);
  if (i < 0) {
    const j = S.cols.findIndex((c) => c.key && c.sel === u);
    if (j >= 0) { S.cols = S.cols.slice(0, j + 1).concat([{ iri: u }]); i = j + 1; }
    else { S.cols = S.cols.concat([{ iri: u }]); i = S.cols.length - 1; }
  }
  S.cols = S.cols.slice(0, i + 1);
  if (key) S.cols.push({ iri: u, key, page: 0 });
  S.sel = u;
  save();
  render();
}

function drawCols(cols) {
  const S = V.S;
  const host = $('#gvcols');
  const nw = narrow();
  const hop = (i) => Math.floor(i / 2) + (cols[i].c.key ? 1 : 0);
  const colHtml = (x, i) => {
    if (!x.c.key) {
      const f = x.f;
      const next = cols[i + 1];
      const max = Math.max(1, ...f.groups.map((g) => g.n));
      const sec = (dir, lab) => {
        const gs = f.groups.filter((g) => g.dir === dir && (S.dir === 'both' || S.dir === dir));
        if (!gs.length) return '';
        return `<div class="gv-cgl">${lab}</div>${gs.map((g) => { const l = look(g.cls); const on = next && next.c.key === g.key; return `<button class="gv-cg${on ? ' on' : ''}" data-col="${i}" data-key="${esc(g.key)}" title="${esc(g.pq)}"><span class="r"><span class="nm mono">${esc(g.pq)}</span><span class="n mono">${n(g.n)}</span></span><i class="gv-meter"><b style="--c:var(${l.color});width:${Math.max(3, Math.round(100 * g.n / max))}%"></b></i></button>`; }).join('')}`;
      };
      const ty = f.cls[0];
      return `<div class="gv-col gv-nd" data-ci="${i}"${colW(i)}>${nw ? '' : rzHtml('c', i)}<div class="gv-colh"><div class="gv-hopl mono"><span>HOP ${hop(i)}</span><span>${n(f.total)}</span></div><div class="gv-ct">${swatch(ty ? ty.iri : null)}${nmHtml(f, (f.label ? '' : 'mono ') + 't')}</div>${f.sub ? `<div class="gv-cs">${esc(f.sub)}</div>` : f.props.find((p) => /file|path/i.test(p[0])) ? `<div class="gv-cs mono">${esc(f.props.find((p) => /file|path/i.test(p[0]))[1])}</div>` : ''}</div><div class="gv-colb">${sec('out', 'Out')}${sec('in', 'In')}${f.groups.length ? '' : '<div class="wb-none">0 edges</div>'}</div></div>`;
    }
    const { g, r, size } = x;
    const page = x.c.page || 0;
    const a = r.total ? page * size + 1 : 0, b = Math.min(r.total, page * size + r.rows.length);
    const next = cols[i + 1];
    return `<div class="gv-col gv-lst" data-ci="${i}"${colW(i)}>${nw ? '' : rzHtml('c', i)}<div class="gv-colh"><div class="gv-hopl mono"><span>HOP ${hop(i)}</span><span>${n(r.total)}</span></div><div class="gv-ct"><span class="t mono">${g.dir === 'in' ? '<span class="gv-in">←</span>' : ''}${esc(g.pq)}</span></div><label class="gv-cf">${IC.search(12)}<input placeholder="Filter" data-cfilter="${i}" value="${esc(x.c.text || '')}" autocomplete="off"></label><div class="gv-sortr"><span>Sort</span>${r.sort === 'deg' || g.n <= BIG ? `<button data-csort="${i}">${r.sort === 'deg' ? 'Degree ↓' : 'Name ↑'}</button>` : '<span>Name ↑</span>'}</div></div><div class="gv-colb">${r.rows.map((row) => `<button class="gv-ci${next && next.c.iri === row.iri && !next.c.key ? ' on' : S.sel === row.iri ? ' on' : ''}" data-col="${i}" data-pick="${esc(row.iri)}" title="${esc(row.name + (row.name !== row.qname ? ' · ' + row.qname : ''))}">${swatch(row.cls)}${nmHtml(row, 'nm mono')}${row.deg != null ? `<span class="n mono">${n(row.deg)}</span>` : ''}</button>`).join('') || '<div class="wb-none">0</div>'}</div><div class="gv-colf"><span class="mono">${a ? n(a) + '–' + n(b) : 0} of ${n(r.total)}</span><span class="gv-pgs"><button class="wb-pg step" data-cpg="${i}" data-to="${page - 1}" ${page <= 0 ? 'disabled' : ''} aria-label="Previous page">‹</button><button class="wb-pg step" data-cpg="${i}" data-to="${page + 1}" ${b >= r.total ? 'disabled' : ''} aria-label="Next page">›</button></span></div></div>`;
  };
  const show = nw ? [cols.length - 1] : cols.map((_, i) => i);
  host.innerHTML = (nw ? miniTop(cols) : '') + show.map((i) => colHtml(cols[i], i)).join('');
  host.scrollLeft = host.scrollWidth;
  host.onclick = (e) => {
    const b = e.target.closest('[data-key]');
    if (b) { const i = +b.dataset.col; S.cols = S.cols.slice(0, i + 1).concat([{ iri: S.cols[i].iri, key: b.dataset.key, page: 0 }]); S.sel = S.cols[i].iri; save(); render(); return; }
    const p = e.target.closest('[data-pick]');
    if (p) { const i = +p.dataset.col; S.cols = S.cols.slice(0, i + 1).concat([{ iri: p.dataset.pick }]); S.cols[i].sel = p.dataset.pick; S.sel = p.dataset.pick; save(); render(); return; }
    const pg = e.target.closest('[data-cpg]');
    if (pg && !pg.disabled) { const i = +pg.dataset.cpg; S.cols = S.cols.slice(0, i + 1); S.cols[i].page = +pg.dataset.to; save(); render(); return; }
    const so = e.target.closest('[data-csort]');
    if (so) { const i = +so.dataset.csort; S.cols = S.cols.slice(0, i + 1); S.cols[i].sort = (S.cols[i].sort || 'deg') === 'deg' ? 'name' : 'deg'; S.cols[i].page = 0; save(); render(); }
  };
  $$('[data-cfilter]', host).forEach((inp) => {
    let t = null;
    inp.addEventListener('input', () => { clearTimeout(t); t = setTimeout(() => { const i = +inp.dataset.cfilter; S.cols = S.cols.slice(0, i + 1); S.cols[i].text = inp.value.trim(); S.cols[i].page = 0; save(); V.refocus = i; render(); }, 200); });
  });
  if (V.refocus != null) { const inp = host.querySelector(`[data-cfilter="${V.refocus}"]`); V.refocus = null; if (inp) { inp.focus(); inp.setSelectionRange(inp.value.length, inp.value.length); } }
  const back = host.querySelector('[data-back]');
  if (back) back.addEventListener('click', () => { S.cols = S.cols.slice(0, -1); const last = S.cols[S.cols.length - 1]; S.sel = last.key ? last.iri : last.iri; save(); render(); });
  drawPath(cols);
}

function miniTop(cols) {
  const last = cols[cols.length - 1];
  const f = last.f;
  if (last.c.key) return '';
  const ty = f.cls[0];
  return `<div class="gv-nhead"><div class="gv-dh">${swatch(ty ? ty.iri : null)}<span>${esc(ty ? ty.name : '')}${f.home ? ' · ' + esc(f.home) : ''}</span><span class="gv-hopr mono">HOP ${Math.floor((cols.length - 1) / 2)} · ${n(f.total)}</span></div><div class="gv-dt${f.label ? '' : ' mono'}">${esc(disp(f).t)}</div>${f.props.find((p) => /file|path/i.test(p[0])) ? `<div class="gv-di mono">${esc(f.props.find((p) => /file|path/i.test(p[0]))[1])}</div>` : `<div class="gv-di mono">${esc(f.qname)}</div>`}</div><div class="gv-mini">${miniSvg(f, 360, 150)}</div>`;
}

function drawPath(cols) {
  const S = V.S;
  const host = $('#gvpath');
  if (!host) return;
  const parts = [];
  const nw = narrow();
  cols.forEach((x, i) => {
    if (x.c.key) { parts.push(`<span class="gv-pe mono">${esc(nw ? local(x.g.pq) : x.g.pq)}${x.g.dir === 'in' ? ' ←' : ''}${IC.arrow}</span>`); return; }
    const ty = x.f.cls[0];
    parts.push(`<button class="gv-pn${i === cols.length - 1 ? ' last' : ''}${i === 0 ? ' root' : ''}" data-pn="${i}">${swatch(ty ? ty.iri : null)}${nmHtml(x.f, x.f.label ? 'nm' : 'nm mono')}</button>`);
  });
  const show = nw ? parts.slice(-3) : parts;
  host.innerHTML = (nw && cols.length > 1 ? '<button class="gv-back" data-back aria-label="Back">‹</button>' : '') + show.join('');
  host.onclick = (e) => {
    const b = e.target.closest('[data-pn]');
    if (b) { const i = +b.dataset.pn; S.cols = S.cols.slice(0, i + 1); S.sel = S.cols[i].iri; save(); render(); return; }
    if (e.target.closest('[data-back]')) { S.cols = S.cols.slice(0, -1); S.sel = S.cols[S.cols.length - 1].iri; save(); render(); }
  };
}

function pathQuery() {
  const S = V.S;
  const cols = S.cols;
  const pats = [];
  let v = 0;
  const vars = ['?n0'];
  for (const c of cols) {
    if (!c.key) continue;
    const [dir, p] = [c.key.slice(0, c.key.indexOf(' ')), c.key.slice(c.key.indexOf(' ') + 1)];
    const a = '?n' + v, b = '?n' + (v + 1);
    pats.push(dir === 'out' ? `  ${a} ${iri(p)} ${b} .` : `  ${b} ${iri(p)} ${a} .`);
    v++;
    vars.push(b);
  }
  const ne = vars.flatMap((b, i) => vars.slice(0, i).map((a) => `${b} != ${a}`));
  return `SELECT ${vars.join(' ')}\nWHERE {\n  VALUES ?n0 { ${iri(S.focus)} }\n${pats.join('\n')}${ne.length ? `\n  FILTER(${ne.join(' && ')})` : ''}\n}\nLIMIT 100`;
}
async function savePath() {
  const b = $('#gvsave');
  try {
    await track(C.api('/api/queries', { body: { name: 'Path from ' + local(qname(V.S.focus)), body: pathQuery() } }));
    b.textContent = 'Saved';
  } catch (e) { b.textContent = e.message; }
  done();
}

function miniSvg(f, w, h) {
  const gs = f.groups.slice(0, 6);
  const cx = w / 2, cy = h / 2;
  const R = Math.min(w * 0.36, h * 0.38);
  const fl = look(f.cls[0] ? f.cls[0].iri : null);
  let s = '';
  gs.forEach((g, i) => {
    const a = -Math.PI / 2 + (i + 0.5) * (Math.PI * 2 / Math.max(gs.length, 1));
    const x = cx + Math.cos(a) * Math.min(R * 1.25, w * 0.2), y = cy + Math.sin(a) * R;
    const l = look(g.cls);
    const right = Math.cos(a) >= 0;
    s += `<line x1="${cx}" y1="${cy}" x2="${f1(x)}" y2="${f1(y)}" class="ml"/><g transform="translate(${f1(x)} ${f1(y)})" style="--c:var(${l.color})">${svgShape(l.shape, 5, 'fill')}<text class="mono" x="${right ? 10 : -10}" dy="4" text-anchor="${right ? 'start' : 'end'}">${esc(local(g.pq))}${g.dir === 'in' ? ' ←' : ''} ×${esc(compact(g.n))}</text></g>`;
  });
  return `<svg width="100%" viewBox="0 0 ${w} ${h}" class="gv-msvg">${s}<g transform="translate(${cx} ${cy})" style="--c:var(${fl.color})"><rect class="selbox on" x="-14" y="-14" width="28" height="28" rx="6"/>${svgShape(fl.shape, 8, 'fill')}</g></svg>`;
}

async function drawPanel() {
  const S = V.S;
  const host = $('#gvpanel');
  if (!host) return;
  let u = S.mode === 'c' ? (S.sel || S.focus) : S.sel;
  const my = (V.pseq = (V.pseq || 0) + 1);
  if (!u && S.focus) { try { if ((await info(S.focus)).uses) u = S.focus; } catch (_) {} if (my !== V.pseq) return; }
  if (!u) { host.hidden = true; host.innerHTML = ''; return; }
  let f, ur = null;
  host.dataset.pend = '1';
  try {
    f = S.mode === 'c' ? await pathInfo(u, colEx(u)) : await info(u);
    if (f.uses) { const st = uvState(u); ur = await uses(u, st.page, st.text).catch((e) => ({ err: e.message || String(e) })); }
  } catch (e) { if (my === V.pseq) { delete host.dataset.pend; host.hidden = false; host.innerHTML = `<div class="wb-err mono">${esc(e.message)}</div>`; } return; }
  if (my !== V.pseq) return;
  delete host.dataset.pend;
  const nw = narrow();
  const ty = f.cls[0];
  const isF = u === S.focus;
  const expd = isExp(u, null);
  const head = `<div class="gv-dhead"><div class="gv-dh">${swatch(ty ? ty.iri : null)}<span>${esc(ty ? ty.name : '')}</span>${f.home ? `<span class="gv-dot">·</span><span class="mono">${esc(f.home)}</span>` : ''}${nw ? `<span class="gv-dn mono">${n(f.total)} edges</span>` : ''}${S.mode === 'b' && !nw ? '<button class="gv-x" data-close aria-label="Close">×</button>' : ''}</div><div class="gv-dt${f.label && !/^[\w.]+$/.test(disp(f).t) ? '' : ' mono'}">${esc(disp(f).t)}</div><div class="gv-di mono">${esc(f.props.find((p) => /file|path/i.test(p[0])) ? f.props.find((p) => /file|path/i.test(p[0]))[1] : f.qname)}</div></div>`;
  const acts = `<div class="gv-acts"><button class="gv-btn pri" data-act="focus" ${isF ? 'disabled' : ''}>Focus</button><button class="gv-btn${expd ? ' on' : ''}" data-act="expand" aria-pressed="${expd}">Expand</button><button class="gv-btn" data-act="query">Query</button><a class="gv-btn" data-term href="${esc(C.termHref(u))}" data-nav>Open term</a></div>`;
  const edgeRow = (g) => {
    const on = S.mode === 'c' ? S.cols.some((c) => c.iri === u && c.key === g.key) : isF ? g.state === 'show' || (g.state === undefined && gstate(g) === 'show') : isExp(u, g.key);
    return `<button class="gv-er${on ? ' on' : ''}" data-ek="${esc(g.key)}" aria-pressed="${on}"><span class="d">${g.dir}</span><span class="nm mono">${esc(g.pq)}</span><span class="n mono">${n(g.n)}</span><span class="t">${on ? '✓' : '+'}</span></button>`;
  };
  const props = f.props.slice(0, 8);
  const propsHtml = props.length ? `<div class="gv-dsec gv-kv">${props.map(([k, v]) => `<div class="kv"><span>${esc(local(k))}</span><span class="mono">${esc(v)}</span></div>`).join('')}${f.props.length > 8 ? `<button class="gv-lnk" data-act="query">${n(f.props.length - 8)} more</button>` : ''}</div>` : '';
  const groups = isF && V.model ? V.model.groups : f.groups;
  const edges = `<div class="gv-dsec gv-edges"><div class="gv-sh"><span>Edges</span><span class="mono">${n(f.total)}</span></div>${groups.map(edgeRow).join('') || '<div class="wb-none">0</div>'}</div>`;
  const foot = `<div class="gv-dfoot"><button data-act="copy">Copy IRI</button>${!isF && S.mode !== 'c' ? '<button data-act="hide">Hide</button>' : ''}</div>`;
  const mini = S.mode === 'c' && !nw ? `<div class="gv-dsec gv-mini">${miniSvg(f, 340, 180)}</div>` : '';
  const uh = ur ? usesHtml(u, ur) : '';
  const bindU = () => { const sec = V.el.querySelector('.gv-uses'); if (sec) bindUses(sec, u); };
  if (nw && S.mode === 'c') { host.hidden = true; host.innerHTML = ''; drawNarrowC(f, u); if (uh) { $('#gvcols').insertAdjacentHTML('beforeend', `<div class="gv-col gv-uvc">${uh}</div>`); bindU(); } return; }
  if (nw) {
    const top = groups.slice(0, 3);
    host.innerHTML = `<button class="gv-handle" data-handle aria-label="Details"></button>${head}<div class="gv-echips">${top.map((g) => `<button class="gv-ec${S.mode !== 'c' && isExp(u, g.key) ? ' on' : ''}" data-ek="${esc(g.key)}"><span class="mono">${esc(g.pq)}</span><b class="mono">${n(g.n)}</b></button>`).join('')}${groups.length > 3 ? `<button class="gv-ec more" data-handle>+${groups.length - 3}</button>` : ''}</div>${uh}<div class="gv-full">${propsHtml}${edges}</div>${acts}`;
  } else {
    host.innerHTML = head + (S.mode === 'c' ? '' : acts) + uh + mini + propsHtml + edges + (S.mode === 'c' ? `<div class="gv-dsp"></div>${acts}` : foot);
  }
  bindU();
  host.hidden = false;
  host.classList.toggle('full', !!V.sheetFull);
  if (S.mode === 'b') { const rl = $('#gvrail'); if (rl && nw) rl.classList.add('hidden'); }
  host.onclick = (e) => {
    const a = e.target.closest('[data-act]');
    if (e.target.closest('[data-handle]')) { V.sheetFull = !V.sheetFull; host.classList.toggle('full', V.sheetFull); done(); return; }
    if (e.target.closest('[data-close]')) { S.sel = null; save(); host.hidden = true; if (V.qg) V.qg.select(null); $$('.gv-ring [data-id]').forEach((g) => g.classList.remove('sel')); const rl = $('#gvrail'); if (rl) rl.classList.remove('hidden'); done(); return; }
    const ek = e.target.closest('[data-ek]');
    if (ek) {
      if (isF && S.mode !== 'c') { const g = V.model.groups.find((x) => x.key === ek.dataset.ek); S.pred[g.key] = g.state === 'show' ? (g.n > DENSE ? 'count' : 'off') : 'show'; if (S.dir !== 'both' && g.dir !== S.dir) S.dir = 'both'; save(); render(); return; }
      expand(u, ek.dataset.ek);
      return;
    }
    if (!a) return;
    const k = a.dataset.act;
    if (k === 'focus') setFocus(u);
    else if (k === 'expand') expand(u, null);
    else if (k === 'query') queryNode(u);
    else if (k === 'copy') { try { navigator.clipboard.writeText(u); } catch (_) {} a.textContent = 'Copied'; done(); }
    else if (k === 'hide') { S.hidden = S.hidden.concat([u]).slice(-200); S.sel = null; save(); render(); }
  };
}

function drawNarrowC(f, u) {
  const cols = $('#gvcols');
  let bar = $('.gv-cbar');
  if (!bar) { bar = document.createElement('div'); bar.className = 'gv-cbar'; cols.parentNode.appendChild(bar); }
  bar.innerHTML = `<button class="gv-btn" data-act="focus" ${u === V.S.focus ? 'disabled' : ''}>Focus</button><button class="gv-btn" data-act="expand">Expand</button><button class="gv-btn" data-act="query">Query</button><a class="gv-btn" data-term href="${esc(C.termHref(u))}" data-nav>Open term</a>`;
  bar.onclick = (e) => { const a = e.target.closest('[data-act]'); if (!a) return; if (a.dataset.act === 'focus') setFocus(u); else if (a.dataset.act === 'query') queryNode(u); else { const last = V.S.cols[V.S.cols.length - 1]; if (!last.key && f.groups[0]) openCol(u, f.groups[0].key); } };
}

window.QuadraGraphView = { mount, get state() { return V; } };
})();
