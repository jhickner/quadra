(() => {
const KEY = 'quadra.split';
const root = document.documentElement;
const all = () => { try { return JSON.parse(localStorage.getItem(KEY) || '{}') || {}; } catch (_) { return {}; } };
function get(k) { const v = all()[k]; return typeof v === 'number' ? v : null; }
function put(k, v) {
  const s = all();
  if (v == null) delete s[k]; else s[k] = Math.round(v);
  try { localStorage.setItem(KEY, JSON.stringify(s)); } catch (_) {}
}
function show(k, v) { if (v == null) root.style.removeProperty('--sp-' + k); else root.style.setProperty('--sp-' + k, Math.round(v) + 'px'); }
for (const [k, v] of Object.entries(all())) if (typeof v === 'number') show(k, v);

function drag(host, sel, o) {
  const axis = (h) => (o.axis ? o.axis(h) : 'x');
  let moved = 0;
  host.addEventListener('pointerdown', (e) => {
    const h = e.target.closest && e.target.closest(sel);
    if (!h || e.button !== 0) return;
    const st = o.start(h);
    if (st == null) return;
    e.preventDefault();
    const y = axis(h) === 'y', p0 = y ? e.clientY : e.clientX;
    let live = false;
    h.setPointerCapture(e.pointerId);
    const mv = (ev) => {
      const d = (y ? ev.clientY : ev.clientX) - p0;
      if (!live && Math.abs(d) < 3) return;
      if (!live) { live = true; h.classList.add('on'); root.classList.add(y ? 'sp-rzy' : 'sp-rz'); }
      o.move(h, st, d);
    };
    const up = () => {
      h.removeEventListener('pointermove', mv); h.removeEventListener('pointerup', up); h.removeEventListener('pointercancel', up);
      if (!live) return;
      h.classList.remove('on');
      root.classList.remove('sp-rz', 'sp-rzy');
      moved = Date.now();
      if (o.end) o.end(h, st);
    };
    h.addEventListener('pointermove', mv);
    h.addEventListener('pointerup', up);
    h.addEventListener('pointercancel', up);
  });
  host.addEventListener('click', (e) => { if (moved && Date.now() - moved < 400 && e.target.closest && e.target.closest(sel)) { moved = 0; e.preventDefault(); e.stopImmediatePropagation(); } }, true);
  host.addEventListener('keydown', (e) => {
    const h = e.target.closest && e.target.closest(sel);
    if (!h) return;
    const step = (e.shiftKey ? 4 : 1) * (o.step || 16);
    const ks = axis(h) === 'y' ? ['ArrowUp', 'ArrowDown'] : ['ArrowLeft', 'ArrowRight'];
    const i = ks.indexOf(e.key);
    if (i < 0) return;
    const st = o.start(h);
    if (st == null) return;
    e.preventDefault();
    o.move(h, st, i ? step : -step);
    if (o.end) o.end(h, st);
  });
  host.addEventListener('dblclick', (e) => {
    const h = e.target.closest && e.target.closest(sel);
    if (h && o.reset) { e.preventDefault(); o.reset(h); }
  });
}

function html(k, side, min, max, label) {
  return `<div class="sp-h" data-sp="${k}" data-side="${side}" data-min="${min}" data-max="${max}" role="separator" aria-orientation="vertical" aria-label="${label || 'Resize'}" tabindex="0"></div>`;
}

const pane = (h) => (h.dataset.side === 'r' ? h.nextElementSibling : h.previousElementSibling);
const other = (h) => (h.dataset.side === 'r' ? h.previousElementSibling : h.nextElementSibling);
drag(document, '.sp-h', {
  start(h) {
    const p = pane(h);
    if (!p || !p.checkVisibility()) return null;
    const w0 = p.getBoundingClientRect().width, min = +h.dataset.min || 160;
    const o = other(h), rest = +h.dataset.rest || 320;
    let max = +h.dataset.max || 720;
    if (o) max = Math.min(max, w0 + o.getBoundingClientRect().width - rest);
    return { w0, min, max: Math.max(min, max) };
  },
  move(h, st, d) {
    const px = Math.max(st.min, Math.min(st.max, Math.round(st.w0 + (h.dataset.side === 'r' ? -d : d))));
    st.px = px;
    show(h.dataset.sp, px);
    h.setAttribute('aria-valuenow', px);
  },
  end(h, st) { if (st.px != null) put(h.dataset.sp, st.px); },
  reset(h) { show(h.dataset.sp, null); put(h.dataset.sp, null); },
});

window.QuadraSplit = { drag, html, get, put };
})();
