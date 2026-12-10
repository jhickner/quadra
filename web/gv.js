(() => {
const KEY = 'quadra.gv';
const CKEY = 'quadra.gv.cls';
const WBKEY = 'quadra.wb';
const TYPE = 'http://www.w3.org/1999/02/22-rdf-syntax-ns#type';
const RDFS = 'http://www.w3.org/2000/01/rdf-schema#';
const MODES = [['s', 'Schema'], ['i', 'Instance'], ['a', 'Canvas'], ['b', 'Rings'], ['c', 'Columns']];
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
  prev: '<svg width="14" height="14" viewBox="0 0 14 14" aria-hidden="true"><path d="M8.5 3L4.5 7l4 4" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"/></svg>',
  next: '<svg width="14" height="14" viewBox="0 0 14 14" aria-hidden="true"><path d="M5.5 3l4 4-4 4" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"/></svg>',
  clock: '<svg width="14" height="14" viewBox="0 0 14 14" aria-hidden="true"><circle cx="7" cy="7" r="5.4" fill="none" stroke="currentColor" stroke-width="1.3"/><path d="M7 4v3.2l2.2 1.4" fill="none" stroke="currentColor" stroke-width="1.3" stroke-linecap="round"/></svg>',
  down: '<svg width="10" height="10" viewBox="0 0 10 10" aria-hidden="true"><path d="M2.5 3.8L5 6.3l2.5-2.5" fill="none" stroke="currentColor" stroke-width="1.3" stroke-linecap="round" stroke-linejoin="round"/></svg>',
  x: '<svg width="12" height="12" viewBox="0 0 12 12" aria-hidden="true"><path d="M2.5 2.5l7 7M9.5 2.5l-7 7" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round"/></svg>',
  s: '<svg width="16" height="16" viewBox="0 0 16 16" aria-hidden="true"><rect x="1" y="6" width="5" height="4" rx="1" fill="none" stroke="currentColor" stroke-width="1.2"/><rect x="10" y="2" width="5" height="4" rx="1" fill="none" stroke="currentColor" stroke-width="1.2"/><rect x="10" y="10" width="5" height="4" rx="1" fill="none" stroke="currentColor" stroke-width="1.2"/><path d="M6 8h2m0-4v8m0-8h2m-2 8h2" fill="none" stroke="currentColor" stroke-width="1.1"/></svg>',
  i: '<svg width="16" height="16" viewBox="0 0 16 16" aria-hidden="true"><rect x="1" y="5.5" width="6" height="5" rx="1" fill="currentColor"/><path d="M7 8h2.5m0-5v10m0-10H11m-1.5 10H11m-1.5-5H11" fill="none" stroke="currentColor" stroke-width="1.1"/><circle cx="13" cy="3" r="1.4" fill="currentColor"/><circle cx="13" cy="8" r="1.4" fill="currentColor"/><circle cx="13" cy="13" r="1.4" fill="currentColor"/></svg>',
  list: '<svg width="10" height="10" viewBox="0 0 10 10" aria-hidden="true"><path d="M1.5 2.5h7M1.5 5h7M1.5 7.5h7" stroke="currentColor" stroke-width="1.1" stroke-linecap="round"/></svg>',
  up: '<svg width="10" height="10" viewBox="0 0 10 10" aria-hidden="true"><path d="M2.5 6.2L5 3.7l2.5 2.5" fill="none" stroke="currentColor" stroke-width="1.3" stroke-linecap="round" stroke-linejoin="round"/></svg>',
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
function nmHtml(x, cl, fitPx) { const d = disp(x); if (d.ln) cl = cl.replace(/\s*\bmono\b/, ''); const t = fitPx ? fitW(d.t, fitPx, fnt(/mono/.test(cl) ? 500 : 400, 13)) || d.t : d.t; return `<span class="${cl}"${t !== d.t ? ` title="${esc(d.t)}"` : ''}>${fitPx ? esc(t) : brk(t)}</span>${d.ln ? `<span class="gv-ln mono">${esc(d.ln)}</span>` : ''}${d.ty ? `<span class="gv-ty">${esc(d.ty)}</span>` : ''}`; }
let MC = null, MF = '';
const BRK = '\\s\\-_/:.#·,;';
const BRE = new RegExp(`[^${BRK}]+[${BRK}]*|[${BRK}]+`, 'g');
const TRAIL = new RegExp(`[${BRK}]+$`);
function sans() { return V.sans || (V.sans = getComputedStyle(document.documentElement).getPropertyValue('--sans').trim() || 'system-ui, sans-serif'); }
function fnt(w, px) { return `${w} ${px}px ${sans()}`; }
function tw(s, font) { if (!MC) MC = document.createElement('canvas').getContext('2d'); if (MF !== font) { MC.font = font; MF = font; } return MC.measureText(s).width * 1.04; }
function toks(s) { return String(s).match(BRE) || []; }
const FC = new Map();
function fitW(s, w, font) {
  s = String(s || '');
  const k = font + '|' + Math.round(w) + '|' + s;
  if (FC.has(k)) return FC.get(k);
  let out = '';
  if (tw(s, font) <= w) out = s;
  else { let acc = ''; for (const t of toks(s)) { if (tw((acc + t).replace(TRAIL, '') + '…', font) > w) break; acc += t; } const a = acc.replace(TRAIL, ''); out = a ? a + '…' : ''; }
  if (FC.size > 20000) FC.clear();
  FC.set(k, out);
  return out;
}
function hardW(s, w, font) { let a = ''; for (const ch of s) { if (a && tw(a + ch, font) > w) break; a += ch; } return a; }
function wrapW(s, wf, max, font) {
  const out = [];
  const ts = toks(s);
  let cur = '';
  for (let i = 0; i < ts.length; i++) {
    const t = ts[i];
    if (out.length === max - 1) { const rest = (cur + ts.slice(i).join('')).trim(); const w = wf(out.length); out.push(tw(rest, font) <= w ? rest : fitW(rest, w, font) || hardW(rest, w - tw('…', font), font) + '…'); return out; }
    if (tw((cur + t).trimEnd(), font) <= wf(out.length)) { cur += t; continue; }
    if (cur.trim()) { out.push(cur.trimEnd()); cur = ''; i--; continue; }
    const h = hardW(t, wf(out.length), font);
    out.push(h); ts[i] = t.slice(h.length); i--;
  }
  if (cur.trim()) out.push(cur.trimEnd());
  return out;
}
function brk(s) { return String(s ?? '').split(/(?<=[/#:_.\-])(?=\S)/).map(esc).join('<wbr>'); }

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

const DEF = { mode: 's', focus: null, sel: null, hops: 1, dir: 'both', pred: {}, cls: {}, clsAll: true, gr: {}, trail: [], exp: [], more: {}, cols: [], hidden: [], sort: 'deg' };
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
function memo(key, fn) { return put(key + '|' + (ver() || '') + '|' + JSON.stringify([V.S.cls, V.S.clsAll, V.S.gr]), fn); }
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
const onCls = () => Object.keys(V.S.cls).filter((k) => V.S.cls[k] === true);
const clsQ = () => V.S.clsAll === false ? { cls_on: onCls(), cls_inv: 1 } : { cls_off: offCls() };
const filtered = () => V.S.clsAll === false || offCls().length > 0 || offGr().length > 0;
function clsOn(u) { const S = V.S; return S.clsAll === false ? S.cls[u] === true : S.cls[u] !== false; }
function toggleCls(u) {
  const S = V.S, on = clsOn(u);
  if (S.clsAll === false) { if (on) delete S.cls[u]; else S.cls[u] = true; } else if (on) S.cls[u] = false; else delete S.cls[u];
  keepPos(); save(); render();
}
function allCls(on) { keepPos(); V.S.cls = {}; V.S.clsAll = on; save(); render(); }
function keepPos() {
  const S = V.S;
  V.tcarry = null;
  if (!S.focus) return;
  const base = { mode: S.mode, focus: S.focus, hops: S.hops };
  if (S.mode === 'a' && V.qg && V.el.querySelector('#gvstage .gv-qg')) V.tcarry = Object.assign(base, { view: V.qg.view(), pos: V.qg.world(true), snap: V.qg.snap() });
  else if (S.mode === 'b' && V.rl && V.rl.svg && V.rl.svg.isConnected && V.ring) {
    V.bview = V.ring.state();
    const old = new Map();
    for (const el of V.rl.svg.querySelectorAll('.gv-n:not(.focus):not(.gv-die), .gv-sp:not(.gv-die), .gv-chip:not(.gv-die), .gv-band:not(.gv-die)')) old.set(rkey(el), el.outerHTML);
    V.tcarry = Object.assign(base, { old });
  } else if (S.mode === 'c') {
    const h = $('#gvcols');
    if (h) V.tcarry = Object.assign(base, { left: h.scrollLeft, tops: Object.fromEntries([...h.querySelectorAll('.gv-col[data-ci]')].map((c) => { const b = c.querySelector('.gv-colb'); return [c.dataset.ci, b ? b.scrollTop : 0]; })) });
  }
}
const rkey = (el) => el.tagName + ' ' + (el.dataset.id || el.dataset.e || el.dataset.chip || '');
const motion = () => (matchMedia('(prefers-reduced-motion: reduce)').matches ? 0 : 450);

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

function nbRows(r) {
  const t = r.terms || [];
  return (r.rows || []).map((row) => Object.assign({}, row, { x: t[row.x], cls: row.cls == null ? null : t[row.cls], p: row.p == null ? undefined : t[row.p] }));
}

function nb(u, g, off, size, opt = {}) {
  const text = (opt.text || '').toLowerCase();
  const sort = g.n > BIG ? 'name' : (opt.sort || 'deg');
  const ex = opt.excl || [];
  return memo(`nb ${u} ${g.key} ${off} ${size} ${sort} ${text} ${ex.join(' ')}`, async () => {
    const r = await gq('nb', { iri: u, p: g.p, dir: g.dir, off, size, sort, text, ex, ...clsQ(), gr_off: offGr() });
    const rows = nbRows(r).map((row) => rowNode(row.x, row.cls, { deg: row.deg != null ? +row.deg : null, key: g.key, pq: g.pq, dir: g.dir }));
    return { rows, total: filtered() || text ? r.total : g.n, sort };
  });
}

function nb2(u, limit, ex) {
  const off = Object.entries(V.S.pred).filter(([, v]) => v === 'off').map(([k]) => k.slice(k.indexOf(' ') + 1));
  const d = V.S.dir;
  return memo(`nb2 ${u} ${limit} ${d} ${off.join(' ')} ${(ex || []).join(' ')}`, async () => {
    const r = await gq('nb', { iri: u, dir: d, size: limit, ex: ex || [], pred_off: off, ...clsQ(), gr_off: offGr() });
    return nbRows(r).map((row) => rowNode(row.x, row.cls, { key: row.dir + ' ' + row.p.iri, pq: row.p.qname || qname(row.p.iri), dir: row.dir }));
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
  if (!groups.some((g) => g.state === 'show')) {
    const top = groups.filter((g) => g.state === 'count' && !S.pred[g.key]).sort((a, b) => b.n - a.n)[0];
    if (top) top.state = 'show';
  }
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
      <div class="gv-hs" id="gvhs"></div>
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
  if (V && V.el === el && el.querySelector('.gv')) {
    fromUrl(p);
    syncUrl(false);
    modeTabs();
    $('#gvat').textContent = '@ ' + (ver() ? 'v' + ver() : 'v' + C.head);
    return render();
  }
  V = { el, S: loadS(), cache: new Map(), pend: new Map(), ac: new AbortController(), busy: 0, graphs: [], seq: 0, gq: null, hops: {}, menu: null };
  fromUrl(p);
  syncUrl(false);
  el.innerHTML = shellHtml();
  document.title = 'Quadra · Graph';
  applyW();
  bindResize();
  bindTop();
  return start();
}

function fromUrl(p) {
  const S = V.S;
  const want = p.get('iri') || p.get('focus');
  if (want) { const w = wbState(), pv = /^\d+$/.test(p.get('v') || '') ? +p.get('v') : null; if ((w.ver || null) !== pv) { w.ver = pv; writeJ(WBKEY, w); } }
  if (p.get('mode') && MODES.some((m) => m[0] === p.get('mode'))) S.mode = p.get('mode');
  const h = +p.get('hops');
  if (h >= 1 && h <= 3) S.hops = h;
  const st = history.state && history.state.gv;
  if (st && Array.isArray(st.trail)) S.trail = st.trail.slice();
  if (want && want !== S.focus) { if (st) resetFocus(want); else setFocus(want, true); }
  if (want && p.has('sel')) S.sel = want;
  save();
}

async function start() {
  const mine = V;
  C.api('/api/graphs').then((g) => {
    if (V !== mine) return;
    V.graphs = g.items || [];
    const t = V.graphs.reduce((a, x) => a + (x.triples || 0), 0);
    V.gcount = V.graphs.reduce((a, x) => a + (x.graphs || 1), 0);
    const st = $('#gvstats');
    if (st) st.textContent = `${n(t)} triples · ${n(V.gcount)} graphs`;
    $$('[data-gtot]').forEach((e) => { e.textContent = n(V.gcount); });
  }, () => {});
  $('#gvat').textContent = '@ ' + (ver() ? 'v' + ver() : 'v' + C.head);
  if (!V.S.focus && V.S.mode !== 's') {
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
      const typing = /INPUT|TEXTAREA|SELECT/.test(document.activeElement.tagName);
      if (e.altKey && !typing && (e.key === 'ArrowLeft' || e.key === 'ArrowRight')) { e.preventDefault(); if (e.key === 'ArrowLeft') history.back(); else history.forward(); return; }
      if (e.key === 'Enter' && !typing && !e.altKey && V.S.mode === 's' && V.sc && V.sc.sel && !(e.target.closest && e.target.closest('button, a'))) { e.preventDefault(); toInst(V.sc.sel); return; }
      if (e.key === 'Enter' && !typing && !e.altKey && !isSI() && !(e.target.closest && e.target.closest('button, a, [data-rz]'))) { const u = V.S.sel; if (u && u !== V.S.focus && !u.startsWith('chip:')) { e.preventDefault(); setFocus(u); return; } }
      if (e.key === 'Escape') { closeMenu(); if (V.tp && V.tp.open) tpToggle(false); const r = V.el.querySelector('.gv-res.drop'); if (r) r.classList.add('hidden'); }
    });
    document.addEventListener('click', (e) => {
      if (!V || !V.menu || V.menu.contains(e.target)) return;
      closeMenu();
    });
    window.addEventListener('resize', () => { if (V && V.el.querySelector('.gv') && V.lastW !== innerWidth) { V.lastW = innerWidth; closeMenu(); render(); } });
  }
  V.lastW = innerWidth;
}

function closeMenu() { if (V && V.menu) { V.menu.remove(); V.menu = null; } if (V) $$('.gv-vis[aria-expanded=true]').forEach((b) => b.setAttribute('aria-expanded', 'false')); }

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
    syncUrl(true);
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
  if (m === 'i' && V.S.mode === 's' && V.sc && V.sc.sel) { toInst(V.sc.sel); return; }
  if (m === 's') V.wantCls = true;
  if (V.qg) { V.view = V.qg.view(); }
  V.S.mode = m;
  save();
  syncUrl(true);
  modeTabs();
  render();
}

function setFocus(u, quiet, trail, sel) {
  const S = V.S;
  if (trail) S.trail = trail;
  else if (S.focus && S.focus !== u) S.trail = S.trail.filter((x) => x !== u && x !== S.focus).concat([S.focus]).slice(-6);
  resetFocus(u);
  if (sel) S.sel = sel;
  save();
  syncUrl(!quiet);
  if (!quiet) render();
}
function resetFocus(u) {
  const S = V.S;
  V.carry = null;
  if (V.qg && S.mode === 'a' && S.focus && S.focus !== u && V.el.querySelector('#gvstage .gv-qg')) V.carry = { from: S.focus, to: u, view: V.qg.view(), pos: V.qg.world() };
  S.focus = u;
  S.sel = null;
  S.exp = [];
  S.more = {};
  S.cols = [{ iri: u }];
  V.view = null;
  V.bview = null;
}
function syncUrl(push) {
  const S = V.S;
  if (!S.focus) return;
  const url = '/graph?' + new URLSearchParams(Object.assign({ iri: S.focus, mode: S.mode, hops: String(S.hops) }, ver() ? { v: ver() } : {}));
  let L = vlog();
  const k0 = curK(), i = k0 ? L.log.findIndex((e) => e.k === k0) : -1;
  if (push && location.pathname + location.search !== url) {
    const k = vkey();
    history.pushState({ gv: { trail: S.trail.slice(), k } }, '', url);
    L = vlog();
    L.log.push(vent(k, L.log.some((e) => e.k === k0) ? L.log.find((e) => e.k === k0).seg : ++L.seg));
    return vput(L);
  }
  const k = k0 || vkey();
  if (i >= 0) Object.assign(L.log[i], vent(k, L.log[i].seg));
  else L.log.push(vent(k, ++L.seg));
  vput(L);
  history.replaceState(Object.assign({}, history.state, { gv: { trail: S.trail.slice(), k } }), '', url);
}
const LOGK = 'quadra.gvlog';
function vlog() { try { const L = JSON.parse(sessionStorage.getItem(LOGK) || 'null'); if (L && Array.isArray(L.log)) return L; } catch (_) {} return { log: [], seg: 0 }; }
function vput(L) { if (L.log.length > 2000) L.log = L.log.slice(-2000); try { sessionStorage.setItem(LOGK, JSON.stringify(L)); } catch (_) {} }
function curK() { return (history.state && history.state.gv && history.state.gv.k) || null; }
function vkey() { return Date.now().toString(36) + Math.random().toString(36).slice(2, 8); }
function vent(k, seg) { const S = V.S; return { k, seg, iri: S.focus, mode: S.mode, hops: S.hops, v: ver(), n: (V.names && V.names[S.focus]) || '' }; }
function vcut() {
  const k = curK();
  if (!k) return;
  const L = vlog(), i = L.log.findIndex((e) => e.k === k);
  if (i < 0) return;
  const s = L.log[i].seg, nl = L.log.filter((e, j) => j <= i || e.seg !== s);
  if (nl.length !== L.log.length) { L.log = nl; vput(L); }
}
if (!history.__gvcut) {
  const hp = history.pushState;
  history.pushState = function (...a) { vcut(); return hp.apply(this, a); };
  history.__gvcut = true;
}
function navPos() {
  const L = vlog(), k = curK(), i = k ? L.log.findIndex((e) => e.k === k) : -1;
  const seg = i >= 0 ? L.log.filter((e) => e.seg === L.log[i].seg) : [];
  return { L, i, seg, j: i >= 0 ? seg.indexOf(L.log[i]) : -1 };
}
function vname(e) { return e.n || (V.names && V.names[e.iri]) || local(qname(e.iri)); }
function navHtml() {
  const P = navPos();
  return `<div class="gv-hist"><div class="gv-nbg"><button type="button" class="gv-nb" data-nav="-1" aria-label="Back"${P.j > 0 ? '' : ' disabled'}>${IC.prev}</button><button type="button" class="gv-nb" data-nav="1" aria-label="Forward"${P.j >= 0 && P.j < P.seg.length - 1 ? '' : ' disabled'}>${IC.next}</button></div><button type="button" class="gv-vis" aria-label="Visited" aria-haspopup="listbox" aria-expanded="false"${P.L.log.length ? '' : ' disabled'}>${IC.clock}${IC.down}</button></div>`;
}
function visMenu(anchor) {
  const open = V.menu && V.menu.classList.contains('vis');
  closeMenu();
  if (open) return;
  const P = navPos(), k = curK(), all = P.L.log.slice().reverse();
  const cs = P.i >= 0 ? P.L.log[P.i].seg : null;
  const MN = Object.fromEntries(MODES);
  const m = document.createElement('div');
  m.className = 'wb-menu vis';
  m.innerHTML = `<label class="gv-vf">${IC.search(12)}<input placeholder="Filter" aria-label="Filter visited" autocomplete="off" spellcheck="false"></label><div class="wb-ml" role="listbox" aria-label="Visited"></div><div class="gv-vft"><span class="mono"></span><button type="button" data-more>More</button></div>`;
  document.body.appendChild(m);
  V.menu = m;
  anchor.setAttribute('aria-expanded', 'true');
  const inp = m.querySelector('input'), list = m.querySelector('.wb-ml'), ft = m.querySelector('.gv-vft span'), more = m.querySelector('[data-more]');
  let lim = 50;
  const off = (e) => (e.seg === cs ? P.seg.indexOf(e) - P.j : null);
  const meta = (e) => [MN[e.mode] || '', e.mode === 'c' || e.mode === 's' || e.mode === 'i' ? '' : e.hops === 1 ? '1 hop' : e.hops + ' hops', e.v ? 'v' + e.v : ''].filter(Boolean).join(' · ');
  const draw = () => {
    const q = inp.value.trim().toLowerCase();
    const rows = q ? all.filter((e) => vname(e).toLowerCase().includes(q) || e.iri.toLowerCase().includes(q)) : all;
    const sh = rows.slice(0, lim);
    list.innerHTML = sh.map((e) => { const o = off(e); return `<button type="button" role="option" data-vk="${esc(e.k)}" class="${e.k === k ? 'on' : ''}" aria-selected="${e.k === k}" title="${esc(e.iri)}"><span class="gv-vo mono">${o === null ? '' : o === 0 ? '<i></i>' : (o > 0 ? '+' : '-') + Math.abs(o)}</span><span class="t mono">${esc(vname(e))}</span><span class="wb-ms">${esc(meta(e))}</span></button>`; }).join('');
    ft.textContent = (sh.length ? `1–${n(sh.length)}` : '0') + ` of ${n(rows.length)}`;
    more.hidden = sh.length >= rows.length;
  };
  draw();
  const r = anchor.getBoundingClientRect();
  m.style.left = Math.max(8, Math.min(r.left, innerWidth - m.offsetWidth - 8)) + 'px';
  m.style.top = r.bottom + 6 + 'px';
  m.style.maxHeight = Math.max(160, innerHeight - r.bottom - 14) + 'px';
  inp.addEventListener('input', () => { lim = 50; draw(); list.scrollTop = 0; });
  inp.addEventListener('keydown', (e) => { if (e.key === 'Enter') { const b = list.querySelector('[data-vk]'); if (b) b.click(); } });
  m.addEventListener('click', (e) => {
    e.stopPropagation();
    if (e.target.closest('[data-more]')) { lim += 50; draw(); return; }
    const b = e.target.closest('[data-vk]');
    if (!b) return;
    closeMenu();
    jump(b.dataset.vk);
  });
  if (!matchMedia('(pointer: coarse)').matches) inp.focus();
}
function jump(k) {
  const P = navPos();
  const t = P.seg.findIndex((e) => e.k === k);
  if (t >= 0 && P.j >= 0) { if (t !== P.j) history.go(t - P.j); return; }
  const e = P.L.log.find((x) => x.k === k);
  if (!e) return;
  const w = wbState();
  if ((w.ver || null) !== (e.v || null)) { w.ver = e.v || null; writeJ(WBKEY, w); V.cache.clear(); $('#gvat').textContent = '@ ' + (w.ver ? 'v' + w.ver : 'v' + C.head); }
  V.S.mode = e.mode;
  V.S.hops = e.hops;
  modeTabs();
  setFocus(e.iri);
}
function focusOn(u) {
  if (u === V.S.focus) select(u);
  else setFocus(u, false, null, u);
}
function select(u) {
  V.S.sel = u;
  save();
  if (V.qg && V.S.mode === 'a') V.qg.select(u);
  if (V.S.mode === 'b') { $$('.gv-ring [data-id]').forEach((g) => g.classList.toggle('sel', g.dataset.id === u)); if (V.ring && V.ring.refix) V.ring.refix(); }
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
  if (V.animP) { if (!V.animW) { V.animW = true; V.animP.then(() => { V.animW = false; done(); }); } return; }
  sheetPad();
  const k = curK(), nm = V.S.focus && V.names && V.names[V.S.focus];
  if (k && nm) { const L = vlog(), e = L.log.find((x) => x.k === k); if (e && e.iri === V.S.focus && e.n !== nm) { e.n = nm; vput(L); } }
  V.seq++;
  window.__gv = snapshot();
  C.ready('gv');
}
function snapshot() {
  const S = V.S;
  const m = V.model;
  return {
    mode: S.mode, focus: S.focus, sel: S.sel, hops: S.hops, dir: S.dir, pred: Object.assign({}, S.pred), cls: Object.assign({}, S.cls), clsAll: S.clsAll !== false, gr: Object.assign({}, S.gr), exp: S.exp.slice(), cols: S.cols.map((c) => Object.assign({}, c)),
    si: isSI() ? V.sx || null : null,
    drawn: m && !isSI() ? [...m.nodes.keys()] : [], groups: m ? m.groups.map((g) => ({ key: g.key, pq: g.pq, n: g.n, state: g.state, shown: g.nodes ? g.nodes.length : 0, rest: g.rest })) : [],
    seq: V.seq,
  };
}

async function render() {
  const S = V.S;
  const body = $('#gvbody');
  if (!body) return;
  const tc = V.tcarry && V.tcarry.focus === S.focus && V.tcarry.mode === S.mode && V.tcarry.hops === S.hops ? V.tcarry : null;
  V.tcarry = null;
  const my = (V.rseq = (V.rseq || 0) + 1);
  newGen();
  if (isSI()) {
    closeMenu();
    body.classList.add('loading');
    let panel = null;
    try {
      panel = await (S.mode === 's' ? renderS(my) : renderI(my));
    } catch (e) {
      if (my !== V.rseq) return;
      body.innerHTML = `<div class="wb-err mono gv-fail">${esc(e.message || String(e))}</div>`;
    } finally {
      if (my === V.rseq) {
        body.classList.remove('loading');
        const st = V.ig;
        if (S.mode === 'i' && st && st.center && V.zz) { const el = $(`.gv-sx [data-gk="${CSS.escape(st.center)}"]`); st.center = null; if (el) V.zz.center(el); }
        const wait = [panel, V.spend].filter(Boolean);
        if (wait.length) Promise.all(wait).then(() => { if (my === V.rseq) done(); }, () => { if (my === V.rseq) done(); }); else done();
      }
    }
    return;
  }
  const hs0 = $('#gvhs');
  if (hs0) hs0.innerHTML = '';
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
    drawLegend(E);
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
      if (tc) holdCols(tc);
      drawLegend(cols[0] && cols[0].f);
    } else {
      const m = await model();
      if (my !== V.rseq) return;
      V.model = m;
      body.innerHTML = layoutHtml();
      bindLayout();
      drawLegend(m.f);
      V.hold = tc;
      try { if (S.mode === 'a') drawA(m); else drawB(m); } finally { V.hold = null; }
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
  return `<div class="gv-sbox${inline ? ' inline' : ''}"><label class="gv-search">${IC.search()}<i class="gv-spin"></i><input placeholder="${isSI() ? 'Find class or instance' : 'Search nodes'}" autocomplete="off" spellcheck="false" aria-label="Search nodes" value="${esc(V.sq || '')}"><span class="wb-kbd mono">/</span></label><div class="gv-res${inline ? '' : ' drop'} hidden" role="listbox"></div></div>`;
}

function crumbs() {
  const S = V.S;
  if (!S.focus) return '<div class="gv-crumbs"></div>';
  const t = S.trail.slice(-2);
  const nm = (u) => V.names[u] || local(qname(u));
  const cr = (u, w, f) => { const x = nm(u), y = fitW(x, w, f) || fitW(local(qname(u)), w, f) || '…'; return { t: esc(y), ti: y !== x ? ` title="${esc(x)}"` : '' }; };
  const parts = t.map((u, i) => { const c = cr(u, 96, fnt(400, 13)); return `<button class="gv-cr" data-go="${esc(u)}" data-gi="${S.trail.length - t.length + i}"${c.ti}>${c.t}</button>`; });
  const cf = cr(S.focus, S.mode === 'b' && S.sel && S.sel !== S.focus ? 150 : 220, fnt(600, 13));
  parts.push(`<span class="gv-cr on"${cf.ti}>${cf.t}</span>`);
  if (S.mode === 'b' && S.sel && S.sel !== S.focus) { const c = cr(S.sel, 110, fnt(400, 12)); parts.push(`<span class="gv-cr sel"${c.ti}>${c.t}</span>`); }
  return `<div class="gv-crumbs">${parts.join('<span class="gv-csep">›</span>')}</div>`;
}

function layoutHtml() {
  const S = V.S;
  V.names = V.names || {};
  if (V.model) for (const [k, x] of V.model.nodes) V.names[k] = x.name;
  const nw = narrow();
  if (S.mode === 'a') {
    return `<div class="gv-a">
      ${nw ? `<div class="gv-ntop"><div class="gv-nrow">${navHtml()}${searchHtml(false)}</div><div class="gv-fchips" id="gvfchips"></div></div>` : `<aside class="gv-rail wb-panel"><div class="gv-rs">${searchHtml(true)}</div><div class="gv-rf" id="gvrail"></div></aside>`}
      <section class="gv-canvas${nw ? '' : ' wb-panel'}">
        ${nw ? '' : `<div class="gv-ch"><div class="gv-chl">${navHtml()}${crumbs()}</div><div class="gv-chr"><span class="gv-cnt mono" id="gvcnt"></span><div class="gv-zoom"><button data-z="out" aria-label="Zoom out">−</button><button data-z="fit">Fit</button><button data-z="in" aria-label="Zoom in">+</button></div></div></div>`}
        <div class="gv-stage" id="gvstage">${nw ? '<span class="gv-cnt float mono" id="gvcnt"></span><div class="gv-zoom v"><button data-z="in" aria-label="Zoom in">+</button><button data-z="out" aria-label="Zoom out">−</button></div>' : ''}</div>
      </section>
      ${nw ? '' : rzHtml('p')}<aside class="gv-panel${nw ? ' gv-sht' : ' wb-panel'}" id="gvpanel" hidden></aside>
      <div class="gv-sheet hidden" id="gvsheet"></div>
    </div>`;
  }
  if (S.mode === 'b') {
    return `<div class="gv-b${nw ? '' : ' wb-panel'}">
      <div class="gv-stage" id="gvstage">${nw ? '<span class="gv-cnt float mono" id="gvcnt"></span>' : ''}</div>
      <div class="gv-card gv-bs">${nw ? `<div class="gv-nrow">${navHtml()}${searchHtml(false)}</div>` : `${searchHtml(false)}<div class="gv-nrow">${navHtml()}${crumbs()}</div>`}<div class="gv-hops" id="gvhops">${[1, 2, 3].map((h) => `<button data-hop="${h}" class="${S.hops === h ? 'on' : ''}"><span>${h === 1 ? '1 hop' : nw ? h : h + ' hops'}</span><b class="mono" data-hn="${h}">${hopText(h)}</b></button>`).join('')}</div></div>
      <div class="gv-card gv-sectors${nw ? ' gv-sht' : ''}" id="gvrail"></div>
      ${nw ? '<aside class="gv-card gv-panel gv-sht" id="gvpanel" hidden></aside>' : `<div class="gv-pw">${rzHtml('p')}<aside class="gv-card gv-panel" id="gvpanel" hidden></aside></div>`}
      ${nw ? '' : '<div class="gv-bbar"><div class="gv-card gv-zbar"><span class="mono" id="gvcnt"></span><div class="gv-zoom"><button data-z="out" aria-label="Zoom out">−</button><button data-z="fit">Fit</button><button data-z="in" aria-label="Zoom in">+</button></div></div></div>'}
    </div>`;
  }
  return `<div class="gv-c">
    <div class="gv-strip">${navHtml()}${nw ? '' : searchHtml(false)}<div class="gv-path" id="gvpath"></div>${nw ? '' : '<div class="gv-sa"><button class="gv-btn" id="gvsave" type="button">Save path</button><button class="gv-btn" id="gvsparql" type="button">As SPARQL</button></div>'}</div>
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
  $$('[data-go]').forEach((b) => b.addEventListener('click', () => setFocus(b.dataset.go, false, V.S.trail.slice(0, +b.dataset.gi))));
  $$('[data-nav]').forEach((b) => b.addEventListener('click', () => history.go(+b.dataset.nav)));
  $$('.gv-vis').forEach((b) => b.addEventListener('click', (e) => { e.stopPropagation(); visMenu(b); }));
  const hops = $('#gvhops');
  if (hops) hops.addEventListener('click', (e) => { const b = e.target.closest('[data-hop]'); if (b) setHops(+b.dataset.hop); });
  const sv = $('#gvsave'), sq = $('#gvsparql');
  if (sv) sv.addEventListener('click', savePath);
  if (sq) sq.addEventListener('click', () => toWorkbench('Path from ' + local(qname(V.S.focus)), pathQuery()));
}

function setHops(h) { V.S.hops = h; save(); syncUrl(true); render(); }

function zoom(z) {
  if (isSI() && V.zz) { if (z === 'fit') V.zz.home(); else V.zz.zoomBy(z === 'in' ? 1.25 : 1 / 1.25); done(); return; }
  if (V.S.mode === 'a' && V.qg) { if (z === 'fit') V.qg.fit(); else V.qg.zoomBy(z === 'in' ? 1.4 : 1 / 1.4); done(); return; }
  if (V.S.mode === 'b' && V.ring) { if (z === 'fit') V.ring.fit(); else V.ring.zoomBy(z === 'in' ? 1.4 : 1 / 1.4); done(); }
}

function bindSearch(box) {
  const inp = box.querySelector('input');
  const res = box.querySelector('.gv-res');
  const lab = box.querySelector('.gv-search');
  let t = null, ctl = null, bt = null;
  const idle = () => { clearTimeout(bt); lab.classList.remove('busy'); };
  const run = async (page, size, quiet) => {
    const s = inp.value.trim();
    V.sq = s;
    if (ctl) ctl.abort();
    idle();
    if (!s) { ctl = null; delete res.dataset.pend; res.classList.add('hidden'); res.innerHTML = ''; return; }
    const mine = ctl = new AbortController();
    res.dataset.pend = '';
    bt = setTimeout(() => { if (mine === ctl) lab.classList.add('busy'); }, 150);
    try {
      const r = await track(C.api('/api/search?' + new URLSearchParams({ q: s, size: String(size), page: String(page) }), { signal: mine.signal }));
      if (mine !== ctl) return;
      const items = r.items || [];
      const total = r.total || 0;
      const shown = (page - 1) * size + items.length;
      res.innerHTML = items.map((it, i) => { const ty = (it.types || [])[0]; return `<button class="gv-ri${i === 0 && page === 1 ? ' first' : ''}" data-pick="${esc(it.iri)}"${it.has_instances || (it.types || []).some((t) => CLS_T.includes(t.iri)) ? ' data-pc' : ''} role="option">${swatch(ty ? ty.iri : null)}${nmHtml({ name: it.label || local(it.qname || it.iri), clsName: ty ? (ty.label || local(ty.iri)) : '', qname: it.qname, iri: it.iri }, 'nm' + (it.label ? '' : ' mono'))}</button>`; }).join('')
        + (total > shown || page > 1 ? `<div class="gv-rmore">${size === SPAGE ? `<button data-more>${n(total - shown)} more matches</button>` : `<span class="mono">${n((page - 1) * size + 1)}–${n(shown)} of ${n(total)}${r.total_capped ? '+' : ''}</span><span class="gv-pgs"><button class="wb-pg step" data-spg="${page - 1}" ${page <= 1 ? 'disabled' : ''} aria-label="Previous page">‹</button><button class="wb-pg step" data-spg="${page + 1}" ${shown >= total ? 'disabled' : ''} aria-label="Next page">›</button></span>`}</div>` : '')
        + (!items.length ? '<div class="wb-none">0 matches</div>' : '');
      res.classList.remove('hidden');
      res.dataset.size = size;
      res.dataset.page = page;
    } catch (e) {
      if (mine !== ctl) return;
      res.innerHTML = `<div class="wb-err mono">${esc(e.message)}</div>`; res.classList.remove('hidden');
    }
    if (mine === ctl) idle();
    if (mine !== ctl || t) return;
    delete res.dataset.pend;
    if (!quiet) done();
  };
  inp.addEventListener('input', () => { clearTimeout(t); res.dataset.pend = ''; t = setTimeout(() => { t = null; run(1, SPAGE); }, 120); });
  inp.addEventListener('focus', () => { if (inp.value.trim() && !res.innerHTML) run(1, SPAGE); else if (inp.value.trim()) res.classList.remove('hidden'); });
  inp.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') { const f = res.querySelector('[data-pick]'); if (f) pick(f.dataset.pick, f.hasAttribute('data-pc')); }
    if (e.key === 'Escape') { inp.value = ''; V.sq = ''; res.classList.add('hidden'); res.innerHTML = ''; }
  });
  res.addEventListener('click', (e) => {
    e.stopPropagation();
    const p = e.target.closest('[data-pick]');
    if (p) { pick(p.dataset.pick, p.hasAttribute('data-pc')); return; }
    if (e.target.closest('[data-more]')) { run(1, 20); return; }
    const g = e.target.closest('[data-spg]');
    if (g && !g.disabled) run(+g.dataset.spg, 20);
  });
  if (res.classList.contains('drop')) document.addEventListener('click', (e) => { if (!box.contains(e.target)) res.classList.add('hidden'); });
  if (V.sq && box.classList.contains('inline')) V.spend = run(1, SPAGE, true);
  const pick = (u, isCls) => { res.classList.add('hidden'); inp.blur(); if (V.S.mode === 's' && !isCls) toInst(u); else if (V.S.mode === 'i' && isCls) toSchema(u); else setFocus(u); };
}

function railSections(m) {
  const S = V.S;
  const f = m.f;
  const g = m.groups;
  const vis = g.filter((x) => x.state !== 'off').length;
  const hopsHtml = `<div class="gv-hrow"><span class="gv-lab">Hops</span><div class="gv-seg mono" data-seg="hops">${[1, 2, 3].map((h) => `<button data-hop="${h}" class="${S.hops === h ? 'on acc' : ''}">${h}</button>`).join('')}</div><div class="gv-seg" data-seg="dir">${[['out', 'Out'], ['in', 'In'], ['both', 'Both']].map(([k, l]) => `<button data-dir="${k}" class="${S.dir === k ? 'on' : ''}">${l}</button>`).join('')}</div></div>`;
  const predHtml = `<div class="gv-sec"><div class="gv-sh"><span>Predicates</span><span class="mono">${n(g.length)}</span></div>${g.map((x) => `<button class="gv-row ${x.state}" data-pred="${esc(x.key)}" aria-pressed="${x.state === 'show'}" title="${esc(x.dir + ' ' + x.pq)}"><i class="gv-box${x.state === 'show' ? ' on' : ''}"></i><span class="nm mono">${x.dir === 'in' ? '<span class="gv-in">←</span>' : ''}${brk(x.pq)}</span><span class="n mono">${n(x.n)}</span></button>`).join('') || '<div class="wb-none">0</div>'}</div>`;
  const on = f.graphs.filter((x) => S.gr[x.iri] !== false).length;
  const grHtml = `<div class="gv-sec"><div class="gv-sh"><span>Named graphs</span><span class="mono">${n(f.graphs.length)} of <span data-gtot>${n(V.gcount || V.graphs.length)}</span></span></div>${f.graphs.map((x) => `<button class="gv-row${S.gr[x.iri] === false ? ' off' : ''}" data-gr="${esc(x.iri)}" aria-pressed="${S.gr[x.iri] !== false}"><i class="gv-box${S.gr[x.iri] !== false ? ' on' : ''}"></i><span class="nm mono">${esc(x.key)}</span><span class="n mono">${n(x.n)}</span></button>`).join('') || '<div class="wb-none">0</div>'}</div>`;
  return { hopsHtml, predHtml, grHtml, vis, on };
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
    if (!narrow()) { host.innerHTML = R.hopsHtml + R.predHtml + R.grHtml; bindFilters(host); return; }
    const fc = $('#gvfchips');
    fc.innerHTML = `<button class="gv-fc acc" data-sheet="hops">${S.hops} hop${S.hops > 1 ? 's' : ''}</button><button class="gv-fc" data-sheet="pred">Predicates <b class="mono">${R.vis}/${m.groups.length}</b></button><button class="gv-fc" data-sheet="gr">Graphs <b class="mono">${R.on}</b></button>`;
    fc.addEventListener('click', (e) => { const b = e.target.closest('[data-sheet]'); if (b) openSheet(b.dataset.sheet); });
    if (V.sheet) openSheet(V.sheet);
    return;
  }
  const grs = m.f.graphs;
  host.innerHTML = `<div class="gv-sech"><span class="gv-lab">Sectors</span><span class="gv-by">Group by <b>predicate</b></span>${narrow() ? '<button class="gv-handle" data-handle aria-label="Sectors"></button>' : ''}</div><div class="gv-secl">${m.groups.map((g) => {
    const l = look(g.cls);
    const lab = { show: 'Shown', count: 'Count', off: 'Off' }[g.state];
    return `<div class="gv-srow ${g.state}"><i class="gv-bar" style="--c:var(${l.color})"></i><button class="nm" data-sec="${esc(g.key)}" title="${esc(g.dir + ' ' + g.pq)}">${g.dir === 'in' ? '<span class="gv-in">←</span>' : ''}${brk(g.pq)}</button><span class="n mono">${n(g.n)}</span><button class="gv-st ${g.state}" data-state="${esc(g.key)}">${lab}</button></div>`;
  }).join('')}</div>${grs.length ? `<div class="gv-gchips">${grs.slice(0, 3).map((x) => `<button class="gv-gc${S.gr[x.iri] === false ? ' off' : ''}" data-gr="${esc(x.iri)}" aria-pressed="${S.gr[x.iri] !== false}" title="${esc(x.iri)}">${brk(x.key)}</button>`).join('')}${grs.length > 3 ? `<button class="gv-gmore mono" data-gmore>+${grs.length - 3}</button>` : ''}</div>` : ''}`;
  bindFilters(host);
  const gm = host.querySelector('[data-gmore]');
  if (gm) gm.addEventListener('click', (e) => { e.stopPropagation(); gmenu(gm, grs); });
  const hd = host.querySelector('[data-handle]');
  host.classList.toggle('min', narrow() && V.secMin !== false);
  if (hd) hd.addEventListener('click', () => { V.secMin = !host.classList.contains('min'); host.classList.toggle('min', V.secMin); sheetPad(); });
}

const LEGMAX = 40;
const tpSize = () => narrow() ? 10 : 14;
function tpS() {
  if (!V.tp) V.tp = { open: false, text: '', sort: 'count', page: 0, res: null, resK: '', all: null, allV: null, cache: new Map(), view: [] };
  const T = V.tp;
  if (T.allV !== (ver() || '')) { T.all = null; T.allV = ver() || ''; }
  return T;
}
const tpKey = () => { const T = tpS(); return [ver() || '', T.text, T.sort, T.page, tpSize()].join('|'); };
function tpFetch(text, sort, page) {
  const T = tpS(), size = tpSize(), k = [ver() || '', text, sort, page, size].join('|');
  if (!T.cache.has(k)) {
    const q = { text, sort, off: String(page * size), size: String(size) };
    if (ver()) q.version = String(ver());
    const p = C.api('/api/graph/classes?' + new URLSearchParams(q));
    p.catch(() => T.cache.delete(k));
    T.cache.set(k, p);
  }
  return T.cache.get(k);
}

function drawLegend(f) {
  const host = $('.gv-canvas') || $('.gv-bbar') || $('.gv-b') || $('.gv-cbody');
  if (!host) return;
  const T = tpS(), nw = narrow();
  const cl = (f && f.classes) || [];
  T.view = cl;
  const on = cl.filter((c) => clsOn(c.iri)).length;
  const rest = Math.max(0, cl.length - LEGMAX);
  const chips = cl.slice(0, LEGMAX).map((c) => { const o = clsOn(c.iri); return `<button class="gv-lc${o ? '' : ' off'}" data-tcls="${esc(c.iri)}" aria-pressed="${o}" title="${esc(c.name)}">${swatch(c.iri)}<span class="nm mono">${esc(c.name)}</span><span class="n mono">${n(c.n)}</span></button>`; }).join('');
  const el = document.createElement('div');
  el.className = 'gv-leg';
  el.id = 'gvleg';
  el.innerHTML = nw
    ? `<button class="gv-lega" data-topen aria-expanded="${T.open}">Types <b class="mono">${on}/${cl.length}</b></button><div class="gv-legc">${chips}${rest ? `<button class="gv-legm mono" data-topen data-more="${rest}">+${n(rest)}</button>` : ''}</div>`
    : `<span class="gv-legl">Types</span><div class="gv-legc">${chips}<button class="gv-legm mono" data-topen data-more="${rest}" hidden>+${n(rest)}</button></div><button class="gv-lega" data-topen aria-expanded="${T.open}">All types <b class="mono" data-tall>${T.all == null ? '' : n(T.all)}</b></button>`;
  if (host.classList.contains('gv-bbar')) host.prepend(el); else host.appendChild(el);
  el.addEventListener('click', (e) => {
    const c = e.target.closest('[data-tcls]');
    if (c) { toggleCls(c.dataset.tcls); return; }
    if (e.target.closest('[data-topen]')) { e.stopPropagation(); tpToggle(!T.open || !!e.target.closest('.gv-legm')); }
  });
  if (!nw) { legFit(el); new ResizeObserver(() => { if (el.isConnected) legFit(el); }).observe(el); }
  if (T.all == null) {
    el.dataset.pend = '';
    const v0 = T.allV;
    tpFetch('', 'count', 0).then((r) => { if (T.allV === v0) T.all = r.all; }, () => {}).then(() => {
      delete el.dataset.pend;
      if (!el.isConnected) return;
      const b = el.querySelector('[data-tall]');
      if (b && T.all != null) { b.textContent = n(T.all); legFit(el); }
      const tp = $('#gvtp');
      if (tp) tpFill(tp);
      done();
    });
  }
  tpDraw();
}

function legFit(el) {
  const box = el.querySelector('.gv-legc'), more = box && box.querySelector('.gv-legm');
  if (!more || narrow()) return;
  const cs = [...box.querySelectorAll('.gv-lc')], rest = +more.dataset.more || 0;
  cs.forEach((c) => { c.hidden = false; });
  more.hidden = !rest;
  const over = () => box.scrollWidth > box.clientWidth + 1;
  let hid = 0;
  if (over()) { more.hidden = false; for (let i = cs.length - 1; i >= 0 && over(); i--) { cs[i].hidden = true; hid++; } }
  more.textContent = '+' + n(rest + hid);
  more.hidden = rest + hid === 0;
  if (V.tp && V.tp.open) { const tp = $('#gvtp'); if (tp) tpPos(tp); }
}

function tpToggle(open) {
  const T = tpS();
  T.open = open;
  $$('#gvleg .gv-lega').forEach((b) => b.setAttribute('aria-expanded', String(open)));
  tpDraw();
  if (open) { const i = $('#gvtp [data-tfilter]'); if (i && !narrow()) i.focus({ preventScroll: true }); }
  done();
}

function tpDraw() {
  const old = $('#gvtp');
  if (old) old.remove();
  const T = tpS(), body = $('#gvbody');
  if (!T.open || !body) return;
  const el = document.createElement('div');
  el.className = 'gv-tp';
  el.id = 'gvtp';
  el.setAttribute('role', 'dialog');
  el.setAttribute('aria-label', 'All types');
  el.innerHTML = `<div class="gv-tph"><span class="gv-tpt">${narrow() ? 'Types' : 'All types'}</span><label class="gv-tpf">${IC.search(12)}<input placeholder="Filter types" value="${esc(T.text)}" autocomplete="off" spellcheck="false" aria-label="Filter types" data-tfilter></label><div class="gv-seg">${[['count', 'Count'], ['name', 'A–Z']].map(([k, l]) => `<button data-ts="${k}" class="${T.sort === k ? 'on' : ''}">${l}</button>`).join('')}</div><button class="gv-tpx" data-tclose aria-label="Close">${IC.x}</button></div>`
    + `<div class="gv-tps"><span class="mono" data-tsum></span><span class="gv-dsp"></span><button class="gv-tpa" data-tall-on>Show all</button><span class="gv-tpd">·</span><button class="gv-tpa" data-tall-off>Hide all</button></div>`
    + `<div class="gv-tpl" data-tl></div><div class="gv-tpft"><span class="mono" data-tft></span><span class="gv-pgs"><button class="wb-pg step" data-tpg="-1" aria-label="Previous page">‹</button><button class="wb-pg step" data-tpg="1" aria-label="Next page">›</button></span></div>`;
  body.appendChild(el);
  el.addEventListener('click', (e) => {
    e.stopPropagation();
    const c = e.target.closest('[data-tcls]');
    if (c) { toggleCls(c.dataset.tcls); return; }
    const s = e.target.closest('[data-ts]');
    if (s) { T.sort = s.dataset.ts; T.page = 0; el.querySelectorAll('[data-ts]').forEach((b) => b.classList.toggle('on', b === s)); tpLoad(el); return; }
    const pg = e.target.closest('[data-tpg]');
    if (pg && !pg.disabled) { T.page = Math.max(0, T.page + +pg.dataset.tpg); tpLoad(el); return; }
    if (e.target.closest('[data-tclose]')) { tpToggle(false); return; }
    if (e.target.closest('[data-tall-on]')) { allCls(true); return; }
    if (e.target.closest('[data-tall-off]')) allCls(false);
  });
  const inp = el.querySelector('[data-tfilter]');
  let t = null;
  inp.addEventListener('input', () => { clearTimeout(t); el.dataset.pend = ''; t = setTimeout(() => { T.text = inp.value.trim(); T.page = 0; tpLoad(el); }, 150); });
  tpFill(el);
  tpPos(el);
  if (T.resK !== tpKey()) tpLoad(el);
}

function tpPos(el) {
  const leg = $('#gvleg'), body = $('#gvbody');
  if (narrow() || !leg || !body) { el.style.right = el.style.bottom = el.style.width = el.style.maxHeight = ''; return; }
  const br = body.getBoundingClientRect(), lr = leg.getBoundingClientRect();
  el.style.right = Math.max(8, br.right - lr.right) + 'px';
  el.style.bottom = Math.round(br.bottom - lr.top + 8) + 'px';
  el.style.width = Math.min(580, Math.round(lr.right - br.left - 8)) + 'px';
  el.style.maxHeight = Math.max(200, Math.round(lr.top - br.top - 16)) + 'px';
}

function tpFill(el) {
  const T = tpS(), r = T.resK === tpKey() ? T.res : null;
  const view = T.view || [], on = view.filter((c) => clsOn(c.iri)).length;
  const all = r ? r.all : T.all;
  el.querySelector('[data-tsum]').textContent = `${n(on)} of ${n(view.length)} in view shown` + (all != null && !narrow() ? ` · ${n(Math.max(0, all - view.length))} not in view` : '');
  const list = el.querySelector('[data-tl]');
  if (r && r.err) list.innerHTML = `<div class="wb-err mono">${esc(r.err)}</div>`;
  else if (r) list.innerHTML = r.rows.map((x) => { const c = x.c, o = clsOn(c.iri); return `<button class="gv-tr${o ? '' : ' off'}" data-tcls="${esc(c.iri)}" aria-pressed="${o}" title="${esc(c.qname || c.iri)}"><i class="gv-box${o ? ' on' : ''}"></i>${swatch(c.iri)}<span class="nm mono">${esc(nameOf(c))}</span><span class="n mono">${n(x.n)}</span></button>`; }).join('') || '<div class="wb-none">0</div>';
  const size = tpSize(), tot = r && !r.err ? r.total : 0, a = tot ? T.page * size + 1 : 0, b = r && !r.err ? T.page * size + r.rows.length : 0;
  el.querySelector('[data-tft]').textContent = r ? `${a ? n(a) + '–' + n(b) : 0} of ${n(tot)}` : '';
  el.querySelector('[data-tpg="-1"]').disabled = T.page <= 0;
  el.querySelector('[data-tpg="1"]').disabled = !r || b >= tot;
}

function tpLoad(el) {
  const T = tpS(), k = tpKey();
  el.dataset.pend = '';
  tpFetch(T.text, T.sort, T.page).catch((e) => ({ err: e.message || String(e), rows: [], total: 0 })).then((r) => {
    if (tpKey() !== k) return;
    if (!r.err && T.page > 0 && T.page * tpSize() >= r.total) { T.page = Math.max(0, Math.ceil(r.total / tpSize()) - 1); tpLoad(el); return; }
    T.res = r;
    T.resK = k;
    if (!r.err && r.all != null) T.all = r.all;
    if (!el.isConnected) return;
    delete el.dataset.pend;
    tpFill(el);
    done();
  });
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
  const body = { hops: R.hopsHtml, pred: R.predHtml, gr: R.grHtml }[k];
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
        nodes.push({ id: s.node.iri, label: disp(s.node).t, tag: s.node.clsName, cls: s.node.cls, x, y, r: 9, color: l.color, shape: l.shape });
        pos.set(s.node.iri, [x, y, th]);
      } else {
        const g = s.chip;
        const id = 'chip:' + g.key;
        const l = look(g.cls);
        nodes.push({ id, chip: s.kind === 'rest' ? '+' + n(g.rest) : n(g.total), chip2: s.kind === 'rest' ? g.clsName : `${local(g.pq)}${g.clsName ? ' · ' + g.clsName : ''}`, chip3: s.kind === 'rest' ? '' : local(g.pq), dash: s.kind === 'count', x, y, r: 10, color: l.color, key: g.key });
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
      nodes.push({ id: k.iri, label: disp(k).t, tag: k.clsName, cls: k.cls, x, y, r: 7, color: l.color, shape: l.shape });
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
  const cy = V.carry, hd = V.hold;
  V.carry = null;
  let anim = null, view = V.view;
  if (hd && hd.pos[V.S.focus]) {
    anim = holdA(d, hd);
    view = hd.view;
  } else if (cy && cy.to === V.S.focus && cy.pos[cy.to] && !V.view) {
    const U = cy.pos[cy.to], O = cy.pos[cy.from], pf = d.nodes.find((x) => x.id === cy.from);
    const rot = O && pf && (pf.x || pf.y) ? Math.atan2(O[1] - U[1], O[0] - U[0]) - Math.atan2(pf.y, pf.x) : 0;
    const c = Math.cos(rot), s = Math.sin(rot);
    const from = {};
    for (const p of d.nodes) {
      const x = p.x, y = p.y;
      p.x = U[0] + x * c - y * s;
      p.y = U[1] + x * s + y * c;
      const o = !p.chip && cy.pos[p.id];
      if (o) { p.x = o[0]; p.y = o[1]; from[p.id] = o; } else from[p.id] = U;
    }
    anim = { from, dur: matchMedia('(prefers-reduced-motion: reduce)').matches ? 0 : 450 };
    view = cy.view;
  }
  const fin = Object.fromEntries(d.nodes.filter((x) => !x.die).map((x) => [x.id, [x.x, x.y]]));
  V.amem = anim && anim.hold && V.amem && V.amem.focus === V.S.focus ? { focus: V.S.focus, pos: Object.assign(V.amem.pos, fin) } : { focus: V.S.focus, pos: fin };
  const box = document.createElement('div');
  box.className = 'gv-qg';
  host.prepend(box);
  V.qg = QuadraGraph.mount(box, { nodes: d.nodes, edges: d.edges, groups: [] }, {
    fixed: true, flat: true, controls: false, keepLabels: true, sel: V.S.sel, view, anim, labelColor: true, allEdgeLabels: true, halo: narrow() ? '--bg' : '--panel',
    onSelect: (id) => { if (!id) return; if (id.startsWith('chip:')) { const g = m.groups.find((x) => x.key === id.slice(5)); if (g) more(g); return; } focusOn(id); },
  });
  V.view = null;
  V.animP = null;
  if (V.qg.anim) { host.dataset.anim = ''; V.animP = V.qg.anim.then(() => { V.animP = null; delete host.dataset.anim; }); }
  const drawn = d.nodes.filter((x) => !x.chip && !x.die && x.id !== V.S.focus).length;
  V.drawn = drawn;
  countText();
}

function holdA(d, hd) {
  const S = V.S, cur = hd.pos, mem = V.amem && V.amem.focus === S.focus ? V.amem.pos : {};
  const F = cur[S.focus], f0 = d.nodes.find((x) => x.id === S.focus) || { x: 0, y: 0 };
  const at = new Map(), from = {}, born = {};
  const ids = new Set(d.nodes.map((x) => x.id));
  const old = hd.snap.nodes.filter((x) => !ids.has(x.id));
  for (const p of d.nodes) { const o = cur[p.id]; if (o) { p.x = o[0]; p.y = o[1]; at.set(p.id, o); from[p.id] = o; } }
  const nb = new Map();
  const link = (a, b) => { if (!nb.has(a)) nb.set(a, []); nb.get(a).push(b); };
  for (const e of d.edges) { link(e.s, e.t); link(e.t, e.s); }
  const free = (x, y, r) => { for (const [a, b] of at.values()) if ((a - x) ** 2 + (b - y) ** 2 < r * r) return false; return true; };
  for (const p of d.nodes) {
    if (cur[p.id]) continue;
    const fx = p.x - f0.x, fy = p.y - f0.y, m = mem[p.id], R0 = p.chip ? 40 : 26;
    if (m && free(m[0], m[1], 14)) { p.x = m[0]; p.y = m[1]; }
    else {
      const q = (nb.get(p.id) || []).find((u) => at.has(u)) || S.focus;
      const Q = at.get(q) || F;
      let a, r;
      if (q === S.focus) { a = Math.atan2(fy, fx); r = Math.hypot(fx, fy) || 230; }
      else { a = Math.atan2(Q[1] - F[1], Q[0] - F[0]); r = 120; }
      let x = Q[0] + Math.cos(a) * r, y = Q[1] + Math.sin(a) * r;
      search: for (let ring = 0; ring < 6; ring++) for (let i = 0; i < 24; i++) {
        const t = a + (i % 2 ? 1 : -1) * Math.ceil(i / 2) * 0.13, rr = r + ring * 34;
        const xx = Q[0] + Math.cos(t) * rr, yy = Q[1] + Math.sin(t) * rr;
        if (free(xx, yy, R0)) { x = xx; y = yy; break search; }
      }
      p.x = x; p.y = y;
    }
    at.set(p.id, [p.x, p.y]);
    from[p.id] = [p.x, p.y];
    born[p.id] = 1;
  }
  for (const x of old) {
    const g = Object.assign({}, x);
    g.die = true;
    from[g.id] = [g.x, g.y];
    d.nodes.push(g);
  }
  const all = new Set(d.nodes.map((x) => x.id));
  const seen = new Set(d.edges.map((e) => e.s + ' ' + e.t));
  for (const e of hd.snap.edges) {
    if (seen.has(e.s + ' ' + e.t) || !all.has(e.s) || !all.has(e.t)) continue;
    seen.add(e.s + ' ' + e.t);
    d.edges.push({ s: e.s, t: e.t, label: e.label, dash: e.dash, die: true });
  }
  return { from, born, hold: true, dur: motion() };
}

function holdCols(tc) {
  const h = $('#gvcols');
  if (!h) return;
  for (const c of h.querySelectorAll('.gv-col[data-ci]')) { const b = c.querySelector('.gv-colb'), t = tc.tops[c.dataset.ci]; if (b && t) b.scrollTop = t; }
  h.scrollLeft = tc.left;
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

function ringAvail(svg) {
  const W = svg.clientWidth, H = svg.clientHeight;
  if (narrow()) return { av: Math.max(120, Math.min(W, H)), cx: W / 2, cy: H / 2 };
  const sb = svg.getBoundingClientRect();
  let l = 0, r = W;
  const side = (sel) => { const e = document.querySelector(sel); if (!e || e.hidden || e.classList.contains('hidden') || !e.offsetParent) return null; const b = e.getBoundingClientRect(); return b.width ? [b.left - sb.left, b.right - sb.left] : null; };
  for (const sel of ['.gv-bs', '#gvrail']) { const x = side(sel); if (x && x[0] < W / 2) l = Math.max(l, x[1] + 8); }
  const p = side('#gvpanel');
  if (p && p[0] > W / 2 && p[0] - 8 - l >= W * 0.45) r = p[0] - 8;
  if (r - l < W * 0.4) { l = 0; r = W; }
  const lg = document.querySelector('#gvleg'), lb = lg && lg.getBoundingClientRect();
  const hb = lb && lb.width ? Math.max(H * 0.6, Math.min(H, lb.top - sb.top - 4)) : H;
  return { av: Math.max(120, Math.min(r - l, hb - 40)), cx: (l + r) / 2, cy: hb / 2 + 10 };
}

function drawB(m) {
  const S = V.S;
  const items = m.vis.map((g) => ({ g, k: g.state === 'show' ? g.nodes.length + (g.rest > 0 ? 1 : 0) : 2 })).filter((it) => it.k > 0 && (it.g.state === 'show' ? it.g.nodes.length || it.g.rest : it.g.total));
  const T = items.reduce((a, it) => a + it.k, 0) || 1;
  const hd = V.hold;
  const gap = items.length > 1 ? Math.min(0.06, 1.2 / items.length) : 0;
  const A = Math.PI * 2 - gap * items.length;
  const alH = hd && V.rmem && V.rmem.focus === S.focus ? ringAlloc(items, T, A, gap, V.rmem) : null;
  const mem = alH ? V.rmem : null;
  const r1 = mem ? mem.r1 : T > 60 ? 6 : 8;
  const R1 = mem ? mem.R1 : Math.max(190, Math.ceil((T * (r1 * 2.4 + 6)) / A));
  const al = alH || ringAlloc(items, T, A, gap, null);
  const nm = { focus: S.focus, R1, r1, g: {}, n: {}, c: {} };
  const RG = 170;
  const maxHop = m.extra.reduce((a, e) => (e.nodes.length ? Math.max(a, e.hop) : a), 1);
  const ringR = (h) => R1 + (h - 1) * RG;
  const spokes = [], arcs = [], nodesSvg = [], chips = [];
  const L = { nodes: [], arcs: [], chips: [], R1, r1, RG, maxHop, Rh: 118, lpx: 210 };
  const pos = new Map();
  pos.set(S.focus, [0, 0, 0]);
  const rings = [`<circle class="gv-r1" r="${R1}"/>`];
  for (let h = 2; h <= maxHop; h++) rings.push(`<circle class="gv-r2" r="${ringR(h)}"/>`);
  let drawn = 0;
  for (const [ii, it] of items.entries()) {
    const g = it.g;
    const [a0, a1] = al[ii], span = a1 - a0;
    nm.g[g.key] = [a0, a1];
    const l = look(g.cls);
    const mid = (a0 + a1) / 2;
    if (g.state === 'show') {
      arcs.push(`<path class="gv-arc" style="--c:var(${l.color})" d="${arc(R1, a0, a1)}"/>`);
      const slots = g.nodes.length + (g.rest > 0 ? 1 : 0);
      const ths = ringSlots(g, a0, span, slots, mem, Math.min(span / slots, (r1 * 2.4 + 6) / R1) * 0.8);
      g.nodes.forEach((x, i) => {
        const th = ths.n[i];
        nm.n[x.iri] = th;
        const [px, py] = pt(R1, th);
        pos.set(x.iri, [px, py, th]);
        spokes.push(`<line class="gv-sp" data-e="${esc(x.iri)}" x1="0" y1="0" x2="${f1(px)}" y2="${f1(py)}"/>`);
        nodesSvg.push(nodeSvg(x, px, py, th, look(x.cls), r1, g.pq));
        L.nodes.push({ id: x.iri, th, R: R1, r: r1, hop: 1, full: disp(x).t, deg: x.deg || 0, i: L.nodes.length });
        drawn++;
      });
      if (g.rest > 0) {
        const th = ths.rest;
        nm.c[g.key] = th;
        const t = '+' + compact(g.rest);
        chips.push(`<g class="gv-chip" data-chip="${esc(g.key)}"><rect y="-10" height="20" rx="10"/><text class="b" text-anchor="middle" dy="4"></text></g>`);
        L.chips.push({ rest: true, th, hh: 10, v: { h: esc(t), w: Math.max(34, tw(t, fnt(600, 12)) + 18) } });
      }
      L.arcs.push({ a0, a1, R: R1, r: r1, pq: g.pq, cnt: n(g.total), color: l.color, dir: g.dir });
    } else {
      const ticks = Math.min(60, Math.max(4, Math.round(span * 40)));
      let d = '';
      for (let i = 0; i < ticks; i++) { const th = a0 + span * ((i + 0.5) / ticks); const [x0, y0] = pt(R1 - 8, th), [x1, y1] = pt(R1 + 10, th); d += `M${f1(x0)} ${f1(y0)}L${f1(x1)} ${f1(y1)}`; }
      arcs.push(`<path class="gv-band" data-chip="${esc(g.key)}" style="--c:var(${l.color})" d="${d}"/>`);
      chips.push(`<g class="gv-chip wide" data-chip="${esc(g.key)}"><rect y="-12" height="24" rx="12"/><text text-anchor="middle" dy="4"></text></g>`);
      L.chips.push({ rest: false, th: mid, hh: 12, lim: span / 2 + gap / 2, cnt: compact(g.total), name: g.clsName ? `${local(g.pq)} · ${g.clsName}` : local(g.pq), alt: local(g.pq) });
    }
  }
  const byParent = new Map();
  for (const ex of m.extra) { if (!byParent.has(ex.parent)) byParent.set(ex.parent, []); byParent.get(ex.parent).push(ex); }
  for (const [parent, exs] of byParent) {
    const pp = pos.get(parent);
    if (!pp) continue;
    const kids = exs.flatMap((e) => e.nodes);
    if (!kids.length) continue;
    const th = pp[2];
    const hop = exs[0].hop;
    const ring = ringR(hop);
    const step = Math.min(0.12, 1.4 / kids.length);
    const k0 = th - step * (kids.length - 1) / 2;
    const l = look(kids[0].cls);
    const kt = kids.map((x, i) => (mem && mem.n[x.iri] != null ? mem.n[x.iri] : k0 + step * i));
    const ka = Math.min(...kt) - step / 2, kb = Math.max(...kt) + step / 2;
    arcs.push(`<path class="gv-arc o" style="--c:var(${l.color})" d="${arc(ring, ka, kb)}"/>`);
    kids.forEach((x, i) => {
      const t2 = kt[i];
      nm.n[x.iri] = t2;
      const [px, py] = pt(ring, t2);
      pos.set(x.iri, [px, py, t2]);
      spokes.push(`<line class="gv-sp o" data-e="${esc(parent)} ${esc(x.iri)}" x1="${f1(pp[0])}" y1="${f1(pp[1])}" x2="${f1(px)}" y2="${f1(py)}"/>`);
      nodesSvg.push(nodeSvg(x, px, py, t2, look(x.cls), 7, x.pq));
      L.nodes.push({ id: x.iri, th: t2, R: ring, r: 7, hop, full: disp(x).t, deg: x.deg || 0, i: L.nodes.length });
      drawn++;
    });
    const lab = exs[0].key ? (kids[0].pq || '') : kids.map((k) => local(k.pq)).filter((v, i, s) => s.indexOf(v) === i).slice(0, 2).join(', ');
    L.arcs.push({ a0: ka, a1: kb, R: ring, r: 7, pq: lab, cnt: n(kids.length), color: l.color });
  }
  const f = m.nodes.get(S.focus);
  const fl = look(f.cls);
  L.hub = hubLayout(disp(f).t, f.clsName, m.f.sub, L.Rh);
  const hub = `<g class="gv-n focus gv-hub${S.sel === S.focus ? ' sel' : ''}" data-id="${esc(S.focus)}" data-full="${esc(disp(f).t)}" data-ty="${esc(f.clsName || '')}" style="--c:var(${fl.color})"><circle class="plate" r="${L.Rh}"/><circle class="halo" cy="${f1(L.hub.cy)}" r="24"/><circle class="fill" cy="${f1(L.hub.cy)}" r="18"/>${L.hub.ty ? `<text class="fty" text-anchor="middle" y="${f1(L.hub.tyY)}">${esc(L.hub.ty)}</text>` : ''}<text class="fl" text-anchor="middle">${L.hub.lines.map((s, i) => `<tspan x="0" y="${f1(L.hub.y0 + i * 19)}">${esc(s)}</tspan>`).join('')}</text>${L.hub.sub ? `<text class="fs" text-anchor="middle" y="${f1(L.hub.subY)}">${esc(L.hub.sub)}</text>` : ''}</g>`;
  const defs = L.arcs.map((_, i) => `<path id="gvsa${i}"/>`).join('');
  const slabs = L.arcs.map((s, i) => `<text class="gv-slab" data-arc="${i}"><textPath href="#gvsa${i}" startOffset="50%" text-anchor="middle"></textPath></text>`).join('');
  const host = $('#gvstage');
  host.querySelectorAll('svg, .gv-tip').forEach((x) => x.remove());
  host.insertAdjacentHTML('afterbegin', `<svg class="gv-ring" role="img" aria-label="${esc(f.name)}"><defs>${defs}</defs><g class="vp">${rings.join('')}${spokes.join('')}${arcs.join('')}${hub}${slabs}${nodesSvg.join('')}${chips.join('')}</g></svg><div class="gv-tip" hidden></div>`);
  V.drawn = drawn;
  countText();
  const svg = host.querySelector('svg');
  L.svg = svg;
  V.rmem = mem ? { focus: S.focus, R1, r1, g: Object.assign(mem.g, nm.g), n: Object.assign(mem.n, nm.n), c: Object.assign(mem.c, nm.c) } : nm;
  L.els = new Map([...svg.querySelectorAll('.gv-n:not(.focus)')].map((g) => [g.dataset.id, g.querySelector('.nl')]));
  L.slabs = [...svg.querySelectorAll('.gv-slab textPath')];
  L.paths = [...svg.querySelectorAll('defs path')];
  L.chipEls = [...svg.querySelectorAll('.gv-chip')];
  L.hubEl = svg.querySelector('.gv-hub');
  V.rl = L;
  if (hd && hd.old) ringFade(host, svg, hd.old);
  const outer = ringR(maxHop) + (maxHop > 1 ? 7 : r1) * 1.25 + 8;
  V.ring = ringPan(svg, (av) => { L.lpx = av >= 600 ? 210 : Math.max(76, Math.round(av * 0.24)); return (av / 2 - 0.85 * (L.lpx + 12) - 8) / outer; }, (u) => ringFix(L, u));
  svg.addEventListener('click', (e) => {
    if (V.ring.dragged()) return;
    const c = e.target.closest('[data-chip]');
    if (c) { const g = m.groups.find((x) => x.key === c.dataset.chip); if (g) more(g); return; }
    const nd = e.target.closest('[data-id]');
    if (nd) focusOn(nd.dataset.id);
  });
  const tip = host.querySelector('.gv-tip');
  svg.addEventListener('pointerover', (e) => {
    const nd = e.target.closest('.gv-n');
    if (!nd || e.pointerType === 'touch') return;
    const sh = nd.querySelector('.fill');
    const b = sh.getBoundingClientRect(), hb = host.getBoundingClientRect();
    tip.innerHTML = `<div class="t">${esc(nd.dataset.full || '')}</div>${nd.dataset.ty || nd.dataset.pq ? `<div class="m">${nd.dataset.ty ? `<span>${esc(nd.dataset.ty)}</span>` : ''}${nd.dataset.pq ? `<span class="mono">${esc(nd.dataset.pq)}</span>` : ''}</div>` : ''}`;
    tip.hidden = false;
    const tw0 = tip.offsetWidth, th0 = tip.offsetHeight;
    let x = b.right - hb.left + 10, y = b.top - hb.top - th0 - 6;
    if (x + tw0 > hb.width - 8) x = b.left - hb.left - tw0 - 10;
    if (y < 8) y = b.bottom - hb.top + 6;
    tip.style.left = f1(Math.max(8, x)) + 'px';
    tip.style.top = f1(Math.max(8, Math.min(hb.height - th0 - 8, y))) + 'px';
  });
  svg.addEventListener('pointerout', (e) => { const nd = e.target.closest('.gv-n'); if (nd && !nd.contains(e.relatedTarget)) tip.hidden = true; });
  svg.addEventListener('pointerdown', () => { tip.hidden = true; });
  if (S.sel) $$('.gv-ring [data-id]').forEach((g) => g.classList.toggle('sel', g.dataset.id === S.sel));
}

function ringAlloc(items, T, A, gap, mem) {
  const TAU = Math.PI * 2;
  let a = -Math.PI / 2 - (items[0] ? ((items[0].k / T) * A) / 2 : 0);
  const out = items.map((it) => { const span = Math.min(TAU - 0.04, (it.k / T) * A); const a0 = a + gap / 2; a += span + gap; return [a0, a0 + span]; });
  if (!mem) return out;
  const norm = (x) => x - TAU * Math.floor((x + Math.PI) / TAU);
  const taken = [];
  items.forEach((it, i) => { const m = mem.g[it.g.key]; if (m) { out[i] = m.slice(); taken.push([norm(m[0]), norm(m[0]) + m[1] - m[0]]); } });
  items.forEach((it, i) => {
    if (mem.g[it.g.key]) return;
    const want = out[i][1] - out[i][0];
    let best = null;
    const t = taken.slice().sort((x, y) => x[0] - y[0]);
    if (!t.length) best = [out[i][0], out[i][0] + TAU];
    else for (let j = 0; j < t.length; j++) { const s0 = t[j][1], e0 = j + 1 < t.length ? t[j + 1][0] : t[0][0] + TAU; if (!best || e0 - s0 > best[1] - best[0]) best = [s0, e0]; }
    const room = best[1] - best[0] - gap;
    if (room < want * 0.6) { out.fail = true; return; }
    const span = Math.min(want, room);
    const a0 = (best[0] + best[1]) / 2 - span / 2;
    out[i] = [a0, a0 + span];
    taken.push([norm(a0), norm(a0) + span]);
  });
  return out.fail ? null : out;
}
function ringSlots(g, a0, span, slots, mem, sep) {
  const nat = Array.from({ length: slots }, (_, i) => a0 + span * ((i + 0.5) / slots));
  if (!mem) return { n: g.nodes.map((_, i) => nat[i]), rest: nat[slots - 1] };
  const d = (x, y) => Math.abs(Math.atan2(Math.sin(x - y), Math.cos(x - y)));
  const n = g.nodes.map((x) => (mem.n[x.iri] != null ? mem.n[x.iri] : null));
  const used = n.filter((x) => x != null);
  const rest = g.rest > 0 && mem.c[g.key] != null ? mem.c[g.key] : null;
  if (rest != null) used.push(rest);
  const open = nat.filter((t) => used.every((u) => d(t, u) >= sep));
  n.forEach((x, i) => { if (x == null) { n[i] = open.length ? open.shift() : nat[i]; used.push(n[i]); } });
  return { n, rest: rest != null ? rest : open.length ? open.pop() : nat[slots - 1] };
}
function ringFade(host, svg, old) {
  const dur = motion(), vp = svg.querySelector('.vp'), now = new Set();
  const els = [...svg.querySelectorAll('.gv-n:not(.focus), .gv-sp, .gv-chip, .gv-band')];
  for (const el of els) now.add(rkey(el));
  const run = [];
  for (const [k, html] of old) {
    if (now.has(k)) continue;
    vp.insertAdjacentHTML(k.startsWith('line') || k.startsWith('path') ? 'afterbegin' : 'beforeend', html);
    const el = k.startsWith('line') || k.startsWith('path') ? vp.firstElementChild : vp.lastElementChild;
    el.classList.add('gv-die');
    el.classList.remove('sel');
    run.push(el.animate([{ opacity: 1 }, { opacity: 0 }], { duration: dur, fill: 'forwards' }).finished.then(() => el.remove()));
  }
  for (const el of els) if (!old.has(rkey(el))) run.push(el.animate([{ opacity: 0 }, { opacity: 1 }], { duration: dur }).finished);
  if (!run.length) return;
  host.dataset.anim = '';
  V.animP = Promise.all(run).catch(() => {}).then(() => { V.animP = null; if (svg.isConnected) delete host.dataset.anim; });
}

function hubLayout(title, ty, sub, Rh) {
  const fT = fnt(600, 15), lh = 19;
  const chord = (y) => Math.max(40, 2 * Math.sqrt(Math.max(0, Rh * Rh - (Math.abs(y) + 10) ** 2)) - 28);
  let best = null;
  for (let nL = 1; nL <= 3; nL++) {
    const tyH = ty ? 18 : 0, subH = sub ? 20 : 0;
    const H = 48 + 10 + tyH + nL * lh + subH;
    const top = -H / 2;
    const y0 = top + 48 + 10 + tyH + 14;
    const lines = wrapW(title, (i) => chord(y0 + i * lh - 5), nL, fT);
    best = { cy: top + 24, tyY: top + 48 + 10 + 11, y0, lines, subY: y0 + (lines.length - 1) * lh + 20, H };
    if (lines.join(' ').replace(/\s+/g, '') === String(title).replace(/\s+/g, '')) break;
  }
  best.ty = ty ? fitW(ty.toUpperCase(), chord(best.tyY), fnt(600, 10.5)) : '';
  best.sub = sub ? fitW(sub, chord(best.subY), fnt(400, 12)) : '';
  return best;
}

function ringFix(L, u) {
  if (!L.svg.isConnected) return;
  const sel = V.S.sel;
  const lh = 12 * u * 1.2;
  const fl = fnt(400, 12);
  const dist = (x, y) => { const d = Math.abs(x - y) % (Math.PI * 2); return d > Math.PI ? Math.PI * 2 - d : d; };
  const fs = 11 * u;
  const edge1 = L.R1 - L.r1 * 1.25 - 4 * u;
  const s = Math.max(0.6, Math.min(u, (edge1 - fs - 4 * u) / L.Rh));
  const slabOk = L.Rh * s <= edge1 - fs - 2 * u;
  L.hubEl.setAttribute('transform', s !== 1 ? `scale(${f1(s * 100) / 100})` : '');
  const placedC = [];
  const fc = fnt(600, 12), fr = fnt(400, 12);
  L.chipEls.forEach((el, i) => {
    const c = L.chips[i];
    const cs = Math.abs(Math.cos(c.th)), sn = Math.abs(Math.sin(c.th));
    const ri = L.R1 + (c.rest ? L.r1 * 1.25 : 10) + 4 * u;
    let v = c.v || null;
    if (!c.rest) {
      const tmax = (ri * Math.sin(Math.min(c.lim, 1.45))) / u - 3;
      const wmax = Math.min(240, L.lpx + 20, sn > 0.05 ? ((tmax - c.hh * cs) / sn) * 2 : 240);
      const cw = tw(c.cnt, fc);
      const room = wmax - 26 - cw - tw(' ', fr);
      const rest = room < 40 ? '' : tw(c.name, fr) <= room ? c.name : tw(c.alt, fr) <= room ? c.alt : fitW(c.alt, room, fr);
      const w = Math.max(34, cw + 26 + (rest ? tw(' ' + rest, fr) : 0));
      v = w <= wmax ? { h: `<tspan class="b">${esc(c.cnt)}</tspan>${rest ? ' ' + esc(rest) : ''}`, w } : null;
    }
    let ah = 0, hr = 0;
    if (v) {
      hr = (v.w / 2) * cs + c.hh * sn;
      const ht = (v.w / 2) * sn + c.hh * cs + 3;
      ah = Math.asin(Math.min(1, (ht * u) / ri));
      if (placedC.some((p) => dist(p.th, c.th) < p.ah + ah)) v = null;
    }
    el.style.display = v ? '' : 'none';
    if (!v) return;
    placedC.push({ th: c.th, ah });
    const [x, y] = pt(ri + hr * u, c.th);
    el.setAttribute('transform', `translate(${f1(x)} ${f1(y)}) scale(${f1(u * 100) / 100})`);
    const r = el.querySelector('rect');
    r.setAttribute('x', f1(-v.w / 2));
    r.setAttribute('width', f1(v.w));
    const t = el.querySelector('text');
    if (t.dataset.h !== v.h) { t.innerHTML = v.h; t.dataset.h = v.h; }
  });
  const placed = new Map();
  const order = L.nodes.slice().sort((x, y) => (y.id === sel) - (x.id === sel) || y.deg - x.deg || x.i - y.i);
  let shown = 0, hidden = 0;
  for (const it of order) {
    const el = L.els.get(it.id);
    if (!el) continue;
    const Rl = it.R + it.r + 8;
    const half = lh / 2 / Rl;
    const wpx = it.hop < L.maxHop ? Math.min(L.lpx, (L.RG - (8.75 + 19 * u) - (it.r + 8)) / u) : L.lpx;
    const txt = wpx > 24 ? fitW(it.full, wpx, fl) : '';
    const ring = placed.get(it.R) || [];
    let ok = !!txt;
    if (ok) ok = !ring.some((p) => dist(p, it.th) < half * 2) && (it.R !== L.R1 || !placedC.some((c) => dist(c.th, it.th) < c.ah + half));
    if (ok) { ring.push(it.th); placed.set(it.R, ring); shown++; } else hidden++;
    if (el.textContent !== (ok ? txt : '')) el.textContent = ok ? txt : '';
    el.style.display = ok ? '' : 'none';
  }
  const fa = fnt(500, 11), fcn = fnt(600, 11);
  L.arcs.forEach((s0, i) => {
    const tp = L.slabs[i], path = L.paths[i];
    const mid = (s0.a0 + s0.a1) / 2;
    const half = Math.min((s0.a1 - s0.a0) / 2, 1.2);
    const top = Math.sin(mid) < 0;
    const edge = s0.R - s0.r * 1.25 - 4 * u;
    const Rp = top ? edge - 0.78 * fs : edge - 0.22 * fs;
    path.setAttribute('d', top ? arc(Rp, mid - half, mid + half) : arcRev(Rp, mid + half, mid - half));
    const avail = (half * 2 * (Rp - fs) - 10 * u) / u;
    const cw = tw(' ' + s0.cnt, fcn);
    let p = '';
    if (cw < avail) {
      const room = avail - cw;
      p = tw(s0.pq, fa) <= room ? s0.pq : fitW(local(s0.pq), room, fa);
      if (p.replace('…', '').length < 3) p = '';
    }
    const html = p && (slabOk || s0.R !== L.R1) ? `<tspan>${esc(p)}</tspan> <tspan class="c" style="--c:var(${s0.color})">${esc(s0.cnt)}</tspan>` : '';
    if (tp.dataset.h !== html) { tp.innerHTML = html; tp.dataset.h = html; }
    tp.parentNode.style.display = html ? '' : 'none';
  });
  V.ringLab = { shown, hidden, u: f1(u * 100) / 100, hub: f1(s * 100) / 100 };
}

function nodeSvg(x, px, py, th, lk, r, pq) {
  const right = Math.cos(th) >= 0;
  const deg = (th * 180 / Math.PI) + (right ? 0 : 180);
  return `<g class="gv-n" data-id="${esc(x.iri)}" data-full="${esc(disp(x).t)}" data-ty="${esc(x.clsName || '')}" data-pq="${esc(pq || '')}" transform="translate(${f1(px)} ${f1(py)})" style="--c:var(${lk.color})"><rect class="selbox" x="${-r - 5}" y="${-r - 5}" width="${2 * r + 10}" height="${2 * r + 10}" rx="5"/>${svgShape(lk.shape, r, 'fill')}<text class="nl" transform="rotate(${f1(deg)})" x="${right ? r + 8 : -r - 8}" dy=".35em" text-anchor="${right ? 'start' : 'end'}"></text></g>`;
}

function arcRev(r, a0, a1) {
  const [x0, y0] = pt(r, a0), [x1, y1] = pt(r, a1);
  return `M${f1(x0)} ${f1(y0)}A${r} ${r} 0 ${a0 - a1 > Math.PI ? 1 : 0} 0 ${f1(x1)} ${f1(y1)}`;
}

function ringPan(svg, extent, onScale) {
  const vp = svg.querySelector('.vp');
  const S = { k: 1, tx: 0, ty: 0, drag: null, moved: false };
  let lastU = 0;
  const W = () => svg.clientWidth, H = () => svg.clientHeight;
  const apply = () => {
    vp.setAttribute('transform', `translate(${f1(S.tx)} ${f1(S.ty)}) scale(${S.k})`);
    const u = Math.max(1, 0.85 / S.k);
    svg.style.setProperty('--inv', String(u));
    if (onScale && Math.abs(u - lastU) > 1e-3) { lastU = u; onScale(u); }
  };
  const kf = typeof extent === 'function' ? extent : (av) => av / (extent * 2);
  const fit = () => {
    const ra = ringAvail(svg);
    S.k = Math.max(0.02, Math.min(1.6, kf(ra.av)));
    S.tx = ra.cx;
    S.ty = ra.cy;
    lastU = 0;
    apply();
  };
  if (V.bview) { kf(ringAvail(svg).av); Object.assign(S, V.bview); } else fit();
  apply();
  const zoomAt = (px, py, k) => { k = Math.max(0.02, Math.min(6, k)); S.tx = px - ((px - S.tx) / S.k) * k; S.ty = py - ((py - S.ty) / S.k) * k; S.k = k; apply(); keep(); };
  const keep = () => { V.bview = { k: S.k, tx: S.tx, ty: S.ty }; };
  let travel = 0;
  svg.addEventListener('pointerdown', (e) => { if (e.button !== 0 && e.pointerType === 'mouse') return; S.drag = { x: e.clientX, y: e.clientY, tx: S.tx, ty: S.ty }; travel = 0; });
  svg.addEventListener('pointermove', (e) => { if (!S.drag) return; travel = Math.max(travel, Math.hypot(e.clientX - S.drag.x, e.clientY - S.drag.y)); if (travel > 3) { if (!svg.hasPointerCapture(e.pointerId)) svg.setPointerCapture(e.pointerId); S.tx = S.drag.tx + e.clientX - S.drag.x; S.ty = S.drag.ty + e.clientY - S.drag.y; apply(); } });
  const end = () => { if (S.drag && travel > 3) keep(); S.drag = null; };
  svg.addEventListener('pointerup', end);
  svg.addEventListener('pointercancel', end);
  svg.addEventListener('wheel', (e) => { e.preventDefault(); const r = svg.getBoundingClientRect(); zoomAt(e.clientX - r.left, e.clientY - r.top, S.k * Math.exp(-e.deltaY * 0.0015)); }, { passive: false });
  return { fit: () => { fit(); V.bview = null; }, zoomBy: (f) => zoomAt(W() / 2, H() / 2, S.k * f), dragged: () => travel > 3, state: () => ({ k: S.k, tx: S.tx, ty: S.ty }), refix: () => { if (onScale) onScale(Math.max(1, 0.85 / S.k)); } };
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
    parts.push(`<button class="gv-pn${i === cols.length - 1 ? ' last' : ''}${i === 0 ? ' root' : ''}" data-pn="${i}">${swatch(ty ? ty.iri : null)}${nmHtml(x.f, x.f.label ? 'nm' : 'nm mono', 220)}</button>`);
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
  const head = `<div class="gv-dhead"><div class="gv-dh">${swatch(ty ? ty.iri : null)}<span class="gv-tyn">${esc(ty ? ty.name : '')}</span>${nw ? `<span class="gv-dn mono">${n(f.total)} edges</span>` : ''}${S.mode === 'b' && !nw ? '<button class="gv-x" data-close aria-label="Close">×</button>' : ''}</div><div class="gv-dt${f.label && !/^[\w.]+$/.test(disp(f).t) ? '' : ' mono'}">${brk(disp(f).t)}</div><div class="gv-di mono">${brk(f.props.find((p) => /file|path/i.test(p[0])) ? f.props.find((p) => /file|path/i.test(p[0]))[1] : f.qname)}</div>${f.home ? `<div class="gv-dg mono">${brk(f.home)}</div>` : ''}</div>`;
  const acts = `<div class="gv-acts"><button class="gv-btn pri" data-act="focus" ${isF ? 'disabled' : ''}>Focus</button><button class="gv-btn${expd ? ' on' : ''}" data-act="expand" aria-pressed="${expd}">Expand</button><button class="gv-btn" data-act="query">Query</button><a class="gv-btn" data-term href="${esc(C.termHref(u))}" data-nav>Open term</a></div>`;
  const edgeRow = (g) => {
    const on = S.mode === 'c' ? S.cols.some((c) => c.iri === u && c.key === g.key) : isF ? g.state === 'show' || (g.state === undefined && gstate(g) === 'show') : isExp(u, g.key);
    return `<button class="gv-er${on ? ' on' : ''}" data-ek="${esc(g.key)}" aria-pressed="${on}"><span class="d">${g.dir}</span><span class="nm mono">${brk(g.pq)}</span><span class="n mono">${n(g.n)}</span><span class="t">${on ? '✓' : '+'}</span></button>`;
  };
  const props = f.props.slice(0, 8);
  const prose = (v) => /\s/.test(String(v)) && String(v).length > 48;
  const propsHtml = props.length ? `<div class="gv-dsec gv-kv">${props.map(([k, v]) => prose(v) ? `<div class="kv long"><span>${esc(local(k))}</span><p class="gv-pv">${esc(v)}</p><button class="gv-lnk gv-pvm" data-pv hidden>More</button></div>` : `<div class="kv"><span>${esc(local(k))}</span><span${/\s/.test(String(v)) ? '' : ' class="mono"'}>${brk(v)}</span></div>`).join('')}${f.props.length > 8 ? `<button class="gv-lnk" data-act="query">${n(f.props.length - 8)} more</button>` : ''}</div>` : '';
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
  host.querySelectorAll('.kv.long').forEach((k) => { const p = k.querySelector('.gv-pv'); k.querySelector('[data-pv]').hidden = p.scrollHeight <= p.clientHeight + 2; });
  host.classList.toggle('full', !!V.sheetFull);
  if (S.mode === 'b') { const rl = $('#gvrail'); if (rl && nw) rl.classList.add('hidden'); }
  host.onclick = (e) => {
    const a = e.target.closest('[data-act]');
    const pv = e.target.closest('[data-pv]');
    if (pv) { const k = pv.closest('.kv'); const on = k.classList.toggle('open'); pv.textContent = on ? 'Less' : 'More'; done(); return; }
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

const ROWS_I = 4;
const IPAGE = 50;
const CLS_T = ['http://www.w3.org/2002/07/owl#Class', 'http://www.w3.org/2000/01/rdf-schema#Class'];
const isSI = () => V.S.mode === 's' || V.S.mode === 'i';
const idOf = (u) => local(qname(u));
function schema(u) { return memo0('schema ' + u, () => gq('schema', { iri: u })); }
function scS() {
  if (!V.sc) V.sc = { tab: 'inst', cls: null, text: '', sort: 'deg', page: 0, f: [], sel: null, cols: { title: true, out: true, in: true }, facets: null, sheet: true };
  if (V.sc.cls !== V.S.focus) Object.assign(V.sc, { cls: V.S.focus, text: '', page: 0, f: [], sel: null, facets: null });
  return V.sc;
}
function igS() {
  if (!V.ig || V.ig.iri !== V.S.focus) V.ig = { iri: V.S.focus, open: {}, pg: {}, tx: {} };
  return V.ig;
}
function termName(t) { return t ? (t.kind === 'iri' ? nameOf(t) : String(t.value ?? '')) : ''; }
function rels(sc) {
  const seen = new Map();
  for (const [dir, list] of [['out', sc.out], ['in', sc.in]]) {
    for (const r of list) {
      if (!r.c || r.c.iri === sc.iri) continue;
      const k = r.c.iri;
      if (!seen.has(k)) seen.set(k, { iri: k, name: nameOf(r.c), n: r.cn || 0, edges: [] });
      seen.get(k).edges.push({ dir, p: r.p.iri, pq: nameOf(r.p) });
    }
  }
  return [...seen.values()];
}
function pz(stage, box, w, h) {
  const P = V.pz && V.pz.key === box.dataset.key ? Object.assign({}, V.pz.P) : null;
  const Z = { P: P || { k: 1, x: 24, y: 0 }, w, h };
  const apply = () => { box.style.transform = `translate(${Z.P.x}px,${Z.P.y}px) scale(${Z.P.k})`; V.pz = { key: box.dataset.key, P: Object.assign({}, Z.P), z: Z }; };
  Z.fit = () => {
    const sw = stage.clientWidth, sh = stage.clientHeight;
    const k = Math.max(0.25, Math.min(1, (sw - 48) / w, (sh - 48) / h));
    Z.P = { k, x: w * k + 48 <= sw ? 24 : (sw - w * k) / 2, y: Math.max(24, (sh - h * k) / 2) };
    if (h * k + 48 > sh) Z.P.y = 24;
    apply();
  };
  Z.zoomBy = (f, cx, cy) => {
    const r = stage.getBoundingClientRect();
    const x = cx == null ? r.width / 2 : cx - r.left, y = cy == null ? r.height / 2 : cy - r.top;
    const k = Math.max(0.25, Math.min(2.5, Z.P.k * f));
    Z.P.x = x - (x - Z.P.x) * (k / Z.P.k);
    Z.P.y = y - (y - Z.P.y) * (k / Z.P.k);
    Z.P.k = k;
    apply();
  };
  Z.center = (el) => {
    const sr = stage.getBoundingClientRect(), er = el.getBoundingClientRect();
    Z.P.y += sr.top + sr.height / 2 - (er.top + er.height / 2);
    apply();
  };
  Z.home = () => {
    Z.fit();
    const f = box.querySelector('.gv-sn.focus, .gv-if');
    if (!narrow() || !f || Z.P.k >= 0.7) return;
    Z.P.k = 0.7;
    Z.P.x = 12;
    apply();
    Z.center(f);
  };
  if (P) apply(); else Z.home();
  let drag = null;
  stage.onpointerdown = (e) => {
    if (e.button !== 0 || e.target.closest('button, input, a, .gv-ib')) return;
    drag = { x: e.clientX, y: e.clientY, px: Z.P.x, py: Z.P.y };
    stage.setPointerCapture(e.pointerId);
    stage.classList.add('drag');
  };
  stage.onpointermove = (e) => { if (!drag) return; Z.P.x = drag.px + e.clientX - drag.x; Z.P.y = drag.py + e.clientY - drag.y; apply(); };
  stage.onpointerup = stage.onpointercancel = () => { drag = null; stage.classList.remove('drag'); };
  stage.onwheel = (e) => {
    e.preventDefault();
    if (e.ctrlKey || e.metaKey) Z.zoomBy(Math.exp(-e.deltaY / 300), e.clientX, e.clientY);
    else { Z.P.x -= e.deltaX; Z.P.y -= e.deltaY; apply(); }
  };
  return Z;
}
function crumbsSI(cls, inst) {
  const nm = (t, w, f) => { const y = fitW(t, w, f) || '…'; return { t: esc(y), ti: y !== t ? ` title="${esc(t)}"` : '' }; };
  const parts = ['<span class="gv-cr">Schema</span>'];
  if (cls) { const c = nm(cls.name, 180, fnt(inst ? 400 : 600, 13)); parts.push(inst ? `<button class="gv-cr" data-scls="${esc(cls.iri)}"${c.ti}>${c.t}</button>` : `<span class="gv-cr on"${c.ti}>${c.t}</span>`); }
  if (inst) { const c = nm(inst, 220, fnt(600, 13)); parts.push(`<span class="gv-cr on"${c.ti}>${c.t}</span>`); }
  return `<div class="gv-crumbs">${parts.join('<span class="gv-csep">›</span>')}</div>`;
}
function siHtml(kind, cls, inst) {
  const nw = narrow();
  const zoom = '<div class="gv-zoom"><button data-z="out" aria-label="Zoom out">−</button><button data-z="fit">Fit</button><button data-z="in" aria-label="Zoom in">+</button></div>';
  if (nw) {
    return `<div class="gv-si gv-si-${kind} nw">
      <div class="gv-ntop">${searchHtml(false)}<div class="gv-nrow">${navHtml()}${crumbsSI(cls, inst)}</div></div>
      ${kind === 's' ? '<div class="gv-stage gv-sst" id="gvstage"></div><aside class="gv-ssh" id="gvpanel"></aside>' : '<div class="gv-ilist" id="gvstage"></div>'}
    </div>`;
  }
  return `<div class="gv-si gv-si-${kind}">
    <section class="gv-canvas wb-panel">
      <div class="gv-ch"><div class="gv-chl">${navHtml()}${crumbsSI(cls, inst)}</div><div class="gv-chr"><span class="gv-cnt mono" id="gvcnt"></span>${zoom}</div></div>
      <div class="gv-stage gv-sst" id="gvstage"></div>
    </section>
    <aside class="gv-spane wb-panel" id="gvpanel"></aside>
  </div>`;
}
function bindSI() {
  const hs = $('#gvhs');
  if (hs) hs.innerHTML = narrow() ? '' : searchHtml(false);
  bindLayout();
  $$('[data-scls]').forEach((b) => b.addEventListener('click', () => toSchema(b.dataset.scls)));
}
function toSchema(c) { V.S.mode = 's'; V.wantCls = true; modeTabs(); setFocus(c); }
function toInst(u) { V.S.mode = 'i'; modeTabs(); setFocus(u); }
function siPend(el, on) { if (!el) return; if (on) el.dataset.gvp = ''; else delete el.dataset.gvp; }

async function renderS(my) {
  const S = V.S;
  let u = S.focus, sc = u ? await schema(u) : null;
  if (!sc || (!sc.n && !sc.sup.length && !sc.sub.length)) {
    let c = null;
    const want = V.wantCls;
    V.wantCls = false;
    if (u && !want) { S.mode = 'i'; save(); syncUrl(false); modeTabs(); return renderI(my); }
    if (u) { try { const f = await info(u); c = f.cls[0] ? f.cls[0].iri : null; } catch (_) {} }
    if (!c) { const r = await gq('classes', { size: 1, sort: 'count' }); c = r.rows && r.rows[0] ? r.rows[0].c.iri : null; }
    if (my !== V.rseq) return null;
    if (c && c !== u) { setFocus(c, true); u = c; sc = await schema(c); }
  }
  if (my !== V.rseq || !sc) return null;
  const R = rels(sc).sort((a, b) => b.n - a.n).slice(0, 10);
  const top = R.slice(0, 6);
  const h2 = await settled(top.map((r) => schema(r.iri)), () => null);
  if (my !== V.rseq) return null;
  const shown = new Set([sc.iri, ...R.map((r) => r.iri), ...sc.sup.slice(0, 2).map((x) => x.c.iri), ...sc.sub.slice(0, 4).map((x) => x.c.iri)]);
  top.forEach((r, i) => {
    r.kids = [];
    const h = h2[i];
    if (!h) return;
    for (const k of rels(h).filter((x) => x.edges.some((e) => e.dir === 'out')).sort((a, b) => b.n - a.n)) {
      if (r.kids.length >= 2) break;
      if (shown.has(k.iri)) continue;
      shown.add(k.iri);
      r.kids.push(Object.assign(k, { edges: k.edges.filter((e) => e.dir === 'out') }));
    }
  });
  R.forEach((r) => { r.kids = r.kids || []; });
  const cls = { iri: sc.iri, name: nameOf(sc.cls), n: sc.n };
  V.names = V.names || {};
  V.names[sc.iri] = cls.name;
  const body = $('#gvbody');
  body.innerHTML = siHtml('s', cls, null);
  bindSI();
  drawSGraph(sc, cls, R);
  V.sx = { kind: 's', cls: sc.iri, nodes: [...shown], rels: R.map((r) => r.iri) };
  return drawSPanel(sc, cls);
}

function drawSGraph(sc, cls, R) {
  const stage = $('#gvstage');
  const nw = narrow();
  const node = (c, k) => `<button class="gv-sn${k ? ' ' + k : ''}" data-cls="${esc(c.iri)}">${swatch(c.iri)}<span class="nm">${esc(c.name)}</span><span class="gv-snc mono">${IC.list}${n(c.n)}</span></button>`;
  const sup = sc.sup.slice(0, 2).map((x) => ({ iri: x.c.iri, name: nameOf(x.c), n: x.n }));
  const sub = sc.sub.slice(0, 4).map((x) => ({ iri: x.c.iri, name: nameOf(x.c), n: x.n }));
  stage.innerHTML = `<div class="gv-sx" data-key="s ${esc(sc.iri)}"><svg class="gv-se"></svg>${node(cls, 'focus')}${sup.map((c) => node(c, 'sup')).join('')}${sub.map((c) => node(c, 'sub')).join('')}${R.map((r) => node(r) + r.kids.map((k) => node(k, 'h2')).join('')).join('')}</div>`;
  const box = stage.firstElementChild;
  const el = new Map([...box.querySelectorAll('.gv-sn')].map((e) => [e.dataset.cls + (e.classList.contains('focus') ? '#f' : ''), e]));
  const sz = (e) => [e.offsetWidth, e.offsetHeight];
  const lab = (es) => { const t = es.map((e) => (e.dir === 'in' ? '← ' : '') + e.pq); return t.length > 2 ? t.slice(0, 2).join(' · ') + ' +' + (t.length - 2) : t.join(' · '); };
  const lw = (s) => tw(s, '400 11px ' + getComputedStyle(document.documentElement).getPropertyValue('--mono'));
  const RH = nw ? 50 : 62, G = 14;
  const fe = el.get(cls.iri + '#f');
  const [fw, fh] = sz(fe);
  let y = 0;
  const rows = [];
  for (const r of R) { rows.push({ r, y }); y += Math.max(1, r.kids.length) * RH; }
  const span = Math.max(y - (RH - 40), fh);
  const supH = sup.length ? 110 : 0;
  const fy = Math.max(supH, span / 2 - fh / 2);
  const fx = 0;
  const w0 = Math.max(fw, ...sup.map((c) => sz(el.get(c.iri))[0]), ...sub.map((c) => sz(el.get(c.iri))[0] + 28));
  const L1 = Math.min(200, Math.max(56, ...R.map((r) => lw(lab(r.edges))))) + 22;
  const trunk = fx + fw + 36;
  const x1 = Math.max(fx + w0 + 40, trunk + L1);
  const w1 = Math.max(0, ...R.map((r) => sz(el.get(r.iri))[0]));
  const L2 = Math.min(180, Math.max(40, ...R.flatMap((r) => r.kids.map((k) => lw(lab(k.edges)))))) + 50;
  const x2 = x1 + w1 + L2;
  const pos = (e, x, yy) => { e.style.left = x + 'px'; e.style.top = yy + 'px'; };
  const off = fy - (span / 2 - fh / 2) > 0 ? fy - (span / 2 - fh / 2) : 0;
  pos(fe, fx, fy);
  const P = [];
  const mid = (e) => { const [w, h] = sz(e); return [parseFloat(e.style.left), parseFloat(e.style.top), w, h]; };
  sup.forEach((c, i) => { const e = el.get(c.iri); pos(e, fx + i * (sz(e)[0] + 16), fy - 110); });
  sub.forEach((c, i) => { pos(el.get(c.iri), fx + 28, fy + fh + 40 + i * RH); });
  let maxX = 0, maxY = fy + fh;
  const parts = [];
  const lf = '400 11px ' + getComputedStyle(document.documentElement).getPropertyValue('--mono');
  const text = (x, yy, s, wmax) => { const t = wmax ? fitW(s, wmax, lf) || s : s; return `<text x="${x}" y="${yy}">${esc(t)}</text>`; };
  if (sup.length) {
    const [sx, sy, sw, sh] = mid(el.get(sup[0].iri));
    const cx = fx + Math.min(fw, sw) / 2;
    parts.push(`<path class="dash" d="M${cx},${fy} V${sy + sh}" marker-end="url(#gvtri)"/>`, text(cx + 8, (fy + sy + sh) / 2 + 4, 'subClassOf'));
  }
  if (sub.length) {
    const lx = fx + 12;
    const last = mid(el.get(sub[sub.length - 1].iri));
    parts.push(`<path class="dash" d="M${lx},${last[1] + last[3] / 2} V${fy + fh}" marker-end="url(#gvtri)"/>`);
    sub.forEach((c) => { const [sx, sy, , sh] = mid(el.get(c.iri)); parts.push(`<path class="dash" d="M${lx},${sy + sh / 2} H${sx}"/>`); });
  }
  const cy = fy + fh / 2;
  const ys = [];
  for (const { r, y: ry } of rows) {
    const e = el.get(r.iri);
    const [, h] = sz(e);
    const yy = ry + off + (Math.max(0, span - y) / 2) * 0;
    pos(e, x1, yy);
    const ey = yy + h / 2;
    ys.push(ey);
    const allIn = r.edges.every((x) => x.dir === 'in');
    parts.push(`<path d="M${trunk},${ey} H${x1}"${allIn ? ' marker-start="url(#gvarr)"' : ' marker-end="url(#gvarr)"'}/>`, text(trunk + 8, ey - 6, lab(r.edges), x1 - trunk - 14));
    const [ew] = sz(e);
    r.kids.forEach((k, j) => {
      const ke = el.get(k.iri);
      const [, kh] = sz(ke);
      const ky = yy + j * RH;
      pos(ke, x2, ky);
      const kmid = ky + kh / 2, sx = x1 + ew, mx = sx + Math.max(24, (x2 - sx) * 0.6);
      parts.push(`<path d="M${sx},${ey} H${mx} V${kmid} H${x2}" marker-end="url(#gvarr)"/>`, j === 0 && kmid === ey ? text(sx + 10, ey - 6, lab(k.edges), x2 - sx - 16) : text(mx + 6, kmid - 6, lab(k.edges), x2 - mx - 12));
      maxX = Math.max(maxX, x2 + sz(ke)[0]);
      maxY = Math.max(maxY, ky + kh);
    });
    maxX = Math.max(maxX, x1 + ew);
    maxY = Math.max(maxY, yy + h);
  }
  if (ys.length) parts.unshift(`<path d="M${fx + fw},${cy} H${trunk} M${trunk},${Math.min(cy, ...ys)} V${Math.max(cy, ...ys)}"/>`);
  sub.forEach((c) => { const m = mid(el.get(c.iri)); maxY = Math.max(maxY, m[1] + m[3]); maxX = Math.max(maxX, m[0] + m[2]); });
  maxX = Math.max(maxX, fx + w0);
  const top0 = Math.min(0, fy - supH);
  const W = maxX + 8, H = maxY - top0 + 8;
  const svg = box.querySelector('svg');
  svg.setAttribute('width', W);
  svg.setAttribute('height', H);
  svg.innerHTML = `<defs><marker id="gvarr" viewBox="0 0 8 8" refX="7" refY="4" markerWidth="7" markerHeight="7" orient="auto-start-reverse"><path d="M0,0 L8,4 L0,8 z"/></marker><marker id="gvtri" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="10" markerHeight="10" orient="auto"><path class="hollow" d="M1,1 L9,5 L1,9 z"/></marker></defs>` + parts.join('');
  box.style.width = W + 'px';
  box.style.height = H + 'px';
  const cnt = $('#gvcnt');
  if (cnt) cnt.textContent = `${n(1 + R.length + R.reduce((a, r) => a + r.kids.length, 0) + sup.length + sub.length)} of ${n(sc.classes)} classes`;
  V.zz = pz(stage, box, W, H);
  box.addEventListener('click', (e) => { const b = e.target.closest('[data-cls]'); if (b && !b.classList.contains('focus')) setFocus(b.dataset.cls); else if (b && narrow()) sheetOpen(true); });
}

function sheetOpen(on) { const s = V.sc; if (s) s.sheet = on; const h = $('#gvpanel'); if (h) h.classList.toggle('min', !on); if (V.zz) V.zz.home(); }

function relRows(list, dir) {
  return list.map((r) => `<button class="gv-rr" data-cls="${esc(r.c ? r.c.iri : '')}"${r.c ? '' : ' disabled'}><span class="p mono">${esc(nameOf(r.p))}</span><span class="a">${dir === 'in' ? '←' : '→'}</span>${r.c ? swatch(r.c.iri) : ''}<span class="c">${esc(r.c ? nameOf(r.c) : '')}</span><span class="n mono">${n(r.cn)}</span></button>`).join('');
}

function drawSPanel(sc, cls) {
  const s = scS();
  const host = $('#gvpanel');
  const nw = narrow();
  const tabs = `<div class="gv-stabs" role="tablist"><button role="tab" data-stab="details" class="${s.tab === 'details' ? 'on' : ''}" aria-selected="${s.tab === 'details'}">Details</button><button role="tab" data-stab="inst" class="${s.tab === 'inst' ? 'on' : ''}" aria-selected="${s.tab === 'inst'}">Instances <b class="mono">${n(sc.n)}</b></button></div>`;
  const head = nw
    ? `<button class="gv-handle" data-shandle aria-label="Details"></button><div class="gv-shd">${swatch(cls.iri)}<span class="t">${esc(cls.name)}</span><span class="q mono">${esc(sc.cls.qname || '')}</span><button class="gv-x" data-sclose aria-label="Close">${IC.x}</button></div>`
    : `<div class="gv-shd"><div class="k">${swatch(cls.iri)}<span>Class</span></div><div class="t">${esc(cls.name)}</div><div class="q mono">${esc(sc.cls.qname || sc.iri)} · ${n(sc.n)} instances</div></div>`;
  host.innerHTML = head + tabs + '<div class="gv-sbody" id="gvsbody"></div>';
  host.classList.toggle('min', nw && !s.sheet);
  host.onclick = (e) => {
    const t = e.target.closest('[data-stab]');
    if (t) { s.tab = t.dataset.stab; drawSPanel(sc, cls).then(done, done); return; }
    if (e.target.closest('[data-shandle]')) { sheetOpen(!s.sheet); done(); return; }
    if (e.target.closest('[data-sclose]')) { sheetOpen(false); done(); return; }
    const c = e.target.closest('.gv-rr[data-cls]');
    if (c && c.dataset.cls) setFocus(c.dataset.cls);
  };
  const b = $('#gvsbody');
  if (s.tab === 'details') {
    const sec = (t, cnt, rows) => `<div class="gv-rsh"><span>${t}</span><span class="mono">${n(cnt)}</span></div>${rows}`;
    const supRows = (l, t) => l.length ? sec(t, l.length, l.map((x) => `<button class="gv-rr" data-cls="${esc(x.c.iri)}">${swatch(x.c.iri)}<span class="c">${esc(nameOf(x.c))}</span><span class="n mono">${n(x.n)}</span></button>`).join('')) : '';
    const props = sc.props.length ? sec('Properties', sc.props.length, sc.props.map((p) => `<div class="gv-rr static"><span class="p mono wide">${esc(nameOf(p.p))}</span></div>`).join('')) : '';
    b.innerHTML = `<div class="gv-sdet">${supRows(sc.sup, 'Superclasses')}${supRows(sc.sub, 'Subclasses')}${sec('Out', sc.out.length, relRows(sc.out, 'out'))}${sec('In', sc.in.length, relRows(sc.in, 'in'))}${props}<div class="gv-acts"><button class="gv-btn" data-sq>Query</button><a class="gv-btn" href="${esc(C.termHref(sc.iri))}" data-term data-nav>Open term</a></div></div>`;
    b.querySelector('[data-sq]').addEventListener('click', () => toWorkbench('Instances of ' + qname(sc.iri), `SELECT ?instance\nWHERE {\n  ?instance a ${iri(sc.iri)} .\n}\nLIMIT 100`));
    return Promise.resolve();
  }
  b.innerHTML = `<div class="gv-ibar"><label class="gv-ifl">${IC.search(12)}<input placeholder="${nw ? 'Filter' : 'Filter by ID or title'}" value="${esc(s.text)}" autocomplete="off" spellcheck="false" aria-label="Filter instances" data-ifilter></label>${nw ? '' : '<button class="gv-ob" data-icols>Columns</button>'}</div><div class="gv-ichips" id="gvichips"></div><div class="gv-itab" id="gvitab"></div><div class="gv-ift" id="gvift"></div>`;
  const inp = b.querySelector('[data-ifilter]');
  let t = null;
  inp.addEventListener('input', () => { clearTimeout(t); siPend(b, true); t = setTimeout(() => { s.text = inp.value.trim(); s.page = 0; s.sel = null; loadInsts(sc).then(done, done); }, 160); });
  b.addEventListener('click', (e) => {
    const fx = e.target.closest('[data-fx]');
    if (fx) { s.f.splice(+fx.dataset.fx, 1); s.page = 0; s.sel = null; loadInsts(sc).then(done, done); return; }
    const fp = e.target.closest('[data-fp]');
    if (fp) { e.stopPropagation(); facetMenu(fp, sc, fp.dataset.fp || null); return; }
    const cb = e.target.closest('[data-icols]');
    if (cb) { e.stopPropagation(); colsMenu(cb, sc); return; }
    const pg = e.target.closest('[data-ipg]');
    if (pg && !pg.disabled) { s.page = Math.max(0, s.page + +pg.dataset.ipg); s.sel = null; loadInsts(sc).then(done, done); return; }
    if (e.target.closest('[data-isort]')) { s.sort = s.sort === 'deg' ? 'id' : 'deg'; s.page = 0; loadInsts(sc).then(done, done); return; }
    const fo = e.target.closest('[data-ifocus]');
    if (fo) { toInst(fo.dataset.ifocus); return; }
    const r = e.target.closest('[data-irow]');
    if (r) { s.sel = s.sel === r.dataset.irow ? null : r.dataset.irow; drawInsts(sc); done(); }
  });
  return loadInsts(sc);
}

async function loadInsts(sc) {
  const s = scS();
  const b = $('#gvsbody');
  siPend(b, true);
  const q = { iri: sc.iri, text: s.text, sort: s.sort, off: s.page * IPAGE, size: IPAGE, f: s.f.map((x) => x.p + ' ' + x.k) };
  const key = JSON.stringify(q);
  s.qk = key;
  try {
    const [r, fs] = await Promise.all([memo0('insts ' + key, () => gq('insts', q)), s.facets ? Promise.resolve(s.facets) : memo0('facets ' + sc.iri, () => gq('facet', { iri: sc.iri })).catch(() => ({ rows: [] }))]);
    if (s.qk !== key || !b.isConnected) return;
    s.res = r;
    s.facets = fs;
    drawInsts(sc);
  } catch (e) {
    if (s.qk !== key || !b.isConnected) return;
    $('#gvitab').innerHTML = `<div class="wb-err mono">${esc(e.message || String(e))}</div>`;
  } finally { if (s.qk === key) siPend(b, false); }
}

function drawInsts(sc) {
  const s = scS(), r = s.res, nw = narrow();
  if (!r) return;
  const fs = (s.facets && s.facets.rows) || [];
  const act = new Set(s.f.map((x) => x.p));
  const chips = s.f.map((x, i) => `<button class="gv-fch on" data-fx="${i}"><span>${esc(x.pn)}</span> <b>${esc(x.vn)}</b>${IC.x}</button>`).join('')
    + (nw ? (fs.length ? `<button class="gv-fch" data-fp="">Filters${s.f.length ? ' ' + s.f.length : ''}</button>` : '') : fs.filter((f) => !act.has(f.p.iri)).slice(0, s.f.length ? 2 : 3).map((f) => `<button class="gv-fch" data-fp="${esc(f.p.iri)}">${esc(nameOf(f.p))}${IC.down}</button>`).join(''));
  const tot = `<span class="gv-icnt mono">${n(r.total)}${r.capped ? '+' : ''}${r.total !== r.all ? ` of ${n(r.all)}` : ''}</span>`;
  $('#gvichips').innerHTML = `<div class="gv-fchs">${chips}</div>${tot}`;
  const C2 = s.cols;
  const rowsHtml = r.rows.map((x) => {
    const u = x.x.iri, id = idOf(u), lb = x.x.label && x.x.label !== id ? x.x.label : '';
    const title = x.title || lb;
    const on = s.sel === u;
    if (nw) return `<div class="gv-ir${on ? ' on' : ''}" data-irow="${esc(u)}"><div class="l1"><span class="id mono">${esc(id)}</span><span class="d mono">${n(x.out + x.in)}</span></div>${title ? `<div class="tt">${esc(title)}</div>` : ''}${on ? `<button class="gv-btn pri wide" data-ifocus="${esc(u)}">Focus</button>` : ''}</div>`;
    const io = C2.out || C2.in ? (on ? `<span class="fo"><button class="gv-btn pri sm" data-ifocus="${esc(u)}">Focus</button></span>` : `${C2.out ? `<span class="o mono">${n(x.out)}</span>` : ''}${C2.in ? `<span class="o mono">${n(x.in)}</span>` : ''}`) : (on ? `<span class="fo"><button class="gv-btn pri sm" data-ifocus="${esc(u)}">Focus</button></span>` : '');
    return `<div class="gv-ir${on ? ' on' : ''}" data-irow="${esc(u)}" title="${esc(u)}"><span class="id mono">${esc(id)}</span>${C2.title ? `<span class="tt">${esc(title)}</span>` : '<span class="tt"></span>'}${io}</div>`;
  }).join('');
  const hdr = nw ? '' : `<div class="gv-ih"><span class="id">ID</span><span class="tt">${C2.title ? 'Title' : ''}</span>${C2.out ? '<span class="o">Out</span>' : ''}${C2.in ? '<span class="o">In</span>' : ''}</div>`;
  $('#gvitab').innerHTML = hdr + (rowsHtml || '<div class="wb-none">0</div>');
  const a = r.total ? r.off + 1 : 0, z = r.off + r.rows.length;
  $('#gvift').innerHTML = `<span class="mono">${n(a)}–${n(z)} of ${n(r.total)}${r.capped ? '+' : ''}</span><span class="gv-dsp"></span>${nw ? '' : `<span class="gv-sl">Sort</span><button class="gv-ob" data-isort>${s.sort === 'deg' ? 'Most linked' : 'ID'}</button>`}<span class="gv-pgs"><button class="wb-pg step" data-ipg="-1" ${s.page <= 0 ? 'disabled' : ''} aria-label="Previous page">‹</button><button class="wb-pg step" data-ipg="1" ${z >= r.total ? 'disabled' : ''} aria-label="Next page">›</button></span>`;
  V.sx = Object.assign(V.sx || {}, { tab: s.tab, rows: r.rows.map((x) => x.x.iri), total: r.total, page: s.page, sel: s.sel, f: s.f.map((x) => x.p + ' ' + x.k), sort: s.sort });
}

function menuAt(anchor, cls) {
  closeMenu();
  const m = document.createElement('div');
  m.className = 'wb-menu ' + cls;
  document.body.appendChild(m);
  V.menu = m;
  const place = () => { const r = anchor.getBoundingClientRect(); m.style.left = Math.max(8, Math.min(r.left, innerWidth - m.offsetWidth - 8)) + 'px'; m.style.top = r.bottom + 6 + 'px'; m.style.maxHeight = Math.max(160, innerHeight - r.bottom - 14) + 'px'; };
  return { m, place };
}

function colsMenu(anchor, sc) {
  const s = scS();
  const { m, place } = menuAt(anchor, 'gv-cm');
  const draw = () => { m.innerHTML = [['title', 'Title'], ['out', 'Out'], ['in', 'In']].map(([k, l]) => `<button data-ck="${k}" role="menuitemcheckbox" aria-checked="${s.cols[k]}"><i class="gv-box${s.cols[k] ? ' on' : ''}"></i><span>${l}</span></button>`).join(''); };
  draw();
  place();
  m.addEventListener('click', (e) => { e.stopPropagation(); const b = e.target.closest('[data-ck]'); if (!b) return; s.cols[b.dataset.ck] = !s.cols[b.dataset.ck]; draw(); drawInsts(sc); done(); });
}

function facetMenu(anchor, sc, p0) {
  const s = scS();
  const { m, place } = menuAt(anchor, 'gv-fm');
  const st = { p: p0, text: '', page: 0 };
  const fs = (s.facets && s.facets.rows) || [];
  const draw = async () => {
    if (!st.p) {
      m.innerHTML = `<div class="wb-ml">${fs.map((f) => `<button data-fpp="${esc(f.p.iri)}"><span class="t">${esc(nameOf(f.p))}</span><span class="wb-ms mono">${n(f.nv)}</span></button>`).join('') || '<div class="wb-none">0</div>'}</div>`;
      place();
      return;
    }
    const pn = nameOf((fs.find((f) => f.p.iri === st.p) || { p: { iri: st.p } }).p);
    if (!m.querySelector('[data-fvl]')) {
      m.innerHTML = `<div class="gv-fmh mono">${esc(pn)}</div><label class="gv-vf">${IC.search(12)}<input placeholder="Filter" aria-label="Filter values" autocomplete="off" spellcheck="false"></label><div class="wb-ml" data-fvl></div><div class="gv-vft"><span class="mono" data-fvc></span><span class="gv-pgs"><button class="wb-pg step" data-fvp="-1" aria-label="Previous page">‹</button><button class="wb-pg step" data-fvp="1" aria-label="Next page">›</button></span></div>`;
      const inp = m.querySelector('input');
      let t = null;
      inp.addEventListener('input', () => { clearTimeout(t); m.dataset.gvp = ''; t = setTimeout(() => { st.text = inp.value.trim(); st.page = 0; draw(); }, 150); });
      if (!matchMedia('(pointer: coarse)').matches) inp.focus();
    }
    m.dataset.gvp = '';
    const k = [st.p, st.text, st.page].join('|');
    st.k = k;
    let r;
    try { r = await memo0('fv ' + sc.iri + ' ' + k, () => gq('facet', { iri: sc.iri, p: st.p, text: st.text, off: st.page * 20, size: 20 })); } catch (e) { r = { rows: [], total: 0, err: e.message }; }
    if (st.k !== k || !m.isConnected) return;
    delete m.dataset.gvp;
    m.querySelector('[data-fvl]').innerHTML = r.err ? `<div class="wb-err mono">${esc(r.err)}</div>` : r.rows.map((v, i) => `<button data-fv="${i}"><span class="t">${esc(termName(v.o))}</span><span class="wb-ms mono">${n(v.n)}</span></button>`).join('') || '<div class="wb-none">0</div>';
    const a = r.total ? st.page * 20 + 1 : 0, z = st.page * 20 + r.rows.length;
    m.querySelector('[data-fvc]').textContent = `${n(a)}–${n(z)} of ${n(r.total)}`;
    m.querySelector('[data-fvp="-1"]').disabled = st.page <= 0;
    m.querySelector('[data-fvp="1"]').disabled = z >= r.total;
    st.rows = r.rows;
    st.pn = pn;
    place();
    done();
  };
  m.addEventListener('click', (e) => {
    e.stopPropagation();
    const pp = e.target.closest('[data-fpp]');
    if (pp) { st.p = pp.dataset.fpp; m.innerHTML = ''; draw(); return; }
    const pg = e.target.closest('[data-fvp]');
    if (pg && !pg.disabled) { st.page = Math.max(0, st.page + +pg.dataset.fvp); draw(); return; }
    const v = e.target.closest('[data-fv]');
    if (!v) return;
    const row = st.rows[+v.dataset.fv];
    s.f = s.f.filter((x) => x.p !== st.p).concat([{ p: st.p, k: row.k, pn: st.pn, vn: termName(row.o) }]);
    s.page = 0;
    s.sel = null;
    closeMenu();
    loadInsts(sc).then(done, done);
  });
  draw();
}

async function renderI(my) {
  const S = V.S;
  const f = await info(S.focus);
  if (my !== V.rseq) return null;
  const cls = f.cls[0] || null;
  const st = igS();
  const groups = f.groups.filter((g) => g.dir === 'out').concat(f.groups.filter((g) => g.dir === 'in'));
  let first = true;
  for (const g of groups) {
    if (st.open[g.key] === undefined) { st.open[g.key] = g.n >= 3 && g.dir === 'out' && first; if (st.open[g.key]) first = false; }
  }
  const [cn, lists] = await Promise.all([
    cls ? memo0('cn ' + cls.iri, () => gq('insts', { iri: cls.iri, size: 1, sort: 'id' })).then((r) => r.all, () => null) : Promise.resolve(null),
    settled(groups.map((g) => (g.n <= 2 ? nb(S.focus, g, 0, g.n, { sort: 'deg' }) : st.open[g.key] ? nb(S.focus, g, (st.pg[g.key] || 0) * (narrow() ? 3 : ROWS_I), narrow() ? 3 : ROWS_I, { text: st.tx[g.key] || '' }) : Promise.resolve(null))), (i) => ({ rows: [], total: groups[i].n, failed: true })),
  ]);
  if (my !== V.rseq) return null;
  const C0 = cls ? { iri: cls.iri, name: cls.name, n: cn } : null;
  const name = disp(f).t;
  V.names = V.names || {};
  V.names[S.focus] = name;
  const body = $('#gvbody');
  body.innerHTML = siHtml('i', C0, idOf(S.focus));
  bindSI();
  const G = groups.map((g, i) => ({ g, l: lists[i], st: g.n <= 2 ? 'flat' : st.open[g.key] ? 'open' : 'closed' }));
  V.sx = { kind: 'i', focus: S.focus, groups: G.map((x) => ({ key: x.g.key, n: x.g.n, st: x.st, page: st.pg[x.g.key] || 0, rows: x.l ? x.l.rows.map((r) => r.iri) : [] })) };
  if (narrow()) drawIList(f, C0, G);
  else { drawIGraph(f, C0, G); drawIPanel(f, C0, groups); }
  return null;
}

function grpCls(g) { return g.cls ? { iri: g.cls, name: g.clsName } : null; }
function boxHtml(x, nw) {
  const g = x.g, st = igS(), c = grpCls(g), l = x.l || { rows: [], total: g.n };
  const pg = st.pg[g.key] || 0, per = nw ? 3 : ROWS_I, tot = l.total;
  const a = tot ? pg * per + 1 : 0, z = pg * per + l.rows.length;
  const rows = l.rows.map((r) => { const d = disp(r); return `<button class="gv-ibr" data-go2="${esc(r.iri)}" title="${esc(r.iri)}"><span class="nm${r.label ? '' : ' mono'}">${esc(d.t)}</span><span class="ty">${esc(r.clsName && r.clsName !== g.clsName ? r.clsName : '')}</span></button>`; }).join('');
  return `<div class="gv-ib" data-gk="${esc(g.key)}"><div class="gv-ibh">${c ? swatch(c.iri) : ''}<span class="t">${esc(c ? c.name : g.pq)}</span><span class="n mono">${n(g.n)}</span><label class="gv-ibf">${IC.search(11)}<input placeholder="Filter" value="${esc(st.tx[g.key] || '')}" aria-label="Filter ${esc(g.pq)}" autocomplete="off" spellcheck="false" data-gtx="${esc(g.key)}"></label><button class="gv-ibx" data-gtog="${esc(g.key)}" aria-label="Collapse">${IC.up}</button></div><div class="gv-ibl">${rows || '<div class="wb-none">0</div>'}</div><div class="gv-ibft"><span class="mono">${n(a)}–${n(z)} of ${n(tot)}</span><span class="gv-pgs"><button class="wb-pg step" data-gpg="-1" data-gk2="${esc(g.key)}" ${pg <= 0 ? 'disabled' : ''} aria-label="Previous page">‹</button><button class="wb-pg step" data-gpg="1" data-gk2="${esc(g.key)}" ${z >= tot ? 'disabled' : ''} aria-label="Next page">›</button></span></div></div>`;
}

function bindIGroups(host, f) {
  const st = igS();
  host.addEventListener('click', (e) => {
    const go = e.target.closest('[data-go2]');
    if (go) { setFocus(go.dataset.go2); return; }
    const sc = e.target.closest('[data-scls]');
    if (sc) { toSchema(sc.dataset.scls); return; }
    const t = e.target.closest('[data-gtog]');
    if (t) { const k = t.dataset.gtog; st.open[k] = !st.open[k]; render(); return; }
    const pg = e.target.closest('[data-gpg]');
    if (pg && !pg.disabled) { const k = pg.dataset.gk2; st.pg[k] = Math.max(0, (st.pg[k] || 0) + +pg.dataset.gpg); render(); }
  });
  host.addEventListener('input', (e) => {
    const i = e.target.closest('[data-gtx]');
    if (!i) return;
    const k = i.dataset.gtx;
    clearTimeout(st.tt);
    host.dataset.gvp = '';
    st.tt = setTimeout(() => { st.tx[k] = i.value.trim(); st.pg[k] = 0; st.refocus = k; render(); }, 180);
  });
}

function drawIGraph(f, cls, G) {
  const stage = $('#gvstage');
  const id = idOf(f.iri), sub = disp(f).t !== id ? disp(f).t : f.sub;
  const items = [];
  G.forEach((x) => {
    if (x.st === 'flat') (x.l ? x.l.rows : []).forEach((r, j) => items.push({ x, html: `<button class="gv-inn" data-go2="${esc(r.iri)}" title="${esc(r.iri)}">${swatch(r.cls)}<span class="nm${r.label ? '' : ' mono'}">${esc(disp(r).t)}</span><span class="ty">${esc(r.clsName || '')}</span></button>`, lab: j === 0 }));
    else if (x.st === 'open') items.push({ x, html: boxHtml(x, false), lab: true });
    else items.push({ x, html: `<button class="gv-inn gv-stk" data-gtog="${esc(x.g.key)}">${x.g.cls ? swatch(x.g.cls) : ''}<span class="nm">${esc(x.g.clsName || x.g.pq)}</span><span class="gv-snc mono">${IC.list}${n(x.g.n)}</span></button>`, lab: true });
  });
  stage.innerHTML = `<div class="gv-sx" data-key="i ${esc(f.iri)}"><svg class="gv-se"></svg>${cls ? `<button class="gv-sn gv-stk" data-scls="${esc(cls.iri)}">${swatch(cls.iri)}<span class="nm">${esc(cls.name)}</span>${cls.n != null ? `<span class="gv-snc mono">${IC.list}${n(cls.n)}</span>` : ''}</button>` : ''}<div class="gv-if"><div class="l1">${swatch(cls ? cls.iri : null)}<span class="mono">${esc(id)}</span></div>${sub ? `<div class="l2">${esc(sub)}</div>` : ''}</div>${items.map((it, i) => `<div class="gv-it" data-ii="${i}">${it.html}</div>`).join('')}</div>`;
  const box = stage.firstElementChild;
  const fe = box.querySelector('.gv-if'), ce = box.querySelector('.gv-sn.gv-stk');
  const its = [...box.querySelectorAll('.gv-it')];
  const mono = getComputedStyle(document.documentElement).getPropertyValue('--mono');
  const labT = (x) => (x.g.dir === 'in' ? '← ' : '') + x.g.pq;
  const L = Math.min(200, Math.max(60, ...items.filter((i) => i.lab).map((i) => tw(labT(i.x), '400 11px ' + mono)))) + 24;
  const fw = fe.offsetWidth, fh = fe.offsetHeight;
  const GAP = 12;
  let y = 0;
  const ys = its.map((e, i) => { const yy = y; y += e.offsetHeight + (items[i + 1] && items[i + 1].x !== items[i].x ? GAP + 6 : GAP); return yy; });
  const span = Math.max(y - GAP, fh);
  const ctop = cls ? 120 : 0;
  const fy = Math.max(ctop, span / 2 - fh / 2);
  const shift = fy - (span / 2 - fh / 2);
  const fx = 0;
  fe.style.left = fx + 'px'; fe.style.top = fy + 'px';
  if (ce) { ce.style.left = fx + Math.max(0, (fw - ce.offsetWidth) / 2) + 'px'; ce.style.top = fy - 110 + 'px'; }
  const trunk = fx + fw + 36, x1 = trunk + L;
  const parts = [];
  const cy = fy + fh / 2;
  const mids = [];
  let maxX = fx + fw;
  its.forEach((e, i) => {
    const yy = ys[i] + Math.max(0, shift);
    e.style.left = x1 + 'px'; e.style.top = yy + 'px';
    const m = yy + Math.min(e.offsetHeight, 40) / 2;
    mids.push(m);
    const it = items[i], inn = it.x.g.dir === 'in';
    parts.push(`<path d="M${trunk},${m} H${x1}"${inn ? ' marker-start="url(#gvarr)"' : ' marker-end="url(#gvarr)"'}/>`);
    if (it.lab) parts.push(`<text x="${trunk + 8}" y="${m - 6}">${esc(fitW(labT(it.x), L - 14, '400 11px ' + mono) || labT(it.x))}</text>`);
    maxX = Math.max(maxX, x1 + e.offsetWidth);
  });
  if (mids.length) parts.unshift(`<path d="M${fx + fw},${cy} H${trunk} M${trunk},${Math.min(cy, ...mids)} V${Math.max(cy, ...mids)}"/>`);
  if (ce) { const cx = parseFloat(ce.style.left) + ce.offsetWidth / 2; parts.push(`<path class="dash" d="M${cx},${fy} V${fy - 110 + ce.offsetHeight}" marker-end="url(#gvarr)"/>`, `<text x="${cx + 8}" y="${fy - 50}">type</text>`); }
  const H = Math.max(fy + fh, ...its.map((e, i) => ys[i] + Math.max(0, shift) + e.offsetHeight)) + 8, W = maxX + 8;
  const svg = box.querySelector('svg');
  svg.setAttribute('width', W); svg.setAttribute('height', H);
  svg.innerHTML = '<defs><marker id="gvarr" viewBox="0 0 8 8" refX="7" refY="4" markerWidth="7" markerHeight="7" orient="auto-start-reverse"><path d="M0,0 L8,4 L0,8 z"/></marker></defs>' + parts.join('');
  box.style.width = W + 'px'; box.style.height = H + 'px';
  const cnt = $('#gvcnt');
  if (cnt) cnt.textContent = `${n(f.total)} linked · ${n(G.length)} groups`;
  V.zz = pz(stage, box, W, H);
  bindIGroups(box, f);
  const st = igS();
  if (st.refocus) { const i = box.querySelector(`[data-gtx="${CSS.escape(st.refocus)}"]`); st.refocus = null; if (i) { i.focus(); i.setSelectionRange(i.value.length, i.value.length); } }
}

function drawIPanel(f, cls, groups) {
  const host = $('#gvpanel');
  const id = idOf(f.iri), sub = disp(f).t !== id ? disp(f).t : f.sub;
  const row = (g) => `<button class="gv-rr" data-gk="${esc(g.key)}"><span class="p mono">${esc(g.pq)}</span><span class="a">${g.dir === 'in' ? '←' : '→'}</span>${g.cls ? swatch(g.cls) : ''}<span class="c">${esc(g.clsName || '')}</span><span class="n mono">${n(g.n)}</span></button>`;
  const outs = groups.filter((g) => g.dir === 'out'), ins = groups.filter((g) => g.dir === 'in');
  const props = f.props.slice(0, 12);
  host.innerHTML = `<div class="gv-shd">${cls ? `<button class="k" data-scls="${esc(cls.iri)}">${swatch(cls.iri)}<span>${esc(cls.name)}</span></button>` : ''}<div class="t mono">${esc(id)}</div>${sub ? `<div class="s">${esc(sub)}</div>` : ''}</div><div class="gv-sdet"><div class="gv-rsh"><span>Out</span><span class="mono">${n(outs.length)}</span></div>${outs.map(row).join('')}<div class="gv-rsh"><span>In</span><span class="mono">${n(ins.length)}</span></div>${ins.map(row).join('')}${props.length ? `<div class="gv-rsh"><span>Properties</span><span class="mono">${n(f.props.length)}</span></div>${props.map(([k, v]) => `<div class="gv-kvr"><span class="p mono">${esc(local(k))}</span><span class="v">${esc(v)}</span></div>`).join('')}` : ''}<div class="gv-acts"><button class="gv-btn" data-iq>Query</button><a class="gv-btn" href="${esc(C.termHref(f.iri))}" data-term data-nav>Open term</a></div></div>`;
  host.onclick = (e) => {
    const sc = e.target.closest('[data-scls]');
    if (sc) { toSchema(sc.dataset.scls); return; }
    if (e.target.closest('[data-iq]')) { queryNode(f.iri); return; }
    const r = e.target.closest('[data-gk]');
    if (!r) return;
    const k = r.dataset.gk, st = igS(), g = groups.find((x) => x.key === k);
    const show = () => { const el = $(`.gv-sx [data-gk="${CSS.escape(k)}"]`) || [...$$('.gv-sx .gv-it')].find((e2) => e2.querySelector(`[data-gtog="${CSS.escape(k)}"]`)); if (el && V.zz) V.zz.center(el); done(); };
    if (g && g.n >= 3 && !st.open[k]) { st.open[k] = true; st.center = k; render(); } else show();
  };
}

function drawIList(f, cls, G) {
  const host = $('#gvstage');
  const st = igS();
  const id = idOf(f.iri), sub = disp(f).t !== id ? disp(f).t : f.sub;
  const rows = G.map((x) => {
    const g = x.g, one = x.st === 'flat' && x.l && x.l.rows.length === 1 ? x.l.rows[0] : null;
    const open = x.st === 'open' || (x.st === 'flat' && !one && st.open[g.key]);
    const head = `<button class="gv-iar" ${one ? `data-go2="${esc(one.iri)}"` : `data-gtog="${esc(g.key)}"`}><span class="p mono">${g.dir === 'in' ? '← ' : ''}${esc(g.pq)}</span>${swatch(one ? one.cls : g.cls)}<span class="c">${esc(one ? disp(one).t : (g.clsName || g.pq))}</span>${one ? '' : `<span class="n mono">${n(g.n)}</span>`}<span class="ch">${open ? IC.down : IC.next}</span></button>`;
    return `<div class="gv-ia${open ? ' open' : ''}" data-gk="${esc(g.key)}">${head}${open ? boxHtml(x.st === 'flat' ? Object.assign({}, x) : x, true).replace(/<div class="gv-ibh">[\s\S]*?<\/button><\/div>/, `<div class="gv-ibh"><label class="gv-ibf">${IC.search(11)}<input placeholder="Filter" value="${esc(st.tx[g.key] || '')}" aria-label="Filter ${esc(g.pq)}" autocomplete="off" spellcheck="false" data-gtx="${esc(g.key)}"></label></div>`) : ''}</div>`;
  }).join('');
  host.innerHTML = `<div class="gv-ifc"><div class="l1">${swatch(cls ? cls.iri : null)}<span class="mono">${esc(id)}</span>${cls ? `<button class="gv-ifk" data-scls="${esc(cls.iri)}">${IC.list}${esc(cls.name)}${cls.n != null ? ` <b class="mono">${n(cls.n)}</b>` : ''}</button>` : ''}</div>${sub ? `<div class="l2">${esc(sub)}</div>` : ''}</div><div class="gv-ial">${rows}</div>`;
  bindIGroups(host, f);
  if (st.refocus) { const i = host.querySelector(`[data-gtx="${CSS.escape(st.refocus)}"]`); st.refocus = null; if (i) { i.focus(); i.setSelectionRange(i.value.length, i.value.length); } }
}

window.QuadraGraphView = { mount, get state() { return V; } };
})();
