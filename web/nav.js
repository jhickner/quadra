(() => {
const esc = (s) => String(s ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
const n = (x) => (x ?? 0).toLocaleString('en-US');
const st = (c) => `fill="none" style="stroke:${c}" stroke-width="1.4" stroke-linecap="round" stroke-linejoin="round"`;
const IC = {
  logo: '<svg width="24" height="24" viewBox="0 0 24 24" aria-hidden="true"><rect x="2" y="2" width="9" height="9" rx="2" style="fill:var(--accent)"/><rect x="13" y="2" width="9" height="9" rx="2" fill="none" style="stroke:var(--accent)" stroke-width="2"/><rect x="2" y="13" width="9" height="9" rx="2" fill="none" style="stroke:var(--accent)" stroke-width="2"/><rect x="13" y="13" width="9" height="9" rx="2" style="fill:var(--accent)"/></svg>',
  workbench: (c) => `<svg width="20" height="20" viewBox="0 0 16 16" aria-hidden="true"><rect x="2" y="2" width="5" height="5" rx="1" ${st(c)}/><rect x="9" y="2" width="5" height="5" rx="1" ${st(c)}/><rect x="2" y="9" width="5" height="5" rx="1" ${st(c)}/><rect x="9" y="9" width="5" height="5" rx="1" ${st(c)}/></svg>`,
  graph: (c) => `<svg width="20" height="20" viewBox="0 0 16 16" aria-hidden="true"><circle cx="4" cy="4" r="2" ${st(c)}/><circle cx="12" cy="5" r="2" ${st(c)}/><circle cx="7" cy="12.5" r="2" ${st(c)}/><path d="M6 4.3l4 .5M5 5.8l1.3 4.8M10.8 6.7l-2.6 4.2" ${st(c)}/></svg>`,
  terms: (c) => `<svg width="20" height="20" viewBox="0 0 16 16" aria-hidden="true"><circle cx="7" cy="7" r="4.5" ${st(c)}/><path d="M10.5 10.5L14 14" ${st(c)}/></svg>`,
  review: (c) => `<svg width="20" height="20" viewBox="0 0 16 16" aria-hidden="true"><rect x="2" y="2" width="12" height="12" rx="2.5" ${st(c)}/><path d="M5 8.2l2 2 4-4.4" ${st(c)}/></svg>`,
  history: (c) => `<svg width="20" height="20" viewBox="0 0 16 16" aria-hidden="true"><circle cx="8" cy="8" r="6" ${st(c)}/><path d="M8 4.8V8l2.2 1.6" ${st(c)}/></svg>`,
  admin: (c) => `<svg width="20" height="20" viewBox="0 0 16 16" aria-hidden="true"><circle cx="8" cy="8" r="2.2" ${st(c)}/><path d="M8 1.5v2M8 12.5v2M1.5 8h2M12.5 8h2M3.4 3.4l1.4 1.4M11.2 11.2l1.4 1.4M3.4 12.6l1.4-1.4M11.2 4.8l1.4-1.4" ${st(c)}/></svg>`,
  more: (c) => `<svg width="20" height="20" viewBox="0 0 16 16" aria-hidden="true"><circle cx="3.5" cy="8" r="1.3" style="fill:${c}"/><circle cx="8" cy="8" r="1.3" style="fill:${c}"/><circle cx="12.5" cy="8" r="1.3" style="fill:${c}"/></svg>`,
  lock: '<svg width="14" height="14" viewBox="0 0 16 16" aria-hidden="true"><rect x="3" y="7" width="10" height="7" rx="1.5" fill="none" stroke="currentColor" stroke-width="1.6"/><path d="M5.5 7V5a2.5 2.5 0 0 1 5 0" fill="none" stroke="currentColor" stroke-width="1.6"/></svg>',
  sun: '<svg width="16" height="16" viewBox="0 0 16 16" aria-hidden="true"><circle cx="8" cy="8" r="3" fill="none" stroke="currentColor" stroke-width="1.5"/><path d="M8 1.5v1.5M8 13v1.5M1.5 8H3M13 8h1.5M3.4 3.4l1 1M11.6 11.6l1 1M3.4 12.6l1-1M11.6 4.4l1-1" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round"/></svg>',
  moon: '<svg width="16" height="16" viewBox="0 0 16 16" aria-hidden="true"><path d="M13.5 9.6A5.6 5.6 0 0 1 6.4 2.5A5.6 5.6 0 1 0 13.5 9.6Z" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linejoin="round"/></svg>',
};

const RAIL = [['workbench', 'Workbench', '/'], ['graph', 'Graph', '/graph'], ['terms', 'Terms', '/search'], ['review', 'Review', '/approvals'], ['history', 'History', '/versions'], ['admin', 'Admin', '/rules']];
const SECT = {
  review: [['approvals', 'Approvals', '/approvals'], ['changesets', 'Change sets', '/changesets'], ['workspaces', 'Workspaces', '/workspaces'], ['promotions', 'Promotions', '/promotions']],
  history: [['versions', 'Versions', '/versions'], ['audit', 'Audit', '/audit'], ['deprecations', 'Deprecations', '/deprecations']],
  admin: [['rules', 'Approval rules', '/rules'], ['access', 'Access', '/settings/access', 1], ['users', 'Users', '/settings/users', 1], ['roles', 'Roles', '/settings/roles', 1]],
};
const TABS = ['workbench', 'graph', 'terms', 'review'];
const R = { ctx: null, root: null, at: null, extra: {} };

function where(path) {
  const seg = path.split('/')[1] || '';
  if (!seg || seg === 'query') return { rail: 'workbench', item: null };
  if (seg === 'graph') return { rail: 'graph', item: null };
  if (seg === 'search' || seg === 'term') return { rail: 'terms', item: null };
  if (seg === 'settings') return { rail: 'admin', item: path.split('/')[2] || 'access' };
  if (seg === 'account') return { rail: null, item: null };
  for (const [k, items] of Object.entries(SECT)) if (items.some(([i]) => i === seg)) return { rail: k, item: seg };
  return { rail: null, item: null };
}

function items(rail) {
  const admin = R.ctx.me && R.ctx.me.admin;
  return (SECT[rail] || []).filter((x) => !x[3] || admin);
}

function count(k) {
  const c = R.ctx.counts || {};
  if (k in R.extra) return R.extra[k];
  const v = { changesets: c.changesets, workspaces: c.workspaces, promotions: c.promotions, deprecations: c.deprecations, rules: c.rules }[k];
  if (v == null) return '';
  return n(v) + (c[k + '_capped'] ? '+' : '');
}

function pill(v, cls) { return v ? `<span class="${cls}">${n(v)}</span>` : ''; }
function title(at) {
  const it = at.item && (SECT[at.rail] || []).find(([k]) => k === at.item);
  if (it) return it[1];
  const r = RAIL.find(([k]) => k === at.rail);
  return r ? r[1] : location.pathname === '/account' ? 'Account' : '';
}

function railItem([k, l, h], at, tab) {
  const on = at.rail === k;
  const c = on ? 'var(--accent)' : 'var(--muted)';
  const need = k === 'review' ? (R.ctx.counts || {}).needs_me : 0;
  return `<a class="${tab ? 'qr-tab' : 'qr-it'}${on ? ' on' : ''}" href="${h}" data-nav data-rail="${k}"${on ? ' aria-current="page"' : ''}>${IC[k](c)}<span class="qr-l">${l}</span>${pill(need, 'qr-badge')}</a>`;
}

function who() {
  const C = R.ctx;
  const me = C.me || {};
  const ini = (me.name || '?').split(/[\s.\-_]+/).filter(Boolean).slice(0, 2).map((w) => w[0].toUpperCase()).join('');
  if (C.auth === 'users' || (C.inst.dev && C.inst.dev.logins > 1)) return `<button class="qr-me" id="me" type="button" data-acct aria-label="${esc(me.name || 'Account')}" title="${esc(me.name || '')}"><span class="qr-av">${esc(ini)}</span></button>`;
  return me.admin ? `<a class="qr-lock" href="/settings/access" data-nav data-nosign aria-label="No sign-in" title="No sign-in">${IC.lock}</a>` : `<span class="qr-lock" data-nosign aria-label="No sign-in" title="No sign-in">${IC.lock}</span>`;
}

function themeIcon() { return R.ctx.theme() === 'dark' ? IC.sun : IC.moon; }

function sect(at) {
  const list = items(at.rail);
  if (!list.length) return '';
  return `<aside class="qr-sect" aria-label="${esc(title({ rail: at.rail }))}"><div class="qr-sh">${esc(title({ rail: at.rail }))}</div>${list.map(([k, l, h]) => {
    const on = at.item === k;
    const v = k === 'approvals' ? pill((R.ctx.counts || {}).needs_me, 'qr-pill') : `<span class="qr-n mono">${esc(count(k))}</span>`;
    return `<a class="qr-si${on ? ' on' : ''}" href="${h}" data-nav data-sect="${k}"${on ? ' aria-current="page"' : ''}><span class="qr-st">${l}</span>${v}</a>`;
  }).join('')}</aside>`;
}

function draw() {
  const at = R.at;
  const root = R.root;
  root.querySelector('.qr-rail').innerHTML = `<a class="qr-logo" href="/" data-nav aria-label="Workbench">${IC.logo}</a>
    ${RAIL.map((x) => railItem(x, at)).join('')}
    <div class="qr-foot">${who()}<button class="qr-theme" id="qrtheme" type="button" aria-label="Theme">${themeIcon()}</button></div>`;
  const s = root.querySelector('.qr-sectw');
  const sh = sect(at);
  s.innerHTML = sh ? sh + window.QuadraSplit.html('nav', 'l', 160, 400, 'Resize navigation') : '';
  root.classList.toggle('has-sect', !!s.firstChild);
  const on = s.querySelector('.qr-si.on'), sc = s.querySelector('.qr-sect');
  if (on && sc && sc.scrollWidth > sc.clientWidth) sc.scrollLeft += on.getBoundingClientRect().left - sc.getBoundingClientRect().left - (sc.clientWidth - on.offsetWidth) / 2;
  const more = !TABS.includes(at.rail);
  root.querySelector('.qr-tabs').innerHTML = RAIL.filter(([k]) => TABS.includes(k)).map((x) => railItem(x, at, true)).join('')
    + `<button class="qr-tab${more && at.rail ? ' on' : ''}" type="button" data-qrmore>${IC.more(more && at.rail ? 'var(--accent)' : 'var(--muted)')}<span class="qr-l">More</span></button>`;
  root.dataset.rail = at.rail || '';
  bind();
}

function bind() {
  const root = R.root;
  root.querySelector('#qrtheme').addEventListener('click', () => R.ctx.toggleTheme());
  const me = root.querySelector('.qr-rail [data-acct]');
  if (me) me.addEventListener('click', (e) => { e.stopPropagation(); account(me); });
  root.querySelector('[data-qrmore]').addEventListener('click', moreSheet);
}

function account(anchor) {
  const C = R.ctx;
  if (C.auth === 'users' && window.QuadraAuth && !(C.inst.dev && C.inst.dev.logins > 1)) return window.QuadraAuth.acctMenu(anchor);
  return C.personMenu(anchor);
}

function closeSheet() { const s = document.querySelector('.qr-sheet-bg'); if (s) s.remove(); }

function moreSheet() {
  if (document.querySelector('.qr-sheet-bg')) return closeSheet();
  const C = R.ctx;
  const at = R.at;
  const grp = (k) => `<div class="qr-mh">${esc(title({ rail: k }))}</div>${items(k).map(([i, l, h]) => `<a class="qr-mi${at.item === i ? ' on' : ''}" href="${h}" data-nav><span>${l}</span><span class="qr-n mono">${esc(count(i))}</span></a>`).join('')}`;
  const users = C.auth === 'users' && !(C.inst.dev && C.inst.dev.logins > 1);
  const acct = users ? `<a class="qr-mi" href="/account" data-nav><span>My account</span><span class="qr-n">${esc((C.me || {}).name || '')}</span></a><button class="qr-mi" type="button" data-out><span>Sign out</span></button>`
    : C.inst.dev && C.inst.dev.logins > 1 ? `<button class="qr-mi" type="button" data-person><span>Switch person</span><span class="qr-n">${esc((C.me || {}).name || '')}</span></button>` : '';
  const bg = document.createElement('div');
  bg.className = 'qr-sheet-bg';
  bg.innerHTML = `<div class="qr-sheet" role="dialog" aria-label="More">${grp('history')}${grp('admin')}<div class="qr-msep"></div>
    <button class="qr-mi" type="button" data-qtheme>${themeIcon()}<span>${C.theme() === 'dark' ? 'Light mode' : 'Dark mode'}</span></button>
    ${users || (C.inst.dev && C.inst.dev.logins > 1) ? acct : `<div class="qr-mi qr-ns" data-nosign>${IC.lock}<span>No sign-in</span></div>`}</div>`;
  document.body.appendChild(bg);
  bg.addEventListener('click', async (e) => {
    if (e.target === bg || e.target.closest('a')) { closeSheet(); return; }
    if (e.target.closest('[data-qtheme]')) { closeSheet(); C.toggleTheme(); return; }
    if (e.target.closest('[data-out]')) { closeSheet(); if (window.QuadraAuth) await window.QuadraAuth.signOut(); return; }
    const p = e.target.closest('[data-person]');
    if (p) { e.stopPropagation(); closeSheet(); C.personMenu(document.querySelector('.qr-tabs [data-qrmore]')); }
  });
  C.ready('more');
}

function frame(app, ctx, path) {
  R.ctx = ctx;
  closeSheet();
  if (!app.querySelector(':scope > .qr')) {
    app.innerHTML = '<div class="qr"><nav class="qr-rail" aria-label="Main"></nav><div class="qr-sectw"></div><div class="qr-page" id="qpage"></div><nav class="qr-tabs" aria-label="Main"></nav></div>';
    R.root = app.querySelector('.qr');
    R.extra = {};
  }
  R.at = where(path);
  draw();
  return R.root.querySelector('#qpage');
}

function counts(extra) {
  Object.assign(R.extra, extra);
  if (R.root && document.body.contains(R.root)) draw();
}
function refresh() { if (R.root && document.body.contains(R.root)) draw(); }

document.addEventListener('keydown', (e) => { if (e.key === 'Escape') closeSheet(); });
window.QuadraRail = { frame, counts, refresh, title: () => title(R.at || {}), icons: IC };
})();
