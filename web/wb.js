(() => {
const W3 = 'http://www.w3.org/';
const STD = new Set(['rdf', 'rdfs', 'owl', 'xsd', 'skos', 'dcterms', 'prov', 'sh', 'oboInOwl', 'vs', 'quadra']);
const PAGE = 50;
const VPAGE = 25;
const VKNN = 200;
const PEEK = 5;
const CAT_PAGE = 50;
const KEY = 'quadra.wb';
const DEFAULT_Q = 'SELECT ?s ?p ?o\nWHERE {\n  ?s ?p ?o .\n}\nLIMIT 100';

const SVG = {
  logo: '<svg width="24" height="24" viewBox="0 0 24 24" aria-hidden="true"><rect x="2" y="2" width="9" height="9" rx="2" style="fill:var(--accent)"/><rect x="13" y="2" width="9" height="9" rx="2" fill="none" style="stroke:var(--accent)" stroke-width="2"/><rect x="2" y="13" width="9" height="9" rx="2" fill="none" style="stroke:var(--accent)" stroke-width="2"/><rect x="13" y="13" width="9" height="9" rx="2" style="fill:var(--accent)"/></svg>',
  chev: '<svg width="12" height="12" viewBox="0 0 12 12" aria-hidden="true"><path d="M3 4.5L6 7.5L9 4.5" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round"/></svg>',
  search: (s = 12) => `<svg width="${s}" height="${s}" viewBox="0 0 12 12" aria-hidden="true"><circle cx="5.2" cy="5.2" r="3.7" fill="none" stroke="currentColor" stroke-width="1.3"/><path d="M8 8L10.5 10.5" fill="none" stroke="currentColor" stroke-width="1.3" stroke-linecap="round"/></svg>`,
  classes: '<svg width="15" height="15" viewBox="0 0 16 16" aria-hidden="true"><path d="M8 2L14 5L8 8L2 5L8 2Z" fill="none" style="stroke:var(--ic-class)" stroke-width="1.4" stroke-linejoin="round"/><path d="M2 8L8 11L14 8M2 11L8 14L14 11" fill="none" style="stroke:var(--ic-class)" stroke-width="1.4" stroke-linejoin="round"/></svg>',
  individuals: '<svg width="15" height="15" viewBox="0 0 16 16" aria-hidden="true"><circle cx="8" cy="8" r="5.5" fill="none" style="stroke:var(--ic-ind)" stroke-width="1.4"/><circle cx="8" cy="8" r="2" style="fill:var(--ic-ind)"/></svg>',
  properties: '<svg width="15" height="15" viewBox="0 0 16 16" aria-hidden="true"><rect x="2.5" y="4" width="11" height="8" rx="2" fill="none" style="stroke:var(--ic-prop)" stroke-width="1.4"/><path d="M5.5 8H10.5" fill="none" style="stroke:var(--ic-prop)" stroke-width="1.4" stroke-linecap="round"/></svg>',
  predicates: '<svg width="15" height="15" viewBox="0 0 16 16" aria-hidden="true"><circle cx="3.5" cy="8" r="2" fill="none" style="stroke:var(--ic-pred)" stroke-width="1.4"/><circle cx="12.5" cy="8" r="2" fill="none" style="stroke:var(--ic-pred)" stroke-width="1.4"/><path d="M5.5 8H10.5" fill="none" style="stroke:var(--ic-pred)" stroke-width="1.4"/></svg>',
  spin: '<span class="wb-spin" aria-hidden="true"></span>',
};

const SECTIONS = [['classes', 'Classes'], ['individuals', 'Individuals'], ['properties', 'Properties'], ['predicates', 'Predicates']];

let C = null;
let W = null;

const $ = (s, el) => (el || W.el).querySelector(s);
const $$ = (s, el) => [...(el || W.el).querySelectorAll(s)];
const esc = (s) => C.esc(s);
const n = (x) => C.n(x);
const lit = (s) => '"' + String(s).replace(/\\/g, '\\\\').replace(/"/g, '\\"').replace(/\n/g, '\\n') + '"';
const iri = (s) => '<' + s + '>';
const uid = () => Math.random().toString(36).slice(2, 10);
function ticker(show, tick) {
  const t0 = Date.now();
  let iv = null;
  const f = () => tick(((Date.now() - t0) / 1000).toFixed(1) + ' s');
  const tm = setTimeout(() => { show(); f(); iv = setInterval(f, 100); }, 150);
  return () => { clearTimeout(tm); clearInterval(iv); };
}

function load() {
  try { return JSON.parse(localStorage.getItem(KEY) || 'null') || {}; } catch (_) { return {}; }
}
function save() {
  try {
    localStorage.setItem(KEY, JSON.stringify({ tabs: W.tabs.map((t) => ({ id: t.id, name: t.name, text: t.text, ran: !!t.ran, node: t.node, preview: !!t.preview })), active: W.active, vtext: W.vec.text, vfilters: W.vec.filters, ver: W.ver }));
  } catch (_) {}
}

function bump(panel) {
  const el = $(`[data-p="${panel}"]`);
  if (!el) return;
  el.dataset.seq = String((+el.dataset.seq || 0) + 1);
}

function prefixes() { return (C.inst && C.inst.prefixes) || {}; }
function qname(u) {
  const p = prefixes();
  let best = '';
  let bk = '';
  for (const [k, ns] of Object.entries(p)) if (u.startsWith(ns) && ns.length > best.length) { best = ns; bk = k; }
  return best ? bk + ':' + u.slice(best.length) : u;
}
function expand(q) {
  const m = /^([A-Za-z][\w.-]*):(.*)$/.exec(q);
  const p = prefixes();
  if (m && p[m[1]]) return (p[m[1]] + m[2]).toLowerCase();
  return q.toLowerCase();
}
function cellText(c) {
  if (!c) return '';
  if (c.kind === 'iri') return c.qname || qname(c.iri);
  if (c.kind === 'bnode') return '_:' + (c.value || c.id || '');
  return c.value != null ? String(c.value) : (c.nt || '');
}
function cellRaw(c) {
  if (!c) return '';
  if (c.kind === 'iri') return c.iri;
  return c.value != null ? String(c.value) : (c.nt || '');
}

async function q(text, opts = {}) {
  const body = { query: text, page: opts.page || 1, size: opts.size || PAGE };
  if (W.ver) body.version = W.ver;
  if (opts.run) body.run = opts.run;
  return C.api('/api/query', { body, signal: opts.signal });
}
async function count(text, signal) {
  const r = await q(text, { size: 1, signal });
  const c = r.rows && r.rows[0] && r.rows[0][0];
  return c ? +c.value || 0 : 0;
}

function pagerHtml(total, page, size, id) {
  const pages = Math.max(1, Math.ceil(total / size));
  const a = total ? (page - 1) * size + 1 : 0;
  const b = Math.min(total, page * size);
  const nums = [];
  const add = (p) => nums.push(p);
  if (pages <= 7) for (let i = 1; i <= pages; i++) add(i);
  else {
    add(1);
    const lo = Math.max(2, Math.min(page - 1, pages - 4));
    const hi = Math.min(pages - 1, Math.max(page + 1, 5));
    if (lo > 2) add('…');
    for (let i = lo; i <= hi; i++) add(i);
    if (hi < pages - 1) add('…');
    add(pages);
  }
  return `<span class="wb-range mono" data-range>${a ? n(a) + '–' + n(b) : 0} of ${n(total)}</span>
    <span class="wb-pages" data-pager="${id}">
      <button class="wb-pg step" data-pg="${page - 1}" ${page <= 1 ? 'disabled' : ''} aria-label="Previous page">‹</button>
      ${nums.map((p) => p === '…' ? '<span class="wb-ell">…</span>' : `<button class="wb-pg${p === page ? ' on' : ''}" data-pg="${p}">${n(p)}</button>`).join('')}
      <button class="wb-pg step" data-pg="${page + 1}" ${page >= pages ? 'disabled' : ''} aria-label="Next page">›</button>
    </span>`;
}

function closeMenu() {
  if (W && W.menu) { W.menu.remove(); W.menu = null; }
  const b = W && W.el && W.el.querySelector('#wbpfx');
  if (b) b.setAttribute('aria-expanded', 'false');
}
function menu(anchor, html, cls) {
  closeMenu();
  const m = document.createElement('div');
  m.className = 'wb-menu ' + (cls || '');
  m.innerHTML = html;
  document.body.appendChild(m);
  const r = anchor.getBoundingClientRect();
  const mw = m.offsetWidth;
  let left = r.left;
  if (left + mw > window.innerWidth - 8) left = Math.max(8, window.innerWidth - mw - 8);
  m.style.left = left + 'px';
  m.style.top = Math.min(r.bottom + 6, window.innerHeight - 80) + 'px';
  m.style.maxHeight = Math.max(160, window.innerHeight - r.bottom - 20) + 'px';
  W.menu = m;
  return m;
}

function shellHtml() {
  return `<div class="wb" data-pane="query" data-side="catalog">
  <header class="wb-top">
    <div class="wb-tl">
      <h1 class="wb-title">${SVG.logo}<span>Workbench</span></h1>
      <button class="wb-ds" id="wbds" type="button"><i class="wb-dot"></i><span class="id mono" id="wbdsid"></span><span class="at mono" id="wbdsat"></span>${SVG.chev}</button>
      <span class="wb-stats mono" id="wbstats"></span>
    </div>
    <div class="wb-tr">
      <button class="wb-link" id="wbexport" type="button">Export TTL</button>
      <button class="wb-primary" id="wbnew" type="button">New query</button>
    </div>
  </header>
  <div class="wb-body">
    <div class="wb-rz" data-rz="1" role="separator" aria-orientation="vertical" tabindex="0"></div><div class="wb-rz" data-rz="2" role="separator" aria-orientation="vertical" tabindex="0" aria-label="Resize Vector Search"></div>
    <nav class="wb-switch" id="wbswitch"><button data-to="query">Query</button><button data-to="catalog">Catalog</button><button data-to="vector">Vector Search</button></nav>
    <section class="wb-panel wb-q" data-p="query" data-seq="0">
      <div class="wb-tabs">
        <div class="wb-tablist" id="wbtabs"></div>
        <div class="wb-run"><span class="wb-kbd mono">⌘↵</span><button class="wb-runbtn" id="wbrun" type="button">Run <span>→</span></button></div>
      </div>
      <div class="wb-ed" id="wbed">
        <div class="wb-gut mono" id="wbgut" aria-hidden="true"></div>
        <div class="wb-code"><pre class="wb-hl mono" id="wbhl" aria-hidden="true"></pre><textarea class="mono" id="wbsrc" spellcheck="false" autocomplete="off" autocapitalize="off" aria-label="SPARQL"></textarea></div>
      </div>
      <div class="wb-res" id="wbres">
        <div class="wb-rh">
          <div class="wb-rhl"><span class="wb-h">Results</span><span class="wb-cnt mono hidden" id="wbcnt"></span><span class="wb-ms mono" id="wbms"></span><a class="wb-link sm hidden" id="wbgraph" href="/graph" data-nav>Graph view</a></div>
          <div class="wb-rhr">
            <label class="wb-filter">${SVG.search()}<input id="wbfilter" placeholder="Filter rows" autocomplete="off"></label>
            <div class="wb-seg" id="wbview"><button data-v="table" class="on">Table</button><button data-v="json">JSON</button><button data-v="graph">Graph</button></div>
            <button class="wb-link sm" id="wbcsv" type="button">CSV</button>
          </div>
        </div>
        <div class="wb-out" id="wbout"></div>
        <div class="wb-foot hidden" id="wbpager"></div>
      </div>
    </section>
    <section class="wb-panel wb-cat" data-p="catalog" data-seq="0">
      <div class="wb-ph">
        <div class="wb-phl"><span class="wb-h lg">Catalog</span><span class="wb-pill mono" id="wbcattotal">…</span></div>
        <button class="wb-link sm mono" id="wbttl" type="button">TTL</button>
      </div>
      <div class="wb-catf">
        <label class="wb-sbox">${SVG.search(13)}<input id="wbcatq" placeholder="Search catalog" autocomplete="off"><span class="wb-kbd mono">/</span></label>
        <button class="wb-combo" id="wbpfx" type="button" aria-haspopup="listbox" aria-expanded="false" aria-label="Prefix"><span class="v" id="wbpfxv">All</span>${SVG.chev}</button>
      </div>
      <div class="wb-catlist" id="wbcat"></div>
      <div class="wb-foot hidden" id="wbcatpager"></div>
    </section>
    <section class="wb-panel wb-vec" data-p="vector" data-seq="0">
      <div class="wb-ph vt">
        <div class="wb-vtabs"><button data-vt="search" class="on">Vector Search</button><button data-vt="indexes">Indexes</button></div>
        <span class="wb-model mono" id="wbmodel"></span>
      </div>
      <div id="wbvsearch" class="wb-vbody">
        <div class="wb-vq">
          <label class="wb-vbox" id="wbvbox">${SVG.search(14)}${SVG.spin}<input id="wbvq" placeholder="Search embeddings" autocomplete="off"><span class="wb-kbd mono">↵</span></label>
          <div class="wb-vchips" id="wbvchips"></div>
        </div>
        <div class="wb-mh"><div class="wb-mhl"><span class="wb-h">Semantic matches</span><span class="wb-ms mono" id="wbvcount"></span></div><button class="wb-link sm" id="wbvsort" type="button">Score ↓</button></div>
        <div class="wb-vbusy hidden" id="wbvbusy" role="status"></div>
        <div class="wb-matches" id="wbmatches" role="listbox" aria-label="Semantic matches"></div>
        <div class="wb-foot" id="wbvpager"></div>
      </div>
      <div id="wbvindexes" class="wb-vbody hidden"></div>
    </section>
  </div>
</div>`;
}

function mount(el, ctx) {
  C = ctx;
  const st = load();
  closeMenu();
  W = {
    el, tabs: [], active: null, ver: st.ver || null, view: 'table', menu: null,
    res: null, page: 1, sort: null, filter: '', running: null,
    cat: { prefix: '', q: '', unused: false, section: null, page: 1, sel: null, ctl: null },
    vec: { tab: 'search', text: st.vtext || '', filters: st.vfilters || {}, page: 1, asc: false, ctl: null, total: 0, emb: null },
    graphs: [], schema: null,
  };
  el.innerHTML = shellHtml();
  document.title = 'Quadra · ' + (C.inst ? C.inst.name : '');
  W.tabs = Array.isArray(st.tabs) && st.tabs.length ? st.tabs.map((t) => ({ ...t, ran: !!t.ran })) : [];
  W.active = st.active;
  bind();
  $('#wbvq').value = W.vec.text;
  layoutPane();
  return start(st);
}

async function start(st) {
  const jobs = [header(), catalogRefresh(), vecInit()];
  if (!W.tabs.length) jobs.push(seedTabs());
  await Promise.allSettled(jobs.slice(3));
  if (!W.tabs.find((t) => t.id === W.active)) W.active = W.tabs[0].id;
  drawTabs();
  loadEditor();
  const t = activeTab();
  if (t.ran) jobs.push(run());
  await Promise.allSettled(jobs);
  C.ready('wb');
}

async function seedTabs() {
  let items = [];
  try { items = ((await C.api('/api/queries')).items || []).slice(0, 3); } catch (_) {}
  W.tabs = items.map((x) => ({ id: uid(), name: x.name, text: x.body.trim(), ran: false }));
  if (!W.tabs.length) W.tabs = [{ id: uid(), name: 'Query 1', text: DEFAULT_Q, ran: false }];
  W.tabs[0].ran = true;
  W.active = W.tabs[0].id;
  save();
}

function activeTab() { return W.tabs.find((t) => t.id === W.active) || W.tabs[0]; }

async function header() {
  const inst = C.inst || {};
  $('#wbdsid').textContent = inst.server || inst.name || '';
  $('#wbdsat').textContent = '@ ' + (W.ver ? 'v' + W.ver : 'v' + C.head);
  try {
    const g = await C.api('/api/graphs');
    W.graphs = g.items || [];
    const t = W.graphs.reduce((a, x) => a + (x.triples || 0), 0);
    $('#wbstats').textContent = `${n(t)} triples · ${n(W.graphs.reduce((a, x) => a + (x.graphs || 1), 0))} graphs`;
  } catch (_) { $('#wbstats').textContent = ''; }
}

function bind() {
  $('#wbnew').addEventListener('click', () => newTab('', DEFAULT_Q, false));
  $('#wbexport').addEventListener('click', (e) => download('CONSTRUCT { ?s ?p ?o } WHERE { ?s ?p ?o }', 'text/turtle', (C.inst.server || 'dataset') + '.ttl', e.currentTarget));
  $('#wbttl').addEventListener('click', (e) => {
    const gs = W.graphs.filter((g) => g.kind === 'ontology').map((g) => iri(g.iri)).join(' ');
    download(`CONSTRUCT { ?s ?p ?o } WHERE { VALUES ?g { ${gs} } GRAPH ?g { ?s ?p ?o } }`, 'text/turtle', (C.inst.server || 'ontology') + '-ontology.ttl', e.currentTarget);
  });
  $('#wbds').addEventListener('click', (e) => { e.stopPropagation(); versionMenu(e.currentTarget); });
  bindCols();
  $('#wbswitch').addEventListener('click', (e) => {
    const b = e.target.closest('[data-to]');
    if (!b) return;
    const to = b.dataset.to;
    const wb = $('.wb');
    if (to !== 'query') wb.dataset.side = to;
    wb.dataset.pane = to;
    layoutPane();
  });
  const src = $('#wbsrc');
  src.addEventListener('input', () => { const t = activeTab(); t.text = src.value; if (t.preview) { t.preview = false; drawTabs(); } paint(); save(); });
  src.addEventListener('scroll', syncScroll);
  src.addEventListener('keydown', (e) => {
    if (e.key === 'Enter' && (e.metaKey || e.ctrlKey)) { e.preventDefault(); W.page = 1; run(); return; }
    if (e.key === 'Tab' && !e.shiftKey) {
      e.preventDefault();
      const s = src.selectionStart;
      src.setRangeText('  ', s, src.selectionEnd, 'end');
      src.dispatchEvent(new Event('input'));
    }
  });
  $('#wbrun').addEventListener('click', () => { if (W.running) cancel(); else { W.page = 1; run(); } });
  $('#wbtabs').addEventListener('click', (e) => {
    const x = e.target.closest('[data-close]');
    if (x) { e.stopPropagation(); closeTab(x.dataset.close); return; }
    if (e.target.closest('[data-more]')) { e.stopPropagation(); tabMenu(e.target.closest('[data-more]')); return; }
    if (e.target.closest('[data-add]')) { newTab('', DEFAULT_Q, false); return; }
    const t = e.target.closest('[data-tab]');
    if (t && t.dataset.tab !== W.active) activate(t.dataset.tab);
  });
  $('#wbtabs').addEventListener('dblclick', (e) => {
    const t = e.target.closest('[data-tab]');
    if (!t) return;
    keep(t.dataset.tab);
    renameTab(t.dataset.tab);
  });
  $('#wbview').addEventListener('click', (e) => {
    const b = e.target.closest('[data-v]');
    if (!b) return;
    W.view = b.dataset.v;
    $$('#wbview button').forEach((x) => x.classList.toggle('on', x === b));
    drawResults();
    bump('query');
  });
  $('#wbfilter').addEventListener('input', (e) => { W.filter = e.target.value.trim(); W.page = 1; if (W.res && W.res.form === 'select') run(true); });
  $('#wbcsv').addEventListener('click', (e) => {
    const t = activeTab();
    download(wrapQ(t.text), 'text/csv', (t.name || 'results').replace(/[^\w.-]+/g, '-') + '.csv', e.currentTarget);
  });
  $('#wbout').addEventListener('click', (e) => {
    const h = e.target.closest('[data-sort]');
    if (h) {
      const v = h.dataset.sort;
      W.sort = !W.sort || W.sort.v !== v ? { v, dir: 'asc' } : W.sort.dir === 'asc' ? { v, dir: 'desc' } : null;
      W.page = 1;
      run(true);
      return;
    }
    const tr = e.target.closest('tr[data-i]');
    if (tr && !e.target.closest('a')) {
      $$('#wbout tr.sel').forEach((x) => x.classList.remove('sel'));
      tr.classList.add('sel');
    }
  });
  $('#wbpager').addEventListener('click', (e) => {
    const b = e.target.closest('[data-pg]');
    if (!b || b.disabled) return;
    W.page = +b.dataset.pg;
    run(true);
  });

  $('#wbcatq').addEventListener('input', (e) => { W.cat.q = e.target.value.trim(); W.cat.page = 1; catalogRefresh(); });
  $('#wbcatq').addEventListener('keydown', (e) => { if (e.key === 'Escape') { e.target.value = ''; W.cat.q = ''; catalogRefresh(); } });
  $('#wbpfx').addEventListener('click', (e) => { e.stopPropagation(); prefixMenu(e.currentTarget); });
  $('#wbpfx').addEventListener('keydown', (e) => { if (e.key === 'ArrowDown' && !W.menu) { e.preventDefault(); prefixMenu(e.currentTarget); } });
  $('#wbcat').addEventListener('click', (e) => {
    const all = e.target.closest('[data-all]');
    if (all) { W.cat.section = all.dataset.all; W.cat.page = 1; catalogRefresh(); return; }
    if (e.target.closest('[data-back]')) { W.cat.section = null; W.cat.page = 1; catalogRefresh(); return; }
    const r = e.target.closest('[data-item]');
    if (r) catalogOpen(r.dataset.kind, r.dataset.item, r);
  });
  $('#wbcat').addEventListener('dblclick', (e) => { if (e.target.closest('[data-item]')) keep(W.active); });
  $('#wbcatpager').addEventListener('click', (e) => {
    const b = e.target.closest('[data-pg]');
    if (!b || b.disabled) return;
    W.cat.page = +b.dataset.pg;
    catalogRefresh();
  });

  $('.wb-vtabs').addEventListener('click', (e) => {
    const b = e.target.closest('[data-vt]');
    if (!b) return;
    W.vec.tab = b.dataset.vt;
    $$('.wb-vtabs button').forEach((x) => x.classList.toggle('on', x === b));
    $('#wbvsearch').classList.toggle('hidden', W.vec.tab !== 'search');
    $('#wbvindexes').classList.toggle('hidden', W.vec.tab !== 'indexes');
    if (W.vec.tab === 'indexes') drawIndexes();
  });
  $('#wbvq').addEventListener('keydown', (e) => {
    if (e.key === 'Enter') { W.vec.text = e.target.value.trim(); W.vec.page = 1; save(); vecSearch(); }
    if (e.key === 'Escape') { e.target.value = ''; }
  });
  $('#wbvchips').addEventListener('click', (e) => {
    const x = e.target.closest('[data-unf]');
    if (x) { delete W.vec.filters[x.dataset.unf]; W.vec.page = 1; save(); drawVChips(); vecSearch(); return; }
    if (e.target.closest('[data-addf]')) { e.stopPropagation(); filterMenu(e.target.closest('[data-addf]')); }
  });
  $('#wbvsort').addEventListener('click', () => { W.vec.asc = !W.vec.asc; W.vec.page = 1; vecSearch(); });
  $('#wbvpager').addEventListener('click', (e) => {
    if (e.target.closest('[data-openq]')) { if (W.vec.text) newTab('Similar to ' + W.vec.text, vecQuery(), true); return; }
    const b = e.target.closest('[data-pg]');
    if (!b || b.disabled) return;
    W.vec.page = +b.dataset.pg;
    vecSearch();
  });
  $('#wbout').addEventListener('click', (e) => {
    const a = e.target.closest('a[data-node]');
    if (!a || e.metaKey || e.ctrlKey || e.shiftKey || e.button) return;
    e.preventDefault();
    e.stopPropagation();
    openNode(a.dataset.node, null);
  }, true);
  $('#wbmatches').addEventListener('click', (e) => {
    const m = e.target.closest('[data-m]');
    if (!m || e.target.closest('a')) return;
    openNode(m.dataset.m, m);
  });
  $('#wbmatches').addEventListener('dblclick', (e) => { const m = e.target.closest('[data-m]'); if (m && !e.target.closest('a')) keep(W.active); });
  $('#wbmatches').addEventListener('keydown', (e) => {
    const m = e.target.closest('[data-m]');
    if (!m || e.target !== m) return;
    if (e.key === 'Enter' || e.key === ' ') { e.preventDefault(); openNode(m.dataset.m, m); }
    else if (e.key === 'ArrowDown' || e.key === 'ArrowUp') { const x = e.key === 'ArrowDown' ? m.nextElementSibling : m.previousElementSibling; if (x) { e.preventDefault(); x.focus(); } }
  });

  if (!window.__wbBound) {
    window.__wbBound = true;
    document.addEventListener('click', (e) => { if (W && W.menu && !W.menu.contains(e.target)) closeMenu(); });
    document.addEventListener('keydown', (e) => {
      if (!W || !document.body.contains(W.el.querySelector('.wb'))) return;
      if (e.key === 'Escape') closeMenu();
      if (e.key === '/' && !/INPUT|TEXTAREA|SELECT/.test(document.activeElement.tagName)) {
        const inp = W.el.querySelector('#wbcatq');
        if (inp) { e.preventDefault(); const wb = W.el.querySelector('.wb'); if (getComputedStyle(inp).display !== 'none' && inp.offsetParent === null) { wb.dataset.side = 'catalog'; wb.dataset.pane = 'catalog'; layoutPane(); } inp.focus(); }
      }
    });
    window.addEventListener('resize', () => { if (W && W.el.querySelector('#wbtabs')) drawTabs(); });
  }
}

function layoutPane() {
  const wb = $('.wb');
  $$('#wbswitch button').forEach((b) => { b.classList.toggle('on', b.dataset.to === wb.dataset.pane); b.classList.toggle('alt', b.dataset.to === wb.dataset.side); });
  colsFit();
}

const COLS = 'quadra.cols';
const CMIN = { q: 360, cat: 240, vec: 280, side: 260 };
const colMode = () => (innerWidth >= 1240 ? 3 : innerWidth >= 820 ? 2 : 1);
const clampN = (lo, v, hi) => Math.max(lo, Math.min(hi, v));
function colDefaults() { const vw = innerWidth / 100; return { cat: clampN(300, 26 * vw, 420), vec: clampN(320, 29 * vw, 480), side: clampN(300, 38 * vw, 400) }; }
function colsLoad() { try { return JSON.parse(localStorage.getItem(COLS) || 'null') || {}; } catch (_) { return {}; } }
function colsSave(v) { try { localStorage.setItem(COLS, JSON.stringify(Object.assign(colsLoad(), v))); } catch (_) {} }
function colsRoom() {
  const body = $('.wb-body');
  const gap = parseFloat(getComputedStyle(body).columnGap) || 16;
  return body.clientWidth - CMIN.q - gap * (colMode() === 3 ? 2 : 1);
}
function colsSet(v) {
  const body = $('.wb-body');
  const mode = colMode();
  const room = colsRoom();
  if (mode === 3) {
    let cat = Math.max(CMIN.cat, Math.round(v.cat));
    let vec = Math.max(CMIN.vec, Math.round(v.vec));
    let over = cat + vec - room;
    if (over > 0) {
      const a = Math.min(Math.round(over * cat / (cat + vec)), cat - CMIN.cat);
      cat -= a; over -= a;
      const b = Math.min(over, vec - CMIN.vec);
      vec -= b; over -= b;
      if (over > 0) cat -= Math.min(over, cat - CMIN.cat);
    }
    W.cols = { mode, cat, vec };
    body.style.setProperty('--wb-cat', cat + 'px');
    body.style.setProperty('--wb-vec', vec + 'px');
  } else if (mode === 2) {
    const side = clampN(CMIN.side, Math.round(v.side), Math.max(CMIN.side, room));
    W.cols = { mode, side };
    body.style.setProperty('--wb-side', side + 'px');
  } else W.cols = { mode };
  colsHandles();
}
function colsFit() {
  if (!W || !$('.wb-body')) return;
  const d = colDefaults();
  const st = colsLoad();
  colsSet({ cat: st.cat != null ? st.cat : d.cat, vec: st.vec != null ? st.vec : d.vec, side: st.side != null ? st.side : d.side });
}
function colsHandles() {
  const body = $('.wb-body');
  const mode = W.cols.mode;
  const vis = (el) => el && el.checkVisibility();
  const side = [$('.wb-cat'), $('.wb-vec')].find(vis);
  const pairs = mode === 3 ? [[$('.wb-q'), $('.wb-cat'), 'Catalog', 'cat'], [$('.wb-cat'), $('.wb-vec'), 'Vector Search', 'vec']] : mode === 2 && side ? [[$('.wb-q'), side, side.classList.contains('wb-cat') ? 'Catalog' : 'Vector Search', 'side']] : [];
  const br = body.getBoundingClientRect();
  $$('.wb-rz').forEach((h, i) => {
    const pr = pairs[i];
    h.hidden = !pr;
    if (!pr) return;
    const a = pr[0].getBoundingClientRect(), b = pr[1].getBoundingClientRect();
    h.style.left = ((a.right + b.left) / 2 - br.left) + 'px';
    h.style.top = (Math.max(a.top, b.top) - br.top) + 'px';
    h.style.height = Math.min(a.bottom, b.bottom) - Math.max(a.top, b.top) + 'px';
    h.setAttribute('aria-label', 'Resize ' + pr[2]);
    h.setAttribute('aria-valuenow', W.cols[pr[3]]);
    h.setAttribute('aria-valuemin', CMIN[pr[3]]);
  });
}
function colsMove(h, start, dx) {
  const k = h.dataset.rz;
  if (start.mode === 3 && k === '1') colsSet({ cat: clampN(CMIN.cat, start.cat - dx, colsRoom() - start.vec), vec: start.vec });
  else if (start.mode === 3) { const t = start.cat + start.vec; const cat = clampN(CMIN.cat, start.cat + dx, t - CMIN.vec); colsSet({ cat, vec: t - cat }); }
  else if (start.mode === 2) colsSet({ side: start.side - dx });
}
function colsStore() { const c = W.cols; if (c.mode === 3) colsSave({ cat: c.cat, vec: c.vec }); else if (c.mode === 2) colsSave({ side: c.side }); }
function bindCols() {
  $$('.wb-rz').forEach((h) => {
    h.addEventListener('pointerdown', (e) => {
      if (e.button !== 0) return;
      e.preventDefault();
      h.setPointerCapture(e.pointerId);
      h.classList.add('on');
      document.documentElement.classList.add('wb-resizing');
      const start = Object.assign({}, W.cols), x0 = e.clientX;
      const mv = (ev) => colsMove(h, start, ev.clientX - x0);
      const up = () => { h.removeEventListener('pointermove', mv); h.removeEventListener('pointerup', up); h.removeEventListener('pointercancel', up); h.classList.remove('on'); document.documentElement.classList.remove('wb-resizing'); colsStore(); };
      h.addEventListener('pointermove', mv);
      h.addEventListener('pointerup', up);
      h.addEventListener('pointercancel', up);
    });
    h.addEventListener('keydown', (e) => {
      const step = e.shiftKey ? 64 : 16;
      const dx = e.key === 'ArrowLeft' ? -step : e.key === 'ArrowRight' ? step : 0;
      if (!dx) return;
      e.preventDefault();
      colsMove(h, Object.assign({}, W.cols), dx);
      colsStore();
    });
    h.addEventListener('dblclick', () => {
      const st = colsLoad();
      if (W.cols.mode === 3) { delete st.cat; delete st.vec; } else delete st.side;
      try { localStorage.setItem(COLS, JSON.stringify(st)); } catch (_) {}
      colsFit();
    });
  });
  const ro = new ResizeObserver(() => { if (!document.body.contains(ro.el)) { ro.disconnect(); return; } colsFit(); });
  ro.el = $('.wb-body');
  ro.observe(ro.el);
}

function versionMenu(anchor) {
  if (W.menu) return closeMenu();
  const m = menu(anchor, `<div class="wb-mh2"><label class="wb-sbox sm">${SVG.search()}<input placeholder="Version" inputmode="numeric" data-vq></label></div><div class="wb-ml" data-vl></div>`, 'ver');
  const list = m.querySelector('[data-vl]');
  const draw = async (qv) => {
    let items = [];
    try {
      const num = /^\d+$/.test(qv) ? Math.min(+qv, C.head) : 0;
      const page = num ? Math.floor((C.head - num) / 50) + 1 : 1;
      const r = await C.api('/api/versions?' + new URLSearchParams({ size: '50', page: String(page) }));
      items = (r.items || []).filter((v) => !num || v.version <= num);
    } catch (_) {}
    list.innerHTML = [`<button data-ver="" class="${!W.ver ? 'on' : ''}"><span class="mono">Latest</span><span class="wb-ms mono">v${C.head}</span></button>`]
      .concat(items.map((v) => `<button data-ver="${v.version}" class="${+W.ver === v.version ? 'on' : ''}"><span class="mono">v${v.version}</span><span class="t">${esc(v.title || '')}</span></button>`)).join('');
  };
  draw('');
  m.querySelector('[data-vq]').addEventListener('input', (e) => draw(e.target.value.trim()));
  m.querySelector('[data-vq]').focus();
  list.addEventListener('click', (e) => {
    const b = e.target.closest('[data-ver]');
    if (!b) return;
    W.ver = b.dataset.ver ? +b.dataset.ver : null;
    save();
    closeMenu();
    $('#wbdsat').textContent = '@ ' + (W.ver ? 'v' + W.ver : 'v' + C.head);
    catalogRefresh();
    if (activeTab().ran) run();
    if (W.vec.text) vecSearch();
  });
}

async function download(text, accept, name, btn) {
  const was = btn ? btn.innerHTML : '';
  if (btn) { btn.disabled = true; btn.innerHTML = SVG.spin + was; }
  try {
    const fd = new URLSearchParams({ query: text });
    const r = await fetch('/sparql', { method: 'POST', credentials: 'same-origin', headers: Object.assign({ Accept: accept, 'Content-Type': 'application/x-www-form-urlencoded' }, C.csrf ? { 'X-CSRF-Token': C.csrf } : {}), body: fd });
    if (!r.ok) throw new Error((await r.text()).slice(0, 200) || r.statusText);
    const blob = await r.blob();
    const a = document.createElement('a');
    a.href = URL.createObjectURL(blob);
    a.download = name;
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(a.href), 0);
    W.lastDownload = { name, size: blob.size, type: blob.type };
  } catch (e) {
    W.lastDownload = { name, error: String(e.message || e) };
    flash(String(e.message || e));
  } finally {
    if (btn) { btn.disabled = false; btn.innerHTML = was; }
    bump('query');
  }
}

function flash(msg) {
  const out = $('#wbout');
  if (out) out.insertAdjacentHTML('afterbegin', `<div class="wb-err mono">${esc(msg)}</div>`);
}

function drawTabs() {
  const host = $('#wbtabs');
  if (!host) return;
  const act = activeTab();
  const tab = (t) => `<div class="wb-tab${t.id === act.id ? ' on' : ''}${t.preview ? ' pv' : ''}" data-tab="${t.id}" title="${esc(t.name)}"><span class="nm">${esc(t.name)}</span>${W.tabs.length > 1 ? `<button class="x" data-close="${t.id}" aria-label="Close">×</button>` : ''}</div>`;
  host.innerHTML = W.tabs.map(tab).join('') + '<button class="wb-tabmore hidden" data-more></button><button class="wb-tabadd" data-add aria-label="New tab">+</button>';
  const max = host.clientWidth;
  const tabs = $$('.wb-tab', host);
  const more = $('[data-more]', host);
  const hidden = [];
  const fits = () => host.scrollWidth <= max + 1;
  if (!fits()) {
    more.classList.remove('hidden');
    for (let i = tabs.length - 1; i >= 0 && !fits(); i--) {
      if (tabs[i].dataset.tab === act.id) continue;
      tabs[i].classList.add('hidden');
      hidden.push(tabs[i].dataset.tab);
      more.textContent = '+' + hidden.length;
    }
  }
  W.hiddenTabs = hidden;
}

function tabMenu(anchor) {
  if (W.menu) return closeMenu();
  const ids = new Set(W.hiddenTabs || []);
  const m = menu(anchor, `<div class="wb-mh2"><label class="wb-sbox sm">${SVG.search()}<input placeholder="Search tabs" data-tq></label></div><div class="wb-ml" data-tl></div>`, 'tabs');
  const list = m.querySelector('[data-tl]');
  const draw = (f) => {
    const items = W.tabs.filter((t) => ids.has(t.id) && (!f || t.name.toLowerCase().includes(f)));
    list.innerHTML = items.slice(0, 200).map((t) => `<button data-go="${t.id}"><span class="t${t.preview ? ' pv' : ''}">${esc(t.name)}</span></button>`).join('');
  };
  draw('');
  m.querySelector('[data-tq]').addEventListener('input', (e) => draw(e.target.value.trim().toLowerCase()));
  m.querySelector('[data-tq]').focus();
  list.addEventListener('click', (e) => { const b = e.target.closest('[data-go]'); if (b) { closeMenu(); activate(b.dataset.go); } });
}

function renameTab(id) {
  const t = W.tabs.find((x) => x.id === id);
  const el = $(`[data-tab="${id}"] .nm`);
  if (!t || !el) return;
  const inp = document.createElement('input');
  inp.className = 'wb-rename';
  inp.value = t.name;
  el.replaceWith(inp);
  inp.focus();
  inp.select();
  const done = (ok) => { if (ok && inp.value.trim()) { if (inp.value.trim() !== t.name) t.preview = false; t.name = inp.value.trim(); } save(); drawTabs(); };
  inp.addEventListener('keydown', (e) => { if (e.key === 'Enter') done(true); if (e.key === 'Escape') done(false); });
  inp.addEventListener('blur', () => done(true));
}

function activate(id, runAfter) {
  if (W.running) cancel();
  W.active = id;
  W.res = null; W.page = 1; W.sort = null; W.filter = ''; $('#wbfilter').value = '';
  save();
  drawTabs();
  loadEditor();
  const t = activeTab();
  if (t.ran || runAfter) run(); else { clearResults(); bump('query'); }
}

function newTab(name, text, runNow) {
  const ex = name && W.tabs.find((t) => t.name === name);
  if (ex) {
    ex.text = text;
    activate(ex.id, runNow);
    return ex;
  }
  let k = W.tabs.length + 1;
  while (W.tabs.some((t) => t.name === 'Query ' + k)) k++;
  const t = { id: uid(), name: name || 'Query ' + k, text, ran: false };
  W.tabs.push(t);
  activate(t.id, runNow);
  const wb = $('.wb');
  if (wb.dataset.pane !== 'query' && window.innerWidth < 820) { wb.dataset.pane = 'query'; layoutPane(); }
  if (!runNow) $('#wbsrc').focus();
  return t;
}

function keep(id) {
  const t = W.tabs.find((x) => x.id === id);
  if (!t || !t.preview) return;
  t.preview = false;
  save();
  drawTabs();
}

function previewTab(name, text, node) {
  const cur = activeTab();
  if (cur && cur.name === name && cur.text === text && cur.ran) {
    cur.node = node;
    save();
    graphLink();
    return cur;
  }
  const ex = W.tabs.find((t) => !t.preview && t.name === name && t.text === text);
  if (ex) { ex.node = node; activate(ex.id, true); return ex; }
  let t = W.tabs.find((x) => x.preview);
  if (t) Object.assign(t, { name, text, ran: false, node });
  else { t = { id: uid(), name, text, ran: false, node, preview: true }; W.tabs.push(t); }
  activate(t.id, true);
  const wb = $('.wb');
  if (wb.dataset.pane !== 'query' && window.innerWidth < 820) { wb.dataset.pane = 'query'; layoutPane(); }
  return t;
}

function closeTab(id) {
  const i = W.tabs.findIndex((t) => t.id === id);
  if (i < 0 || W.tabs.length < 2) return;
  W.tabs.splice(i, 1);
  if (W.active === id) activate(W.tabs[Math.min(i, W.tabs.length - 1)].id);
  else { save(); drawTabs(); bump('query'); }
}

function loadEditor() {
  const t = activeTab();
  $('#wbsrc').value = t.text;
  paint();
}

function paint() {
  const src = $('#wbsrc').value;
  const lines = src.split('\n').length;
  let g = '';
  for (let i = 1; i <= lines; i++) g += i + '\n';
  $('#wbgut').textContent = g;
  $('#wbhl').innerHTML = (window.RdfFmt ? window.RdfFmt.highlight(src) : esc(src)) + '\n';
  syncScroll();
}
function syncScroll() {
  const s = $('#wbsrc');
  $('#wbhl').scrollTop = s.scrollTop;
  $('#wbhl').scrollLeft = s.scrollLeft;
  $('#wbgut').scrollTop = s.scrollTop;
}

function splitPrologue(text) {
  const m = /^(\s*(?:(?:#[^\n]*\n|PREFIX\s+[A-Za-z0-9_.-]*:\s*<[^>]*>|BASE\s*<[^>]*>)\s*)*)/i.exec(text);
  const pro = m ? m[1] : '';
  return { pro, body: text.slice(pro.length) };
}
function wrapQ(text) {
  const vars = W.res && W.res.form === 'select' ? W.res.vars : null;
  if (!vars || (!W.filter && !W.sort)) return text;
  const { pro, body } = splitPrologue(text);
  if (!/^\s*SELECT\b/i.test(body)) return text;
  const f = W.filter ? `\n  FILTER(${vars.map((v) => `(BOUND(?${v}) && CONTAINS(LCASE(STR(?${v})), ${lit(W.filter.toLowerCase())}))`).join(' || ')})` : '';
  const o = W.sort && vars.includes(W.sort.v) ? `\nORDER BY ${W.sort.dir === 'desc' ? 'DESC' : 'ASC'}(?${W.sort.v})` : '';
  return `${pro}SELECT * WHERE {\n  {\n${body.trim()}\n  }${f}\n}${o}`;
}

function setRunning(on) {
  const b = $('#wbrun');
  b.classList.toggle('running', !!on);
  b.innerHTML = on ? SVG.spin + 'Cancel' : 'Run <span>→</span>';
}

function cancel() {
  const r = W.running;
  if (!r) return;
  r.ctl.abort();
  C.api('/api/query/cancel', { body: { run: r.id } }).catch(() => {});
}

async function run(keepState) {
  const t = activeTab();
  if (W.running) { W.running.ctl.abort(); }
  if (W.runTick) W.runTick();
  if (!keepState) { W.sort = null; W.filter = ''; $('#wbfilter').value = ''; W.res = null; }
  const ctl = new AbortController();
  const id = uid();
  const me = { ctl, id };
  W.running = me;
  setRunning(true);
  W.runTick = ticker(() => { $('#wbout').classList.add('loading'); $('#wbout').setAttribute('aria-busy', 'true'); }, (s) => { $('#wbms').textContent = s; });
  t.ran = true;
  save();
  const t0 = performance.now();
  try {
    const r = await q(wrapQ(t.text), { page: W.page, size: PAGE, run: id, signal: ctl.signal });
    if (W.running !== me) return;
    r.wall = Math.round(performance.now() - t0);
    W.res = r;
    drawResults();
  } catch (e) {
    if (W.running !== me) return;
    if (e.name === 'AbortError') {
      $('#wbms').textContent = 'Cancelled';
    } else {
      W.res = null;
      clearResults();
      $('#wbout').innerHTML = `<div class="wb-err mono">${esc(e.message || String(e))}</div>`;
    }
  } finally {
    if (W.running === me) { W.running = null; W.runTick(); W.runTick = null; $('#wbout').classList.remove('loading'); $('#wbout').removeAttribute('aria-busy'); setRunning(false); bump('query'); }
  }
}

function clearResults() {
  $('#wbcnt').classList.add('hidden');
  $('#wbms').textContent = '';
  $('#wbout').innerHTML = '';
  $('#wbpager').classList.add('hidden');
}

function valHtml(c, first) {
  if (!c) return '<span class="wb-unb"></span>';
  if (c.kind === 'iri') return `<a href="${esc(C.termHref(c.iri))}" data-nav class="wb-iri${first ? ' k' : ''}" title="${esc(c.iri)}">${esc(c.qname || qname(c.iri))}</a>`;
  if (c.kind === 'literal') {
    const v = esc(c.value);
    return c.lang ? `${v}<span class="wb-dt">@${esc(c.lang)}</span>` : v;
  }
  return esc(cellText(c));
}

function graphLink() {
  const a = $('#wbgraph');
  if (!a) return;
  const t = activeTab();
  a.classList.toggle('hidden', !t || !t.node);
  if (t && t.node) a.setAttribute('href', '/graph?' + new URLSearchParams({ iri: t.node }));
}

function drawResults() {
  graphLink();
  const r = W.res;
  const out = $('#wbout');
  if (!r) { clearResults(); return; }
  const cnt = $('#wbcnt');
  cnt.classList.remove('hidden');
  $('#wbms').textContent = (r.ms != null ? r.ms : r.wall) + ' ms';
  if (r.form === 'ask') {
    cnt.textContent = r.boolean ? 'true' : 'false';
    out.innerHTML = `<div class="wb-ask mono">${r.boolean ? 'true' : 'false'}</div>`;
    $('#wbpager').classList.add('hidden');
    return;
  }
  const label = r.form === 'select' ? (r.total === 1 ? 'row' : 'rows') : (r.total === 1 ? 'triple' : 'triples');
  cnt.textContent = `${n(r.total)}${r.truncated ? '+' : ''} ${label}`;
  const pg = $('#wbpager');
  if (r.total > PAGE) { pg.classList.remove('hidden'); pg.innerHTML = pagerHtml(r.total, r.page, PAGE, 'res'); } else { pg.classList.remove('hidden'); pg.innerHTML = `<span class="wb-range mono" data-range>${r.total ? '1–' + n(r.total) : 0} of ${n(r.total)}</span>`; }
  const vars = r.vars || [];
  const rows = r.rows || [];
  if (W.view === 'json') {
    const js = { head: { vars }, results: { bindings: rows.map((row) => Object.fromEntries(vars.map((v, i) => [v, row[i]]).filter(([, c]) => c).map(([v, c]) => [v, c.kind === 'iri' ? { type: 'uri', value: c.iri } : { type: c.kind === 'literal' ? 'literal' : c.kind, value: cellRaw(c), ...(c.datatype ? { datatype: c.datatype } : {}), ...(c.lang ? { 'xml:lang': c.lang } : {}) }]))) } };
    out.innerHTML = `<pre class="wb-json mono">${RdfFmt.json(js, { iri: (u, q) => `<a class="js-s js-iri" href="${esc(C.termHref(u))}" data-node="${esc(u)}" title="${esc(u)}">${q}</a>` })}</pre>`;
    return;
  }
  if (W.view === 'graph') { drawGraph(out, vars, rows); return; }
  if (!rows.length) { out.innerHTML = '<div class="wb-none">0 rows</div>'; return; }
  const sorter = r.form === 'select';
  out.innerHTML = `<table class="wb-tbl mono"><thead><tr>${vars.map((v) => `<th>${sorter ? `<button data-sort="${esc(v)}">?${esc(v)}${W.sort && W.sort.v === v ? (W.sort.dir === 'asc' ? ' ↑' : ' ↓') : ''}</button>` : '?' + esc(v)}</th>`).join('')}</tr></thead><tbody>${rows.map((row, i) => `<tr data-i="${i}">${row.map((c, k) => `<td>${valHtml(c, k === 0)}</td>`).join('')}</tr>`).join('')}</tbody></table>`;
}

function graphPatterns(text) {
  const body = text.replace(/#[^\n]*/g, '').replace(/"(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*'/g, '""');
  const pfx = {};
  body.replace(/PREFIX\s+([\w-]*):\s*<([^>]*)>/gi, (m, p, u) => { pfx[p] = u; return m; });
  const out = [];
  const re = /\?(\w+)\s+(\?\w+|<[^>\s]*>|[A-Za-z][\w.-]*:[\w.-]*|:[\w.-]+|a)\s+\?(\w+)/g;
  let m;
  while ((m = re.exec(body))) {
    const p = m[2];
    const pv = p[0] === '?' ? p.slice(1) : null;
    const lab = pv ? null : p === 'a' ? 'rdf:type' : p[0] === '<' ? qname(p.slice(1, -1)) : (pfx[p.split(':')[0]] != null ? p : p);
    out.push({ s: m[1], pv, lab, o: m[3] });
    re.lastIndex = m.index + m[0].length - m[3].length - 1;
  }
  return out;
}

function graphData(vars, rows, text) {
  const nodes = new Map();
  const edges = [];
  const groups = [];
  const gIdx = new Map();
  const grp = (name) => { if (!gIdx.has(name)) { gIdx.set(name, groups.length); groups.push({ label: name, c: groups.length }); } return gIdx.get(name); };
  let lits = false;
  const node = (c, col) => {
    if (!c) return null;
    const id = c.kind === 'iri' ? c.iri : 'l:' + cellRaw(c);
    if (!nodes.has(id)) {
      const lit = c.kind !== 'iri';
      if (lit) lits = true;
      nodes.set(id, { id, label: lit ? cellText(c) : (c.qname || qname(c.iri)), lit, g: lit ? 0 : grp('?' + col), href: lit ? null : C.termHref(c.iri), ghref: lit ? null : '/graph?' + new URLSearchParams({ iri: c.iri }) });
    }
    return nodes.get(id).id;
  };
  const ix = Object.fromEntries(vars.map((v, i) => [v, i]));
  const pats = graphPatterns(text || '').filter((p) => ix[p.s] != null && ix[p.o] != null && (!p.pv || ix[p.pv] != null));
  const triple = vars.length === 3 && rows.every((row) => !row[1] || row[1].kind === 'iri');
  for (const row of rows) {
    if (pats.length) {
      for (const p of pats) {
        const a = node(row[ix[p.s]], p.s), b = node(row[ix[p.o]], p.o);
        const pc = p.pv ? row[ix[p.pv]] : null;
        if (a && b) edges.push({ s: a, t: b, label: p.lab || (pc ? (pc.qname || qname(pc.iri || '')) || cellText(pc) : '') });
      }
    } else if (triple) {
      const a = node(row[0], vars[0]), b = node(row[2], vars[2]);
      if (a && b) edges.push({ s: a, t: b, label: row[1] ? (row[1].qname || qname(row[1].iri)) : '' });
    } else {
      const a = node(row[0], vars[0]);
      for (let k = 1; k < row.length; k++) { const b = node(row[k], vars[k]); if (a && b && a !== b) edges.push({ s: a, t: b, label: '' }); }
    }
  }
  if (lits) groups.push({ label: 'Literal', c: -1 });
  return { nodes: [...nodes.values()], edges, groups };
}

function drawGraph(out, vars, rows) {
  const d = graphData(vars, rows, (activeTab() || {}).text);
  if (!d.nodes.length) { out.innerHTML = '<div class="wb-none">0 rows</div>'; return; }
  out.innerHTML = '<div class="wb-graph"></div>';
  QuadraGraph.mount(out.firstChild, d);
}

function catFilters(v) {
  const f = [];
  if (W.cat.prefix && prefixes()[W.cat.prefix]) f.push(`FILTER(STRSTARTS(STR(${v}), ${lit(prefixes()[W.cat.prefix])}))`);
  if (W.cat.q) f.push(`FILTER(CONTAINS(LCASE(STR(${v})), ${lit(expand(W.cat.q))}))`);
  return f.join(' ');
}
const OWL = 'http://www.w3.org/2002/07/owl#';
const RDFS = 'http://www.w3.org/2000/01/rdf-schema#';
function catQueries(kind) {
  const f = catFilters('?x');
  const notW3 = (v) => `FILTER(!STRSTARTS(STR(${v}), "${W3}"))`;
  if (W.cat.unused) {
    const decl = {
      classes: `{ ?x a <${OWL}Class> } UNION { ?x a <${RDFS}Class> }`,
      properties: `{ ?x a <${OWL}DatatypeProperty> }`,
      predicates: `{ ?x a <${OWL}ObjectProperty> }`,
    }[kind];
    if (!decl) return null;
    const use = kind === 'classes' ? 'FILTER NOT EXISTS { ?s a ?x }' : 'FILTER NOT EXISTS { ?s ?x ?o }';
    const core = `{ SELECT DISTINCT ?x WHERE { ${decl} ${f} } } ${use}`;
    return { list: `SELECT ?x (0 AS ?n) WHERE { ${core} } ORDER BY ?x`, count: `SELECT (COUNT(?x) AS ?n) WHERE { ${core} }` };
  }
  if (kind === 'classes') {
    const ids = `SELECT DISTINCT ?x WHERE { { ?x a <${OWL}Class> } UNION { ?x a <${RDFS}Class> } UNION { ?i a ?x ${notW3('?x')} } ${f} }`;
    return { list: `SELECT ?x (COUNT(?s) AS ?n) WHERE { { ${ids} } OPTIONAL { ?s a ?x } } GROUP BY ?x ORDER BY DESC(?n) ?x`, count: `SELECT (COUNT(?x) AS ?n) WHERE { ${ids} }` };
  }
  if (kind === 'individuals') {
    const ids = `SELECT DISTINCT ?x WHERE { ?x a ?c ${notW3('?c')} FILTER(isIRI(?x)) ${f} }`;
    return { list: `SELECT ?x (COUNT(?o) AS ?n) WHERE { { ${ids} } ?x ?p ?o } GROUP BY ?x ORDER BY DESC(?n) ?x`, count: `SELECT (COUNT(?x) AS ?n) WHERE { ${ids} }` };
  }
  const test = (kind === 'properties' ? 'isLiteral(?o)' : 'isIRI(?o)') + ` && !STRSTARTS(STR(?x), "${W3}")`;
  return { list: `SELECT ?x (COUNT(*) AS ?n) WHERE { ?s ?x ?o FILTER(${test}) ${f} } GROUP BY ?x ORDER BY DESC(?n) ?x`, count: `SELECT (COUNT(DISTINCT ?x) AS ?n) WHERE { ?s ?x ?o FILTER(${test}) ${f} }` };
}

function pickPrefix(v) {
  if (v === '') { W.cat.prefix = ''; W.cat.unused = false; } else if (v === '!unused') W.cat.unused = !W.cat.unused; else W.cat.prefix = W.cat.prefix === v ? '' : v;
  W.cat.page = 1;
  catalogRefresh();
}

function drawChips() {
  const v = W.cat.prefix ? W.cat.prefix + (W.cat.unused ? ' · Unused' : '') : W.cat.unused ? 'Unused' : 'All';
  const b = $('#wbpfx');
  $('#wbpfxv').textContent = v;
  $('#wbpfxv').classList.toggle('mono', !!W.cat.prefix);
  b.classList.toggle('on', !!(W.cat.prefix || W.cat.unused));
  b.title = v;
}

function prefixMenu(anchor) {
  if (W.menu) return closeMenu();
  const mine = Object.keys(prefixes()).filter((k) => !STD.has(k)).sort();
  const opts = [['', 'All']].concat(mine.map((k) => [k, k]), [['!unused', 'Unused']]);
  const on = (v) => (v === '' ? !W.cat.prefix && !W.cat.unused : v === '!unused' ? W.cat.unused : W.cat.prefix === v);
  const m = menu(anchor, `<div class="wb-mh2"><label class="wb-sbox sm">${SVG.search()}<input placeholder="Prefix" autocomplete="off" data-pq role="combobox" aria-controls="wbpfxl" aria-expanded="true"></label></div><div class="wb-ml" id="wbpfxl" role="listbox" aria-label="Prefix" data-pl></div>`, 'pfx');
  m.style.minWidth = Math.max(200, anchor.offsetWidth) + 'px';
  anchor.setAttribute('aria-expanded', 'true');
  const list = m.querySelector('[data-pl]'), inp = m.querySelector('[data-pq]');
  let shown = [], act = 0;
  const mark = () => {
    $$('[data-pv]', list).forEach((x, i) => { x.classList.toggle('act', i === act); x.setAttribute('aria-selected', i === act ? 'true' : 'false'); });
    const a = list.children[act];
    if (a) { a.scrollIntoView({ block: 'nearest' }); inp.setAttribute('aria-activedescendant', a.id); }
  };
  const draw = (f) => {
    shown = opts.filter(([v, l]) => !f || v === '' || l.toLowerCase().includes(f));
    if (f && shown.length > 1 && shown[0][0] === '') shown = shown.slice(1);
    list.innerHTML = shown.length ? shown.map(([v, l], i) => `<button type="button" role="option" id="wbpo${i}" data-pv="${esc(v)}" class="${on(v) ? 'on' : ''}${v === '!unused' ? ' tog' : ''}"><span class="t${v && v !== '!unused' ? ' mono' : ''}">${esc(l)}</span>${on(v) ? '<span class="ck">✓</span>' : ''}</button>`).join('') : '<div class="wb-none">0</div>';
    act = Math.max(0, shown.findIndex(([v]) => on(v)));
    if (f) act = 0;
    mark();
  };
  const close = () => { closeMenu(); anchor.setAttribute('aria-expanded', 'false'); anchor.focus(); };
  draw('');
  inp.addEventListener('input', () => draw(inp.value.trim().toLowerCase()));
  inp.addEventListener('keydown', (e) => {
    if (e.key === 'ArrowDown' || e.key === 'ArrowUp') { e.preventDefault(); if (shown.length) { act = (act + (e.key === 'ArrowDown' ? 1 : shown.length - 1)) % shown.length; mark(); } }
    else if (e.key === 'Home' || e.key === 'End') { e.preventDefault(); act = e.key === 'Home' ? 0 : shown.length - 1; mark(); }
    else if (e.key === 'Enter') { e.preventDefault(); const o = shown[act]; if (o) { close(); pickPrefix(o[0]); } }
    else if (e.key === 'Escape') { e.preventDefault(); e.stopPropagation(); close(); }
    else if (e.key === 'Tab') close();
  });
  list.addEventListener('mousemove', (e) => { const b = e.target.closest('[data-pv]'); if (b) { const i = [...list.children].indexOf(b); if (i !== act) { act = i; mark(); } } });
  list.addEventListener('click', (e) => { const b = e.target.closest('[data-pv]'); if (b) { close(); pickPrefix(b.dataset.pv); } });
  inp.focus();
}

async function catalogRefresh() {
  drawChips();
  if (W.cat.ctl) W.cat.ctl.abort();
  const ctl = new AbortController();
  W.cat.ctl = ctl;
  const sig = ctl.signal;
  const host = $('#wbcat');
  host.classList.add('loading');
  const kinds = SECTIONS.map(([k]) => k);
  try {
    const qs = Object.fromEntries(kinds.map((k) => [k, catQueries(k)]));
    const sec = W.cat.section;
    const body = { ns: (W.cat.prefix && prefixes()[W.cat.prefix]) || '', q: W.cat.q ? expand(W.cat.q) : '', unused: W.cat.unused, section: sec || '', off: sec ? (W.cat.page - 1) * CAT_PAGE : 0, size: sec ? CAT_PAGE : PEEK };
    if (W.ver) body.version = W.ver;
    const pre = await C.api('/api/query/catalog', { body, signal: sig }).catch((e) => { if (e.name === 'AbortError' || sig.aborted) throw e; return null; });
    if (sig.aborted) return;
    const fast = pre && pre.ready ? pre : null;
    host.dataset.src = fast ? 'counts' : 'sparql';
    const counts = fast ? kinds.map((k) => (qs[k] ? fast.counts[k] || 0 : 0)) : await Promise.all(kinds.map((k) => (qs[k] ? count(qs[k].count, sig) : Promise.resolve(0))));
    if (sig.aborted) return;
    const cn = Object.fromEntries(kinds.map((k, i) => [k, counts[i]]));
    $('#wbcattotal').textContent = n(counts.reduce((a, b) => a + b, 0));
    if (sec) {
      const r = fast ? { rows: fast.rows[sec] || [] } : qs[sec] ? await q(qs[sec].list, { page: W.cat.page, size: CAT_PAGE, signal: sig }) : { rows: [], total: 0 };
      if (sig.aborted) return;
      const label = SECTIONS.find(([k]) => k === sec)[1];
      host.innerHTML = `<div class="wb-sech"><button class="wb-back" data-back>‹ ${esc(label)}</button><span class="wb-ms mono">${n(cn[sec])}</span></div>${rowsHtml(sec, r.rows || []) || '<div class="wb-none">0</div>'}`;
      const pg = $('#wbcatpager');
      pg.classList.toggle('hidden', cn[sec] <= CAT_PAGE);
      pg.innerHTML = cn[sec] > CAT_PAGE ? pagerHtml(cn[sec], W.cat.page, CAT_PAGE, 'cat') : '';
    } else {
      const lists = fast ? kinds.map((k) => ({ rows: (qs[k] && fast.rows[k]) || [] })) : await Promise.all(kinds.map((k) => (qs[k] && cn[k] ? q(qs[k].list, { size: PEEK, signal: sig }) : Promise.resolve({ rows: [] }))));
      if (sig.aborted) return;
      host.innerHTML = kinds.map((k, i) => {
        const label = SECTIONS[i][1];
        if (W.cat.unused && !qs[k]) return '';
        return `<div class="wb-sec" data-sec="${k}"><div class="wb-sech"><span class="wb-sl">${esc(label)}</span><span class="wb-sr"><span class="wb-ms mono" data-count>${n(cn[k])}</span>${cn[k] > PEEK ? `<button class="wb-all" data-all="${k}">All</button>` : ''}</span></div>${rowsHtml(k, lists[i].rows || [])}</div>`;
      }).join('');
      $('#wbcatpager').classList.add('hidden');
    }
  } catch (e) {
    if (e.name === 'AbortError' || sig.aborted) return;
    host.innerHTML = `<div class="wb-err mono">${esc(e.message || String(e))}</div>`;
  } finally {
    if (W.cat.ctl === ctl) { W.cat.ctl = null; host.classList.remove('loading'); bump('catalog'); }
  }
}

function rowsHtml(kind, rows) {
  return rows.map((row) => {
    const c = row[0];
    if (!c || c.kind !== 'iri') return '';
    const cnt = row[1] ? +row[1].value : 0;
    const name = c.qname || qname(c.iri);
    const sel = W.cat.sel === kind + ' ' + c.iri ? ' sel' : '';
    return `<button class="wb-item${sel}${kind === 'individuals' ? ' mono' : ''}" data-kind="${kind}" data-item="${esc(c.iri)}" title="${esc(c.label && c.label !== name ? c.label + ' · ' + c.iri : c.iri)}">${SVG[kind]}<span class="nm">${esc(name)}</span><span class="n mono">${n(cnt)}</span></button>`;
  }).join('');
}

function catalogOpen(kind, u, el) {
  W.cat.sel = kind + ' ' + u;
  $$('#wbcat .wb-item.sel').forEach((x) => x.classList.remove('sel'));
  el.classList.add('sel');
  const name = qname(u);
  const L = `<${RDFS}label>`;
  const texts = {
    classes: [`Instances of ${name}`, `SELECT ?instance ?label\nWHERE {\n  ?instance a ${iri(u)} .\n  OPTIONAL { ?instance ${L} ?label }\n}\nORDER BY ?instance`],
    individuals: [`Facts of ${name}`, `SELECT ?predicate ?object\nWHERE {\n  ${iri(u)} ?predicate ?object .\n}\nORDER BY ?predicate`],
    properties: [`Uses of ${name}`, `SELECT ?subject ?value\nWHERE {\n  ?subject ${iri(u)} ?value .\n}\nORDER BY ?subject`],
    predicates: [`Uses of ${name}`, `SELECT ?subject ?object\nWHERE {\n  ?subject ${iri(u)} ?object .\n}\nORDER BY ?subject`],
  };
  const [nm, text] = texts[kind];
  previewTab(nm, text, undefined);
}

function openNode(u, el) {
  W.vec.sel = u;
  $$('#wbmatches .wb-match.sel').forEach((x) => { x.classList.remove('sel'); x.setAttribute('aria-selected', 'false'); });
  if (el) { el.classList.add('sel'); el.setAttribute('aria-selected', 'true'); }
  const v = iri(u);
  previewTab('Node ' + qname(u), `SELECT ?subject ?predicate ?object\nWHERE {\n  { VALUES ?subject { ${v} } ?subject ?predicate ?object }\n  UNION\n  { VALUES ?object { ${v} } ?subject ?predicate ?object }\n}\nORDER BY ?predicate ?subject ?object`, u);
}

async function vecInit() {
  drawVChips();
  W.vec.embP = C.api('/api/embeddings').then((e) => { W.vec.emb = e; return e; }, () => null);
  const e = await W.vec.embP;
  $('#wbmodel').textContent = e ? (e.on ? `${e.model} · ${e.dim}d` : 'off') : '';
  if (W.vec.text) await vecSearch();
  else { drawMatches(null); bump('vector'); }
}

function drawVChips() {
  const f = W.vec.filters;
  const chips = [];
  if (f.cls) chips.push(['cls', 'Class = ' + qname(f.cls)]);
  if (f.graph) chips.push(['graph', 'Graph = ' + ((W.graphs.find((g) => g.iri === f.graph) || {}).key || qname(f.graph))]);
  if (f.min != null) chips.push(['min', 'Score ≥ ' + Number(f.min).toFixed(2)]);
  $('#wbvchips').innerHTML = chips.map(([k, l]) => `<span class="wb-fchip">${esc(l)}<button data-unf="${k}" aria-label="Remove">×</button></span>`).join('') + '<button class="wb-fadd" data-addf>+ Filter</button>';
}

function filterMenu(anchor) {
  if (W.menu) return closeMenu();
  const m = menu(anchor, `<div class="wb-ftabs"><button data-ft="cls" class="on">Class</button><button data-ft="graph">Graph</button><button data-ft="min">Score</button></div><div class="wb-fbody" data-fb></div>`, 'filter');
  const body = m.querySelector('[data-fb]');
  const show = async (ft) => {
    m.querySelectorAll('[data-ft]').forEach((b) => b.classList.toggle('on', b.dataset.ft === ft));
    if (ft === 'min') {
      body.innerHTML = `<form class="wb-minf" data-minf><input type="number" min="0" max="1" step="0.01" value="${W.vec.filters.min != null ? W.vec.filters.min : '0.70'}" data-min aria-label="Score"><button class="wb-primary sm" type="submit">Apply</button></form>`;
      body.querySelector('[data-min]').focus();
      body.querySelector('[data-minf]').addEventListener('submit', (e) => {
        e.preventDefault();
        const v = parseFloat(body.querySelector('[data-min]').value);
        if (!(v >= 0 && v <= 1)) return;
        W.vec.filters.min = v;
        apply();
      });
      return;
    }
    if (ft === 'graph') {
      body.innerHTML = `<div class="wb-ml">${W.graphs.map((g) => `<button data-pick="${esc(g.iri)}"><span class="t">${esc(g.label || g.key)}</span><span class="wb-ms mono">${n(g.triples || 0)}</span></button>`).join('')}</div>`;
      body.querySelectorAll('[data-pick]').forEach((b) => b.addEventListener('click', () => { W.vec.filters.graph = b.dataset.pick; apply(); }));
      return;
    }
    body.innerHTML = `<label class="wb-sbox sm">${SVG.search()}<input placeholder="Search classes" data-cq></label><div class="wb-ml" data-cl></div>`;
    const list = body.querySelector('[data-cl]');
    let ctl = null;
    const draw = async (s) => {
      if (ctl) ctl.abort();
      ctl = new AbortController();
      const f = s ? `FILTER(CONTAINS(LCASE(STR(?x)), ${lit(expand(s))}))` : '';
      try {
        const r = await q(`SELECT ?x (COUNT(?s) AS ?n) WHERE { ?s a ?x FILTER(!STRSTARTS(STR(?x), "${W3}")) ${f} } GROUP BY ?x ORDER BY DESC(?n) ?x`, { size: 50, signal: ctl.signal });
        list.innerHTML = (r.rows || []).map((row) => `<button data-pick="${esc(row[0].iri)}"><span class="t mono">${esc(row[0].qname || qname(row[0].iri))}</span><span class="wb-ms mono">${n(+row[1].value)}</span></button>`).join('') || '<div class="wb-none">0</div>';
        list.querySelectorAll('[data-pick]').forEach((b) => b.addEventListener('click', () => { W.vec.filters.cls = b.dataset.pick; apply(); }));
      } catch (e) { if (e.name !== 'AbortError') list.innerHTML = `<div class="wb-err mono">${esc(e.message)}</div>`; }
      m.dataset.seq = String((+m.dataset.seq || 0) + 1);
    };
    body.querySelector('[data-cq]').addEventListener('input', (e) => draw(e.target.value.trim()));
    body.querySelector('[data-cq]').focus();
    draw('');
  };
  const apply = () => { closeMenu(); W.vec.page = 1; save(); drawVChips(); vecSearch(); };
  m.addEventListener('click', (e) => { e.stopPropagation(); const b = e.target.closest('[data-ft]'); if (b) show(b.dataset.ft); });
  show('cls');
}

function vecQuery() {
  const f = W.vec.filters;
  const pat = f.graph ? `GRAPH ${iri(f.graph)} { ?node a ?class }` : '?node a ?class';
  const cls = f.cls ? `\n  FILTER(?class = ${iri(f.cls)})` : '';
  const min = f.min != null ? ` && ?score >= ${Number(f.min)}` : '';
  const knn = W.vec.asc ? '' : `?node quadra:knn (${lit(W.vec.text)} ${VKNN}) .\n  `;
  const ch = W.vec.emb && W.vec.emb.chunks;
  const snip = ch ? `\n  BIND(quadra:snippet(?node, ${lit(W.vec.text)}) AS ?passage)` : '';
  return `PREFIX quadra: <urn:quadra:>\nSELECT DISTINCT ?node ?score${ch ? ' ?passage' : ''}\nWHERE {\n  ${knn}${pat} .${cls}\n  BIND(quadra:similar(?node, ${lit(W.vec.text)}) AS ?score)${snip}\n  FILTER(BOUND(?score)${min})\n}\nORDER BY ${W.vec.asc ? 'ASC' : 'DESC'}(?score) ?node`;
}

function vecBusy(ctl, id) {
  vecIdle();
  const row = $('#wbvbusy');
  const stop = ticker(() => {
    $('#wbvbox').classList.add('busy');
    $('#wbmatches').setAttribute('aria-busy', 'true');
    row.innerHTML = `${SVG.spin}<b>Searching</b><span class="el mono">0.0 s</span><button class="wb-link sm" type="button" data-vcancel>Cancel</button>`;
    row.classList.remove('hidden');
    row.querySelector('[data-vcancel]').addEventListener('click', () => {
      ctl.abort();
      C.api('/api/query/cancel', { body: { run: id } }).catch(() => {});
      $('#wbvcount').textContent = 'Cancelled';
    });
  }, (t) => { const el = row.querySelector('.el'); if (el) el.textContent = t; });
  W.vec.busy = stop;
}
function vecIdle() {
  if (W.vec.busy) { W.vec.busy(); W.vec.busy = null; }
  const row = $('#wbvbusy');
  row.classList.add('hidden');
  row.innerHTML = '';
  $('#wbvbox').classList.remove('busy');
  $('#wbmatches').removeAttribute('aria-busy');
}

async function vecSearch() {
  $('#wbvsort').textContent = 'Score ' + (W.vec.asc ? '↑' : '↓');
  if (W.vec.ctl) W.vec.ctl.abort();
  if (!W.vec.text) { vecIdle(); $('#wbmatches').classList.remove('loading'); drawMatches(null); bump('vector'); return; }
  const ctl = new AbortController();
  const id = uid();
  W.vec.ctl = ctl;
  $('#wbmatches').classList.add('loading');
  vecBusy(ctl, id);
  try {
    const emb = W.vec.emb || (W.vec.embP && await W.vec.embP);
    if (ctl.signal.aborted) return;
    const r = emb && !emb.on ? { rows: [], total: 0 } : await q(vecQuery(), { page: W.vec.page, size: VPAGE, run: id, signal: ctl.signal });
    if (ctl.signal.aborted) return;
    drawMatches(r);
  } catch (e) {
    if (e.name === 'AbortError' || ctl.signal.aborted) return;
    $('#wbmatches').innerHTML = `<div class="wb-err mono">${esc(e.message || String(e))}</div>`;
    $('#wbvcount').textContent = '';
  } finally {
    if (W.vec.ctl === ctl) { W.vec.ctl = null; vecIdle(); $('#wbmatches').classList.remove('loading'); bump('vector'); }
  }
}

function drawMatches(r) {
  const host = $('#wbmatches');
  const pg = $('#wbvpager');
  if (!r) {
    host.innerHTML = '';
    $('#wbvcount').textContent = '';
    pg.innerHTML = '';
    pg.classList.add('hidden');
    return;
  }
  W.vec.total = r.total;
  $('#wbvcount').textContent = n(r.total);
  const top = W.vec.page === 1 && !W.vec.asc;
  host.innerHTML = (r.rows || []).map((row, i) => {
    const c = row[0];
    const s = row[1] ? +row[1].value : 0;
    const name = c.qname || qname(c.iri);
    const on = W.vec.sel === c.iri;
    return `<div class="wb-match${top && i === 0 ? ' first' : ''}${on ? ' sel' : ''}" data-m="${esc(c.iri)}" tabindex="0" role="option" aria-selected="${on}"><div class="l1"><a class="nm mono" href="${esc(C.termHref(c.iri))}" data-nav title="${esc(c.iri)}">${esc(name)}</a><span class="sc mono">${s.toFixed(2)}</span></div>${c.label && c.label !== name ? `<div class="l2">${esc(c.label)}</div>` : ''}${row[2] && row[2].value ? `<div class="l3">${esc(row[2].value)}</div>` : ''}</div>`;
  }).join('') || '<div class="wb-none">0 matches</div>';
  pg.classList.remove('hidden');
  const pages = Math.max(1, Math.ceil(r.total / VPAGE));
  const a = r.total ? (W.vec.page - 1) * VPAGE + 1 : 0;
  pg.innerHTML = `<span class="wb-range mono" data-range>${a ? n(a) + '–' + n(Math.min(r.total, W.vec.page * VPAGE)) : 0} of ${n(r.total)}</span><span class="wb-pages"><button class="wb-link sm" data-openq>Open as query</button><button class="wb-pg step" data-pg="${W.vec.page - 1}" ${W.vec.page <= 1 ? 'disabled' : ''} aria-label="Previous page">‹</button><button class="wb-pg step" data-pg="${W.vec.page + 1}" ${W.vec.page >= pages ? 'disabled' : ''} aria-label="Next page">›</button></span>`;
}

async function drawIndexes() {
  const host = $('#wbvindexes');
  let e = W.vec.emb;
  try { e = await C.api('/api/embeddings'); W.vec.emb = e; } catch (err) { host.innerHTML = `<div class="wb-err mono">${esc(err.message)}</div>`; bump('vector'); return; }
  const models = e.models || [];
  host.innerHTML = `<div class="wb-idx">
    <div class="wb-kv"><span>Function</span><span class="mono">${esc(e.function || '')}</span></div>
    <div class="wb-kv"><span>Nearest neighbours</span><span class="mono">${esc(e.knn || '')}</span></div>
    <div class="wb-kv"><span>Terms</span><span class="mono">${n(e.terms || 0)}</span></div>
    <div class="wb-kv"><span>Status</span><span class="mono">${e.on ? 'on' : 'off'}${e.error ? ' · ' + esc(e.error) : ''}</span></div>
    <div class="wb-sech"><span class="wb-sl">Models</span><span class="wb-ms mono">${n(models.length)}</span></div>
    ${models.map((m) => `<div class="wb-item static"><span class="nm mono">${esc(m.model)}</span><span class="wb-ms mono">${n(m.dim)}d</span><span class="n mono">${n(m.vectors)}</span></div>`).join('')}
  </div>`;
  bump('vector');
}

window.QuadraWorkbench = { mount, get state() { return W; } };
})();
