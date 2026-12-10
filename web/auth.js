(() => {
let C = null;
const A = { el: null, info: null, roles: null, menu: null, drawer: null, users: null, dirty: null };

const $ = (s, el) => (el || A.el || document).querySelector(s);
const $$ = (s, el) => [...(el || A.el || document).querySelectorAll(s)];
const esc = (s) => C.esc(s);
const n = (x) => C.n(x);
const enc = encodeURIComponent;

const SVG = {
  logo: '<svg width="24" height="24" viewBox="0 0 24 24" aria-hidden="true"><rect x="2" y="2" width="9" height="9" rx="2" style="fill:var(--accent)"/><rect x="13" y="2" width="9" height="9" rx="2" fill="none" style="stroke:var(--accent)" stroke-width="2"/><rect x="2" y="13" width="9" height="9" rx="2" fill="none" style="stroke:var(--accent)" stroke-width="2"/><rect x="13" y="13" width="9" height="9" rx="2" style="fill:var(--accent)"/></svg>',
  lock: '<svg width="12" height="12" viewBox="0 0 12 12" aria-hidden="true"><rect x="2.5" y="5.5" width="7" height="5" rx="1.2" fill="none" stroke="currentColor" stroke-width="1.2"/><path d="M4 5.5V4a2 2 0 0 1 4 0" fill="none" stroke="currentColor" stroke-width="1.2" stroke-linecap="round"/></svg>',
  chev: '<svg width="12" height="12" viewBox="0 0 12 12" aria-hidden="true"><path d="M3 4.5L6 7.5L9 4.5" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round"/></svg>',
  back: '<svg width="14" height="14" viewBox="0 0 14 14" aria-hidden="true"><path d="M8.5 3L4.5 7L8.5 11" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round" stroke-linejoin="round"/></svg>',
  x: '<svg width="14" height="14" viewBox="0 0 14 14" aria-hidden="true"><path d="M3.5 3.5L10.5 10.5M10.5 3.5L3.5 10.5" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round"/></svg>',
  search: '<svg width="14" height="14" viewBox="0 0 14 14" aria-hidden="true"><circle cx="6" cy="6" r="4.2" fill="none" stroke="currentColor" stroke-width="1.4"/><path d="M9.2 9.2L12 12" fill="none" stroke="currentColor" stroke-width="1.4" stroke-linecap="round"/></svg>',
  eye: '<svg width="16" height="16" viewBox="0 0 16 16" aria-hidden="true"><path d="M1.5 8C3 5 5.3 3.5 8 3.5S13 5 14.5 8C13 11 10.7 12.5 8 12.5S3 11 1.5 8Z" fill="none" stroke="currentColor" stroke-width="1.3"/><circle cx="8" cy="8" r="2" fill="none" stroke="currentColor" stroke-width="1.3"/></svg>',
  alert: '<svg width="16" height="16" viewBox="0 0 16 16" aria-hidden="true"><circle cx="8" cy="8" r="6.2" fill="none" stroke="currentColor" stroke-width="1.4"/><path d="M8 4.8V8.6" stroke="currentColor" stroke-width="1.5" stroke-linecap="round"/><circle cx="8" cy="11" r=".9" fill="currentColor"/></svg>',
  warn: '<svg width="14" height="14" viewBox="0 0 14 14" aria-hidden="true"><path d="M7 1.8L12.8 12H1.2Z" fill="none" stroke="currentColor" stroke-width="1.3" stroke-linejoin="round"/><path d="M7 5.5V8.3" stroke="currentColor" stroke-width="1.3" stroke-linecap="round"/><circle cx="7" cy="10.2" r=".75" fill="currentColor"/></svg>',
  plus: '<svg width="14" height="14" viewBox="0 0 14 14" aria-hidden="true"><path d="M7 2.5V11.5M2.5 7H11.5" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round"/></svg>',
  menu: '<svg width="16" height="16" viewBox="0 0 16 16" aria-hidden="true"><path d="M2.5 4.5H13.5M2.5 8H13.5M2.5 11.5H13.5" fill="none" stroke="currentColor" stroke-width="1.5" stroke-linecap="round"/></svg>',
  spin: '<span class="au-spin" aria-hidden="true"></span>',
};

function initials(name) { return (name || '?').split(/[\s.\-_]+/).filter(Boolean).slice(0, 2).map((w) => w[0].toUpperCase()).join(''); }
function nowMs() { return C.now ? C.now.getTime() : Date.now(); }
function ago(iso) {
  if (!iso) return '—';
  const s = Math.max(0, (nowMs() - new Date(iso).getTime()) / 1000);
  if (s < 60) return 'now';
  if (s < 3600) return Math.floor(s / 60) + 'm';
  if (s < 86400) return Math.floor(s / 3600) + 'h';
  if (s < 86400 * 30) return Math.floor(s / 86400) + 'd';
  return day(iso);
}
function agoLong(iso) {
  if (!iso) return '—';
  const s = Math.max(0, (nowMs() - new Date(iso).getTime()) / 1000);
  if (s < 60) return 'now';
  if (s < 3600) return Math.floor(s / 60) + ' min ago';
  if (s < 86400) return Math.floor(s / 3600) + ' h ago';
  if (s < 86400 * 2) return 'Yesterday';
  return day(iso);
}
function day(iso) {
  if (!iso) return '—';
  const d = new Date(iso);
  const y = new Date(nowMs()).getUTCFullYear();
  return d.toLocaleDateString('en-US', { month: 'short', day: 'numeric', year: d.getUTCFullYear() === y ? undefined : 'numeric', timeZone: 'UTC' });
}
function mins(iso) {
  const m = Math.max(1, Math.ceil((new Date(iso).getTime() - nowMs()) / 60000));
  return m >= 120 ? Math.round(m / 60) + ' h' : m + ' min';
}
function uaLabel(ua) {
  if (!ua) return 'Unknown client';
  const b = /Edg\//.test(ua) ? 'Edge' : /Firefox\//.test(ua) ? 'Firefox' : /Chrome\//.test(ua) ? 'Chrome' : /Safari\//.test(ua) ? 'Safari' : /curl\//.test(ua) ? 'curl' : ua.split(/[\s/]/)[0];
  const o = /iPhone|iPad/.test(ua) ? 'iOS' : /Android/.test(ua) ? 'Android' : /Mac OS X|Macintosh/.test(ua) ? 'macOS' : /Windows/.test(ua) ? 'Windows' : /Linux/.test(ua) ? 'Linux' : '';
  return o ? `${b} · ${o}` : b;
}
function cap(s) { s = String(s || ''); return s ? s[0].toUpperCase() + s.slice(1) : s; }
function errText(e) { return e.status === 0 ? 'Server unreachable' : cap(e.message); }
function setErr(el, msg) { if (el) { el.textContent = msg || ''; el.classList.toggle('hidden', !msg); } }
function ready(name) { C.ready(name); }
function api(path, opts) { return C.api(path, opts || {}); }

function stateOf(u) { return u.disabled ? 'disabled' : u.locked ? 'locked' : u.has_password === false && u.kind === 'human' && !u.last_login ? 'invited' : 'active'; }
const STATE_LABEL = { active: 'Active', locked: 'Locked', disabled: 'Disabled', invited: 'No password' };
function stateHtml(u) { const s = stateOf(u); return `<span class="au-state ${s}"><i></i>${STATE_LABEL[s]}</span>`; }
function roleChips(rs) { return (rs || []).map((r) => `<span class="au-role${r === 'admin' ? ' admin' : ''}">${esc(r)}</span>`).join(''); }

async function authInfo(force) {
  if (!A.info || force) A.info = await api('/api/auth', { noLogin: true });
  return A.info;
}
async function rolesList(force) {
  if (!A.roles || force) {
    const r = await api('/api/roles');
    const rs = r.roles || [];
    rs.sort((a, b) => (a.id === 'admin' ? -1 : b.id === 'admin' ? 1 : 0));
    A.roles = rs;
  }
  return A.roles;
}

function closeMenu() { if (A.menu) { A.menu.remove(); A.menu = null; } }
document.addEventListener('click', (e) => { if (A.menu && !A.menu.contains(e.target) && !e.target.closest('[data-acct]')) closeMenu(); });
document.addEventListener('keydown', (e) => {
  if (e.key !== 'Escape') return;
  if (A.menu) { closeMenu(); return; }
  const d = document.querySelector('.au-dialog-wrap');
  if (d) { d.remove(); return; }
  if (A.drawer && A.closeDrawer) A.closeDrawer();
});

function acctMenu(anchor) {
  closeMenu();
  const me = C.me;
  const m = document.createElement('div');
  m.className = 'au-menu';
  m.setAttribute('role', 'menu');
  m.innerHTML = `<div class="au-menu-who"><b>${esc(me.name)}</b><span class="mono">${esc((me.roles || []).join(' · '))}</span></div>
    <a href="/account" data-nav role="menuitem">My account</a>
    <a href="/account?s=tokens" data-nav role="menuitem">My API tokens</a>
    ${me.admin ? '<a href="/settings/users" data-nav role="menuitem">Settings</a>' : ''}
    <div class="au-menu-sep"></div>
    <button type="button" data-signout role="menuitem">Sign out</button>`;
  document.body.appendChild(m);
  const r = anchor.getBoundingClientRect();
  if (r.left < innerWidth / 2 && r.top > innerHeight / 2) { m.style.left = r.right + 8 + 'px'; m.style.bottom = Math.max(8, innerHeight - r.bottom) + 'px'; }
  else { m.style.top = r.bottom + 6 + 'px'; m.style.right = Math.max(8, innerWidth - r.right) + 'px'; }
  A.menu = m;
  m.addEventListener('click', async (e) => {
    if (e.target.closest('a')) { closeMenu(); return; }
    if (e.target.closest('[data-signout]')) { closeMenu(); await signOut(); }
  });
  ready('acct-menu');
}
async function signOut() {
  try { await api('/api/logout', { body: {}, noLogin: true }); } catch (_) {}
  A.info = null;
  history.pushState({}, '', '/');
  C.signedOut();
}

function topbar() {
  const inst = C.inst || {};
  return `<header class="au-top">
    <div class="au-tl">
      <h1 class="au-title">${SVG.logo}<span>${esc(window.QuadraRail ? window.QuadraRail.title() : '')}</span></h1>
      <span class="au-ds"><i></i><span class="mono">${esc(inst.server || inst.id || inst.name || '')}</span><span class="mono at">@ v${esc(C.head)}</span></span>
    </div>
  </header>`;
}

function pagerHtml(total, page, size) {
  const pages = Math.max(1, Math.ceil(total / size));
  const a = total ? (page - 1) * size + 1 : 0;
  const b = Math.min(total, page * size);
  const nums = [];
  if (pages <= 7) for (let i = 1; i <= pages; i++) nums.push(i);
  else {
    nums.push(1);
    const lo = Math.max(2, Math.min(page - 1, pages - 4));
    const hi = Math.min(pages - 1, Math.max(page + 1, 5));
    if (lo > 2) nums.push('…');
    for (let i = lo; i <= hi; i++) nums.push(i);
    if (hi < pages - 1) nums.push('…');
    nums.push(pages);
  }
  return `<span class="au-range mono" data-range>${a ? n(a) + '–' + n(b) : 0} of ${n(total)}</span>
    <span class="au-pages">
      <button class="au-pg step" type="button" data-pg="${page - 1}" ${page <= 1 ? 'disabled' : ''}>Prev</button>
      ${nums.map((p) => p === '…' ? '<span class="au-ell">…</span>' : `<button class="au-pg${p === page ? ' on' : ''}" type="button" data-pg="${p}">${n(p)}</button>`).join('')}
      <button class="au-pg step" type="button" data-pg="${page + 1}" ${page >= pages ? 'disabled' : ''}>Next</button>
    </span>`;
}

function pwField(id, label, ac, extra) {
  return `<div class="au-fld"><label for="${id}">${label}</label><div class="au-pw"><input id="${id}" name="${id}" type="password" autocomplete="${ac}" ${extra || ''}><button type="button" class="au-eye" data-eye="${id}" aria-label="Show password">${SVG.eye}</button></div></div>`;
}
function textField(id, label, ac, val, extra) {
  return `<div class="au-fld"><label for="${id}">${label}</label><input id="${id}" name="${id}" type="text" autocomplete="${ac}" value="${esc(val || '')}" ${extra || ''}></div>`;
}
function bindEyes(root) {
  $$('[data-eye]', root).forEach((b) => b.addEventListener('click', () => {
    const i = root.querySelector('#' + b.dataset.eye);
    i.type = i.type === 'password' ? 'text' : 'password';
    b.classList.toggle('on', i.type === 'text');
  }));
}

async function signIn(app, ctx, msg) {
  C = ctx;
  closeMenu();
  let info;
  try { info = await authInfo(true); } catch (e) {
    app.innerHTML = `<div class="au-login login"><div class="au-login-head">${SVG.logo}<h1>Sign in</h1></div><div class="au-card"><div class="au-alert err" data-autherr>${SVG.alert}<span>${esc(errText(e))}</span></div><button class="au-btn primary wide" type="button" data-retry>Retry</button></div></div>`;
    app.querySelector('[data-retry]').addEventListener('click', () => signIn(app, ctx));
    ready('login');
    return;
  }
  if (info.mode === 'none') {
    app.innerHTML = `<div class="au-login login"><div class="au-login-head">${SVG.logo}<h1>Quadra</h1></div><div class="au-card"><div class="au-alert err" data-autherr>${SVG.alert}<span>Request refused with sign-in off</span></div><button class="au-btn primary wide" type="button" data-retry>Retry</button></div></div>`;
    app.querySelector('[data-retry]').addEventListener('click', () => C.boot());
    ready('login');
    return;
  }
  const setup = !!info.setup;
  let fx = [];
  if (!setup && info.fixture_logins) { try { fx = await api('/api/login/fixtures', { noLogin: true }); } catch (_) { fx = []; } }
  const inst = info.instance || C.inst || {};
  const host = location.host;
  const fields = setup
    ? textField('ln', 'Name', 'name') + textField('lu', 'Username', 'username', '', 'autocapitalize="off" spellcheck="false"') + pwField('lp', 'Password', 'new-password') + pwField('lp2', 'Confirm', 'new-password')
    : textField('lu', 'Username', 'username', '', 'autocapitalize="off" spellcheck="false"') + pwField('lp', 'Password', 'current-password');
  app.innerHTML = `<div class="au-login login" data-login="${setup ? 'setup' : 'password'}">
    <div class="au-login-head">${SVG.logo}<h1>${setup ? 'Create the first admin' : 'Sign in to Quadra'}</h1><span class="au-ds"><i></i><span class="mono">${esc(inst.server || inst.id || '')}</span><span class="mono at">${esc(host)}</span></span></div>
    <form class="au-card login-form" novalidate>
      <div class="au-alert err hidden" role="alert">${SVG.alert}<span data-autherr>${esc(msg || '')}</span></div>
      ${fields}
      <button class="au-btn primary wide" type="submit">${setup ? 'Create admin' : 'Sign in'}</button>
    </form>
    ${Array.isArray(fx) && fx.length ? `<div class="au-fx">${fx.filter((p) => p.kind === 'human').map((p) => `<button class="who" type="button" data-id="${esc(p.id)}"><span class="au-av sm">${esc(initials(p.name))}</span><span class="grow"><b>${esc(p.name)}</b><span class="mono">${esc(p.title || p.id)}</span></span></button>`).join('')}</div>` : ''}
  </div>`;
  const root = app.querySelector('.au-login');
  const box = root.querySelector('.au-alert');
  const errEl = root.querySelector('[data-autherr]');
  const show = (m) => { errEl.textContent = m || ''; box.classList.toggle('hidden', !m); };
  show(msg || '');
  bindEyes(root);
  const lock = (on) => {
    root.querySelector('#lp').disabled = on;
    root.querySelector('button[type=submit]').disabled = on;
    root.classList.toggle('locked', on);
  };
  const done = (r) => { A.info = null; C.signedIn(r); };
  root.querySelector('.login-form').addEventListener('submit', async (ev) => {
    ev.preventDefault();
    const u = root.querySelector('#lu').value.trim();
    const pw = root.querySelector('#lp').value;
    root.querySelector('#lp').classList.remove('bad');
    if (!u || !pw) { show('Username and password required'); ready('login'); return; }
    if (setup && pw !== root.querySelector('#lp2').value) { show('Passwords do not match'); ready('login'); return; }
    show('');
    const btn = root.querySelector('button[type=submit]');
    btn.disabled = true;
    try {
      const body = setup ? { username: u, password: pw, name: root.querySelector('#ln').value.trim() } : { username: u, password: pw };
      done(await api(setup ? '/api/setup' : '/api/login', { body, noLogin: true }));
    } catch (e) {
      btn.disabled = false;
      const b = e.body || {};
      if (e.status === 429) {
        show(b.unlocks_at ? `Account locked. Unlocks in ${mins(b.unlocks_at)}.` : 'Too many failed sign-ins. Try again later.');
        lock(true);
        root.dataset.state = 'locked';
      } else if (e.status === 401) {
        const left = b.attempts_left;
        show('Wrong username or password.' + (typeof left === 'number' ? ` ${left} attempt${left === 1 ? '' : 's'} left.` : ''));
        root.querySelector('#lp').classList.add('bad');
        root.querySelector('#lp').select();
        root.dataset.state = 'wrong';
      } else show(errText(e));
      ready('login');
    }
  });
  root.querySelector('#lu').addEventListener('input', () => { if (root.dataset.state === 'locked') { lock(false); show(''); root.dataset.state = ''; } });
  $$('.who', root).forEach((b) => b.addEventListener('click', async () => {
    try { done(await api('/api/login', { body: { id: b.dataset.id }, noLogin: true })); } catch (e) { show(errText(e)); ready('login'); }
  }));
  const first = root.querySelector(setup ? '#ln' : '#lu');
  if (first) first.focus();
  ready('login');
}

const SECTIONS = [['access', 'Access'], ['users', 'Users'], ['roles', 'Roles']];

async function mount(el, ctx, path, params) {
  C = ctx;
  A.el = el;
  closeMenu();
  if (path === '/account') return account(el, params);
  const sec = (path.split('/')[2] || '').replace(/\/$/, '');
  if (!C.me || !C.me.admin) {
    el.innerHTML = `<div class="au">${topbar()}<div class="au-empty">Not found</div></div>`;
    ready('notfound');
    return;
  }
  if (!sec) { history.replaceState({}, '', '/settings/' + (C.auth === 'users' ? 'users' : 'access')); return mount(el, ctx, location.pathname, params); }
  if (!SECTIONS.find(([k]) => k === sec)) {
    el.innerHTML = `<div class="au">${topbar()}<div class="au-empty">Not found</div></div>`;
    ready('notfound');
    return;
  }
  if (sec !== 'users') closeDrawer(true);
  const key = `${C.auth}|${C.me.id}`;
  const keep = el.querySelector('.au[data-console]');
  if (!keep || keep.dataset.console !== key) {
    el.innerHTML = `<div class="au" data-console="${esc(key)}">${topbar()}<div class="au-console"><main class="au-main" id="aumain"></main></div></div>`;
  }
  const main = $('#aumain');
  let info;
  try {
    [info] = await Promise.all([authInfo(true), rolesList(true)]);
  } catch (e) {
    main.innerHTML = `<div class="au-panel"><div class="au-alert err">${SVG.alert}<span>${esc(errText(e))}</span></div><button class="au-btn" type="button" data-retry>Retry</button></div>`;
    main.querySelector('[data-retry]').addEventListener('click', () => mount(el, ctx, path, params));
    ready(e.status === 0 ? 'unreachable' : 'error');
    return;
  }
  sideNav(sec, info);
  if (sec === 'access') return access(main, info);
  if (sec === 'users') return users(main, params, info);
  if (sec === 'roles') return roles(main);
}

function sideNav(sec, info) {
  const t = el0().querySelector('.au-title span');
  if (t) t.textContent = window.QuadraRail.title();
  window.QuadraRail.counts({ access: info.mode === 'none' ? 'no sign-in' : 'accounts', users: n(info.users || 0), roles: n((A.roles || []).length) });
}
function el0() { return A.el || document; }

function access(main, info) {
  const pol = info.policy || {};
  const cur = info.mode;
  const st = { mode: cur };
  const fixed = info.switchable === false;
  const L = info.listen || {};
  const listen = typeof L === 'string' ? L : `${L.https ? 'https://' : ''}${L.host || '127.0.0.1'}:${L.port || ''}`;
  const loop = /^(https:\/\/)?(127\.|\[?::1\]?|localhost)/.test(listen);
  const POL = [['min_password', 'Minimum password length', ''], ['lock_failures', 'Lock after failed attempts', ''], ['lock_minutes', 'Lock duration', 'min'],
    ['session_max_hours', 'Session length', 'h'], ['session_idle_minutes', 'Idle timeout', 'min']];
  main.innerHTML = `<section class="au-panel" data-p="access">
    <div class="au-ph"><h2>Access</h2><div class="au-acts"><button class="au-btn" type="button" data-discard disabled>Discard</button><button class="au-btn primary" type="button" data-apply disabled>Apply</button></div></div>
    <div class="au-alert err hidden" role="alert" data-err></div>
    <div class="au-sh">Sign-in mode${fixed ? `<span class="au-tag mono">set by ${esc(info.source || 'config')}</span>` : ''}</div>
    <div class="au-modes" role="radiogroup" aria-label="Sign-in mode">
      <label class="au-mode" data-mode="none"><input type="radio" name="aumode" value="none" ${cur === 'none' ? 'checked' : ''} ${fixed ? 'disabled' : ''}>
        <span class="au-mode-b"><span class="au-mode-t">No sign-in${info.source === 'default' || !info.source ? '<span class="au-tag mono">default</span>' : ''}${cur === 'none' ? '<span class="au-tag mono cur">current</span>' : ''}</span>
          <span class="au-kv"><span>Everyone</span><b class="mono">admin</b></span><span class="au-kv"><span>Edits recorded as</span><b class="mono">admin</b></span><span class="au-kv"><span>API tokens</span><b class="mono">not required</b></span></span></label>
      <label class="au-mode" data-mode="users"><input type="radio" name="aumode" value="users" ${cur === 'users' ? 'checked' : ''} ${fixed ? 'disabled' : ''}>
        <span class="au-mode-b"><span class="au-mode-t">User accounts${cur === 'users' ? '<span class="au-tag mono cur">current</span>' : ''}</span>
          <span class="au-kv"><span>Users</span><b class="mono">${n(info.users || 0)}</b></span><span class="au-kv"><span>Admins</span><b class="mono">${n(info.admins || 0)}</b></span><span class="au-kv"><span>Roles</span><b class="mono">${n((A.roles || []).length)}</b></span></span></label>
    </div>
    <div class="au-listen${loop ? '' : ' warn'}">${loop ? '' : SVG.warn}<span>Listening on</span><b class="mono">${esc(listen)}</b></div>
    <div class="au-first hidden" data-first>
      <div class="au-sh">First admin</div>
      <div class="au-grid4">${textField('fa-name', 'Name', 'name')}${textField('fa-user', 'Username', 'username', '', 'autocapitalize="off" spellcheck="false"')}${pwField('fa-pw', 'Password', 'new-password')}${pwField('fa-pw2', 'Confirm', 'new-password')}</div>
    </div>
    <div class="au-sh">Account policy</div>
    <div class="au-policy" data-policy>
      ${POL.map(([k, l, u]) => `<label class="au-prow"><span>${l}</span><span class="au-pin"><input type="number" min="1" inputmode="numeric" data-pol="${k}" value="${esc(pol[k] ?? '')}" class="mono">${u ? `<span class="mono">${u}</span>` : ''}</span></label>`).join('')}
    </div>
  </section>`;
  const p = main.querySelector('[data-p=access]');
  const errBox = p.querySelector('[data-err]');
  bindEyes(p);
  const polDirty = () => $$('[data-pol]', p).some((i) => String(pol[i.dataset.pol] ?? '') !== i.value);
  const sync = () => {
    st.mode = (p.querySelector('input[name=aumode]:checked') || {}).value || cur;
    $$('.au-mode', p).forEach((m) => m.classList.toggle('on', m.dataset.mode === st.mode));
    const first = st.mode === 'users' && cur === 'none' && !(info.admins > 0);
    p.querySelector('[data-first]').classList.toggle('hidden', !first);
    p.querySelector('[data-policy]').classList.toggle('off', st.mode === 'none');
    $$('[data-pol]', p).forEach((i) => { i.disabled = st.mode === 'none'; });
    const dirty = st.mode !== cur || polDirty();
    p.querySelector('[data-discard]').disabled = !dirty;
    const ap = p.querySelector('[data-apply]');
    ap.disabled = !dirty;
    ap.textContent = first ? 'Create admin and apply' : st.mode !== cur && st.mode === 'none' ? 'Turn off sign-in' : 'Apply';
  };
  $$('input[name=aumode]', p).forEach((r) => r.addEventListener('change', () => { setErr(errBox, ''); sync(); ready('access'); }));
  $$('[data-pol]', p).forEach((i) => i.addEventListener('input', sync));
  p.querySelector('[data-discard]').addEventListener('click', () => {
    p.querySelector(`input[name=aumode][value=${cur}]`).checked = true;
    $$('[data-pol]', p).forEach((i) => { i.value = pol[i.dataset.pol] ?? ''; });
    setErr(errBox, '');
    sync();
    ready('access');
  });
  p.querySelector('[data-apply]').addEventListener('click', async (e) => {
    const btn = e.currentTarget;
    setErr(errBox, '');
    const fail = (x) => { btn.disabled = false; setErr(errBox, typeof x === 'string' ? x : errText(x)); ready('access'); };
    if (st.mode === 'none' && cur === 'users') {
      const ok = await confirmDialog('Turn off sign-in?', [['Everyone', 'admin'], ['Sessions ended', n(info.sessions || 0)]], 'Turn off sign-in', true);
      if (!ok) { ready('access'); return; }
    }
    let admin = null;
    if (st.mode === 'users' && cur === 'none' && !(info.admins > 0)) {
      admin = { name: p.querySelector('#fa-name').value.trim(), username: p.querySelector('#fa-user').value.trim(), password: p.querySelector('#fa-pw').value };
      if (!admin.username || !admin.password) return fail('Username and password required');
      if (admin.password !== p.querySelector('#fa-pw2').value) return fail('Passwords do not match');
    }
    btn.disabled = true;
    try {
      if (polDirty() && st.mode === 'users') {
        const body = {};
        $$('[data-pol]', p).forEach((i) => { if (String(pol[i.dataset.pol] ?? '') !== i.value) body[i.dataset.pol] = +i.value; });
        await api('/api/auth/policy', { method: 'PATCH', body });
      }
      if (st.mode !== cur) {
        const r = await api('/api/auth/mode', { body: admin ? { mode: st.mode, admin } : { mode: st.mode }, noLogin: true });
        A.info = null;
        if (r.csrf || st.mode === 'none') { await C.reboot(r); return; }
        C.signedOut();
        return;
      }
      A.info = null;
      await mount(A.el, C, '/settings/access', new URLSearchParams());
    } catch (x) { fail(x); }
  });
  sync();
  ready('access');
}

function confirmDialog(title, rows, okLabel, danger) {
  return new Promise((res) => {
    const w = document.createElement('div');
    w.className = 'au-dialog-wrap';
    w.innerHTML = `<div class="au-dialog" role="dialog" aria-modal="true" aria-label="${esc(title)}"><h3>${esc(title)}</h3>
      <div class="au-dkv">${rows.map(([k, v]) => `<span>${esc(k)}</span><b class="mono">${esc(v)}</b>`).join('')}</div>
      <div class="au-acts"><button class="au-btn" type="button" data-no>Cancel</button><button class="au-btn ${danger ? 'danger-fill' : 'primary'}" type="button" data-yes>${esc(okLabel)}</button></div></div>`;
    document.body.appendChild(w);
    const end = (v) => { w.remove(); res(v); };
    w.addEventListener('click', (e) => { if (e.target === w || e.target.closest('[data-no]')) end(false); if (e.target.closest('[data-yes]')) end(true); });
    w.querySelector('[data-yes]').focus();
    ready('dialog');
  });
}

function uParams(params) {
  const page = Math.max(1, parseInt(params.get('page') || '1', 10) || 1);
  return { q: params.get('q') || '', role: params.get('role') || '', state: params.get('state') || '', page, sel: params.get('sel') || '' };
}
function uHref(f, ch) {
  const o = Object.assign({}, f, ch);
  const q = new URLSearchParams();
  for (const k of ['q', 'role', 'state', 'page', 'sel']) if (o[k] && !(k === 'page' && +o[k] === 1)) q.set(k, o[k]);
  const s = q.toString();
  return '/settings/users' + (s ? '?' + s : '');
}

async function users(main, params, info) {
  const f = uParams(params);
  A.users = f;
  let shell = main.querySelector('[data-p=users]');
  if (!shell) {
    main.innerHTML = `<section class="au-panel flush" data-p="users">
      <div class="au-ph pad"><h2>Users <span class="au-count mono" id="autotal"></span></h2><div class="au-acts"><button class="au-btn primary" type="button" data-new>${SVG.plus}<span>New user</span></button></div></div>
      <div class="au-stabs" id="austabs" role="tablist"></div>
      <div class="au-filters">
        <label class="au-search">${SVG.search}<input id="auq" type="search" placeholder="Search name or username" autocomplete="off" value="${esc(f.q)}"></label>
        <label class="au-select"><span>Role</span><select id="aurole"></select></label>
        <span class="au-match mono" id="aumatch"></span>
      </div>
      <div class="au-tbl-wrap"><table class="au-tbl" id="autbl"><thead><tr><th>Name</th><th>Roles</th><th>Status</th><th class="r">Last sign-in</th><th class="r">Sessions</th></tr></thead><tbody id="aurows"></tbody></table></div>
      <div class="au-foot" id="aupager"></div>
    </section>`;
    shell = main.querySelector('[data-p=users]');
    let t = null;
    shell.querySelector('#auq').addEventListener('input', (e) => { clearTimeout(t); t = setTimeout(() => C.go(uHref(A.users, { q: e.target.value.trim(), page: 1, sel: '' }), true), 200); });
    shell.querySelector('#aurole').addEventListener('change', (e) => C.go(uHref(A.users, { role: e.target.value, page: 1, sel: '' }), true));
    shell.querySelector('#austabs').addEventListener('click', (e) => { const b = e.target.closest('[data-st]'); if (b) C.go(uHref(A.users, { state: b.dataset.st, page: 1, sel: '' }), true); });
    shell.querySelector('#aupager').addEventListener('click', (e) => { const b = e.target.closest('[data-pg]'); if (b && !b.disabled) C.go(uHref(A.users, { page: +b.dataset.pg })); });
    shell.querySelector('#aurows').addEventListener('click', (e) => { const tr = e.target.closest('[data-uid]'); if (tr) C.go(uHref(A.users, { sel: tr.dataset.uid })); });
    shell.querySelector('#aurows').addEventListener('keydown', (e) => { const tr = e.target.closest('[data-uid]'); if (tr && (e.key === 'Enter' || e.key === ' ')) { e.preventDefault(); C.go(uHref(A.users, { sel: tr.dataset.uid })); } });
    shell.querySelector('[data-new]').addEventListener('click', () => C.go(uHref(A.users, { sel: '+new' })));
  }
  const q = shell.querySelector('#auq');
  if (document.activeElement !== q) q.value = f.q;
  const qs = new URLSearchParams();
  if (f.q) qs.set('q', f.q);
  if (f.role) qs.set('role', f.role);
  if (f.state) qs.set('state', f.state);
  qs.set('page', f.page);
  let r;
  try { r = await api('/api/users?' + qs); } catch (e) {
    shell.querySelector('#aurows').innerHTML = `<tr><td colspan="5"><div class="au-alert err">${SVG.alert}<span>${esc(errText(e))}</span></div></td></tr>`;
    ready('users');
    return;
  }
  const cs = r.counts || { all: r.total };
  shell.querySelector('#autotal').textContent = n(info.users ?? cs.all ?? r.total);
  const tabs = [['', 'All', cs.all], ['active', 'Active', cs.active], ['locked', 'Locked', cs.locked], ['disabled', 'Disabled', cs.disabled]];
  shell.querySelector('#austabs').innerHTML = tabs.map(([k, l, c]) => `<button type="button" role="tab" data-st="${k}" class="${f.state === k ? 'on' : ''}" aria-selected="${f.state === k}">${l}${c != null ? `<span class="mono">${n(c)}</span>` : ''}</button>`).join('');
  const rc = r.roles || {};
  shell.querySelector('#aurole').innerHTML = `<option value="">Any</option>` + (A.roles || []).map((x) => `<option value="${esc(x.id)}" ${f.role === x.id ? 'selected' : ''}>${esc(x.id)}${rc[x.id] != null ? ' · ' + n(rc[x.id]) : ''}</option>`).join('');
  shell.querySelector('#aumatch').textContent = `${n(r.total)} match`;
  const items = r.items || [];
  shell.querySelector('#aurows').innerHTML = items.length ? items.map((u) => `<tr data-uid="${esc(u.id)}" tabindex="0" class="${f.sel === u.id ? 'sel' : ''} ${u.disabled ? 'dim' : ''}">
      <td><span class="au-who"><span class="au-av sm">${esc(initials(u.name))}</span><span class="au-who-t"><b>${esc(u.name)}</b><span class="mono">${esc(u.id)}${u.title ? ' · ' + esc(u.title) : ''}</span></span></span></td>
      <td><span class="au-roles">${roleChips(u.roles)}${u.kind !== 'human' ? `<span class="au-role kind">${esc(u.kind)}</span>` : ''}</span></td>
      <td>${stateHtml(u)}</td>
      <td class="r mono">${esc(ago(u.last_login))}</td>
      <td class="r mono">${n(u.sessions || 0)}</td></tr>`).join('')
    : `<tr class="none"><td colspan="5">No users</td></tr>`;
  const pg = shell.querySelector('#aupager');
  pg.innerHTML = pagerHtml(r.total, r.page || f.page, r.size || 50);
  pg.classList.toggle('hidden', !r.total);
  if (f.sel) await openDrawer(f.sel);
  else closeDrawer(true);
  ready('users');
}

function closeDrawer(silent) {
  if (A.drawer) { A.drawer.remove(); A.drawer = null; }
  if (!silent && A.users && A.users.sel) C.go(uHref(A.users, { sel: '' }));
}
A.closeDrawer = () => closeDrawer(false);

function drawerShell(inner) {
  if (A.drawer) A.drawer.remove();
  const d = document.createElement('div');
  d.className = 'au-drawer-wrap';
  d.innerHTML = `<div class="au-scrim" data-close></div><aside class="au-drawer" role="dialog" aria-modal="true">${inner}</aside>`;
  A.el.querySelector('.au').appendChild(d);
  A.drawer = d;
  d.addEventListener('click', (e) => { if (e.target.closest('[data-close]')) closeDrawer(false); });
  return d.querySelector('.au-drawer');
}

async function openDrawer(uid) {
  if (uid === '+new') return newUser();
  let u, sess, toks;
  try {
    [u, sess, toks] = await Promise.all([api('/api/users/' + enc(uid)), api('/api/users/' + enc(uid) + '/sessions').catch(() => ({ items: [] })), api('/api/tokens?user=' + enc(uid) + '&state=active')]);
  } catch (e) {
    const d = drawerShell(`<div class="au-dh"><div class="au-dh-t"><b>${esc(uid)}</b></div><button class="au-x" type="button" data-close aria-label="Close">${SVG.x}</button></div><div class="au-ds-body"><div class="au-alert err">${SVG.alert}<span>${esc(errText(e))}</span></div></div>`);
    ready('drawer');
    return d;
  }
  const roles = (A.roles || []).filter((r) => (r.kind || 'human') === u.kind || (r.id === 'admin' && u.kind === 'human'));
  const st = stateOf(u);
  const mine = C.me && C.me.id === u.id;
  const d = drawerShell(`
    <div class="au-dh">
      <span class="au-av lg">${esc(initials(u.name))}</span>
      <div class="au-dh-t"><b data-uname>${esc(u.name)}</b><span class="mono">${esc(u.id)}${u.title ? ' · ' + esc(u.title) : ''}${u.kind !== 'human' ? ' · ' + esc(u.kind) : ''}</span></div>
      <button class="au-x" type="button" data-close aria-label="Close">${SVG.x}</button>
    </div>
    <div class="au-dbody">
      <div class="au-dsec">
        <div class="au-dmeta">${stateHtml(u)}<span>created ${esc(day(u.created))}</span><span>last sign-in ${esc(agoLong(u.last_login))}</span></div>
        ${st === 'locked' ? `<div class="au-lockbar"><span><b>Locked</b></span><button class="au-btn sm" type="button" data-unlock>Unlock</button></div>` : ''}
        <div class="au-dacts">
          ${u.kind === 'human' ? '<button class="au-btn sm" type="button" data-resetpw>Reset password</button>' : ''}
          <button class="au-btn sm" type="button" data-endall ${sess.items && sess.items.length ? '' : 'disabled'}>End sessions</button>
          ${mine ? '' : `<button class="au-btn sm ${u.disabled ? '' : 'danger'}" type="button" data-disable>${u.disabled ? 'Enable' : 'Disable'}</button>`}
        </div>
        <form class="au-inline hidden" data-pwform novalidate>${pwField('rp1', 'New password', 'new-password')}${pwField('rp2', 'Confirm', 'new-password')}<div class="au-acts"><button class="au-btn sm" type="button" data-pwcancel>Cancel</button><button class="au-btn sm primary" type="submit">Set password</button></div></form>
        <div class="au-alert err hidden" role="alert" data-derr></div>
        <div class="au-alert ok hidden" role="status" data-dok></div>
      </div>
      <div class="au-dsec">
        <div class="au-dsh"><h3>Roles</h3><span class="mono" data-rcount></span></div>
        <div class="au-rlist">${roles.map((r) => `<label class="au-rrow"><input type="checkbox" data-role="${esc(r.id)}" ${u.roles.includes(r.id) ? 'checked' : ''}><span class="au-rname">${esc(cap(r.id))}</span><span class="au-rcan mono">${esc((r.can || []).join(' · '))}</span></label>`).join('')}</div>
      </div>
      <div class="au-dsec">
        <div class="au-dsh"><h3>Sessions <span class="mono">${n((sess.items || []).length)}</span></h3></div>
        <div class="au-list" data-sessions>${sessRows(sess.items || [], false)}</div>
      </div>
      <div class="au-dsec">
        <div class="au-dsh"><h3>API tokens <span class="mono">${n(toks.total || 0)}</span></h3><button class="au-btn link" type="button" data-issue ${u.disabled ? 'disabled' : ''}>Issue token</button></div>
        <div data-issueform></div>
        <div class="au-list" data-tokens>${tokRows(toks.items || [])}</div>
      </div>
    </div>
    <div class="au-dfoot"><button class="au-btn" type="button" data-close>Cancel</button><button class="au-btn primary" type="button" data-saveroles disabled>Save roles</button></div>`);
  d.dataset.uid = u.id;
  bindEyes(d);
  const errBox = d.querySelector('[data-derr]');
  const okBox = d.querySelector('[data-dok]');
  const flash = (m) => { setErr(errBox, ''); setErr(okBox, m); };
  const fail = (e) => { setErr(okBox, ''); setErr(errBox, errText(e)); ready('drawer'); };
  const picked = () => $$('[data-role]', d).filter((i) => i.checked).map((i) => i.dataset.role);
  const syncRoles = () => {
    const p = picked();
    d.querySelector('[data-rcount]').textContent = `${p.length} of ${roles.length}`;
    const dirty = p.slice().sort().join() !== u.roles.slice().sort().join();
    d.querySelector('[data-saveroles]').disabled = !dirty;
    $$('[data-role]', d).forEach((i) => i.closest('.au-rrow').classList.toggle('on', i.checked));
  };
  $$('[data-role]', d).forEach((i) => i.addEventListener('change', () => { syncRoles(); ready('drawer'); }));
  syncRoles();
  const refresh = async (msg) => { A.info = null; await users(A.el.querySelector('#aumain'), new URLSearchParams(uHref(A.users, {}).split('?')[1] || ''), await authInfo(true)); if (msg) flashNow(msg); };
  const flashNow = (m) => { const box = A.drawer && A.drawer.querySelector('[data-dok]'); setErr(box, m); };
  d.querySelector('[data-saveroles]').addEventListener('click', async (e) => {
    e.currentTarget.disabled = true;
    try { await api('/api/users/' + enc(u.id), { method: 'PATCH', body: { roles: picked() } }); await refresh('Roles saved'); } catch (x) { syncRoles(); fail(x); }
  });
  const dis = d.querySelector('[data-disable]');
  if (dis) dis.addEventListener('click', async () => {
    if (!u.disabled && !(await confirmDialog(`Disable ${u.name}?`, [['Username', u.id], ['Sessions ended', n((sess.items || []).length)]], 'Disable', true))) return;
    try { await api('/api/users/' + enc(u.id), { method: 'PATCH', body: { disabled: !u.disabled } }); await refresh(u.disabled ? 'Enabled' : 'Disabled'); } catch (x) { fail(x); }
  });
  const unl = d.querySelector('[data-unlock]');
  if (unl) unl.addEventListener('click', async () => { try { await api('/api/users/' + enc(u.id) + '/unlock', { body: {} }); await refresh('Unlocked'); } catch (x) { fail(x); } });
  d.querySelector('[data-endall]').addEventListener('click', async () => { try { await api('/api/users/' + enc(u.id) + '/sessions', { method: 'DELETE' }); await refresh('Sessions ended'); } catch (x) { fail(x); } });
  const rp = d.querySelector('[data-resetpw]');
  const pf = d.querySelector('[data-pwform]');
  if (rp) rp.addEventListener('click', () => { pf.classList.remove('hidden'); pf.querySelector('#rp1').focus(); ready('drawer'); });
  pf.querySelector('[data-pwcancel]').addEventListener('click', () => { pf.classList.add('hidden'); pf.reset(); ready('drawer'); });
  pf.addEventListener('submit', async (e) => {
    e.preventDefault();
    const a = pf.querySelector('#rp1').value;
    if (a !== pf.querySelector('#rp2').value) { fail({ message: 'Passwords do not match' }); return; }
    try { await api('/api/users/' + enc(u.id) + '/password', { body: { password: a } }); pf.reset(); pf.classList.add('hidden'); flash('Password set'); ready('drawer'); } catch (x) { fail(x); }
  });
  d.querySelector('[data-sessions]').addEventListener('click', async (e) => {
    const b = e.target.closest('[data-revsess]');
    if (!b) return;
    try { await api('/api/sessions/' + enc(b.dataset.revsess), { method: 'DELETE' }); await refresh('Session ended'); } catch (x) { fail(x); }
  });
  bindTokens(d, u, roles.filter((r) => u.roles.includes(r.id)), fail, () => refresh());
  ready('drawer');
  return d;
}

function sessRows(items, own) {
  if (!items.length) return '<div class="au-li none">No sessions</div>';
  return items.map((s) => `<div class="au-li" data-sid="${esc(s.id)}"><div class="au-li-t"><b>${esc(uaLabel(s.user_agent))}</b><span class="mono">${esc(s.ip || '')} · ${esc(agoLong(s.seen))}</span></div>${s.current ? '<span class="au-this">This one</span>' : `<button class="au-btn link" type="button" data-revsess="${esc(s.id)}">${own ? 'Revoke' : 'Revoke'}</button>`}</div>`).join('');
}
function tokRows(items) {
  if (!items.length) return '<div class="au-li none">No tokens</div>';
  return items.map((t) => `<div class="au-li" data-tid="${esc(t.id)}"><div class="au-li-t"><b>${esc(t.name)}</b><span class="mono">${esc((t.roles || []).join(', ') || 'no roles')} · ${t.last_used ? 'used ' + esc(agoLong(t.last_used)) : 'unused'} · ${t.expires ? 'expires ' + esc(day(t.expires)) : 'no expiry'}</span></div><button class="au-btn link danger" type="button" data-revtok="${esc(t.id)}">Revoke</button></div>`).join('');
}
function bindTokens(root, u, held, fail, after) {
  const host = root.querySelector('[data-issueform]');
  const issue = root.querySelector('[data-issue]');
  const form = () => {
    host.innerHTML = `<form class="au-inline" data-tokform novalidate>
      ${textField('tk-name', 'Name', 'off')}
      <div class="au-fld"><span class="au-lbl">Roles</span><div class="au-chks">${held.filter((r) => r.id !== 'admin').map((r) => `<label><input type="checkbox" data-trole="${esc(r.id)}" checked>${esc(r.id)}</label>`).join('') || '<span class="mono faint">none</span>'}</div></div>
      <div class="au-fld"><label for="tk-days">Expires</label><select id="tk-days"><option value="30">30 days</option><option value="90" selected>90 days</option><option value="365">1 year</option><option value="">Never</option></select></div>
      <div class="au-acts"><button class="au-btn sm" type="button" data-tkcancel>Cancel</button><button class="au-btn sm primary" type="submit">Issue</button></div></form>`;
    host.querySelector('#tk-name').focus();
    host.querySelector('[data-tkcancel]').addEventListener('click', () => { host.innerHTML = ''; ready(root.dataset.view || 'drawer'); });
    host.querySelector('[data-tokform]').addEventListener('submit', async (e) => {
      e.preventDefault();
      const body = { name: host.querySelector('#tk-name').value.trim(), roles: $$('[data-trole]', host).filter((i) => i.checked).map((i) => i.dataset.trole) };
      if (u.id !== (C.me || {}).id) body.user = u.id;
      const dv = host.querySelector('#tk-days').value;
      if (dv) body.expires_days = +dv;
      try {
        const t = await api('/api/tokens', { body });
        await after();
        const h2 = (A.drawer && A.drawer.contains(root) ? A.drawer : root.isConnected ? root : document).querySelector('[data-issueform]');
        if (h2) {
          h2.innerHTML = `<div class="au-newtok" data-newtok><div class="au-li-t"><b>${esc(t.name)}</b><span class="mono">${esc((t.roles || []).join(', '))}${t.expires ? ' · expires ' + esc(day(t.expires)) : ''}</span></div><div class="au-secret"><code class="mono" data-secret>${esc(t.token)}</code><button class="au-btn sm" type="button" data-copy>Copy</button></div></div>`;
          h2.querySelector('[data-copy]').addEventListener('click', (ev) => { try { navigator.clipboard.writeText(t.token); ev.currentTarget.textContent = 'Copied'; } catch (_) {} });
        }
        ready(root.dataset.view || 'drawer');
      } catch (x) { fail(x); }
    });
    ready(root.dataset.view || 'drawer');
  };
  if (issue) issue.addEventListener('click', form);
  root.querySelector('[data-tokens]').addEventListener('click', async (e) => {
    const b = e.target.closest('[data-revtok]');
    if (!b) return;
    try { await api('/api/tokens/' + enc(b.dataset.revtok), { method: 'DELETE' }); await after(); } catch (x) { fail(x); }
  });
}

function newUser() {
  const d = drawerShell(`
    <div class="au-dh"><span class="au-av lg">${SVG.plus}</span><div class="au-dh-t"><b>New user</b></div><button class="au-x" type="button" data-close aria-label="Close">${SVG.x}</button></div>
    <form class="au-dbody" data-newform novalidate>
      <div class="au-dsec">
        ${textField('nu-id', 'Username', 'off', '', 'autocapitalize="off" spellcheck="false"')}
        ${textField('nu-name', 'Name', 'off')}
        ${textField('nu-title', 'Title', 'off')}
        <div class="au-fld"><label for="nu-kind">Kind</label><select id="nu-kind"><option value="human">human</option><option value="service">service</option><option value="agent">agent</option></select></div>
        <div data-pwrow>${pwField('nu-pw', 'Password', 'new-password')}${pwField('nu-pw2', 'Confirm', 'new-password')}</div>
      </div>
      <div class="au-dsec"><div class="au-dsh"><h3>Roles</h3><span class="mono" data-rcount></span></div><div class="au-rlist" data-nroles></div></div>
      <div class="au-alert err hidden" role="alert" data-derr></div>
    </form>
    <div class="au-dfoot"><button class="au-btn" type="button" data-close>Cancel</button><button class="au-btn primary" type="button" data-create>Create user</button></div>`);
  d.dataset.uid = '+new';
  bindEyes(d);
  const errBox = d.querySelector('[data-derr]');
  const drawRoles = () => {
    const k = d.querySelector('#nu-kind').value;
    const rs = (A.roles || []).filter((r) => (r.kind || 'human') === k || (r.id === 'admin' && k === 'human'));
    d.querySelector('[data-nroles]').innerHTML = rs.map((r) => `<label class="au-rrow"><input type="checkbox" data-role="${esc(r.id)}"><span class="au-rname">${esc(cap(r.id))}</span><span class="au-rcan mono">${esc((r.can || []).join(' · '))}</span></label>`).join('');
    d.querySelector('[data-pwrow]').classList.toggle('hidden', k !== 'human');
    const sync = () => {
      const on = $$('[data-role]', d).filter((i) => i.checked);
      d.querySelector('[data-rcount]').textContent = `${on.length} of ${rs.length}`;
      $$('[data-role]', d).forEach((i) => i.closest('.au-rrow').classList.toggle('on', i.checked));
    };
    $$('[data-role]', d).forEach((i) => i.addEventListener('change', sync));
    sync();
  };
  d.querySelector('#nu-kind').addEventListener('change', () => { drawRoles(); ready('drawer'); });
  drawRoles();
  const create = async () => {
    setErr(errBox, '');
    const k = d.querySelector('#nu-kind').value;
    const body = { id: d.querySelector('#nu-id').value.trim().toLowerCase(), name: d.querySelector('#nu-name').value.trim(), title: d.querySelector('#nu-title').value.trim(), kind: k,
      roles: $$('[data-role]', d).filter((i) => i.checked).map((i) => i.dataset.role) };
    if (k === 'human') {
      const pw = d.querySelector('#nu-pw').value;
      if (pw !== d.querySelector('#nu-pw2').value) { setErr(errBox, 'Passwords do not match'); ready('drawer'); return; }
      if (pw) body.password = pw;
    }
    try {
      const u = await api('/api/users', { body });
      A.info = null;
      C.go(uHref(A.users, { sel: u.id, q: '', state: '', role: '', page: 1 }), true);
    } catch (x) { setErr(errBox, errText(x)); ready('drawer'); }
  };
  d.querySelector('[data-create]').addEventListener('click', create);
  d.querySelector('[data-newform]').addEventListener('submit', (e) => { e.preventDefault(); create(); });
  d.querySelector('#nu-id').focus();
  ready('drawer');
  return d;
}

async function roles(main) {
  let rc = {};
  try { rc = (await api('/api/users?size=1')).roles || {}; } catch (_) {}
  const rs = A.roles || [];
  main.innerHTML = `<section class="au-panel flush" data-p="roles">
    <div class="au-ph pad"><h2>Roles <span class="au-count mono">${n(rs.length)}</span></h2></div>
    <div class="au-tbl-wrap"><table class="au-tbl roles"><thead><tr><th>Role</th><th>Kind</th><th>Can</th><th class="r">Users</th></tr></thead><tbody>
    ${rs.map((r) => `<tr><td><span class="au-role${r.id === 'admin' ? ' admin' : ''}">${esc(r.id)}</span></td><td class="mono">${esc(r.kind || 'human')}</td><td class="mono au-can">${esc((r.can || []).join(' · '))}</td><td class="r"><a class="mono" href="/settings/users?role=${enc(r.id)}" data-nav>${n(rc[r.id] || 0)}</a></td></tr>`).join('')}
    </tbody></table></div></section>`;
  ready('roles');
}

const ACCT_SIZE = 20;
const TOK_STATES = [['active', 'Active'], ['expired', 'Expired'], ['revoked', 'Revoked']];

function acctTokRow(t, st) {
  const meta = [(t.roles || []).join(', ') || 'no roles', t.last_used ? 'used ' + agoLong(t.last_used).toLowerCase() : 'unused', t.revoked ? 'revoked ' + day(t.revoked) : t.expires ? 'expires ' + day(t.expires) : 'no expiry'];
  const soon = !t.revoked && t.expires && new Date(t.expires).getTime() - nowMs() < 7 * 86400000 && new Date(t.expires).getTime() > nowMs();
  return `<div class="au-arow" data-tid="${esc(t.id)}"><span class="au-ac nm"><span class="t">${esc(t.name)}</span></span><span class="au-ac">${esc((t.roles || []).join(', ') || '—')}</span><span class="au-ac">${t.last_used ? esc(agoLong(t.last_used)) : '<span class="faint">Unused</span>'}</span><span class="au-ac${soon ? ' warn' : ''}">${t.revoked ? esc(day(t.revoked)) : t.expires ? esc(day(t.expires)) : 'Never'}</span><span class="au-ac m">${esc(meta.join(' · '))}</span><span class="au-ac act">${st === 'active' ? `<button class="au-btn link danger" type="button" data-revtok="${esc(t.id)}">Revoke</button>` : ''}</span></div>`;
}
function acctSessRow(s) {
  return `<div class="au-arow${s.current ? ' cur' : ''}" data-sid="${esc(s.id)}"><span class="au-ac nm"><span class="t">${esc(uaLabel(s.user_agent))}</span>${s.current ? '<span class="au-this">This device</span>' : ''}</span><span class="au-ac">${esc(s.ip || '—')}</span><span class="au-ac">${esc(cap(agoLong(s.seen)))}</span><span class="au-ac">${esc(day(s.created))}</span><span class="au-ac m">${esc([s.ip, agoLong(s.seen).toLowerCase()].filter(Boolean).join(' · '))}</span><span class="au-ac act">${s.current ? '' : `<button class="au-btn link danger" type="button" data-revsess="${esc(s.id)}">Revoke</button>`}</span></div>`;
}

async function account(el, params) {
  if (C.auth !== 'users' || !C.me) {
    history.replaceState({}, '', C.me && C.me.admin ? '/settings/access' : '/');
    return C.reroute();
  }
  const me = C.me;
  const acct = me.via === 'session' || me.via === 'token';
  const secs = (acct ? ['password', 'tokens'] : []).concat(['sessions']);
  const want = (params && params.get ? params.get('s') : '') || (location.hash === '#tokens' ? 'tokens' : '');
  const S = { sec: secs.includes(want) ? want : secs[0], ts: 'active', tq: '', tp: 1, sp: 1, tc: null, sn: 0 };
  el.innerHTML = `<div class="au">${topbar()}<main class="au-acct" data-view="account"><div class="au-acct-in">
    <nav class="au-anav" aria-label="Account">
      <div class="au-aprof"><span class="au-av xl">${esc(initials(me.name))}</span><div class="au-aprof-t"><h1>${esc(me.name)}</h1><div class="au-prof-sub"><span>${esc(me.id)}</span>${roleChips(me.roles)}</div></div></div>
      <div class="au-alinks" role="tablist">
        ${acct ? '<a href="/account?s=password" role="tab" data-asec="password"><span>Password</span></a>' : ''}
        ${acct ? '<a href="/account?s=tokens" role="tab" data-asec="tokens"><span>API tokens</span><span class="au-n" data-n="tokens"></span></a>' : ''}
        <a href="/account?s=sessions" role="tab" data-asec="sessions"><span>Sessions</span><span class="au-n" data-n="sessions"></span></a>
      </div>
      <button class="au-aout" type="button" data-signout>Sign out</button>
    </nav>
    <section class="au-apanel" data-panel></section>
  </div></main></div>`;
  const pg = el.querySelector('.au-acct');
  const panel = pg.querySelector('[data-panel]');
  const held = acct ? (A.roles || (await rolesList().catch(() => []))).filter((r) => (me.roles || []).includes(r.id)) : [];
  const setN = (k, v) => { const b = pg.querySelector(`[data-n=${k}]`); if (b) b.textContent = n(v); };
  const fail = (box, x) => { setErr(box, errText(x)); ready('account'); };

  const tokQuery = () => `/api/tokens?state=${S.ts}&page=${S.tp}&size=${ACCT_SIZE}${S.tq ? '&q=' + enc(S.tq) : ''}`;
  const loadTokens = async () => {
    const t = await api(tokQuery());
    if (!S.tq) { S.tc = t.counts; setN('tokens', t.counts.all); }
    return t;
  };
  const loadSessions = async () => {
    const s = await api(`/api/me/sessions?page=${S.sp}&size=${ACCT_SIZE}`);
    S.sn = s.total || 0;
    setN('sessions', S.sn);
    return s;
  };

  const renderPassword = () => {
    panel.innerHTML = `<div class="au-aph"><h2>Password</h2></div>
      <form class="au-form au-apw" data-pwform novalidate>
        ${pwField('cp-cur', 'Current password', 'current-password')}
        ${pwField('cp-new', 'New password', 'new-password')}
        ${pwField('cp-new2', 'Confirm new password', 'new-password')}
        <div class="au-alert err hidden" role="alert" data-pwerr></div>
        <div class="au-alert ok hidden" role="status" data-pwok></div>
        <div class="au-acts"><button class="au-btn primary" type="submit">Update password</button></div>
      </form>`;
    bindEyes(panel);
    const pf = panel.querySelector('[data-pwform]');
    const pe = panel.querySelector('[data-pwerr]');
    const po = panel.querySelector('[data-pwok]');
    pf.addEventListener('submit', async (e) => {
      e.preventDefault();
      setErr(pe, ''); setErr(po, '');
      $$('input', pf).forEach((i) => i.classList.remove('bad'));
      const cur = pf.querySelector('#cp-cur').value;
      const nw = pf.querySelector('#cp-new').value;
      if (nw !== pf.querySelector('#cp-new2').value) { pf.querySelector('#cp-new2').classList.add('bad'); setErr(pe, 'Passwords do not match'); ready('account'); return; }
      const b = pf.querySelector('button[type=submit]');
      b.disabled = true;
      try {
        await api('/api/me/password', { body: { current: cur, password: nw } });
        pf.reset();
        setErr(po, 'Password updated');
        await loadSessions();
      } catch (x) {
        if (x.status === 403) pf.querySelector('#cp-cur').classList.add('bad');
        else if (x.status === 400) pf.querySelector('#cp-new').classList.add('bad');
        setErr(pe, errText(x));
      }
      b.disabled = false;
      ready('account');
    });
  };

  const drawTokens = (t) => {
    const c = S.tc || { active: 0, expired: 0, revoked: 0, all: 0 };
    panel.querySelector('[data-tseg]').innerHTML = TOK_STATES.map(([k, l]) => `<button type="button" role="tab" data-ts="${k}" class="${S.ts === k ? 'on' : ''}" aria-selected="${S.ts === k}">${l} <span>${n(c[k] || 0)}</span></button>`).join('');
    const items = t.items || [];
    panel.querySelector('[data-tokens]').innerHTML = items.length ? items.map((x) => acctTokRow(x, S.ts)).join('') : `<div class="au-arow none">${S.tq ? 'No matches' : 'No ' + S.ts + ' tokens'}</div>`;
    const f = panel.querySelector('[data-tpager]');
    f.innerHTML = pagerHtml(t.total || 0, t.page || S.tp, ACCT_SIZE);
    f.classList.toggle('hidden', (t.total || 0) <= ACCT_SIZE);
  };
  const renderTokens = async () => {
    const t = await loadTokens();
    panel.innerHTML = `<div class="au-aph"><h2>API tokens</h2><button class="au-btn primary" type="button" data-issue>Issue token</button></div>
      <div class="au-atools"><div class="au-seg" role="tablist" data-tseg></div><label class="au-search">${SVG.search}<input type="search" placeholder="Search tokens" aria-label="Search tokens" data-tq value="${esc(S.tq)}"></label></div>
      <div data-issueform></div>
      <div class="au-alert err hidden" role="alert" data-tkerr></div>
      <div class="au-atbl tok"><div class="au-arow head"><span class="au-ac nm">Name</span><span class="au-ac">Roles</span><span class="au-ac">Last used</span><span class="au-ac">${S.ts === 'revoked' ? 'Revoked' : 'Expires'}</span><span class="au-ac act"></span></div><div data-tokens></div></div>
      <div class="au-foot au-afoot" data-tpager></div>`;
    drawTokens(t);
    const err = panel.querySelector('[data-tkerr]');
    const reload = async () => { const r = await loadTokens(); drawTokens(r); panel.querySelector('.au-arow.head .au-ac:nth-child(4)').textContent = S.ts === 'revoked' ? 'Revoked' : 'Expires'; ready('account'); };
    panel.querySelector('[data-tseg]').addEventListener('click', async (e) => {
      const b = e.target.closest('[data-ts]');
      if (!b || b.dataset.ts === S.ts) return;
      S.ts = b.dataset.ts; S.tp = 1;
      try { await reload(); } catch (x) { fail(err, x); }
    });
    let tmr = 0;
    panel.querySelector('[data-tq]').addEventListener('input', (e) => {
      clearTimeout(tmr);
      tmr = setTimeout(async () => { S.tq = e.target.value.trim(); S.tp = 1; try { await reload(); } catch (x) { fail(err, x); } }, 200);
    });
    panel.querySelector('[data-tpager]').addEventListener('click', async (e) => {
      const b = e.target.closest('[data-pg]');
      if (!b || b.disabled) return;
      S.tp = +b.dataset.pg;
      try { await reload(); } catch (x) { fail(err, x); }
    });
    panel.querySelector('[data-tokens]').addEventListener('click', async (e) => {
      const b = e.target.closest('[data-revtok]');
      if (!b) return;
      try { await api('/api/tokens/' + enc(b.dataset.revtok), { method: 'DELETE' }); S.tq = ''; await reload(); } catch (x) { fail(err, x); }
    });
    panel.dataset.view = 'account';
    bindTokens(panel, me, held, (x) => fail(err, x), async () => { S.ts = 'active'; S.tp = 1; await reload(); });
  };

  const drawSessions = (s) => {
    const items = s.items || [];
    panel.querySelector('[data-sessions]').innerHTML = items.length ? items.map(acctSessRow).join('') : '<div class="au-arow none">No sessions</div>';
    const o = panel.querySelector('[data-others]');
    o.classList.toggle('hidden', S.sn < 2);
    panel.classList.toggle('noact', S.sn < 2);
    o.textContent = `Sign out ${S.sn - 1 === 1 ? 'other session' : n(S.sn - 1) + ' others'}`;
    const f = panel.querySelector('[data-spager]');
    f.innerHTML = pagerHtml(s.total || 0, s.page || S.sp, ACCT_SIZE);
    f.classList.toggle('hidden', (s.total || 0) <= ACCT_SIZE);
  };
  const renderSessions = async () => {
    const s = await loadSessions();
    panel.innerHTML = `<div class="au-aph"><h2>Sessions</h2><button class="au-btn danger hidden" type="button" data-others></button></div>
      <div class="au-alert err hidden" role="alert" data-serr></div>
      <div class="au-atbl sess"><div class="au-arow head"><span class="au-ac nm">Device</span><span class="au-ac">Address</span><span class="au-ac">Last seen</span><span class="au-ac">Signed in</span><span class="au-ac act"></span></div><div data-sessions></div></div>
      <div class="au-foot au-afoot" data-spager></div>`;
    drawSessions(s);
    const err = panel.querySelector('[data-serr]');
    const reload = async () => { const r = await loadSessions(); drawSessions(r); ready('account'); };
    panel.querySelector('[data-others]').addEventListener('click', async () => { try { await api('/api/me/sessions', { method: 'DELETE' }); S.sp = 1; await reload(); } catch (x) { fail(err, x); } });
    panel.querySelector('[data-spager]').addEventListener('click', async (e) => {
      const b = e.target.closest('[data-pg]');
      if (!b || b.disabled) return;
      S.sp = +b.dataset.pg;
      try { await reload(); } catch (x) { fail(err, x); }
    });
    panel.querySelector('[data-sessions]').addEventListener('click', async (e) => {
      const b = e.target.closest('[data-revsess]');
      if (!b) return;
      try { await api('/api/sessions/' + enc(b.dataset.revsess), { method: 'DELETE' }); await reload(); } catch (x) { fail(err, x); }
    });
  };

  const show = async (sec) => {
    S.sec = sec;
    panel.dataset.sec = sec;
    panel.classList.remove('noact');
    $$('[data-asec]', pg).forEach((a) => { const on = a.dataset.asec === sec; a.classList.toggle('on', on); a.setAttribute('aria-selected', on); });
    try {
      if (sec === 'password') renderPassword();
      else if (sec === 'tokens') await renderTokens();
      else await renderSessions();
    } catch (x) {
      panel.innerHTML = `<div class="au-alert err">${SVG.alert}<span>${esc(errText(x))}</span></div>`;
    }
    ready('account');
  };
  pg.querySelector('.au-alinks').addEventListener('click', (e) => {
    const a = e.target.closest('[data-asec]');
    if (!a) return;
    e.preventDefault();
    e.stopPropagation();
    if (a.dataset.asec === S.sec) return;
    history.pushState({}, '', '/account?s=' + a.dataset.asec);
    show(a.dataset.asec);
  });
  pg.querySelector('[data-signout]').addEventListener('click', () => signOut());
  await Promise.all([acct && S.sec !== 'tokens' ? loadTokens().catch(() => {}) : null, S.sec !== 'sessions' ? loadSessions().catch(() => {}) : null]);
  await show(S.sec);
}

window.QuadraAuth = { signIn, mount, closeMenu, acctMenu, signOut, get state() { return A; } };
})();
