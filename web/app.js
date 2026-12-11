(() => {
const S = { me: null, inst: null, head: 0, now: null, counts: {}, seq: 0, view: '', menu: null };
window.__onto = { get seq() { return S.seq; }, get view() { return S.view; } };

const $ = (sel, el = document) => el.querySelector(sel);
const $$ = (sel, el = document) => [...el.querySelectorAll(sel)];
const esc = (s) => String(s ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
const n = (x) => (x ?? 0).toLocaleString('en-US');
const nc = (x, capped) => n(x) + (capped ? '+' : '');
const enc = encodeURIComponent;
const SP = (...a) => window.QuadraSplit.html(...a);

function ready(name) {
  S.seq += 1;
  S.view = name;
  document.documentElement.dataset.ready = name + ':' + S.seq;
}

class ApiError extends Error { constructor(msg, status, body) { super(msg); this.status = status; this.body = body; } }

async function api(path, opts = {}) {
  const o = { credentials: 'same-origin', headers: {} };
  const sig = opts.signal || (!opts.body && !opts.method && S.nav ? S.nav.signal : null);
  if (sig) o.signal = sig;
  if (opts.body !== undefined) {
    o.method = opts.method || 'POST';
    if (typeof opts.body === 'string' || opts.body instanceof Blob || opts.body instanceof ArrayBuffer) {
      o.body = opts.body;
      o.headers['Content-Type'] = opts.type || 'application/octet-stream';
    } else {
      o.body = JSON.stringify(opts.body);
      o.headers['Content-Type'] = 'application/json';
    }
  } else if (opts.method) o.method = opts.method;
  if (o.method && o.method !== 'GET' && S.csrf) o.headers['X-CSRF-Token'] = S.csrf;
  let r;
  try { r = await fetch(path, o); } catch (e) { if (e.name === 'AbortError') throw e; throw new ApiError('Server unreachable', 0); }
  if (r.status === 502 || r.status === 503 || r.status === 504) throw new ApiError('Server unreachable', 0);
  const now = r.headers.get('x-onto-now');
  if (now) S.now = new Date(now);
  const ct = r.headers.get('content-type') || '';
  let body;
  try { body = ct.includes('json') ? await r.json() : await r.text(); } catch (e) { if (e.name === 'AbortError') throw e; throw new ApiError('Server unreachable', 0); }
  if (r.status === 401 && !opts.noLogin) { showLogin(); throw new ApiError('sign in required', 401, body); }
  if (!r.ok) throw new ApiError((body && body.error) || r.statusText, r.status, body);
  return body;
}


const errHtml = (e) => e.status === 0 ? `<div class="empty err" data-unreachable><span>Server unreachable</span><button class="btn md" data-retry>Retry</button></div>` : `<div class="empty err">${esc(e.message)}</div>`;
function bindRetry(host, fn) { const b = host.querySelector('[data-retry]'); if (b) b.addEventListener('click', fn); }

const SPIN = '<span class="spin"></span>';
const secs = (ms) => (ms / 1000).toFixed(1) + ' s';
function busyStrip(host, label, onCancel) {
  const t0 = Date.now();
  const nb = $('#navbusy');
  if (nb && host !== nb && $('.busy:not(.done)', nb)) { nb.classList.add('hidden'); nb.innerHTML = ''; }
  host.classList.remove('hidden');
  host.innerHTML = `<span class="busy">${SPIN}<b>${esc(label)}</b><span class="el mono">0.0 s</span>${onCancel ? '<button class="btn link" data-cancel>Cancel</button>' : ''}</span>`;
  const el = $('.el', host);
  const tick = setInterval(() => { el.textContent = secs(Date.now() - t0); }, 100);
  if (onCancel) $('[data-cancel]', host).addEventListener('click', onCancel);
  return { ms: () => Date.now() - t0, stop() { clearInterval(tick); } };
}
function btnBusy(btn, label) {
  if (!btn) return () => {};
  const html = btn.innerHTML; const dis = btn.disabled;
  btn.disabled = true; btn.classList.add('running'); btn.innerHTML = SPIN + esc(label);
  return () => { btn.disabled = dis; btn.classList.remove('running'); btn.innerHTML = html; };
}
async function busyRun(host, label, fn, opts = {}) {
  const ctl = new AbortController();
  let cancelled = false;
  const restore = btnBusy(opts.btn, opts.btnLabel || label);
  const b = busyStrip(host, label, () => { cancelled = true; ctl.abort(); if (opts.onCancel) opts.onCancel(); });
  if (opts.readyName) ready(opts.readyName);
  try {
    const value = await fn(ctl.signal);
    return { value, ms: b.ms() };
  } catch (e) {
    if (cancelled || e.name === 'AbortError') {
      host.innerHTML = `<span class="busy done"><b>Cancelled</b><span class="el mono">${secs(b.ms())}</span></span>`;
      return { cancelled: true, ms: b.ms() };
    }
    throw e;
  } finally { b.stop(); restore(); }
}
function nowMs() { return (S.now ? S.now.getTime() : Date.now()); }
function ago(iso) {
  if (!iso) return '';
  const d = (nowMs() - new Date(iso).getTime()) / 1000;
  if (d < 60) return 'now';
  if (d < 3600) return Math.floor(d / 60) + 'm';
  if (d < 86400) return Math.floor(d / 3600) + 'h';
  return Math.floor(d / 86400) + 'd';
}
function when(iso) {
  if (!iso) return '';
  const t = new Date(iso);
  const sameDay = new Date(nowMs()).toDateString() === t.toDateString();
  if (sameDay) return t.toLocaleTimeString('en-US', { hour: '2-digit', minute: '2-digit', hour12: false });
  return t.toLocaleDateString('en-US', { month: 'short', day: 'numeric' });
}
function initials(name) { return (name || '?').split(/[\s.\-_]+/).filter(Boolean).slice(0, 2).map((w) => w[0].toUpperCase()).join(''); }

const IC = {
  logo: '<svg width="16" height="16" viewBox="0 0 16 16"><circle cx="4" cy="4" r="2" style="fill:var(--on-accent)"/><circle cx="12" cy="4" r="2" style="fill:var(--on-accent)"/><circle cx="8" cy="12" r="2" style="fill:var(--on-accent)"/><path d="M4 4L12 4M4 4L8 12M12 4L8 12" fill="none" style="stroke:var(--on-accent)" stroke-width="1.2"/></svg>',
  search: (c = 'var(--muted)') => `<svg width="16" height="16" viewBox="0 0 16 16"><circle cx="7" cy="7" r="4.5" fill="none" style="stroke:${c}" stroke-width="1.5"/><path d="M10.5 10.5L14 14" fill="none" style="stroke:${c}" stroke-width="1.5" stroke-linecap="round"/></svg>`,
  approvals: (c = 'var(--muted)') => `<svg width="16" height="16" viewBox="0 0 16 16"><rect x="2.5" y="2.5" width="11" height="11" rx="2" fill="none" style="stroke:${c}" stroke-width="1.5"/><path d="M5.5 8L7.2 9.7L10.5 6.3" fill="none" style="stroke:${c}" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"/></svg>`,
  changesets: (c = 'var(--muted)') => `<svg width="16" height="16" viewBox="0 0 16 16"><path d="M4 3V13M12 3V9" fill="none" style="stroke:${c}" stroke-width="1.5" stroke-linecap="round"/><circle cx="12" cy="11.5" r="1.8" fill="none" style="stroke:${c}" stroke-width="1.5"/><path d="M4 8H9" fill="none" style="stroke:${c}" stroke-width="1.5" stroke-linecap="round"/></svg>`,
  workspaces: (c = 'var(--muted)') => `<svg width="16" height="16" viewBox="0 0 16 16"><rect x="2.5" y="3.5" width="11" height="9" rx="1.5" fill="none" style="stroke:${c}" stroke-width="1.5"/><path d="M2.5 6.5H13.5" fill="none" style="stroke:${c}" stroke-width="1.5"/></svg>`,
  promotions: (c = 'var(--muted)') => `<svg width="16" height="16" viewBox="0 0 16 16"><path d="M8 13V3M4 7L8 3L12 7" fill="none" style="stroke:${c}" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"/></svg>`,
  query: (c = 'var(--muted)') => `<svg width="16" height="16" viewBox="0 0 16 16"><path d="M5.5 4.5L2 8L5.5 11.5M10.5 4.5L14 8L10.5 11.5" fill="none" style="stroke:${c}" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"/></svg>`,
  versions: (c = 'var(--muted)') => `<svg width="16" height="16" viewBox="0 0 16 16"><circle cx="8" cy="8" r="5.5" fill="none" style="stroke:${c}" stroke-width="1.5"/><path d="M8 5V8L10 9.5" fill="none" style="stroke:${c}" stroke-width="1.5" stroke-linecap="round"/></svg>`,
  deprecations: (c = 'var(--muted)') => `<svg width="16" height="16" viewBox="0 0 16 16"><circle cx="8" cy="8" r="5.5" fill="none" style="stroke:${c}" stroke-width="1.5"/><path d="M4.2 11.8L11.8 4.2" fill="none" style="stroke:${c}" stroke-width="1.5"/></svg>`,
  audit: (c = 'var(--muted)') => `<svg width="16" height="16" viewBox="0 0 16 16"><path d="M3.5 3.5H12.5M3.5 6.5H12.5M3.5 9.5H9.5M3.5 12.5H7.5" fill="none" style="stroke:${c}" stroke-width="1.5" stroke-linecap="round"/></svg>`,
  rules: (c = 'var(--muted)') => `<svg width="16" height="16" viewBox="0 0 16 16"><path d="M8 2L13 4V8C13 11 10.8 13.2 8 14C5.2 13.2 3 11 3 8V4L8 2Z" fill="none" style="stroke:${c}" stroke-width="1.5" stroke-linejoin="round"/></svg>`,
  workbench: (c = 'var(--muted)') => `<svg width="16" height="16" viewBox="0 0 16 16"><rect x="2.5" y="2.5" width="4.5" height="4.5" rx="1" style="fill:${c}"/><rect x="9" y="2.5" width="4.5" height="4.5" rx="1" fill="none" style="stroke:${c}" stroke-width="1.4"/><rect x="2.5" y="9" width="4.5" height="4.5" rx="1" fill="none" style="stroke:${c}" stroke-width="1.4"/><rect x="9" y="9" width="4.5" height="4.5" rx="1" style="fill:${c}"/></svg>`,
  sun: '<svg width="16" height="16" viewBox="0 0 16 16"><circle cx="8" cy="8" r="3" fill="none" stroke="currentColor" stroke-width="1.4"/><path d="M8 1.5V3M8 13V14.5M1.5 8H3M13 8H14.5M3.4 3.4L4.5 4.5M11.5 11.5L12.6 12.6M3.4 12.6L4.5 11.5M11.5 4.5L12.6 3.4" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round"/></svg>',
  moon: '<svg width="16" height="16" viewBox="0 0 16 16"><path d="M13.5 9.6A5.6 5.6 0 0 1 6.4 2.5A5.6 5.6 0 1 0 13.5 9.6Z" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linejoin="round"/></svg>',
  more: (c = 'var(--muted)') => `<svg width="16" height="16" viewBox="0 0 16 16"><circle cx="3.5" cy="8" r="1.3" style="fill:${c}"/><circle cx="8" cy="8" r="1.3" style="fill:${c}"/><circle cx="12.5" cy="8" r="1.3" style="fill:${c}"/></svg>`,
  chev: '<svg width="12" height="12" viewBox="0 0 12 12"><path d="M3 4.5L6 7.5L9 4.5" fill="none" style="stroke:var(--muted)" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"/></svg>',
  chevr: '<svg class="chev" width="12" height="12" viewBox="0 0 12 12"><path d="M4.5 3L7.5 6L4.5 9" fill="none" style="stroke:var(--sub)" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"/></svg>',
  plus: '<svg width="14" height="14" viewBox="0 0 14 14"><path d="M7 2.5V11.5M2.5 7H11.5" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round"/></svg>',
  x: '<svg width="12" height="12" viewBox="0 0 12 12"><path d="M3.5 3.5L8.5 8.5M8.5 3.5L3.5 8.5" fill="none" stroke="currentColor" stroke-width="1.3" stroke-linecap="round"/></svg>',
  eye: '<svg width="14" height="14" viewBox="0 0 16 16"><path d="M1.5 8C3 5 5.3 3.5 8 3.5S13 5 14.5 8C13 11 10.7 12.5 8 12.5S3 11 1.5 8Z" fill="none" style="stroke:var(--sub)" stroke-width="1.4"/><circle cx="8" cy="8" r="2" fill="none" style="stroke:var(--sub)" stroke-width="1.4"/></svg>',
  arrow: '<svg width="20" height="12" viewBox="0 0 20 12"><path d="M1 6H18M13 1.5L18 6L13 10.5" fill="none" style="stroke:var(--sub)" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"/></svg>',
  play: '<svg width="10" height="10" viewBox="0 0 10 10"><path d="M2 1.5L8.5 5L2 8.5Z" style="fill:var(--on-accent)"/></svg>',
  check: (c = 'var(--on-accent)') => `<svg width="12" height="12" viewBox="0 0 12 12"><path d="M3 6.2L5.1 8.2L9 4" fill="none" style="stroke:${c}" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"/></svg>`,
};

const NAV = [
  ['workbench', 'Workbench', '/'], ['search', 'Search', '/search'], ['approvals', 'Approvals', '/approvals'], ['changesets', 'Change sets', '/changesets'],
  ['workspaces', 'Workspaces', '/workspaces'], ['promotions', 'Promotions', '/promotions'], ['query', 'Query', '/query'],
  ['versions', 'Versions', '/versions'], ['deprecations', 'Deprecations', '/deprecations'], ['audit', 'Audit', '/audit'], ['rules', 'Approval rules', '/rules'],
];

function qn(t) { return t ? (t.qname || t.iri) : ''; }
function statusChip(st, label) { return st ? `<span class="chip ${esc(st)}">${esc(label || S.inst.statuses[st] || st)}</span>` : ''; }
function typeChip(t) { return `<span class="chip">${esc(t.label)}</span>`; }
function instQuery(iri) { return `SELECT ?instance ?g WHERE {\n  GRAPH ?g { ?instance a <${iri}> }\n}\nLIMIT 100`; }
function instHref(iri, label) { return '/query?' + new URLSearchParams({ text: instQuery(iri), name: 'Instances of ' + (label || iri.split(/[#/:]/).pop()), run: '1' }); }
function redirHref(iri, label) { return '/query?' + new URLSearchParams({ text: `SELECT ?alias ?g WHERE {\n  GRAPH ?g { ?alias <http://purl.org/dc/terms/isReplacedBy> <${iri}> }\n}\nLIMIT 100`, name: 'Redirects to ' + (label || iri.split(/[#/:]/).pop()), run: '1' }); }
function termHref(iri) { return '/term?iri=' + enc(iri) + vparam('&'); }
function graphHref(iri, mode) { return '/graph?iri=' + enc(iri) + '&mode=' + mode + '&sel=1' + vparam('&'); }
const GM_CLS = ['http://www.w3.org/2002/07/owl#Class', 'http://www.w3.org/2000/01/rdf-schema#Class'];
const GM_VOCAB = /^http:\/\/www\.w3\.org\/(1999\/02\/22-rdf-syntax-ns|2000\/01\/rdf-schema|2002\/07\/owl)#/;
function graphModes(t) {
  if (t.has_instances || t.types.some((x) => GM_CLS.includes(x.iri))) return [['s', t.iri, 'Schema']];
  const c = t.types.find((x) => !GM_VOCAB.test(x.iri));
  return [['i', t.iri, 'Instance']].concat(c ? [['s', c.iri, 'Schema']] : []);
}
function graphJump(t, id, cls) {
  return `<div class="gjump" id="${id}" role="group" aria-label="Graph"><span class="gl">Graph</span>${graphModes(t).map(([m, u, l]) => `<a class="btn ${cls}" data-gm="${m}" href="${graphHref(u, m)}" data-nav>${l}</a>`).join('')}</div>`;
}
function vparam(sep = '?') { const v = new URLSearchParams(location.search).get('v'); return v ? sep + 'v=' + enc(v) : ''; }
function curV() { return new URLSearchParams(location.search).get('v') || ''; }
function personName(id) { return id; }

const openLink = (l, cls, id) => `<a class="${cls}"${id ? ` id="${id}"` : ''} href="${esc(l.url)}" target="_blank" rel="noopener" title="${esc(l.url)}">Open</a>`;
const dlLink = (d, cls, id) => { const x = (d.name.match(/\.([A-Za-z0-9]+)$/) || [])[1]; return `<a class="${cls}"${id ? ` id="${id}"` : ''} href="${esc(d.url)}" download="${esc(d.name)}" title="${esc(d.name)}">${esc(d.label || (x ? 'Download .' + x.toLowerCase() : 'Download'))}</a>`; };

function valueHtml(v) {
  if (!v) return '';
  if (v.kind === 'iri') return `<a href="${termHref(v.iri)}" data-nav>${esc(v.label || v.qname || v.iri)}</a>${v.link ? openLink(v.link, 'open') : ''}`;
  if (v.kind === 'literal') {
    const num = v.dt_short && /^xsd:(integer|decimal|double|float|int|long)$/.test(v.dt_short);
    return num ? `<span class="num">${esc(v.value)}</span><span class="lit-dt">${esc(v.dt_short)}</span>`
      : `${esc(v.value)}${v.lang ? `<span class="lit-dt">@${esc(v.lang)}</span>` : ''}${v.dt_short && !num && v.dt_short !== 'xsd:string' ? `<span class="lit-dt">${esc(v.dt_short)}</span>` : ''}`;
  }
  return esc(v.value);
}

function shell() {
  const app = $('#qpage');
  app.innerHTML = `
  <div class="main">
    <header class="top">
      <div class="top-brand">${window.QuadraRail.icons.logo}<h1 class="top-title" id="toptitle"></h1><span class="vchip" id="vchip"></span></div>
      <label class="sbox">${IC.search('var(--accent)')}<input id="q" placeholder="Search terms, IRIs, labels" autocomplete="off"><button class="sclear hidden" id="qclear" type="button" aria-label="Clear search">${IC.x}</button><span class="kbd">/</span></label>
      <div class="vpick" id="vpick" tabindex="0"><span class="l">Version</span><span class="v" id="vlabel"></span>${IC.chev}</div>
      <button class="btn lg primary propose" id="propose">${IC.plus}Propose</button>
    </header>
    <div class="bodywrap"><div class="navbusy hidden" id="navbusy"></div><div class="body" id="view"></div></div>
  </div>`;
  const clearQ = () => {
    const q = $('#q');
    q.value = '';
    syncClear();
    q.focus();
    if (location.pathname === '/search' || location.pathname === '/') {
      const p = new URLSearchParams(location.search);
      if (p.get('q')) go('/search?' + setParams(p, { q: null, page: null, sel: null }));
    }
  };
  $('#q').addEventListener('input', syncClear);
  $('#qclear').addEventListener('mousedown', (e) => e.preventDefault());
  $('#qclear').addEventListener('click', clearQ);
  $('#q').addEventListener('keydown', (e) => {
    if (e.key === 'Escape') { e.preventDefault(); clearQ(); }
    if (e.key === 'Enter') { const p = new URLSearchParams(location.pathname === '/search' ? location.search : ''); p.set('q', e.target.value); p.delete('page'); p.delete('sel'); go('/search?' + p); }
  });
  $('#vpick').addEventListener('click', versionMenu);
  $('#propose').addEventListener('click', () => proposeSheet({}));
  if (!S.slashBound) {
    S.slashBound = true;
    document.addEventListener('keydown', (e) => {
      if (e.key === '/' && $('#q') && !/INPUT|TEXTAREA|SELECT/.test(document.activeElement.tagName)) { e.preventDefault(); $('#q').focus(); }
    });
  }
  drawChrome();
}

function theme() { return document.documentElement.dataset.theme === 'light' ? 'light' : 'dark'; }
function themeIcon() { return theme() === 'dark' ? IC.sun : IC.moon; }
function toggleTheme() {
  const t = theme() === 'dark' ? 'light' : 'dark';
  document.documentElement.dataset.theme = t;
  try { localStorage.setItem('quadra.theme', t); } catch (_) {}
  if (window.QuadraRail) window.QuadraRail.refresh();
  document.dispatchEvent(new CustomEvent('quadra:theme'));
}

function syncClear() { const q = $('#q'); if (q) $('#qclear').classList.toggle('hidden', !q.value); }

function drawChrome() {
  const route = location.pathname.split('/')[1] || 'search';
  $('#toptitle').textContent = window.QuadraRail.title();
  const v = curV();
  $('#vlabel').textContent = v ? (/^\d+$/.test(v) ? 'v' + v : v) : `Latest · v${S.head}`;
  $('#vchip').textContent = v ? (/^\d+$/.test(v) ? 'v' + v : v) : 'v' + S.head;
  const q = $('#q');
  if (route === 'search' && (document.activeElement !== q || S.popped)) q.value = new URLSearchParams(location.search).get('q') || '';
  S.popped = false;
  syncClear();
}

function closeMenu() { if (S.menu) { S.menu.remove(); S.menu = null; } }
document.addEventListener('click', (e) => { if (S.menu && !S.menu.contains(e.target) && !e.target.closest('#vpick, #me, [data-qrmore]')) closeMenu(); });

async function versionMenu(e) {
  e.stopPropagation();
  if (S.menu) return closeMenu();
  const vs = await api('/api/versions?releases=1&size=20');
  const recent = await api('/api/versions?size=8');
  const m = document.createElement('div');
  m.className = 'menu';
  m.innerHTML = `<button data-v="">Latest · v${S.head}</button>` + vs.items.map((x) => x.releases.map((r) => `<button data-v="${esc(r)}"><span class="mono">${esc(r)}</span><span class="faint">v${x.version}</span></button>`).join('')).join('')
    + recent.items.filter((x) => !x.latest).map((x) => `<button data-v="${x.version}"><span class="mono">v${x.version}</span><span class="faint grow">${esc(x.title)}</span></button>`).join('');
  $('#vpick').appendChild(m);
  S.menu = m;
  m.addEventListener('click', (ev) => {
    const b = ev.target.closest('[data-v]');
    if (!b) return;
    ev.stopPropagation();
    const p = new URLSearchParams(location.search);
    if (b.dataset.v) p.set('v', b.dataset.v); else p.delete('v');
    closeMenu();
    go(location.pathname + (p.toString() ? '?' + p : ''));
  });
}

async function personMenu(anchor) {
  if (S.menu) return closeMenu();
  const m = document.createElement('div');
  m.className = 'menu qr-menu';
  let fx = [];
  if (S.inst.dev.logins > 1) { try { fx = await api('/api/login/fixtures'); } catch (_) { fx = []; } }
  m.innerHTML = fx.filter((p) => p.id !== S.me.id && p.kind === 'human').map((p) => `<button data-id="${esc(p.id)}"><span class="avatar sm">${esc(initials(p.name))}</span>${esc(p.name)}<span class="faint">${esc(p.title || p.kind)}</span></button>`).join('')
    + (S.auth === 'users' && S.me.id !== 'admin' ? '<a href="/account" data-nav>My account</a>' : '') + (S.me.admin ? '<a href="/settings" data-nav>Settings</a>' : '')
    + (S.auth === 'none' ? '' : '<button data-out>Sign out</button>');
  if (!m.innerHTML) return;
  document.body.appendChild(m);
  const r = anchor.getBoundingClientRect();
  if (r.left < innerWidth / 2 && r.top > innerHeight / 2 && innerWidth > 760) { m.style.left = r.right + 8 + 'px'; m.style.bottom = Math.max(8, innerHeight - r.bottom) + 'px'; }
  else { m.style.right = '8px'; m.style.bottom = Math.max(8, innerHeight - r.top + 8) + 'px'; }
  S.menu = m;
  ready('person-menu');
  m.addEventListener('click', async (ev) => {
    ev.stopPropagation();
    if (ev.target.closest('a[data-nav]')) { ev.preventDefault(); closeMenu(); go(ev.target.closest('a').getAttribute('href')); return; }
    const b = ev.target.closest('button');
    if (!b) return;
    if (b.dataset.out !== undefined) { await api('/api/logout', { body: {} }); location.reload(); return; }
    await api('/api/login', { body: { id: b.dataset.id } });
    closeMenu();
    await boot();
  });
}

async function showLogin(msg) {
  closeMenu();
  S.logins = (S.logins || 0) + 1;
  const loop = S.signedIn && S.logins > 1;
  return window.QuadraAuth.signIn($('#app'), WB, msg || (loop ? 'Signed in, but the browser did not keep the session cookie' : ''));
}

function go(url, replace) {
  if (replace) history.replaceState({}, '', url); else history.pushState({}, '', url);
  route();
}
document.addEventListener('click', (e) => {
  const a = e.target.closest('a[data-nav]');
  if (!a || e.metaKey || e.ctrlKey || e.shiftKey || a.target === '_blank') return;
  e.preventDefault();
  closeMenu();
  go(a.getAttribute('href'));
});
window.addEventListener('popstate', () => { S.popped = true; route(); });

async function refreshCounts() {
  try {
    const s = await api('/api/session');
    S.head = s.head; S.counts = s.counts; S.me = s.person; S.inst = s.instance; S.now = new Date(s.now); S.csrf = s.csrf || null; S.auth = s.auth;
    window.QuadraRail.refresh();
  } catch (_) { /* shown on next route */ }
}

async function route() {
  const path = location.pathname;
  const p = new URLSearchParams(location.search);
  const page = window.QuadraRail.frame($('#app'), WB, path);
  if (path === '/') {
    if (S.nav) S.nav.abort();
    S.nav = null;
    return window.QuadraWorkbench.mount(page, WB);
  }
  if (path === '/graph') {
    if (S.nav) S.nav.abort();
    S.nav = null;
    return window.QuadraGraphView.mount(page, WB);
  }
  if (path === '/account' || path === '/settings' || path.startsWith('/settings/')) {
    if (S.nav) S.nav.abort();
    S.nav = null;
    return window.QuadraAuth.mount(page, WB, path, p);
  }
  if (!$('#view', page)) shell();
  const view = $('#view');
  if (!view) return;
  drawChrome();
  if (S.nav) S.nav.abort();
  const ctl = new AbortController();
  S.nav = ctl;
  const nb = $('#navbusy');
  let strip = null;
  const sb = $('.sbox');
  const label = path === '/' || path === '/search' ? 'Searching' : 'Loading';
  const timer = setTimeout(() => {
    if (S.nav !== ctl || $('#view .busy:not(.done)')) return;
    if (sb && label === 'Searching') sb.classList.add('busy');
    strip = busyStrip(nb, label, () => { ctl.abort(); });
    ready('nav-busy');
  }, 150);
  const done = () => { clearTimeout(timer); if (strip) strip.stop(); if (S.nav === ctl) { S.nav = null; if (sb) sb.classList.remove('busy'); } };
  try {
    await routeInner(path, p, view);
    done();
    if (S.nav === null) { nb.classList.add('hidden'); nb.innerHTML = ''; }
  } catch (e) {
    done();
    if (e.name === 'AbortError') {
      if (S.nav === null) { nb.innerHTML = `<span class="busy done"><b>Cancelled</b><span class="el mono">${strip ? secs(strip.ms()) : ''}</span></span>`; ready('nav-cancelled'); }
      return;
    }
    nb.classList.add('hidden'); nb.innerHTML = '';
    throw e;
  }
}

async function routeInner(path, p, view) {
  try {
    if (path === '/' || path === '/search') return await vSearch(view, p);
    if (path === '/term') return await vTerm(view, p);
    let m = path.match(/^\/approvals(?:\/(CS-\d+))?$/);
    if (m) return await vQueue(view, p, 'approvals', m[1]);
    m = path.match(/^\/changesets\/(CS-\d+)\/page$/);
    if (m) return await vChangeset(view, m[1]);
    m = path.match(/^\/changesets(?:\/(CS-\d+))?$/);
    if (m) return await vQueue(view, p, 'changesets', m[1]);
    m = path.match(/^\/promotions(?:\/(CS-\d+))?$/);
    if (m) { p.set('action', 'promote'); return await vQueue(view, p, 'promotions', m[1]); }
    if (path === '/query') return await vQuery(view, p);
    if (path === '/versions') return await vVersions(view, p);
    if (path === '/rules') return await vRules(view, p);
    if (path === '/workspaces') return await vWorkspaces(view, p);
    if (path === '/deprecations') return await vDeprecations(view, p);
    if (path === '/audit') return await vAudit(view, p);
    view.innerHTML = '<div class="empty">Not found</div>';
    ready('notfound');
  } catch (e) {
    if (e.name === 'AbortError') throw e;
    if (e.status === 401) return;
    if (e.status === 404) { view.innerHTML = '<div class="empty">Not found</div>'; ready('notfound'); return; }
    view.innerHTML = errHtml(e);
    bindRetry(view, () => route());
    ready(e.status === 0 ? 'unreachable' : 'error');
  }
}

function setParams(p, changes) {
  const q = new URLSearchParams(p);
  for (const [k, v] of Object.entries(changes)) {
    q.delete(k);
    if (Array.isArray(v)) v.forEach((x) => q.append(k, x));
    else if (v !== null && v !== undefined && v !== '') q.set(k, v);
  }
  return q;
}

function pager(total, page, size, pos, capped) {
  const a = total ? (page - 1) * size + 1 : 0;
  const b = Math.min(total, page * size);
  return `<div class="pager"><span class="pos">${pos || `${n(a)}–${n(b)} of ${nc(total, capped)}`}</span><button class="btn link" data-page="${page - 1}" ${page <= 1 ? 'disabled' : ''}>Previous</button><button class="btn link" data-page="${page + 1}" ${b >= total ? 'disabled' : ''}>Next</button></div>`;
}
function bindPager(el, p, base) {
  $$('[data-page]', el).forEach((b) => b.addEventListener('click', () => { if (!b.disabled) go(base + '?' + setParams(p, { page: b.dataset.page })); }));
}

/* ---------- Search (1A) ---------- */
const FKEYS = ['prefix', 'type', 'status', 'owner'];
const flow = (x) => String(x || '').replace(/[A-Z]/g, (c) => c.toLowerCase());
const fcmp = (a, b) => { const x = flow(a.label), y = flow(b.label); return x < y ? -1 : x > y ? 1 : a.value < b.value ? -1 : a.value > b.value ? 1 : 0; };

function patchFacets(oldF, newF) {
  for (const ng of $$('.fgroup', newF)) {
    const og = $(`.fgroup[data-fg="${ng.dataset.fg}"]`, oldF);
    if (!og) { oldF.innerHTML = newF.innerHTML; return; }
    const olds = new Map($$('.fopt', og).map((l) => [l.dataset.v, l]));
    let prev = $('.fhead', og);
    for (const nl of $$('.fopt', ng)) {
      let l = olds.get(nl.dataset.v);
      if (l) {
        olds.delete(nl.dataset.v);
        const on = $('.n', l), nn = $('.n', nl);
        if (on.textContent !== nn.textContent) on.textContent = nn.textContent;
        const oi = $('input', l), ni = $('input', nl);
        if (oi.checked !== ni.checked) oi.checked = ni.checked;
        l.classList.toggle('zero', nl.classList.contains('zero'));
      } else l = nl;
      if (prev.nextElementSibling !== l) prev.after(l);
      prev = l;
    }
    olds.forEach((l) => l.remove());
    const om = $('.fmore', og), nm = $('.fmore', ng);
    if (om && nm) { if (om.textContent !== nm.textContent) om.textContent = nm.textContent; if (prev.nextElementSibling !== om) prev.after(om); }
    else if (om) om.remove();
    else if (nm) prev.after(nm);
  }
}

async function ixWatch() {
  if (S.ixw) return;
  S.ixw = true;
  try {
    let st = { state: 'rebuilding' };
    const signal = new AbortController().signal;
    while (st.state === 'rebuilding') st = await api('/api/index/status?while=rebuilding&timeout=25', { signal });
  } catch (e) {
    S.ixw = false;
    return;
  }
  S.ixw = false;
  if (S.view === 'search' && $('#ixbadge')) route();
}

async function vSearch(view, p) {
  const qs = new URLSearchParams();
  for (const k of ['q', 'page', 'sort']) if (p.get(k)) qs.set(k, p.get(k));
  for (const k of ['prefix', 'type', 'status', 'owner']) p.getAll(k).forEach((v) => qs.append(k, v));
  const r = await api('/api/search?' + qs);
  const sel = p.get('sel') || (r.items[0] && r.items[0].iri);
  const showMore = p.get('more') === '1';
  const base = (p.get('q') || '') + '\u0000' + (p.get('sort') || '');
  const oldF = $(':scope > .facets', view);
  const keep = oldF && S.fmemo && S.fmemo.base === base;
  if (!keep) S.fmemo = { base, opts: {} };
  const opts = {};
  for (const k of FKEYS) {
    const m = S.fmemo.opts[k] || (S.fmemo.opts[k] = new Map());
    const seen = new Set();
    const list = r.facets[k].map((o) => { seen.add(o.value); m.set(o.value, o.label); return o; });
    for (const [v, l] of m) if (!seen.has(v)) { seen.add(v); list.push({ value: v, label: l, n: 0, capped: false }); }
    for (const v of p.getAll(k)) if (!seen.has(v)) { seen.add(v); list.push({ value: v, label: k === 'prefix' ? v + ':' : k === 'type' ? v.split(/[#/:]/).pop() : v, n: 0, capped: false }); }
    opts[k] = list.sort(fcmp);
  }
  const facet = (key, title, limit) => {
    const all = opts[key];
    const chosen = p.getAll(key);
    const list = limit && !showMore ? all.slice(0, limit) : all;
    const extra = all.length - list.length;
    return `<div class="fgroup" data-fg="${key}"><div class="fhead">${title}</div>${list.map((o) => `<label class="fopt${o.n ? '' : ' zero'}" data-v="${esc(o.value)}"><input type="checkbox" data-f="${key}" value="${esc(o.value)}" ${chosen.includes(o.value) ? 'checked' : ''}><span class="k">${esc(o.label)}</span><span class="n">${nc(o.n, o.capped)}</span></label>`).join('')}${extra > 0 ? `<button class="fmore" data-more>+ ${extra} more</button>` : ''}</div>`;
  };
  const active = p.getAll('prefix');
  const tlab = Object.fromEntries(opts.type.map((o) => [o.value, o.label]));
  const typeTags = p.getAll('type').map((t) => `<span class="tag ttag">${esc(tlab[t] || t.split(/[#/:]/).pop())}<button data-rmt="${esc(t)}" aria-label="Remove type">${IC.x}</button></span>`).join('');
  const rows = r.items.map((it) => `
    <div class="row ${it.iri === sel ? 'sel' : ''}" data-iri="${esc(it.iri)}">
      <div class="l1"><span class="lbl ${it.status === 'deprecated' ? 'dep' : ''}">${esc(it.label)}</span>${it.types.slice(0, 1).map(typeChip).join('')}${statusChip(it.status, it.status_label)}<span class="grow"></span>${it.has_instances ? `<a class="btn sm inst" href="${instHref(it.iri, it.label)}" data-nav>Instances</a>` : ''}<span class="pfx wide">${esc(it.prefix ? it.prefix + ':' : '')}</span><span class="dot ${esc(it.status)} mdot hidden"></span></div>
      <div class="iri full">${esc(it.iri)}${it.replaced_by ? ' → ' + esc(it.replaced_by.split(/[#/:]/).pop()) : ''}</div>
      <div class="iri mshort hidden">${esc((it.qname || it.iri))} · ${esc((it.types[0] || {}).label || '')}</div>
      <div class="def">${esc(jiraPlain(it.definition) || (it.replaced_by ? 'Replaced' : ''))}</div>
    </div>`).join('');
  const html = `
    <div class="facets br scroll">${facet('prefix', 'Namespace', 0)}${facet('type', 'Type', 5)}${facet('status', 'Status', 0)}${facet('owner', 'Owner', 6)}</div>${SP('facets', 'l', 180, 480, 'Resize filters')}
    <div class="col grow">
      <div class="mfacets">${[['prefix', 'Namespace'], ['type', 'Type'], ['status', 'Status'], ['owner', 'Owner']].map(([k, l]) => { const c = p.getAll(k).length; return `<button data-mf="${k}" class="${c ? 'on' : ''}">${l}${c ? ' ' + c : ''}</button>`; }).join('')}</div>
      <div class="rhead"><span class="big" id="total">${nc(r.total, r.total_capped)}</span><span class="muted">terms</span>${active.map((a) => `<span class="tag">${a ? esc(a) + ':' : '(none)'}<button data-rm="${esc(a)}" aria-label="Remove namespace">${IC.x}</button></span>`).join('')}${typeTags}<span class="grow"></span>${r.index === 'rebuilding' ? '<span class="chip ixbadge" id="ixbadge">Index rebuilding</span>' : ''}<span class="muted" style="font-size:12px">Sort</span><select class="sortsel" id="sort">${[['relevance', 'Relevance'], ['label', 'Label'], ['recent', 'Recent']].map(([v, l]) => `<option value="${v}" ${(p.get('sort') || 'relevance') === v ? 'selected' : ''}>${l}</option>`).join('')}</select></div>
      <div class="list" id="results">${rows || '<div class="empty">No terms</div>'}</div>
      ${pager(r.total, r.page, r.size, null, r.total_capped)}
    </div>${SP('preview', 'r', 280, 760, 'Resize preview')}
    <div class="preview bl" id="preview"></div>`;
  if (keep) {
    const tpl = document.createElement('div');
    tpl.innerHTML = html;
    patchFacets(oldF, $('.facets', tpl));
    [...view.children].forEach((c) => { if (c !== oldF) c.remove(); });
    [...tpl.children].slice(1).forEach((c) => view.append(c));
  } else view.innerHTML = html;
  const fcol = $(':scope > .facets', view);
  if (matchMedia('(max-width: 760px)').matches) { $$('.mshort', view).forEach((x) => x.classList.remove('hidden')); }
  const fsel = (k) => { const dom = $$(`[data-f="${k}"]`, fcol); const shown = new Set(dom.map((x) => x.value)); return [...dom.filter((x) => x.checked).map((x) => x.value), ...p.getAll(k).filter((v) => !shown.has(v))]; };
  fcol.onchange = (e) => { if (e.target.dataset.f) go('/search?' + setParams(p, Object.assign(Object.fromEntries(FKEYS.map((k) => [k, fsel(k)])), { page: null, sel: null }))); };
  fcol.onclick = (e) => { if (e.target.closest('[data-more]')) go('/search?' + setParams(p, { more: '1' }), true); };
  $$('[data-rm]', view).forEach((b) => b.addEventListener('click', () => go('/search?' + setParams(p, { prefix: p.getAll('prefix').filter((x) => x !== b.dataset.rm), page: null }))));
  $$('[data-rmt]', view).forEach((b) => b.addEventListener('click', () => go('/search?' + setParams(p, { type: p.getAll('type').filter((x) => x !== b.dataset.rmt), page: null, sel: null }))));
  $('#sort', view).addEventListener('change', (e) => go('/search?' + setParams(p, { sort: e.target.value, page: null })));
  $$('[data-mf]', view).forEach((b) => b.addEventListener('click', () => facetSheet(b.dataset.mf, opts, p)));
  bindPager(view, p, '/search');
  const narrow = () => matchMedia('(max-width: 1240px)').matches;
  const pick = (row) => {
    if (row.classList.contains('sel')) return;
    $$('.row.sel', view).forEach((x) => x.classList.remove('sel'));
    row.classList.add('sel');
    history.replaceState(history.state, '', '/search?' + setParams(p, { sel: row.dataset.iri }));
    if (!narrow()) preview(row.dataset.iri);
  };
  $$('.row', view).forEach((row) => {
    row.addEventListener('click', (e) => { if (!e.target.closest('a')) go(termHref(row.dataset.iri)); });
    row.addEventListener('mouseenter', () => { if (!narrow()) pick(row); });
  });
  view.onkeydown = null;
  $('#results', view).tabIndex = 0;
  $('#results', view).addEventListener('keydown', (e) => {
    if (e.target !== e.currentTarget) return;
    const rs = $$('.row', view); const i = rs.findIndex((x) => x.classList.contains('sel'));
    if (e.key === 'ArrowDown' && i < rs.length - 1) { e.preventDefault(); pick(rs[i + 1]); rs[i + 1].scrollIntoView({ block: 'nearest' }); }
    if (e.key === 'ArrowUp' && i > 0) { e.preventDefault(); pick(rs[i - 1]); rs[i - 1].scrollIntoView({ block: 'nearest' }); }
    if (e.key === 'Enter' && i >= 0) go(termHref(rs[i].dataset.iri));
  });
  if (sel && !narrow()) await preview(sel); else $('#preview', view).innerHTML = '';
  if (r.index === 'rebuilding') ixWatch();
  ready('search');
}

function facetSheet(key, facets, p) {
  const title = { prefix: 'Namespace', type: 'Type', status: 'Status', owner: 'Owner' }[key];
  const chosen = p.getAll(key);
  const bg = sheet(title, `<div class="stack">${facets[key].map((o) => `<label class="fopt"><input type="checkbox" value="${esc(o.value)}" ${chosen.includes(o.value) ? 'checked' : ''}><span class="k">${esc(o.label)}</span><span class="n">${nc(o.n, o.capped)}</span></label>`).join('')}</div>`,
    `<button class="btn md" data-close>Cancel</button><button class="btn md primary" data-apply>Apply</button>`);
  $('[data-apply]', bg).addEventListener('click', () => { const vals = $$('input:checked', bg).map((x) => x.value); bg.remove(); go('/search?' + setParams(p, { [key]: vals, page: null })); });
}

let previewTok = 0;
async function preview(iri) {
  const el = $('#preview');
  if (!el) return;
  const tok = ++previewTok;
  const t = await api('/api/terms/preview?iri=' + enc(iri) + vparam('&'));
  if (t.redirect || tok !== previewTok) return;
  el.innerHTML = `
    <div style="display:flex;gap:8px">${t.types.slice(0, 1).map(typeChip).join('')}${statusChip(t.status, t.status_label)}</div>
    <h2>${esc(t.label)}</h2>
    <div class="mono muted" style="font-size:12px">${esc(t.iri)}</div>
    ${t.definition ? textBlock(t.definition, 'pv') : ''}
    <div class="kv">${plainFacts(t.facts).map((f) => `<div class="r"><span class="k">${esc(f.p.label || (f.p.qname || '').split(':').pop())}</span><span class="v">${valueHtml(f.value)}</span></div>`).join('')}
      <div class="r"><span class="k">Owner</span><span class="v">${esc(t.owner_label)}</span></div></div>
    ${graphJump(t, 'pvgraph', '')}
    <div class="pv-foot"><a class="btn dark grow" href="${termHref(t.iri)}" data-nav>Open term</a>${t.has_instances ? `<a class="btn" id="pvinst" href="${instHref(t.iri, t.label)}" data-nav>Instances</a>` : ''}<button class="btn" id="pvwatch">${t.watching ? 'Watching' : 'Watch'}</button></div>`;
  bindFolds(el);
  $('#pvwatch', el).addEventListener('click', async () => { const w = await api('/api/watch', { body: { target: t.iri, on: !t.watching } }); t.watching = w.watching; $('#pvwatch', el).textContent = w.watching ? 'Watching' : 'Watch'; });
}

/* ---------- Text ---------- */
const COMMENT_LINK = /[#/:](has_?)?comments?$/i;
const TICKETISH = /issue|ticket|story|task|bug|epic|incident|defect/i;
const isTextFact = (f) => f.value && f.value.kind === 'literal' && !(f.value.dt_short && f.value.dt_short !== 'xsd:string' && f.value.dt_short !== 'rdf:langString')
  && ((S.inst.text_preds || []).includes(f.p.iri) || f.value.value.length > 200 || f.value.value.includes('\n'));
const isCommentLink = (f) => f.value && f.value.kind === 'iri' && COMMENT_LINK.test(f.p.iri);
const plainFacts = (items) => items.filter((f) => !isTextFact(f) && !isCommentLink(f));

function jiraInline(raw) {
  const toks = [];
  const put = (h) => { toks.push(h); return `\u0000${toks.length - 1}\u0000`; };
  const url = (u) => /^(https?:\/\/|mailto:)/i.test(u);
  let s = raw.replace(/\{\{(.+?)\}\}/g, (_, c) => put(`<code>${esc(c)}</code>`))
    .replace(/\[([^\]|]*)\|([^\]\s]+)\]/g, (m, t, u) => url(u) ? put(`<a href="${esc(u)}" target="_blank" rel="noopener">${esc(t || u)}</a>`) : put(esc(t || u)))
    .replace(/\[~(?:accountid:)?([^\]]+)\]/g, (_, u) => put(`<span class="tmention">@${esc(u)}</span>`))
    .replace(/\[((?:https?:\/\/|mailto:)[^\]\s]+)\]/g, (_, u) => put(`<a href="${esc(u)}" target="_blank" rel="noopener">${esc(u)}</a>`))
    .replace(/(^|[\s(])((?:https?:\/\/)[^\s<>()]+[^\s<>().,;:!?'"])/g, (_, b, u) => b + put(`<a href="${esc(u)}" target="_blank" rel="noopener">${esc(u)}</a>`))
    .replace(/!([^!\s|]+\.(?:png|jpe?g|gif|svg|webp))(?:\|[^!]*)?!/gi, (_, f) => put(`<span class="tfile">${esc(f)}</span>`))
    .replace(/\{color(?::[^}]*)?\}/g, '');
  s = esc(s)
    .replace(/(^|[\s(>])\*(\S(?:[^*\n]*?\S)?)\*(?=$|[\s).,:;!?<])/g, '$1<strong>$2</strong>')
    .replace(/(^|[\s(>])_(\S(?:[^_\n]*?\S)?)_(?=$|[\s).,:;!?<])/g, '$1<em>$2</em>')
    .replace(/(^|[\s(>])\+(\S(?:[^+\n]*?\S)?)\+(?=$|[\s).,:;!?<])/g, '$1<u>$2</u>')
    .replace(/(^|[\s(>])-(\S(?:[^-\n]*?\S)?)-(?=$|[\s).,:;!?<])/g, '$1<s>$2</s>');
  return s.replace(/\u0000(\d+)\u0000/g, (_, i) => toks[+i]);
}

function jiraHtml(text) {
  const lines = String(text || '').replace(/\r\n?/g, '\n').split('\n');
  const out = [];
  let para = [], lists = [], quote = false;
  const flushP = () => { if (para.length) out.push(`<p>${para.map(jiraInline).join('<br>')}</p>`); para = []; };
  const closeLists = (d = 0) => { while (lists.length > d) out.push(`</li></${lists.pop()}>`); };
  for (let i = 0; i < lines.length; i++) {
    const ln = lines[i];
    const blk = ln.match(/^\s*\{(code|noformat)(?::[^}]*)?\}(.*)$/);
    if (blk) {
      flushP(); closeLists();
      const body = [];
      let rest = blk[2];
      const end = new RegExp(`\\{${blk[1]}\\}`);
      while (true) {
        const m = rest.match(end);
        if (m) { body.push(rest.slice(0, m.index)); break; }
        body.push(rest);
        if (++i >= lines.length) break;
        rest = lines[i];
      }
      while (body.length && !body[0].trim()) body.shift();
      while (body.length && !body[body.length - 1].trim()) body.pop();
      out.push(`<pre class="tcode">${esc(body.join('\n'))}</pre>`);
      continue;
    }
    if (/^\s*\{quote\}\s*$/.test(ln)) { flushP(); closeLists(); out.push(quote ? '</blockquote>' : '<blockquote>'); quote = !quote; continue; }
    const h = ln.match(/^\s*h([1-6])\.\s+(.*)$/);
    if (h) { flushP(); closeLists(); out.push(`<div class="jh jh${Math.min(+h[1], 4)}">${jiraInline(h[2])}</div>`); continue; }
    const li = ln.match(/^\s*([*#]+|-)\s+(.*)$/);
    if (li) {
      flushP();
      const kinds = li[1] === '-' ? ['ul'] : [...li[1]].map((c) => (c === '#' ? 'ol' : 'ul'));
      let d = 0;
      while (d < lists.length && d < kinds.length && lists[d] === kinds[d]) d++;
      if (d === kinds.length && d === lists.length) out.push('</li><li>');
      else {
        closeLists(Math.max(d, Math.min(lists.length, kinds.length - 1)));
        if (lists.length === kinds.length) out.push('</li><li>');
        while (lists.length < kinds.length) { const k = kinds[lists.length]; lists.push(k); out.push(`<${k}><li>`); }
      }
      out.push(jiraInline(li[2]));
      continue;
    }
    if (/^\s*\|/.test(ln)) {
      flushP(); closeLists();
      const rows = [];
      while (i < lines.length && /^\s*\|/.test(lines[i])) {
        const r = lines[i].trim();
        const head = r.startsWith('||');
        const cells = r.replace(/^\|\|?|\|\|?$/g, '').split(head ? '||' : '|');
        rows.push(`<tr>${cells.map((c) => `<${head ? 'th' : 'td'}>${jiraInline(c.trim())}</${head ? 'th' : 'td'}>`).join('')}</tr>`);
        i++;
      }
      i--;
      out.push(`<div class="ttab"><table>${rows.join('')}</table></div>`);
      continue;
    }
    if (/^\s*-{4,}\s*$/.test(ln)) { flushP(); closeLists(); out.push('<hr>'); continue; }
    if (!ln.trim()) { flushP(); closeLists(); continue; }
    if (lists.length) closeLists();
    para.push(ln);
  }
  flushP(); closeLists();
  if (quote) out.push('</blockquote>');
  return out.join('');
}

function jiraPlain(text) {
  return String(text || '').replace(/\{(code|noformat|quote)(?::[^}]*)?\}/g, ' ').replace(/\{color(?::[^}]*)?\}/g, '').replace(/^\s*h[1-6]\.\s+/gm, '')
    .replace(/^\s*([*#]+|-)\s+/gm, '').replace(/\[([^\]|]*)\|[^\]]*\]/g, '$1').replace(/\[~(?:accountid:)?([^\]]+)\]/g, '@$1').replace(/\{\{(.+?)\}\}/g, '$1')
    .replace(/(^|\s)[*_+]([^*_+\n]+)[*_+](?=\s|$|[.,;:!?])/g, '$1$2').replace(/\|\|?/g, ' ').replace(/\s+/g, ' ').trim();
}

function textBlock(text, cls = '') { return `<div class="tx ${cls}"><div class="txb">${jiraHtml(text)}</div></div>`; }

function bindFolds(el) {
  $$('.tx', el).forEach((t) => {
    if (t.dataset.fold) return;
    t.dataset.fold = '1';
    const b = $('.txb', t);
    if (b.scrollHeight <= b.clientHeight + 2) { t.classList.add('short'); return; }
    t.classList.add('folded');
    t.insertAdjacentHTML('beforeend', '<button class="btn link txmore" type="button" aria-expanded="false">Show more</button>');
    const btn = $('.txmore', t);
    btn.addEventListener('click', () => { const open = t.classList.toggle('open'); btn.textContent = open ? 'Show less' : 'Show more'; btn.setAttribute('aria-expanded', open ? 'true' : 'false'); });
  });
}

function stamp(s) {
  if (!s) return '';
  const t = new Date(s);
  if (isNaN(t)) return s;
  return t.toLocaleString('en-US', { year: 'numeric', month: 'short', day: 'numeric', hour: '2-digit', minute: '2-digit', hour12: false });
}

const commentItem = (c) => `<div class="tcm" data-cm="${esc(c.iri)}"><div class="tcmh"><span class="avatar sm">${esc(initials(c.author || '?'))}</span><b>${c.author_iri ? `<a href="${termHref(c.author_iri)}" data-nav>${esc(c.author)}</a>` : esc(c.author || '—')}</b><span class="mono faint">${esc(stamp(c.created))}</span><a class="faint tcml" href="${termHref(c.iri)}" data-nav aria-label="Open comment">${IC.arrow}</a></div>${textBlock(c.body, 'sm')}</div>`;

async function textSections(main, t, facts) {
  const texts = facts.filter(isTextFact);
  const name = (f) => f.p.label || (f.p.qname || f.p.iri).split(/[:#/]/).pop();
  if (texts.length) {
    main.insertAdjacentHTML('afterbegin', `<div class="tsecs"><section class="tsec" data-sec="text"><div class="tsh">Text</div>${texts.map((f) => `<div class="titem" data-p="${esc(f.p.iri)}"><div class="tk">${esc(name(f))}</div>${textBlock(f.value.value)}</div>`).join('')}</section></div>`);
    bindFolds(main);
  }
  const ticket = facts.some(isCommentLink) || (t.types || []).some((x) => TICKETISH.test(x.label || '') || TICKETISH.test(x.iri || ''));
  if (!ticket) return;
  const th = await api(`/api/terms/thread?iri=${enc(t.iri)}&size=20`);
  if (!th.items.length || !main.isConnected) return;
  $('.tmore', main).insertAdjacentHTML('afterend', `<div class="tsecs after"><section class="tsec" data-sec="comments"><div class="tsh">Comments<span class="n">${n(th.total)}</span></div><div class="tcms">${th.items.map(commentItem).join('')}</div>${th.next ? '<button class="btn md" data-tcmore>More</button>' : ''}</section></div>`);
  bindFolds(main);
  let next = th.next;
  const more = $('[data-tcmore]', main);
  if (more) more.addEventListener('click', async () => {
    more.disabled = true;
    const p2 = await api(`/api/terms/thread?iri=${enc(t.iri)}&size=20&after=${enc(next)}`);
    $('.tcms', main).insertAdjacentHTML('beforeend', p2.items.map(commentItem).join(''));
    bindFolds(main);
    next = p2.next;
    if (next) more.disabled = false; else more.remove();
    ready('term-more');
  });
}

/* ---------- Term (2A) ---------- */
const TERM_TABS = [['facts', 'Facts'], ['links', 'Links'], ['sources', 'Sources'], ['mappings', 'Mappings'], ['history', 'History'], ['changesets', 'Change sets'], ['consumers', 'Consumers'], ['comments', 'Comments']];

function factRows(items, inc) {
  return items.map((f) => `<tr><td class="p">${inc ? valueHtml(f.value) : esc(f.p.qname || f.p.iri)}</td><td>${inc ? esc(f.p.qname || f.p.iri) : valueHtml(f.value)}</td><td class="src">${f.source.length ? f.source.map(valueHtml).join(', ') : (f.cs ? `<a href="/changesets/CS-${f.cs}" data-nav>CS-${f.cs}</a>` : '—')}</td><td class="since">v${f.since}</td></tr>`).join('');
}

const TAB_LIST = {
  facts: { head: ['Property', 'Value', 'Source', 'Since'], url: (t, c) => `/api/terms/facts?iri=${enc(t.iri)}&dir=out${c ? '&after=' + enc(c) : ''}${vparam('&')}`, rows: (r) => factRows(plainFacts(r)) },
  links: { head: ['Subject', 'Property', 'Source', 'Since'], url: (t, c) => `/api/terms/facts?iri=${enc(t.iri)}&dir=in${c ? '&after=' + enc(c) : ''}${vparam('&')}`, rows: (r) => factRows(r, true) },
  sources: { head: ['Property', 'Value', 'Source', 'Since'], url: (t, c) => `/api/terms/facts?iri=${enc(t.iri)}&set=sources${c ? '&after=' + enc(c) : ''}${vparam('&')}`, rows: (r) => factRows(r) },
  mappings: { head: ['Property', 'Value', 'Source', 'Since'], url: (t, c) => `/api/terms/facts?iri=${enc(t.iri)}&set=mappings${c ? '&after=' + enc(c) : ''}${vparam('&')}`, rows: (r) => factRows(r) },
  history: { head: ['Version', 'Change', 'By', 'Facts'], url: (t, c) => `/api/terms/history?iri=${enc(t.iri)}${c ? '&before=' + c : ''}`,
    rows: (r) => r.map((h) => `<tr><td class="p mono">v${h.version}</td><td>${h.cs ? `<a href="/changesets/CS-${h.cs}" data-nav>${esc(h.title || 'CS-' + h.cs)}</a>` : esc(h.title || '')}</td><td class="src">${esc(h.author || '')} · ${esc(when(h.at))}</td><td class="since"><span class="counts"><span class="add">+${n(h.adds)}${h.capped ? '+' : ''}</span> <span class="del">−${n(h.retires)}</span></span></td></tr>`).join('') },
  changesets: { head: ['Change set', 'Title', 'By', 'Status'], url: (t, c) => `/api/terms/changesets?iri=${enc(t.iri)}${c ? '&before=' + c : ''}`,
    rows: (r) => r.map((c) => `<tr><td class="p mono"><a href="/changesets/${c.ref}" data-nav>${c.ref}</a></td><td>${esc(c.title)}</td><td class="src">${esc(c.author_name)} · ${esc(when(c.updated))}</td><td class="since">${esc(c.status)}</td></tr>`).join('') },
  consumers: { head: ['Consumer', 'Kind'], url: (t, c) => `/api/terms/consumers?iri=${enc(t.iri)}${c ? '&after=' + enc(c) : ''}`,
    rows: (r) => r.map((c) => `<tr><td>${c.iri ? `<a href="${termHref(c.iri)}" data-nav>${esc(c.name || c.qname)}</a>` : `<span class="mono">${esc(c.name)}</span>`}</td><td class="src">${esc(c.label)}</td></tr>`).join('') },
};

const tabCount = (t, kind) => api(`/api/terms/count?iri=${enc(t.iri)}&tab=${kind}${vparam('&')}`);

const tabTitle = (kind) => (TERM_TABS.find(([k]) => k === kind) || [kind, kind])[1];
const countHead = (kind) => `<div class="tph"><b>${esc(tabTitle(kind))}</b><span class="n"></span></div>`;

function showCount(view, main, kind, c) {
  if (!main.isConnected) return;
  const txt = nc(c.n, c.capped);
  const b = $(`.tabs [data-tab="${kind}"]`, view);
  const bn = b && $('.n', b);
  if (bn) bn.textContent = txt;
  else if (b) b.insertAdjacentHTML('beforeend', `<span class="n">${txt}</span>`);
  const h = $('.tph .n', main);
  if (h) h.textContent = txt;
}

async function tabList(main, t, kind, first, count) {
  const L = TAB_LIST[kind];
  const page = main.closest('.page');
  const pg = await (first || api(L.url(t, null)));
  const head = countHead(kind);
  const cls = (i) => (i === 2 ? 'src' : i === 3 ? 'r' : '');
  const filled = count.then((c) => showCount(page, main, kind, c));
  if (!pg.items.length && !pg.next) { main.innerHTML = `${head}<div class="empty">None</div><div class="tmore"></div>`; await filled; return; }
  main.innerHTML = `${head}<table class="facts" data-list="${kind}"><thead><tr>${L.head.map((h, i) => `<th class="${cls(i)}">${h}</th>`).join('')}</tr></thead><tbody>${L.rows(pg.items)}</tbody></table><div class="tmore"></div>`;
  const tb = $('tbody', main);
  const more = $('.tmore', main);
  let next = pg.next;
  const foot = () => { more.innerHTML = next ? '<button class="btn md" data-more>More</button>' : ''; };
  if (kind === 'facts' && !tb.children.length) $('table.facts', main).classList.add('hidden');
  const extra = kind === 'facts' ? textSections(main, t, pg.items) : null;
  foot();
  more.addEventListener('click', async (e) => {
    if (!e.target.closest('[data-more]')) return;
    $('[data-more]', more).disabled = true;
    const p2 = await api(L.url(t, next));
    tb.insertAdjacentHTML('beforeend', L.rows(p2.items));
    next = p2.next;
    foot();
    ready('term-more');
  });
  await Promise.all([filled, extra]);
}

async function termTab(view, t, tab, first) {
  const main = $('#tmain', view);
  if (tab === 'comments') {
    const cc = tabCount(t, 'comments');
    const cm = await api('/api/comments?limit=100&target=' + enc(t.iri));
    main.innerHTML = `${countHead('comments')}<div class="stack">${cm.length >= 100 ? `<button class="btn md" id="cmore">Older</button>` : ''}<div class="stack" id="clist">${cm.map(commentHtml).join('')}</div><div class="det-f" style="padding:0;border:0"><input id="cmt" placeholder="Comment"><button class="btn md" id="cmtgo">Comment</button></div></div>`;
    let oldest = cm.length ? cm[0].id : null;
    if ($('#cmore', main)) $('#cmore', main).addEventListener('click', async (e) => {
      const older = await api(`/api/comments?limit=100&before=${oldest}&target=` + enc(t.iri));
      $('#clist', main).insertAdjacentHTML('afterbegin', older.map(commentHtml).join(''));
      if (older.length) oldest = older[0].id;
      if (older.length < 100) e.target.remove();
    });
    $('#cmtgo', main).addEventListener('click', async () => { const v = $('#cmt', main).value.trim(); if (!v) return; await api('/api/comments', { body: { target: t.iri, body: v } }); route(); });
    showCount(view, main, 'comments', await cc);
  } else {
    await tabList(main, t, tab, first, tabCount(t, tab));
  }
}

async function vTerm(view, p) {
  const iri = p.get('iri');
  const t = await api('/api/terms?iri=' + enc(iri) + vparam('&'));
  if (t.redirect) return go(termHref(t.redirect.iri), true);
  const tab = TERM_TABS.some(([k]) => k === p.get('tab')) ? p.get('tab') : 'facts';
  const segs = (t.qname || t.iri).split(/[:/]/);
  const crumbs = [t.namespace || segs[0] + ':', ...segs.slice(1, -1)];
  const cs = t.open_changeset;
  view.innerHTML = `
  <div class="page">
    <div class="crumbs">${crumbs.map((c) => `<span>${esc(c)}</span><span class="sep">/</span>`).join('')}<b>${esc(t.label)}</b></div>
    <div class="th"><h1>${esc(t.label)}</h1><div class="chips">${t.types.slice(0, 2).map(typeChip).join('')}${statusChip(t.status, t.status_label)}</div>
      <div class="acts">${t.link ? openLink(t.link, 'btn md', 'open') : ''}${t.link && t.link.download ? dlLink(t.link.download, 'btn md', 'download') : ''}<button class="btn md" id="watch">${IC.eye}<span>${t.watching ? 'Watching' : 'Watch'}</span></button>
      ${t.has_instances ? `<a class="btn md" id="instq" href="${instHref(t.iri, t.label)}" data-nav>Instances</a>` : ''}${graphJump(t, 'tgraph', 'md')}</div></div>
    <div class="tiri">${esc(t.iri)}</div>
    <div class="tabs">${TERM_TABS.map(([k, l]) => `<button data-tab="${k}" class="${tab === k ? 'on' : ''}">${l}</button>`).join('')}</div>
    <div class="tlay"><div class="tmain" id="tmain"></div>${SP('rail', 'r', 220, 640, 'Resize side panel')}
      <div class="rail">
        ${cs ? `<div class="cs-card" data-cs="${esc(cs.ref)}"><div class="h"><span>Open change set</span><span class="mono">${esc(cs.ref)}</span></div><div class="t">${esc(cs.title)}</div><div class="s">${esc(cs.author_name)} · ${n(cs.required.filter((r) => !r.ok).length)} of ${n(cs.required.length)} approvals pending</div></div>` : ''}
        <div class="card">
          <div class="r"><span class="k">Namespace</span><span class="v">${esc(t.namespace)}</span></div>
          <div class="r"><span class="k">Owner</span><span class="v">${esc(t.owner_label)}</span></div>
          <div class="r"><span class="k">Created</span><span class="v mono">${t.since ? 'v' + t.since : '—'}</span></div>
          <div class="r"><span class="k">In release</span><span class="v">${esc(t.release || '—')}</span></div>
          <div class="r"><span class="k">Read marking</span><span class="v">${esc(t.marking_label || '—')}</span></div>
        </div>
        ${t.redirects_in.length ? `<div class="slabel">Redirects in</div>${t.redirects_in.map((r) => `<a class="redir" href="${termHref(r.iri)}" data-nav><span class="mono">${esc(r.qname || r.iri)}</span><span class="s">isReplacedBy · since v${r.since}</span></a>`).join('')}${t.redirects_more ? `<a class="redir" href="${redirHref(t.iri, t.label)}" data-nav id="redirmore"><span class="s">More</span></a>` : ''}` : ''}
      </div></div>
  </div>`;
  let cur = tab;
  const switchTab = async (k) => {
    if (k === cur) return;
    cur = k;
    history.replaceState(history.state, '', '/term?' + setParams(new URLSearchParams(location.search), { tab: k }));
    $$('.tabs [data-tab]', view).forEach((x) => x.classList.toggle('on', x.dataset.tab === k));
    if (S.nav) S.nav.abort();
    const ctl = new AbortController();
    S.nav = ctl;
    const main = $('#tmain', view);
    main.style.minHeight = main.offsetHeight + 'px';
    const timer = setTimeout(() => {
      if (S.nav !== ctl) return;
      if (!$(':scope > .tbusy', main)) main.insertAdjacentHTML('beforeend', `<div class="tbusy"><span class="busy">${SPIN}<b>Loading</b></span></div>`);
      ready('tab-busy');
    }, 150);
    try {
      await termTab(view, t, k, null);
    } catch (e) {
      if (e.name === 'AbortError' || S.nav !== ctl) return;
      main.innerHTML = errHtml(e);
      bindRetry(main, () => route());
    } finally {
      clearTimeout(timer);
      if (S.nav === ctl) {
        S.nav = null;
        main.style.minHeight = '';
        const ov = $(':scope > .tbusy', main);
        if (ov) ov.remove();
      }
    }
    if (S.nav === null) ready('term');
  };
  $$('[data-tab]', view).forEach((b) => b.addEventListener('click', () => switchTab(b.dataset.tab)));
  $('#watch', view).addEventListener('click', async () => { const w = await api('/api/watch', { body: { target: t.iri, on: !t.watching } }); t.watching = w.watching; $('#watch span', view).textContent = w.watching ? 'Watching' : 'Watch'; });
  const card = $('.cs-card', view);
  if (card) card.addEventListener('click', () => go('/approvals/' + card.dataset.cs));
  await termTab(view, t, tab, tab === 'facts' ? t.facts : null);
  ready('term');
}

function commentHtml(c) {
  return `<div class="cmt"><span class="avatar sm ${c.kind === 'agent' ? 'agent' : ''}">${esc(initials(c.name))}</span><div class="b"><div class="who">${esc(c.name)}<span>${esc(ago(c.at))}</span></div><div class="txt">${esc(c.body)}</div></div></div>`;
}

/* ---------- Proposal sheet ---------- */
function sheet(title, bodyHtml, footHtml) {
  const bg = document.createElement('div');
  bg.className = 'sheet-bg';
  bg.innerHTML = `<div class="sheet" role="dialog"><div class="sheet-h"><h3>${esc(title)}</h3><button class="btn link" data-close>${IC.x}</button></div><div class="sheet-b">${bodyHtml}</div><div class="sheet-f">${footHtml}</div></div>`;
  document.body.appendChild(bg);
  bg.addEventListener('click', (e) => { if (e.target === bg || e.target.closest('[data-close]')) bg.remove(); });
  return bg;
}

const GENERIC = {
  setValue: ['Change value', ['term', 'property', 'value']],
  addValue: ['Add value', ['term', 'property', 'value']],
  removeValue: ['Remove value', ['term', 'property', 'value']],
  attachSource: ['Add citation', ['term', 'source']],
  createTerm: ['Add term', ['iri', 'type', 'label', 'definition']],
  deprecate: ['Deprecate', ['term', 'replacedBy', 'reason']],
  setStatus: ['Change status', ['term', 'status']],
  map: ['Add mapping', ['term', 'external', 'relation']],
  promote: ['Promote', ['term', 'target']],
  sparqlUpdate: ['SPARQL update', ['update']],
};

function proposeSheet({ action, params }) {
  const acts = Object.entries(GENERIC).map(([k, [l, f]]) => [k, l, f]);
  for (const [k, a] of Object.entries(S.inst.actions)) acts.push([k, a.label, Object.keys(a.params)]);
  const def = action || 'createTerm';
  const bg = sheet('Propose', `
    <div class="fld"><label>Action</label><select id="pa">${acts.map(([k, l]) => `<option value="${k}" ${k === def ? 'selected' : ''}>${esc(l)}</option>`).join('')}</select></div>
    <div id="pf" class="stack"></div><div class="fld"><label>Title</label><input id="pt"></div><div class="fld"><label>Note</label><input id="pn"></div><div id="pv" class="stack"></div>`,
  `<button class="btn md" data-close>Cancel</button><button class="btn md" id="pcheck">Check</button><button class="btn md primary" id="psubmit">Submit</button>`);
  const fields = () => acts.find((a) => a[0] === $('#pa', bg).value)[2];
  const draw = () => {
    const vals = Object.assign({}, params || {});
    $('#pf', bg).innerHTML = fields().map((f) => {
      if (f === 'update') return `<div class="fld"><label>SPARQL Update</label><textarea data-p="update">${esc(vals.update || '')}</textarea></div>`;
      if (f === 'status') return `<div class="fld"><label>Status</label><select data-p="status">${Object.entries(S.inst.statuses).map(([k, l]) => `<option value="${k}">${esc(l)}</option>`).join('')}</select></div>`;
      if (f === 'relation') return `<div class="fld"><label>Relation</label><select data-p="relation"><option value="exact">exactMatch</option><option value="close">closeMatch</option></select></div>`;
      return `<div class="fld"><label>${esc(f)}</label><input data-p="${f}" value="${esc(vals[f] || '')}" list="${['term', 'requirement', 'source', 'replacedBy', 'target', 'type', 'property'].includes(f) ? 'dl-' + f : ''}"></div>`;
    }).join('');
    $$('[data-p]', bg).forEach((i) => i.addEventListener('input', () => suggest(i)));
  };
  const suggest = async (i) => {
    if (i.tagName !== 'INPUT' || !i.getAttribute('list') || i.value.length < 2 || /^[a-z]+:\/\//.test(i.value)) return;
    const r = await api('/api/search?size=8&q=' + enc(i.value));
    let dl = $('#' + i.getAttribute('list'));
    if (!dl) { dl = document.createElement('datalist'); dl.id = i.getAttribute('list'); document.body.appendChild(dl); }
    dl.innerHTML = r.items.map((x) => `<option value="${esc(x.iri)}">${esc(x.label)}</option>`).join('');
  };
  const collect = () => { const o = {}; $$('[data-p]', bg).forEach((i) => { if (i.value) o[i.dataset.p] = i.value; }); return o; };
  $('#pa', bg).addEventListener('change', draw);
  draw();
  $('#pcheck', bg).addEventListener('click', async () => {
    $('#pv', bg).innerHTML = '';
    try {
      const v = await api('/api/validate', { body: { action: $('#pa', bg).value, params: collect() } });
      $('#pv', bg).innerHTML = `<div class="ctiles">${v.checks.map((c) => `<div class="ctile ${c.state}">${esc(c.label || c.summary)}</div>`).join('')}</div>${violHtml(v.checks)}${diffHtml(v.edits, v.adds, v.retires, null, v.checks)}<div class="muted">${v.required.map((r) => esc(r.label) + (r.quorum > 1 ? ` ×${r.quorum}` : '')).join(' · ') || 'No review'}</div>`;
    } catch (e) { $('#pv', bg).innerHTML = `<div class="banner red">${esc(e.message)}</div>`; }
  });
  $('#psubmit', bg).addEventListener('click', async () => {
    try {
      const c = await api('/api/changesets', { body: { action: $('#pa', bg).value, params: collect(), title: $('#pt', bg).value || undefined, note: $('#pn', bg).value } });
      bg.remove();
      await refreshCounts();
      go('/approvals/' + c.ref);
    } catch (e) { $('#pv', bg).innerHTML = `<div class="banner red">${esc(e.message)}</div>`; }
  });
}

function violations(checks) {
  return (checks || []).filter((x) => x.name === 'SHACL' && x.state === 'failure').flatMap((x) => x.details || []).filter((v) => v.focus || v.error);
}
function violHtml(checks) {
  const vs = violations(checks);
  if (!vs.length) return '';
  return `<details class="viol" open><summary>${n(vs.length)} shape violation${vs.length === 1 ? '' : 's'}</summary><div class="vtab">${vs.map((v, i) => v.error ? `<div class="vrow" data-viol="${i}"><div class="vk">Shape</div><div class="vv mono">${esc(v.shape)}</div><div class="vk">Error</div><div class="vv">${esc(v.error)}</div></div>` : `<div class="vrow" data-viol="${i}">
      <div class="vk">Focus</div><div class="vv">${v.focus_new ? `<a href="#" class="mono" data-line="${(v.lines || [0])[0]}">${esc(v.focus)}</a> <span class="chip proposed">New term</span>` : `<a href="${termHref(v.focus_iri)}" data-nav class="mono">${esc(v.focus)}</a>`}</div>
      <div class="vk">Path</div><div class="vv mono">${esc(v.path)}</div>
      <div class="vk">Constraint</div><div class="vv mono">${esc(v.constraint || v.kind)}</div>
      <div class="vk">Shape</div><div class="vv">${esc(v.shape_label || v.shape)} <span class="mono faint">${esc(v.property_shape || v.shape)}</span></div>
      <div class="vk">Message</div><div class="vv">${esc(v.message || '')}</div>
      ${(v.lines || []).length ? `<div class="vk">Facts</div><div class="vv">${v.lines.map((l) => `<a href="#" class="mono" data-line="${l}">L${l + 1}</a>`).join(' ')}</div>` : ''}</div>`).join('')}</div></details>`;
}
function bindViol(el) {
  $$('[data-line]', el).forEach((a) => a.addEventListener('click', (e) => {
    e.preventDefault();
    const d = $(`.diff [data-l="${a.dataset.line}"]`, el);
    if (!d) return;
    d.scrollIntoView({ block: 'nearest' });
    $$('.diff .d.flash', el).forEach((x) => x.classList.remove('flash'));
    d.classList.add('flash');
  }));
}
function diffHtml(edits, adds, rets, total, checks) {
  const bad = new Set(violations(checks).flatMap((v) => v.lines || []));
  return `<div class="sec"><div class="sec-h"><span class="grow">Facts</span><span class="counts"><span class="add">+${n(adds)}</span> <span class="del">−${n(rets)}</span></span></div>
    <div class="diff">${edits.map((e, i) => `<div class="d ${e.op === '+' ? 'add' : 'del'}${bad.has(i) ? ' bad' : ''}" data-l="${i}"><span class="ln">${i + 1}</span><span class="op">${e.op === '+' ? '+' : '−'}</span> ${hlTriple(e)}</div>`).join('') || '<div class="muted">None</div>'}${total && total > edits.length ? `<div class="muted" style="padding:4px 6px">${n(total - edits.length)} more</div>` : ''}</div></div>`;
}

/* ---------- Queue + inline review (3A) ---------- */
function checkState(c) {
  if (c.status === 'applied') return c.standing_rule ? '<span class="ok">Auto-applied</span>' : '<span class="ok">Applied</span>';
  const fail = c.checks.filter((x) => x.state === 'failure');
  const ext = c.external_checks.filter((x) => x.state === 'failure');
  if (fail.length || ext.length) {
    const sh = c.checks.find((x) => x.name === 'SHACL' && x.state === 'failure');
    return `<span class="bad">${esc(sh ? sh.label : (fail[0] ? fail[0].summary : ext[0].name + ' failed'))}</span>`;
  }
  if (c.waiting_on_checks) return '<span class="warn">Waiting on checks</span>';
  const board = c.required.find((r) => r.reason === 'breaking' || (r.rules || []).length && r.label === 'Ontology board');
  if (c.class === 'breaking' && board && !board.ok) return `<span class="warn">Board ${board.have}/${board.quorum}</span>`;
  return '<span class="ok">Checks pass</span>';
}
function badges(c, detail) {
  return (c.author_kind === 'agent' ? '<span class="chip agent">Agent</span>' : '') + (c.agent_decision && !detail ? `<span class="chip agent" data-agent-decision>Agent ${c.agent_decision === 'reject' ? 'rejected' : 'approved'}</span>` : '') + (c.class === 'breaking' || c.class === 'clear_or_drop' ? '<span class="chip breaking">Breaking</span>' : '')
    + (c.standing_rule && c.status === 'applied' && !detail ? '<span class="chip policy">Auto-applied</span>' : '') + (c.origin ? `<span class="chip">${esc(c.origin.label)}</span>` : '');
}

async function vQueue(view, p, kind, csref) {
  const st = p.get('state') || ({ approvals: 'needs_me', changesets: 'open' }[kind] || 'all');
  const f = new URLSearchParams();
  for (const k of ['prefix', 'author', 'action', 'origin', 'kind', 'age', 'page', 'q', 'rule']) if (p.get(k)) f.set(k, p.get(k));
  if (st) f.set('state', st);
  const [list, counts] = await Promise.all([api('/api/changesets?' + f), api('/api/changesets/counts?' + setParams(f, { state: null, page: null }))]);
  const sel = csref || (list.items[0] && list.items[0].ref);
  const base = location.pathname.replace(/\/CS-\d+$/, '');
  const chipsDef = kind === 'approvals' ? [['needs_me', 'Needs me'], ['proposed', 'Proposed'], ['failing', 'Checks failing'], ['approved', 'Approved'], ['applied', 'Applied'], ['auto', 'Auto-applied'], ['rejected', 'Rejected']]
    : [['all', 'All'], ['open', 'Open'], ['proposed', 'Proposed'], ['approved', 'Approved'], ['applied', 'Applied'], ['rejected', 'Rejected'], ['withdrawn', 'Withdrawn']];
  const cv = counts.states;
  const cnum = (k) => k === 'all' ? Object.entries(cv).filter(([x]) => !['needs_me', 'failing', 'auto'].includes(x)).reduce((a, [, b]) => a + b, 0) : k === 'open' ? (cv.proposed + cv.approved) : cv[k];
  const sel1 = (name, label, opts, cur) => `<label>${label}<select data-flt="${name}"><option value="">Any</option>${opts.map(([v, l]) => `<option value="${esc(v)}" ${cur === v ? 'selected' : ''}>${esc(l)}</option>`).join('')}</select></label>`;
  view.innerHTML = `<div class="body split ${csref ? 'detail' : ''}" style="flex:1 1 0%;min-width:0">
    <div class="col br csl cs-l" style="width:var(--sp-csl,500px);flex-shrink:0">
      <div class="qchips">${chipsDef.map(([k, l]) => `<button class="qchip ${st === k ? 'on' : ''}" data-st="${k}">${l}<span class="n ${k === 'failing' && cv.failing ? 'red' : ''}">${n(cnum(k))}</span></button>`).join('')}</div>
      <div class="qfilters">${sel1('prefix', 'Namespace', S.inst.namespaces.map((x) => [x.prefix, x.prefix + ':']), p.get('prefix'))}
        ${sel1('author', 'Author', counts.authors.map((a) => [a.id, a.name]), p.get('author'))}
        ${sel1('action', 'Action', counts.actions.map((a) => [a.action, a.label]), p.get('action'))}
        <label>Age<select data-flt="age"><option value="oldest" ${p.get('age') !== 'newest' ? 'selected' : ''}>Oldest</option><option value="newest" ${p.get('age') === 'newest' ? 'selected' : ''}>Newest</option></select></label>
        ${sel1('rule', 'Rule', counts.rules.map((r) => [r.ref, r.name]), p.get('rule'))}
        ${counts.origins.length ? sel1('origin', 'Origin', counts.origins.map((o) => [o.app, (S.inst.origins[o.app] || {}).label || o.app]), p.get('origin')) : ''}</div>
      <div class="list" style="border-top:0">${list.items.map((c) => `<div class="csrow ${c.ref === sel ? 'sel' : ''}" data-cs="${c.ref}">
        <div class="l1"><span class="ref">${c.ref}</span>${badges(c)}<span class="grow"></span><span class="faint" style="font-size:12px">${esc(ago(c.created))}</span></div>
        <div class="ttl">${esc(c.title)}</div>
        <div class="l3"><span>${esc(c.prefixes.map((x) => x + ':').join(' ') || c.graphs.join(' '))}</span><span>${esc(c.author_name)}</span>${checkState(c)}</div></div>`).join('') || '<div class="empty">None</div>'}</div>
      ${pager(list.total, list.page, list.size)}
    </div>${SP('csl', 'l', 320, 900, 'Resize list')}
    <div class="det" id="det"></div></div>`;
  $$('[data-st]', view).forEach((b) => b.addEventListener('click', () => go(base + '?' + setParams(p, { state: b.dataset.st, page: null }))));
  $$('[data-flt]', view).forEach((s) => s.addEventListener('change', () => go(base + '?' + setParams(p, { [s.dataset.flt]: s.value, page: null }))));
  bindPager(view, p, base);
  const split = $('.split', view);
  let tok = 0;
  $$('.csrow', view).forEach((r) => r.addEventListener('click', async () => {
    const ref = r.dataset.cs;
    history.pushState({}, '', base + '/' + ref + (location.search || ''));
    $$('.csrow.sel', view).forEach((x) => x.classList.remove('sel'));
    r.classList.add('sel');
    split.classList.add('detail');
    const mine = ++tok;
    const det = $('#det', view);
    det.classList.add('stale');
    try { await review(det, ref, kind, base, p); } finally { if (mine === tok) det.classList.remove('stale'); }
    if (mine === tok) { det.scrollTop = 0; ready(kind); }
  }));
  if (sel) await review($('#det', view), sel, kind, base, p);
  else $('#det', view).innerHTML = '';
  ready(kind);
}

async function review(el, ref, kind, base, p) {
  const c = await api('/api/changesets/' + ref);
  const imp = c.action === 'setRule' ? { consumers: [], open_changesets: [] } : await api('/api/impact?changeset=' + c.ref);
  const mine = c.author === S.me.id;
  const approver = !!c.can_decide;
  const open = ['proposed', 'approved'].includes(c.status);
  const tiles = [...c.checks.map((x) => ({ state: x.state, label: x.label || x.summary }))];
  if (c.same_on_latest !== null || c.status !== 'applied') tiles.push({ state: c.same_on_latest === false ? 'pending' : 'success', label: c.same_on_latest === false ? 'Not rechecked on latest' : 'Same result on latest' });
  c.external_checks.forEach((x) => tiles.push({ state: x.state, label: `${x.name}${x.summary ? ' · ' + x.summary : x.state === 'pending' ? ' · waiting' : ''}`, url: x.details_url }));
  const statusLabel = c.status === 'applied' && c.standing_rule ? 'Auto-applied' : c.status[0].toUpperCase() + c.status.slice(1);
  el.innerHTML = `
    <div class="det-h"><div class="l1"><button class="btn link back" data-back>←</button><span class="mono">${c.ref}</span><span class="chip ${c.status}">${esc(statusLabel)}</span>${badges(c, true)}<span class="grow"></span>
      ${c.origin && c.origin.url ? `<a href="${esc(c.origin.url)}" target="_blank" rel="noopener">Open in ${esc(c.origin.label)}</a>` : ''}
      <span>Base</span><b>v${c.base}</b><span>Latest</span><b>v${c.head}</b></div>
      <h2><a href="/changesets/${c.ref}/page" data-nav style="color:inherit">${esc(c.title)}</a></h2>${c.note ? `<div class="note">${esc(c.note)}</div>` : ''}</div>
    <div class="det-b">
      ${c.action === 'setRule' ? ruleDiffHtml(c.params) : `<div class="ctiles">${tiles.map((x) => `<div class="ctile ${x.state}"><span class="ct-l">${String(x.label).split(' · ').map((seg, i) => `${i ? '<span class="ct-sep"> · </span>' : ''}<span class="ct-seg${seg.length <= 32 ? ' nw' : ''}">${esc(seg)}</span>`).join('')}</span>${x.url ? `<a href="${esc(x.url)}" target="_blank" rel="noopener">Details</a>` : ''}</div>`).join('')}</div>${violHtml(c.checks)}${diffHtml(c.edits.slice(0, 200), c.adds, c.retires, c.edits_total, c.checks)}`}
      ${c.workspace_members && c.workspace_members.length > 1 ? `<div class="sec"><div class="sec-h">Workspace<span class="n">${c.workspace_members.length}</span></div>${c.workspace_members.map((w) => `<div class="irow"><a href="${base}/${w.ref}" data-nav class="mono">${w.ref}</a><span class="grow" style="padding:0 8px">${esc(w.title)}</span><span class="chip ${w.status}">${esc(w.status)}</span></div>`).join('')}</div>` : ''}
      <div class="two"><div><div class="sec-h">Impact</div>${imp.consumers.slice(0, 6).map((x) => `<div class="irow"><span class="${x.iri ? '' : 'mono'}">${x.iri ? `<a href="${termHref(x.iri)}" data-nav>${esc(x.name || x.qname)}</a>` : esc(x.name)}</span><span class="k">${esc(x.label)}</span></div>`).join('')}${imp.open_changesets.slice(0, 3).map((x) => `<div class="irow"><a href="${base}/${x.ref}" data-nav class="mono">${x.ref}</a><span class="k">open change set</span></div>`).join('')}${!imp.consumers.length && !imp.open_changesets.length ? '<div class="muted">None</div>' : ''}${imp.consumers.length > 6 ? `<div class="faint" style="font-size:12px">${n(imp.consumers.length - 6)} more</div>` : ''}</div>
        <div><div class="sec-h">Approvals</div>
          ${c.required.map((r) => `<div class="arow">${(r.by.length ? r.by : [null]).slice(0, Math.max(1, r.by.length)).map((b) => `<span class="avatar sm ${b && (r.by_agent || []).includes(b) ? 'agent' : ''}">${esc(initials(b ? (b.startsWith('rule:') ? 'R' : b) : r.label))}</span>`).join('')}<span class="grow">${esc(r.label)}${r.quorum > 1 ? ` · quorum ${r.quorum}` : ''}${(r.by_agent || []).map((b) => ` <span class="chip agent" data-agent-approver="${esc(b)}">Agent</span> <span class="mono faint" style="font-size:11px">${esc(b)}</span>`).join('')}</span><span class="${r.ok ? 'ok' : 'warn'}" style="font-size:11px">${Math.min(r.have, r.quorum)}/${r.quorum}</span></div>`).join('')}
          ${!c.required.length && c.standing_rule ? `<div class="arow"><span class="chip policy">No review</span></div>` : ''}
          ${(c.rule_views || []).map((r) => `<div><a class="qchip" style="height:26px" href="/rules?sel=${r.ref}" data-nav>${IC.rules('var(--muted)')}Approval rule <b style="color:var(--blue)">${esc(r.name)}</b><span class="n">${r.review_required ? 'quorum ' + r.quorum : 'no review'}</span></a></div>`).join('')}
        </div></div>
      <div class="sec"><div class="sec-h">Comments<span class="n">${c.comments.length}</span></div><div class="stack">${c.comments.map(commentHtml).join('')}</div></div>
      ${c.action !== 'setRule' ? `<details class="upd"><summary class="muted" style="cursor:pointer;font-size:12px">SPARQL Update</summary>${codeBlock(c.update)}</details>` : ''}
    </div>
    <div class="det-f">${open ? `<input id="cnote" placeholder="Comment">` : '<span class="grow"></span>'}
      ${open && mine ? '<button class="btn" data-a="amend">Amend</button><button class="btn" data-a="withdraw">Withdraw</button>' : ''}
      ${open && !mine && (approver || c.external_checks.some((x) => x.by === S.me.id)) ? '<button class="btn" data-a="return">Return to review</button>' : ''}
      ${open && approver ? `<button class="btn danger" data-a="reject">Reject</button>${c.i_approved ? '' : '<button class="btn primary" data-a="approve">Approve</button>'}` : ''}
      ${open && !approver && !mine ? '<button class="btn" data-a="comment">Comment</button>' : ''}
      ${c.status === 'applied' && c.action !== 'setRule' && S.me.can.includes('propose') ? '<button class="btn" data-a="revert">Revert</button>' : ''}</div>`;
  bindViol(el);
  const back = $('[data-back]', el);
  if (back) back.addEventListener('click', () => go(base + (location.search || '')));
  $$('[data-a]', el).forEach((b) => b.addEventListener('click', async () => {
    const a = b.dataset.a;
    const note = $('#cnote', el) ? $('#cnote', el).value.trim() : '';
    b.disabled = true;
    try {
      if (a === 'amend') return proposeSheet({ action: c.action, params: c.params, amend: c });
      if (a === 'comment') { if (!note) return; await api(`/api/changesets/${c.ref}/comment`, { body: { body: note } }); }
      else if (a === 'revert') { const r = await api(`/api/changesets/${c.ref}/revert`, { body: {} }); await refreshCounts(); return go(base + '/' + r.ref); }
      else await api(`/api/changesets/${c.ref}/${a}`, { body: { note } });
      await refreshCounts();
      route();
    } catch (e) { b.disabled = false; el.querySelector('.det-b').insertAdjacentHTML('afterbegin', `<div class="banner red">${esc(e.message)}</div>`); }
  }));
}

function ruleDiffHtml(params) {
  const r = params.rule; const old = params.previous;
  const row = (k, l, f) => { const a = old ? f(old[k]) : '—'; const b = f(r[k]); return `<div class="irow"><span class="k" style="width:140px">${l}</span><span class="grow">${old && a !== b ? `<span class="bad" style="text-decoration:line-through">${esc(a)}</span> → ` : ''}<b>${esc(b)}</b></span></div>`; };
  const list = (x) => (x || []).join(', ') || 'Anyone';
  return `<div class="sec"><div class="sec-h">Rule change</div>${row('name', 'Name', (x) => x || '')}${row('pattern', 'Graph pattern', (x) => x || '')}${row('change_class', 'Change class', (x) => x || 'all')}${row('review_required', 'Review', (x) => x ? 'Required' : 'No review')}${row('approver_group', 'Approver group', (x) => (x && S.inst.groups[x]) || x || '—')}${row('quorum', 'Quorum', (x) => String(x || 1))}${row('writers', 'Writers', list)}${row('writer_kinds', 'Writer kinds', list)}${row('agent_approvers', 'Agent approvers', (x) => (x || []).join(', ') || 'None')}${row('checks', 'Checks before apply', list)}</div>`;
}

/* ---------- Change set page (3B / 6B) ---------- */
async function vChangeset(view, ref) {
  const c = await api('/api/changesets/' + ref);
  const ev = await api('/api/events?cs=' + c.ref);
  const rules = c.rule_views || [];
  const rule = rules[0];
  const steps = [['Proposed', 'done'], ['Checks', c.checks_ok ? 'done' : 'fail'], c.standing_rule ? ['No review', 'skip'] : ['Approvals', c.approved ? 'done' : 'wait'], ['Applied', c.status === 'applied' ? 'done' : 'wait']];
  if (c.status === 'applied') steps.push(['Release' + (c.release ? ' ' + c.release : ''), c.release ? 'done' : 'wait']);
  const step = ([l, s]) => `<span style="display:flex;align-items:center;gap:8px;font-weight:500;color:${s === 'skip' ? 'var(--amber)' : s === 'wait' ? 'var(--faint)' : s === 'fail' ? 'var(--red)' : 'var(--ink)'}"><span style="width:22px;height:22px;border-radius:11px;display:grid;place-content:center;${s === 'done' ? 'background:var(--green)' : s === 'fail' ? 'background:var(--red)' : s === 'skip' ? 'border:1.5px solid var(--amber)' : 'border:1.5px solid var(--line-strong)'}">${s === 'done' ? IC.check() : s === 'skip' ? '<span style="color:var(--amber);font-size:12px;line-height:1">–</span>' : ''}</span>${l}</span>`;
  view.innerHTML = `<div class="page" style="padding:28px 32px">
    <div class="det-h" style="padding:0;border:0"><div class="l1"><span class="mono">${c.ref}</span><span class="chip ${c.status}">${esc(c.status === 'applied' && c.standing_rule ? 'Auto-applied' : c.status[0].toUpperCase() + c.status.slice(1))}</span>${c.prefixes.map((x) => `<span class="chip">${esc(x)}:</span>`).join('')}${c.standing_rule ? `<span class="chip proposed">${IC.rules('var(--amber)')} Rule ${esc(rule ? rule.name : c.standing_rule)}</span>` : ''}${badges(c, true)}<span class="grow"></span><button class="btn md" id="cwatch">${c.watching ? 'Watching' : 'Watch'}</button></div>
      <h1 style="margin:8px 0 0;font-size:26px;line-height:32px;font-weight:600;letter-spacing:-.025em">${esc(c.title)}</h1>
      <div class="l1" style="font-size:13px"><span>${esc(c.author_name)}</span><span>Base <b>v${c.base}</b></span>${c.applied_version ? `<span>Applied ${esc(when(c.updated))} as <b>v${c.applied_version}</b></span>` : ''}</div></div>
    <div style="display:flex;align-items:center;gap:16px;margin:24px 0;flex-wrap:wrap">${steps.map(step).join('<span style="width:34px;height:1.5px;background:var(--text)"></span>')}</div>
    <div class="tlay" style="margin-top:0"><div class="tmain stack" style="gap:18px">
      <div style="background:var(--side);border-radius:10px;padding:18px 20px" class="stack"><div class="slabel">Action</div><div style="font-family:var(--mono);font-size:15px;display:flex;gap:12px;align-items:center;flex-wrap:wrap">${esc(c.action_label)} ${IC.arrow} <span style="color:var(--blue)">${esc(c.graphs.join(', '))}</span></div>${c.note ? `<div class="muted">${esc(c.note)}</div>` : ''}</div>
      ${c.action === 'setRule' ? ruleDiffHtml(c.params) : violHtml(c.checks) + diffHtml(c.edits.slice(0, 300), c.adds, c.retires, c.edits_total, c.checks)}${c.action !== 'setRule' && c.update ? `<details class="upd"><summary class="muted" style="cursor:pointer;font-size:12px">SPARQL Update</summary>${codeBlock(c.update)}</details>` : ''}
      <div class="sec"><div class="sec-h">Subjects<span class="n">${n(new Set(c.edits.map((e) => e.s)).size)}</span></div><div class="tiles">${[['Added', c.adds], ['Removed', c.retires], ['Graphs', c.graphs.length], ['Subjects', new Set(c.edits.map((e) => e.s)).size]].map(([l, v]) => `<div class="tile" style="flex-direction:row;justify-content:space-between;align-items:center"><span class="t" style="font-size:13px;color:var(--ink)">${l}</span><span class="n" style="font-size:13px">${n(v)}</span></div>`).join('')}</div></div>
    </div>${SP('csrail', 'r', 240, 640, 'Resize side panel')}
    <div class="rail cs-r">
      <div class="stack"><div class="sec-h">Approval rule ${rule && !rule.review_required ? '<span class="warn" style="font-size:12px">No review</span>' : ''}</div>
        ${rules.map((r) => `<a class="cs-card" href="/rules?sel=${r.ref}" data-nav style="text-decoration:none;flex-direction:row;align-items:center;gap:12px"><span class="avatar sm" style="background:var(--amber-bg)">${IC.rules('var(--amber)')}</span><span class="stack" style="gap:2px"><b style="color:var(--ink)">${esc(r.name)}</b><span class="mono muted" style="font-size:11px">${r.ref} · ${esc(r.pattern)}</span></span></a>`).join('') || '<div class="muted">—</div>'}
        ${rule ? `<div class="kv" style="border:0"><div class="r"><span class="k">Writers</span><span class="v" style="text-align:right">${esc(rule.writers.join(', ') || rule.writer_kinds.join(', ') || 'Anyone')}</span></div><div class="r"><span class="k">Change class</span><span class="v" style="text-align:right">${esc(rule.change_class === 'all' ? 'All changes' : rule.change_class)}</span></div><div class="r"><span class="k">Rule change approvers</span><span class="v" style="text-align:right">${esc(S.inst.groups[c.rule_approver] || 'Ontology board')}</span></div></div>` : ''}</div>
      <div class="stack bt" style="padding-top:16px"><div class="sec-h">Checks</div>${c.checks.map((x) => `<div class="irow"><span>${esc(x.name === 'SHACL' ? 'SHACL shapes' : x.name === 'Rules' ? 'Ontology rules' : x.name)}</span><span class="${x.state === 'success' ? 'ok' : 'bad'}">${x.state === 'success' ? 'Pass' : esc(x.summary)}</span></div>`).join('')}${c.external_checks.map((x) => `<div class="irow"><span>${esc(x.name)}</span><span class="${x.state === 'success' ? 'ok' : x.state === 'failure' ? 'bad' : 'warn'}">${esc(x.state === 'success' ? 'Pass' : x.state)}</span></div>`).join('')}<div class="irow"><span>Rechecked on latest</span><span class="${c.same_on_latest === false ? 'warn' : 'ok'}">${c.same_on_latest === false ? 'Not yet' : 'Same edits'}</span></div></div>
      <div class="stack bt" style="padding-top:16px"><div class="sec-h">Activity</div>${ev.events.filter((e) => e.kind !== 'head.moved').slice(-12).reverse().map((e) => `<div class="stack" style="gap:2px"><span class="faint" style="font-size:12px">${esc(when(e.at))}</span><span>${esc(activity(e, c))}</span></div>`).join('')}</div>
      <div style="display:flex;gap:8px">${rule ? `<a class="btn md" href="/rules?sel=${rule.ref}&edit=1" data-nav>Edit rule</a>` : ''}${c.applied_version ? `<a class="btn md primary grow" href="/versions?a=${c.applied_version - 1}&b=${c.applied_version}" data-nav>Open v${c.applied_version}</a>` : `<a class="btn md primary grow" href="/approvals/${c.ref}" data-nav>Review</a>`}</div>
    </div></div></div>`;
  bindViol(view);
  $('#cwatch', view).addEventListener('click', async () => { const w = await api('/api/watch', { body: { target: 'cs:' + c.id, on: !c.watching } }); c.watching = w.watching; $('#cwatch', view).textContent = w.watching ? 'Watching' : 'Watch'; });
  ready('changeset');
}

function activity(e, c) {
  const k = e.kind;
  if (k === 'cs.proposed') return `Proposed ${n(c.adds + c.retires)} fact changes.`;
  if (k === 'cs.applied') return `Applied as v${(e.data || {}).version || c.applied_version}${c.standing_rule ? ' under rule ' + ((c.rule_views || [])[0] || {}).name : ''}.`;
  if (k === 'cs.approved') return 'Approvals complete.';
  if (k === 'cs.approval') return 'Approval recorded.';
  if (k === 'cs.rejected') return 'Rejected.';
  if (k === 'cs.returned') return 'Returned to review.' + ((e.data || {}).note ? ' ' + e.data.note : '');
  if (k === 'cs.check') return `Check ${e.data.name}: ${e.data.state}.`;
  if (k === 'cs.comment') return 'Comment added.';
  if (k === 'cs.amended') return 'Amended.';
  if (k === 'cs.withdrawn') return 'Withdrawn.';
  return k;
}

/* ---------- Query (4A) ---------- */
function highlight(src) { return RdfFmt.highlight(src) + '\n'; }
const hlTriple = (e) => RdfFmt.highlight(`${e.s} ${e.p} ${e.o}`);
function codeBlock(src, opts = {}) {
  const f = RdfFmt.format(src || '', S.inst.prefixes, opts.turtle);
  return `<div class="code"><div class="ch"><button class="btn cbtn" data-copy="${esc(f.text)}">Copy</button></div><pre class="hl">${f.html}</pre></div>`;
}
document.addEventListener('click', async (e) => {
  const b = e.target.closest('[data-copy]');
  if (!b) return;
  try { await navigator.clipboard.writeText(b.dataset.copy); b.textContent = 'Copied'; } catch (err) { b.textContent = 'Copy failed'; }
  setTimeout(() => { b.textContent = 'Copy'; }, 1500);
});

async function vQuery(view, p) {
  const scope = p.get('scope') || 'mine';
  const sq = await api(`/api/queries?scope=${scope}${p.get('f') ? '&q=' + enc(p.get('f')) : ''}`);
  const qid = p.get('id');
  let cur = sq.items.find((x) => String(x.id) === qid) || (!qid && !p.get('text') ? sq.items[0] : null);
  const st = (history.state && history.state.q) || null;
  const text = st ? st.text : p.get('text') || (cur ? cur.body : 'SELECT ?s ?p ?o WHERE {\n  GRAPH ?g { ?s ?p ?o }\n} LIMIT 100');
  const rels = await api('/api/versions?releases=1&size=50');
  const at = p.get('v') || '';
  view.innerHTML = `
    <div class="saved br scroll"><div class="h">Saved queries<span class="n">${n(sq.counts.total)}</span></div>
      <label class="finput">${IC.search()}<input id="sqf" placeholder="Filter" value="${esc(p.get('f') || '')}"></label>
      <div class="stabs">${[['mine', 'Mine', sq.counts.mine], ['team', 'Team', sq.counts.team], ['agents', 'Agents', sq.counts.agents]].map(([k, l, c]) => `<button data-sc="${k}" class="${scope === k ? 'on' : ''}">${l} ${n(c)}</button>`).join('')}</div>
      <div class="stack" style="gap:2px">${sq.items.map((x) => `<div class="sq ${cur && cur.id === x.id ? 'on' : ''}" data-id="${x.id}"><span class="n">${esc(x.name)}</span><span class="s">${esc(x.form)}${x.scope ? ' · ' + esc(x.scope) : ''}</span></div>`).join('') || '<div class="muted" style="padding:8px">None</div>'}</div></div>${SP('saved', 'l', 180, 480, 'Resize saved queries')}
    <div class="col grow">
      <div class="qhead"><input class="qname" id="qname" value="${esc(st && st.name != null ? st.name : p.get('name') || (cur ? cur.name : 'Untitled'))}">
        <span class="qsel">At<select id="qat"><option value="">latest</option>${rels.items.flatMap((v) => v.releases.map((r) => `<option value="${esc(r)}" ${at === r ? 'selected' : ''}>release ${esc(r)}</option>`)).join('')}${/^\d+$/.test(at) ? `<option value="${at}" selected>v${at}</option>` : ''}</select></span>
        <span class="cost" id="cost">Cost <b>—</b></span><button class="btn" id="qsave">Save</button><button class="btn primary" id="qrun">${IC.play} Run</button></div>
      <div class="editor"><div class="gutter" id="gut"></div><div class="ed"><pre id="hl"></pre><textarea id="qtext" spellcheck="false">${esc(text)}</textarea></div></div>
      <div id="qerr"></div>
      <div id="qres" class="col grow"></div>
    </div>`;
  const ta = $('#qtext', view);
  const sync = () => {
    $('#hl', view).innerHTML = highlight(ta.value);
    $('#gut', view).innerHTML = ta.value.split('\n').map((_, i) => `<div>${i + 1}</div>`).join('');
    $('#hl', view).scrollTop = ta.scrollTop; $('#hl', view).scrollLeft = ta.scrollLeft; $('#gut', view).scrollTop = ta.scrollTop;
  };
  let last = st && st.r ? st.r : null;
  let keepT = 0;
  const keep = () => {
    clearTimeout(keepT);
    try { history.replaceState(Object.assign({}, history.state, { q: { text: ta.value, name: $('#qname', view).value, r: last } }), '', location.href); } catch (_) { /* state too large or throttled */ }
  };
  const keepSoon = () => { clearTimeout(keepT); keepT = setTimeout(keep, 250); };
  ta.addEventListener('input', sync); ta.addEventListener('input', keepSoon); ta.addEventListener('scroll', sync); sync();
  $('#qname', view).addEventListener('input', keepSoon);
  view.addEventListener('click', (e) => { if (e.target.closest('a[data-nav]')) keep(); }, true);
  ta.addEventListener('keydown', (e) => {
    if ((e.metaKey || e.ctrlKey) && e.key === 'Enter') { e.preventDefault(); run(1); }
    if (e.key === 'Tab') { e.preventDefault(); const s = ta.selectionStart; ta.setRangeText('  ', s, ta.selectionEnd, 'end'); sync(); }
  });
  $$('[data-sc]', view).forEach((b) => b.addEventListener('click', () => go('/query?' + setParams(p, { scope: b.dataset.sc, id: null, text: null, name: null, run: null }))));
  $$('.sq', view).forEach((b) => b.addEventListener('click', () => go('/query?' + setParams(p, { id: b.dataset.id, text: null, name: null, run: null }))));
  $('#sqf', view).addEventListener('change', (e) => go('/query?' + setParams(p, { f: e.target.value }), true));
  $('#qat', view).addEventListener('change', (e) => go('/query?' + setParams(p, { v: e.target.value, text: ta.value, name: $('#qname', view).value, run: null, id: cur ? cur.id : null }), true));
  $('#qsave', view).addEventListener('click', async () => { const r = await api('/api/queries', { body: { name: $('#qname', view).value || 'Untitled', body: ta.value } }); go('/query?' + setParams(p, { id: r.id, text: null, name: null, run: null, scope: 'mine' })); });
  let running = false;
  const run = async (page) => {
    if (running) return;
    running = true;
    $('#qerr', view).innerHTML = '';
    const res = $('#qres', view);
    const old = $('.scroll', res);
    if (old) old.classList.add('stale');
    let bar = $('.rbar', res);
    if (!bar) { res.innerHTML = '<div class="rbar"></div>'; bar = $('.rbar', res); }
    const runId = Math.random().toString(36).slice(2) + Date.now().toString(36);
    try {
      const out = await busyRun(bar, 'Running', (signal) => api('/api/query', { signal, body: { run: runId, query: ta.value, version: $('#qat', view).value || null, page, size: 100 } }), {
        btn: $('#qrun', view), btnLabel: 'Running', readyName: 'query-running',
        onCancel: () => { api('/api/query/cancel', { body: { run: runId } }).catch(() => {}); },
      });
      if (out.cancelled) { if (old) old.classList.remove('stale'); ready('query-cancelled'); return; }
      const r = out.value;
      last = r;
      keep();
      show(r);
      ready('query-result');
    } catch (e) {
      const b = e.body || {};
      $('#qerr', view).innerHTML = `<div class="qerr">${b.line ? `${b.line}:${b.col} ` : ''}${esc(e.message)}</div>`;
      if (b.cost) { $('#cost', view).hidden = false; $('#cost', view).innerHTML = 'Cost <b class="high">high</b>'; }
      res.innerHTML = '';
      last = null; keep();
      ready('query-error');
    } finally { running = false; }
  };
  const show = (r) => {
      const res = $('#qres', view);
      const lvl = r.cost < 1e5 ? ['low', ''] : r.cost < 1e7 ? ['medium', 'med'] : ['high', 'high'];
      $('#cost', view).hidden = r.cost == null;
      $('#cost', view).innerHTML = `Cost <b class="${lvl[1]}">${lvl[0]}</b>`;
      if (r.form === 'ask') { res.innerHTML = `<div class="rbar"><b>${r.boolean ? 'true' : 'false'}</b><span class="ms">${n(r.ms)} ms</span></div>`; return; }
      const dl = (fmt, label) => `<a href="#" data-dl="${fmt}">${label}</a>`;
      res.innerHTML = `<div class="rbar"><b>${n(r.total)} ${r.form === 'select' ? 'rows' : 'triples'}${r.truncated ? '+' : ''}</b><span class="ms">${n(r.ms)} ms</span><span class="grow"></span>${r.form === 'select' ? dl('text/csv', 'CSV') + dl('application/sparql-results+json', 'JSON') : dl('text/turtle', 'Turtle') + dl('application/n-triples', 'N-Triples')}</div>
        <div class="scroll grow"><table class="res"><thead><tr>${r.vars.map((v) => `<th>?${esc(v)}</th>`).join('')}</tr></thead><tbody>${r.rows.map((row) => `<tr>${row.map((x) => `<td>${x ? (x.kind === 'iri' ? `<a href="${termHref(x.iri)}" data-nav>${esc(x.label && x.label.length < 60 ? x.qname || x.label : x.qname || x.iri)}</a>` : esc(x.value)) : ''}</td>`).join('')}</tr>`).join('')}</tbody></table></div>
        ${pager(r.total, r.page, r.size)}`;
      $$('[data-page]', res).forEach((b) => b.addEventListener('click', () => { if (!b.disabled) run(+b.dataset.page); }));
      $$('[data-dl]', res).forEach((a) => a.addEventListener('click', async (e) => {
        e.preventDefault();
        if (a.dataset.busy) return;
        a.dataset.busy = '1';
        let host = a.nextElementSibling && a.nextElementSibling.classList.contains('dlbusy') ? a.nextElementSibling : null;
        if (!host) { host = document.createElement('span'); host.className = 'dlbusy'; a.after(host); }
        let out;
        try {
          out = await busyRun(host, 'Downloading', async (signal) => {
            const resp = await fetch('/sparql' + ($('#qat', view).value ? '?version=' + enc($('#qat', view).value) : ''), { signal, method: 'POST', headers: Object.assign({ 'Content-Type': 'application/sparql-query', Accept: a.dataset.dl }, S.csrf ? { 'X-CSRF-Token': S.csrf } : {}), body: ta.value });
            if (!resp.ok) { let m = resp.statusText; try { m = (await resp.json()).error || m; } catch (_) { /* text body */ } throw new Error(m); }
            return resp.blob();
          });
        } catch (err) { host.innerHTML = `<span class="busy err">${esc(err.message)}</span>`; delete a.dataset.busy; ready('download-error'); return; }
        delete a.dataset.busy;
        if (out.cancelled) { ready('download-cancelled'); return; }
        const blob = out.value;
        host.innerHTML = `<span class="busy done"><span class="el mono">${n(blob.size)} bytes · ${secs(out.ms)}</span></span>`;
        ready('download-done');
        const u = URL.createObjectURL(blob); const l = document.createElement('a'); l.href = u; l.download = ($('#qname', view).value || 'query') + ({ 'text/csv': '.csv', 'application/sparql-results+json': '.json', 'text/turtle': '.ttl', 'application/n-triples': '.nt' }[a.dataset.dl]); l.click(); URL.revokeObjectURL(u);
      }));
  };
  if (last) show(last);
  $('#qrun', view).addEventListener('click', () => run(1));
  ready('query');
  if (!st && p.get('run') === '1' && p.get('text')) run(1);
}

/* ---------- Versions (5A) ---------- */
async function vVersions(view, p) {
  const f = new URLSearchParams({ page: p.get('page') || '1' });
  if (p.get('rel') === '1') f.set('releases', '1');
  if (p.get('breaking') === '1') f.set('breaking', '1');
  if (p.get('prefix')) f.set('prefix', p.get('prefix'));
  const r = await api('/api/versions?' + f);
  let a = +(p.get('a') || 0); let b = +(p.get('b') || 0);
  if (!b && r.items.length) { b = r.items[0].version; const rel = r.items.find((x) => x.releases.length && x.version !== b); a = rel ? rel.version : (r.items[1] ? r.items[1].version : b - 1); }
  const picks = new Set([a, b]);
  const filt = p.get('rel') === '1' ? 'rel' : p.get('breaking') === '1' ? 'breaking' : 'all';
  view.innerHTML = `<div class="body vsplit ${p.get('a') ? 'detail' : ''}" style="flex:1 1 0%;min-width:0">
    <div class="col br vlist"><div class="vhead"><div class="t"><span class="big">${n(r.total)}</span><span class="muted">versions</span><span class="faint">·</span><span class="muted">${n(r.releases)} release${r.releases === 1 ? '' : 's'}</span></div>
      <div class="fchips"><button class="qchip ${filt === 'all' ? 'on' : ''}" data-vf="all">All</button><button class="qchip ${filt === 'rel' ? 'on' : ''}" data-vf="rel">Releases</button>
        <select class="qchip" id="vns"><option value="">Namespace: Any</option>${S.inst.namespaces.map((x) => `<option value="${esc(x.prefix)}" ${p.get('prefix') === x.prefix ? 'selected' : ''}>Namespace: ${esc(x.prefix)}:</option>`).join('')}</select>
        <button class="qchip ${filt === 'breaking' ? 'on' : ''}" data-vf="breaking">Breaking only</button>
        ${S.me.can.includes('release') ? '<button class="qchip" id="vrel">Name release</button>' : ''}</div></div>
      <div class="list">${r.items.map((v) => `<div class="vrow ${v.version === b ? 'sel' : picks.has(v.version) ? 'pick' : ''}" data-v="${v.version}"><input type="checkbox" ${picks.has(v.version) ? 'checked' : ''}><div class="b"><div class="v">v${v.version}${v.latest ? '<span class="chip latest">latest</span>' : ''}${v.releases.map((x) => `<span class="chip rel">${esc(x)}</span>`).join('')}</div><div class="s">${esc(vsummary(v))}</div></div><span class="t">${esc(when(v.at))}</span></div>`).join('')}</div>
      <div class="pager"><span class="pos">${n((r.items.length ? (+(p.get('page') || 1) - 1) * 50 + 1 : 0))}–${n((+(p.get('page') || 1) - 1) * 50 + r.items.length)} of ${n(r.total)}</span><button class="btn link" data-page="${+(p.get('page') || 1) - 1}" ${+(p.get('page') || 1) <= 1 ? 'disabled' : ''}>Newer</button><button class="btn link" data-page="${+(p.get('page') || 1) + 1}" ${(+(p.get('page') || 1)) * 50 >= r.total ? 'disabled' : ''}>Older</button></div></div>
${SP('vlist', 'l', 320, 900, 'Resize versions')}
    <div class="col grow vdiff" id="vdiff"></div></div>`;
  $$('[data-vf]', view).forEach((x) => x.addEventListener('click', () => go('/versions?' + setParams(p, { rel: x.dataset.vf === 'rel' ? '1' : null, breaking: x.dataset.vf === 'breaking' ? '1' : null, page: null }))));
  $('#vns', view).addEventListener('change', (e) => go('/versions?' + setParams(p, { prefix: e.target.value, page: null })));
  bindPager(view, p, '/versions');
  if ($('#vrel', view)) $('#vrel', view).addEventListener('click', () => {
    const bg = sheet('Name release', `<div class="fld"><label>Version</label><input id="rv" value="${b}"></div><div class="fld"><label>Name</label><input id="rn"></div><div id="rerr"></div>`, '<button class="btn md" data-close>Cancel</button><button class="btn md primary" id="rgo">Save</button>');
    $('#rgo', bg).addEventListener('click', async () => { try { await api('/api/releases', { body: { version: +$('#rv', bg).value, name: $('#rn', bg).value } }); bg.remove(); route(); } catch (e) { $('#rerr', bg).innerHTML = `<div class="banner red">${esc(e.message)}</div>`; } });
  });
  $$('.vrow', view).forEach((row) => row.addEventListener('click', (e) => {
    const v = +row.dataset.v;
    if (e.target.tagName === 'INPUT') {
      const others = [a, b].filter((x) => x !== v);
      const pair = e.target.checked ? [others[others.length - 1] ?? v, v] : [others.find((x) => x > 0) ?? v, others.find((x) => x > 0) ?? v];
      const [x, y] = [Math.min(...pair), Math.max(...pair)];
      return go('/versions?' + setParams(p, { a: x, b: y }), true);
    }
    go('/versions?' + setParams(p, { a: v - 1, b: v }), true);
  }));
  if (a === b) a = b - 1;
  if (b && await vdiff($('#vdiff', view), Math.min(a, b), Math.max(a, b), p)) return;
  ready('versions');
}

function vsummary(v) {
  const graphs = (v.graphs || []).map((g) => g.split('/').pop() + ':');
  const parts = [];
  if (v.kind === 'migration') parts.push('import');
  parts.push(v.title);
  if (graphs.length) parts.push(graphs.slice(0, 3).join(', '));
  parts.push(`${n(v.adds + v.retires)} facts`);
  return parts.join(' · ');
}

async function vdiff(el, a, b, p) {
  el.innerHTML = `<div class="dhead"><button class="btn link back" data-back>←</button><span class="ft">v${a} ${IC.arrow} v${b}</span><span class="grow"></span><span class="counts" id="dcnt"></span></div><div class="dbody" id="dlist"><div class="dlbusy" id="dbusy"></div></div>`;
  $('[data-back]', el).addEventListener('click', () => go('/versions?' + setParams(p, { a: null, b: null })));
  const list = $('#dlist', el);
  const url = (after) => `/api/diff?from=${a}&to=${b}&size=200${after ? '&after=' + enc(after) : ''}`;
  let out;
  try {
    out = await busyRun($('#dbusy', el), 'Comparing', (signal) => api(url(null), { signal }), { readyName: 'diff-running' });
  } catch (e) { $('#dbusy', el).innerHTML = `<span class="busy err">${esc(e.message)}</span>`; ready('diff-error'); return 'error'; }
  if (out.cancelled) { ready('diff-cancelled'); return 'cancelled'; }
  list.innerHTML = '';
  let last = null; let next = null; let loading = false; let pages = 0;
  const fact = (x) => `<div class="d ${x.op === '+' ? 'add' : 'del'}"><span class="op">${x.op === '+' ? '+' : '−'}</span> ${RdfFmt.highlight(`${x.p} ${x.o}`)}</div>`;
  const more = document.createElement('div'); more.className = 'dmore';
  const add = (d) => {
    pages += 1;
    for (const x of d.items) {
      if (!last || last.dataset.s !== x.s_iri) {
        last = document.createElement('div'); last.className = 'dsub'; last.dataset.s = x.s_iri;
        last.innerHTML = `<div class="sh"><a href="${termHref(x.s_iri)}" data-nav class="mono">${esc(x.s)}</a></div><div class="sb"></div>`;
        list.insertBefore(last, more);
      }
      last.lastElementChild.insertAdjacentHTML('beforeend', fact(x));
    }
    next = d.next;
    more.innerHTML = next ? '<button class="btn md" id="dnext">More</button>' : (list.querySelector('.dsub') ? '' : '<div class="empty">No changes</div>');
    if (next) $('#dnext', more).addEventListener('click', page);
    list.dataset.pages = pages;
  };
  async function page() {
    if (loading || !next) return;
    loading = true;
    const host = document.createElement('span'); host.className = 'dlbusy'; more.innerHTML = ''; more.append(host);
    let r;
    try { r = await busyRun(host, 'Loading', (signal) => api(url(next), { signal })); } catch (e) { more.innerHTML = `<span class="busy err">${esc(e.message)}</span>`; loading = false; return; }
    loading = false;
    if (r.cancelled) { more.innerHTML = '<button class="btn md" id="dnext">More</button>'; $('#dnext', more).addEventListener('click', page); return; }
    add(r.value);
    ready('diff-page');
  }
  list.append(more);
  add(out.value);
  if ('IntersectionObserver' in window) {
    const io = new IntersectionObserver((es) => { if (es.some((x) => x.isIntersecting) && next && !loading && list.scrollTop > 0) page(); }, { root: list, rootMargin: '400px' });
    io.observe(more);
  }
  api(`/api/diff/count?from=${a}&to=${b}`).then((c) => {
    const cnt = $('#dcnt', el);
    if (!cnt) return;
    cnt.innerHTML = c.capped ? `<span class="muted">${n(c.cap)}+</span>` : `<span class="add">+${n(c.adds)}</span> <span class="del">−${n(c.retires)}</span>`;
  }).catch((e) => { const cnt = $('#dcnt', el); if (cnt) cnt.innerHTML = `<span class="busy err">${esc(e.message)}</span>`; });
}

/* ---------- Approval rules (6A) ---------- */
async function vRules(view, p) {
  const tab = p.get('tab') || 'rules';
  const f = setParams(new URLSearchParams(), { q: p.get('q'), state: p.get('state'), namespace: p.get('namespace'), writer: p.get('writer'), approver: p.get('approver'), class: p.get('class'), sort: p.get('sort'), page: p.get('page') });
  const r = await api('/api/rules?' + f);
  const st = p.get('state') || 'all';
  const sel = p.get('sel');
  const writersHtml = (x) => (x.writer_kinds.length ? x.writer_kinds : x.writers.length ? [] : ['human', 'agent']).map((k) => `<span class="chip ${k === 'agent' ? 'agent' : ''}">${k[0].toUpperCase() + k.slice(1)}</span>`).join(' ') + x.writers.map((w) => ` <span class="chip agent mono">${esc(w)}</span>`).join('');
  const sel1 = (name, label, opts, cur) => `<label>${label}<select data-flt="${name}"><option value="">Any</option>${opts.map(([v, l]) => `<option value="${esc(v)}" ${cur === v ? 'selected' : ''}>${esc(l)}</option>`).join('')}</select></label>`;
  view.innerHTML = `<div class="body split ${sel ? 'detail' : ''}" style="flex:1 1 0%;min-width:0">
    <div class="col grow csl br" style="min-width:0">
      <div class="rhead" style="padding:20px 24px 12px"><span class="big" style="font-size:22px">Approval rules</span><span class="stabs" style="background:var(--side);padding:3px;border-radius:8px"><button data-tab="rules" class="${tab === 'rules' ? 'on' : ''}" style="${tab === 'rules' ? 'background:var(--panel)' : ''}">Rules <span class="faint mono">${n(r.counts.all)}</span></button><button data-tab="graphs" class="${tab === 'graphs' ? 'on' : ''}" style="${tab === 'graphs' ? 'background:var(--panel)' : ''}">Graphs <span class="faint mono">${n(r.graphs.length)}</span></button></span><span class="grow"></span>${S.me.can.includes('propose') ? `<button class="btn md" id="newrule">${IC.plus} New rule</button>` : ''}</div>
      <div style="padding:0 24px 12px"><label class="finput" style="height:36px">${IC.search()}<input id="rq" placeholder="Graph IRI, pattern, group" value="${esc(p.get('q') || '')}"></label></div>
      ${tab === 'rules' ? `<div class="qchips" style="padding:0 24px 10px">${[['all', 'All', r.counts.all], ['review', 'Review required', r.counts.review], ['no_review', 'No review', r.counts.no_review], ['pending', 'Change pending', r.counts.pending]].map(([k, l, c]) => `<button class="qchip ${st === k ? 'on' : ''}" data-st="${k}">${l}<span class="n">${n(c)}</span></button>`).join('')}</div>
      <div class="qfilters" style="padding:0 24px 12px">${sel1('namespace', 'Namespace', Object.keys(S.inst.modules).map((m) => [m, m]), p.get('namespace'))}${sel1('writer', 'Writer', [['human', 'Human'], ['agent', 'Agent'], ['service', 'Service']], p.get('writer'))}${sel1('approver', 'Approvers', r.groups.map((g) => [g.id, g.label]), p.get('approver'))}${sel1('class', 'Change class', [['all', 'All changes'], ['additive', 'Additive'], ['breaking', 'Breaking'], ['clear_or_drop', 'Clear or drop']], p.get('class'))}<label>Sort<select data-flt="sort"><option value="graph">Graph</option><option value="name" ${p.get('sort') === 'name' ? 'selected' : ''}>Name</option><option value="graphs" ${p.get('sort') === 'graphs' ? 'selected' : ''}>Graphs</option></select></label></div>
      <div class="list scroll"><table class="plain"><thead><tr><th>Rule · graph pattern</th><th>Writers</th><th>Review</th><th>Approvers</th><th style="text-align:right;padding-right:24px">Graphs</th></tr></thead><tbody>${r.items.map((x) => `<tr class="rrow ${x.ref === sel ? 'sel' : ''}" data-r="${x.ref}" style="cursor:pointer;${x.ref === sel ? 'background:var(--blue-row);box-shadow:inset 3px 0 0 var(--blue)' : ''}"><td><div style="display:flex;gap:8px;align-items:center"><b style="font-weight:600;color:var(--ink)">${esc(x.name)}</b>${x.pending ? `<span class="chip proposed">Pending ${esc(x.pending)}</span>` : ''}</div><div style="margin-top:2px"><span class="mono" style="color:var(--blue);font-size:12px">${esc(x.pattern)}</span> <span class="muted" style="font-size:12px">${esc(x.change_class === 'all' ? 'All changes' : x.change_class.replace(/_/g, ' '))}</span></div></td><td>${writersHtml(x)}</td><td>${x.review_required ? '<span class="chip" style="background:var(--panel);border:1px solid var(--line)">Required</span>' : '<span class="chip proposed">No review</span>'}</td><td>${x.review_required ? `${esc(x.approver_label)}<div class="mono faint" style="font-size:11px">quorum ${x.quorum}</div>` : '—'}</td><td class="mono" style="text-align:right;padding-right:24px">${n(x.graphs.length)}</td></tr>`).join('')}</tbody></table>${!r.items.length ? '<div class="empty">None</div>' : ''}</div>
      ${pager(r.total, r.page, r.size)}` : `<div class="list scroll"><table class="plain"><thead><tr><th>Graph</th><th>Steward</th><th>Marking</th><th>Rules</th></tr></thead><tbody>${r.graphs.filter((g) => !p.get('q') || (g.key + g.iri).includes(p.get('q'))).map((g) => `<tr><td><span class="mono">${esc(g.key)}</span><div class="mono faint" style="font-size:11px">${esc(g.iri)}</div></td><td>${esc(g.steward_label)}</td><td>${esc(g.marking || '—')}${g.read_only ? ' · read-only' : ''}${g.derived ? ' · derived' : ''}</td><td>${g.rules.map((x) => `<a href="/rules?sel=${x}" data-nav class="mono">${x}</a>`).join(' ')}</td></tr>`).join('')}</tbody></table></div>`}
    </div>${SP('rdet', 'r', 320, 900, 'Resize details')}
    <div class="det" id="rdet" style="flex:0 0 var(--sp-rdet,440px)"></div></div>`;
  $$('[data-tab]', view).forEach((b) => b.addEventListener('click', () => go('/rules?' + setParams(p, { tab: b.dataset.tab }))));
  $$('[data-st]', view).forEach((b) => b.addEventListener('click', () => go('/rules?' + setParams(p, { state: b.dataset.st, page: null }))));
  $$('[data-flt]', view).forEach((s) => s.addEventListener('change', () => go('/rules?' + setParams(p, { [s.dataset.flt]: s.value, page: null }))));
  $('#rq', view).addEventListener('keydown', (e) => { if (e.key === 'Enter') go('/rules?' + setParams(p, { q: e.target.value, page: null })); });
  bindPager(view, p, '/rules');
  $$('.rrow', view).forEach((tr) => tr.addEventListener('click', () => go('/rules?' + setParams(p, { sel: tr.dataset.r, edit: null }), true)));
  if ($('#newrule', view)) $('#newrule', view).addEventListener('click', () => go('/rules?' + setParams(p, { sel: 'new', edit: '1' }), true));
  const det = $('#rdet', view);
  if (sel) await ruleDrawer(det, sel, r, p); else det.innerHTML = '';
  ready('rules');
}

async function ruleDrawer(el, ref, list, p) {
  const isNew = ref === 'new';
  const x = isNew ? { ref: 'New', name: '', pattern: '', change_class: 'all', writer_kinds: [], writers: [], agent_approvers: [], review_required: true, approver_group: '', quorum: 1, checks: ['shacl', 'rules'], graphs: [], applied: 0, applied_items: [] } : await api('/api/rules/' + ref);
  const editing = isNew || p.get('edit') === '1';
  const dis = editing ? '' : 'disabled';
  const seg = (name, opts, cur) => `<div class="stabs" data-seg="${name}" style="background:var(--side);padding:3px;border-radius:8px">${opts.map(([v, l]) => `<button ${dis} data-v="${v}" class="${String(cur) === String(v) ? 'on' : ''}" style="flex:1;padding:7px 8px;${String(cur) === String(v) ? (name === 'review' && v === 'false' ? 'background:var(--amber-bg);color:var(--amber);border:1px solid var(--amber-line)' : 'background:var(--panel)') : ''}">${l}</button>`).join('')}</div>`;
  const extChecks = x.checks.filter((c) => !['shacl', 'rules'].includes(c));
  el.innerHTML = `
    <div class="det-h"><div class="l1"><button class="btn link back" data-back>←</button><span class="mono">${esc(x.ref)}</span>${editing ? '<span class="chip latest">Editing</span>' : ''}${x.pending ? `<a class="chip proposed" href="/approvals/${x.pending}" data-nav>Pending ${esc(x.pending)}</a>` : ''}<span class="grow"></span><button class="btn link" data-close>${IC.x}</button></div>
      <h2>${esc(x.name || 'New rule')}</h2>${isNew ? '' : `<div class="note muted">Created ${esc(when(x.created))} · ${esc(x.created_by_name)}  ·  Applied <b>${n(x.applied)}</b> change sets</div>`}</div>
    <div class="det-b">
      ${editing ? `<div class="fld"><label style="color:var(--ink);font-weight:600">Name</label><input id="rname" value="${esc(x.name)}"></div>` : ''}
      <div class="fld"><label style="display:flex;color:var(--ink);font-weight:600"><span class="grow">Graph pattern</span><span class="muted" style="font-weight:400">Matches <a href="/rules?tab=graphs&q=${enc(x.pattern.replace('*', ''))}" data-nav id="rmatch">${n(x.graphs.length)} graph${x.graphs.length === 1 ? '' : 's'}</a></span></label><input id="rpat" class="mono" ${dis} value="${esc(x.pattern)}" style="${editing ? 'border:1.5px solid var(--blue)' : ''}"></div>
      <div class="fld"><label style="color:var(--ink);font-weight:600">Change class</label>${seg('class', [['all', 'All changes'], ['additive', 'Additive'], ['breaking', 'Breaking']], x.change_class)}</div>
      <div class="fld"><label style="color:var(--ink);font-weight:600">Who may write</label><div style="display:flex;gap:16px">${['human', 'agent', 'service'].map((k) => `<label class="fopt" style="height:22px"><input type="checkbox" data-wk="${k}" ${dis} ${!x.writer_kinds.length || x.writer_kinds.includes(k) ? 'checked' : ''}><span>${k[0].toUpperCase() + k.slice(1)}</span></label>`).join('')}</div>
        <div style="display:flex;gap:6px;flex-wrap:wrap" id="rwriters">${x.writers.map((w) => `<span class="tag mono">${esc(w)}${editing ? `<button data-rmw="${esc(w)}">${IC.x}</button>` : ''}</span>`).join('')}${editing ? '<input id="raddw" placeholder="Add role or person" style="height:24px;border:1px dashed var(--line);border-radius:6px;padding:0 8px;font-size:12px;width:140px">' : ''}</div></div>
      <div class="fld"><label style="color:var(--ink);font-weight:600">Review</label>${seg('review', [['true', 'Required'], ['false', 'No review']], x.review_required)}</div>
      <div style="display:flex;gap:12px"><div class="fld grow"><label>Approver group</label><select id="rgrp" ${dis || (!x.review_required ? 'disabled' : '')}><option value="">—</option>${list.groups.map((g) => `<option value="${esc(g.id)}" ${x.approver_group === g.id ? 'selected' : ''}>${esc(g.label)}</option>`).join('')}</select></div><div class="fld" style="width:96px"><label>Quorum</label><input id="rquo" type="number" min="1" value="${x.review_required ? x.quorum : ''}" ${dis || (!x.review_required ? 'disabled' : '')}></div></div>
      <div class="fld" id="ragf" style="${x.review_required ? '' : 'display:none'}"><label style="color:var(--ink);font-weight:600">Agent approvers</label><div style="display:flex;gap:6px;flex-wrap:wrap" id="ragents">${(x.agent_approvers || []).map((w) => `<span class="tag mono"><span class="chip agent" style="height:16px;padding:0 5px">Agent</span>${esc(w)}${editing ? `<button data-rma="${esc(w)}">${IC.x}</button>` : ''}</span>`).join('')}${editing ? `<select id="radda" class="boxsel" style="height:24px;border:1px dashed var(--line);border-radius:6px;padding-left:8px;font-size:12px;width:170px"><option value="">Add agent or role</option>${(list.agents || []).map((a) => `<option value="${esc(a.id)}">${esc(a.label)}</option>`).join('')}</select>` : (x.agent_approvers || []).length ? '' : '<span class="muted">None</span>'}</div></div>
      <div class="fld"><label style="color:var(--ink);font-weight:600">Checks before apply</label><div style="display:flex;gap:16px;flex-wrap:wrap">${[['shacl', 'SHACL shapes'], ['rules', 'Ontology rules'], ...extChecks.map((c) => [c, c])].map(([k, l]) => `<label class="fopt" style="height:22px"><input type="checkbox" data-ck="${esc(k)}" ${dis} ${x.checks.includes(k) ? 'checked' : ''}><span>${esc(l)}</span></label>`).join('')}</div></div>
      ${isNew ? '' : `<div class="sec bt" style="padding-top:14px"><div class="sec-h"><span class="grow">Applied under this rule</span><a href="/changesets?rule=${x.ref}&state=applied" data-nav style="font-weight:500;font-size:12px">All ${n(x.applied)}</a></div>${x.applied_items.slice(0, 5).map((a) => `<div class="irow"><a href="/changesets/${a.ref}" data-nav class="mono">${a.ref}</a><span class="grow" style="padding:0 10px">${esc(a.title)} · ${n(a.facts)} facts</span><span class="k">${esc(when(a.at))}</span></div>`).join('') || '<div class="muted">None</div>'}</div>`}
      <div id="rerr"></div>
    </div>
    <div class="det-f" style="flex-direction:column;align-items:stretch;gap:12px"><div style="display:flex;justify-content:space-between;font-size:12px"><span class="muted">${IC.rules()} Rule change approvers <b style="color:var(--ink)">${esc(list.rule_approver.label)}</b></span><span class="mono faint">0 / 1</span></div>
      <div style="display:flex;gap:8px">${editing ? `<button class="btn md" data-cancel>Cancel</button><button class="btn md primary grow" id="rsubmit">Submit rule change</button>` : `<button class="btn md primary grow" id="redit">Edit rule</button>`}</div></div>`;
  const close = () => go('/rules?' + setParams(p, { sel: null, edit: null }), true);
  $$('[data-close], [data-back]', el).forEach((b) => b.addEventListener('click', close));
  if ($('[data-cancel]', el)) $('[data-cancel]', el).addEventListener('click', () => (isNew ? close() : go('/rules?' + setParams(p, { edit: null }), true)));
  if ($('#redit', el)) $('#redit', el).addEventListener('click', () => go('/rules?' + setParams(p, { edit: '1' }), true));
  if (!editing) return;
  const state = { change_class: x.change_class, review_required: x.review_required, writers: [...x.writers], agents: [...(x.agent_approvers || [])] };
  $$('[data-seg]', el).forEach((sg) => $$('button', sg).forEach((b) => b.addEventListener('click', () => {
    if (sg.dataset.seg === 'class') state.change_class = b.dataset.v;
    if (sg.dataset.seg === 'review') { state.review_required = b.dataset.v === 'true'; $('#rgrp', el).disabled = !state.review_required; $('#rquo', el).disabled = !state.review_required; $('#ragf', el).style.display = state.review_required ? '' : 'none'; }
    $$('button', sg).forEach((y) => { y.classList.toggle('on', y === b); y.style.background = y === b ? (sg.dataset.seg === 'review' && b.dataset.v === 'false' ? 'var(--amber-bg)' : '#fff') : ''; });
  })));
  const drawW = () => { $$('.tag', $('#rwriters', el)).forEach((t) => t.remove()); $('#raddw', el).insertAdjacentHTML('beforebegin', state.writers.map((w) => `<span class="tag mono">${esc(w)}<button data-rmw="${esc(w)}">${IC.x}</button></span>`).join('')); $$('[data-rmw]', el).forEach((b) => b.addEventListener('click', () => { state.writers = state.writers.filter((y) => y !== b.dataset.rmw); drawW(); })); };
  drawW();
  const drawA = () => { $$('.tag', $('#ragents', el)).forEach((t) => t.remove()); $('#radda', el).insertAdjacentHTML('beforebegin', state.agents.map((w) => `<span class="tag mono"><span class="chip agent" style="height:16px;padding:0 5px">Agent</span>${esc(w)}<button data-rma="${esc(w)}">${IC.x}</button></span>`).join('')); $$('[data-rma]', el).forEach((b) => b.addEventListener('click', () => { state.agents = state.agents.filter((y) => y !== b.dataset.rma); drawA(); })); };
  drawA();
  $('#radda', el).addEventListener('change', (e) => { const v = e.target.value; if (v && !state.agents.includes(v)) { state.agents.push(v); drawA(); } e.target.value = ''; });
  $('#raddw', el).addEventListener('keydown', (e) => { if (e.key === 'Enter' && e.target.value.trim()) { state.writers.push(e.target.value.trim()); e.target.value = ''; drawW(); } });
  $('#rsubmit', el).addEventListener('click', async () => {
    const kinds = $$('[data-wk]', el).filter((c) => c.checked).map((c) => c.dataset.wk);
    const body = { action: 'setRule', params: { id: isNew ? null : x.id, name: $('#rname', el).value, pattern: $('#rpat', el).value, change_class: state.change_class,
      writer_kinds: kinds.length === 3 ? [] : kinds, writers: state.writers, agent_approvers: state.review_required ? state.agents : [], review_required: state.review_required, approver_group: $('#rgrp', el).value || null,
      quorum: +($('#rquo', el).value || 1), checks: $$('[data-ck]', el).filter((c) => c.checked).map((c) => c.dataset.ck) } };
    try { const c = await api('/api/changesets', { body }); await refreshCounts(); go('/approvals/' + c.ref); } catch (e) { $('#rerr', el).innerHTML = `<div class="banner red">${esc(e.message)}</div>`; }
  });
}

/* ---------- Other lists ---------- */
async function vWorkspaces(view, p) {
  const r = await api('/api/workspaces?page=' + (p.get('page') || 1));
  view.innerHTML = `<div class="col grow"><div class="rhead"><span class="big">${n(r.total)}</span><span class="muted">workspaces</span></div><div class="list scroll"><table class="plain"><thead><tr><th>Workspace</th><th>Author</th><th>Change sets</th><th>Status</th><th>Version</th></tr></thead><tbody>${r.items.map((w) => `<tr><td><a href="/changesets?workspace=${w.id}" data-nav>${esc(w.name)}</a></td><td>${esc(w.author)}</td><td class="mono">${n(w.approved)} / ${n(w.members)}</td><td><span class="chip ${w.status === 'applied' ? 'applied' : 'proposed'}">${esc(w.status)}</span></td><td class="mono">${w.applied_version ? 'v' + w.applied_version : '—'}</td></tr>`).join('')}</tbody></table>${!r.items.length ? '<div class="empty">None</div>' : ''}</div>${pager(r.total, r.page, 50)}</div>`;
  bindPager(view, p, '/workspaces');
  ready('workspaces');
}
async function vDeprecations(view, p) {
  const r = await api('/api/deprecations?page=' + (p.get('page') || 1));
  view.innerHTML = `<div class="col grow"><div class="rhead"><span class="big">${nc(r.total, r.total_capped)}</span><span class="muted">deprecated terms</span></div><div class="list scroll"><table class="plain"><thead><tr><th>Term</th><th>Replaced by</th><th>Still used</th><th>Owner</th></tr></thead><tbody>${r.items.map((t) => `<tr><td><a href="${termHref(t.iri)}" data-nav>${esc(t.label)}</a><div class="mono faint" style="font-size:11px">${esc(t.qname || t.iri)}</div></td><td>${t.replaced_by ? `<a href="${termHref(t.replaced_by)}" data-nav>${esc(t.replaced_by_label || t.replaced_by)}</a>` : '—'}</td><td class="mono">${nc(t.uses, t.uses_capped)}</td><td>${esc(t.owner_label)}</td></tr>`).join('')}</tbody></table>${!r.items.length ? '<div class="empty">None</div>' : ''}</div>${pager(r.total, r.page, 50, null, r.total_capped)}</div>`;
  bindPager(view, p, '/deprecations');
  ready('deprecations');
}
async function vAudit(view, p) {
  const f = setParams(new URLSearchParams(), { page: p.get('page'), person: p.get('person'), result: p.get('result'), kind: p.get('kind') });
  const r = await api('/api/audit?' + f);
  view.innerHTML = `<div class="col grow"><div class="rhead"><span class="big">${n(r.total)}</span><span class="muted">calls</span><span class="grow"></span><div class="qfilters" style="padding:0;border:0"><label>Caller<select data-flt="kind"><option value="">Any</option>${[['human', 'Human'], ['agent', 'Agent'], ['service', 'Service']].map(([v, l]) => `<option value="${v}" ${p.get('kind') === v ? 'selected' : ''}>${l}</option>`).join('')}</select></label><label>Result<select data-flt="result"><option value="">Any</option>${['ok', 'rejected', 'error'].map((x) => `<option ${p.get('result') === x ? 'selected' : ''}>${x}</option>`).join('')}</select></label></div></div><div class="list scroll"><table class="plain"><thead><tr><th>Time</th><th>Caller</th><th>Action</th><th>Target</th><th>Result</th></tr></thead><tbody>${r.items.map((a) => `<tr><td class="mono" style="white-space:nowrap">${esc(when(a.at))}</td><td>${esc(a.person)}${a.kind === 'agent' ? ` <span class="chip agent">Agent</span>${a.model ? `<div class="mono faint" style="font-size:11px">${esc(a.model)} · ${esc(a.prompt_hash || '')}</div>` : ''}` : ''}</td><td class="mono">${esc(a.action)}${a.rule ? `<div class="faint" style="font-size:11px">${esc(a.rule)}</div>` : ''}</td><td class="mono">${esc(a.target)}</td><td class="${a.result === 'ok' ? 'ok' : 'bad'}">${esc(a.result)}${a.error ? `<div class="muted" style="font-size:12px">${esc(a.error)}</div>` : ''}</td></tr>`).join('')}</tbody></table></div>${pager(r.total, r.page, 50)}</div>`;
  $$('[data-flt]', view).forEach((s) => s.addEventListener('change', () => go('/audit?' + setParams(p, { [s.dataset.flt]: s.value, page: null }))));
  bindPager(view, p, '/audit');
  ready('audit');
}

const WB = {
  api, esc, get csrf() { return S.csrf; }, n, ready, go, theme, toggleTheme, themeIcon, termHref,
  get inst() { return S.inst; }, get me() { return S.me; }, get head() { return S.head; }, get auth() { return S.auth; }, get now() { return S.now; }, get counts() { return S.counts; },
  personMenu,
  boot: () => { S.logins = 0; return boot(); },
  reroute: () => route(),
  signedIn: (r) => { S.csrf = (r && r.csrf) || null; S.signedIn = true; return boot(); },
  reboot: (r) => { S.csrf = (r && r.csrf) || null; S.logins = 0; return boot(); },
  signedOut: () => { S.csrf = null; S.me = null; S.signedIn = false; S.logins = 0; return showLogin(); },
};

async function boot() {
  try {
    const s = await api('/api/session');
    S.me = s.person; S.inst = s.instance; S.head = s.head; S.counts = s.counts; S.now = new Date(s.now); S.csrf = s.csrf || null; S.auth = s.auth; S.logins = 0;
    document.title = S.inst.name;
    await route();
  } catch (e) { if (e.status !== 401) { $('#app').innerHTML = errHtml(e); bindRetry($('#app'), () => boot()); ready(e.status === 0 ? 'unreachable' : 'error'); } }
}
boot();
})();
