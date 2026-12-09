(function () {
'use strict';
const KW = new Set('PREFIX BASE SELECT CONSTRUCT DESCRIBE ASK WHERE FILTER OPTIONAL UNION MINUS GRAPH SERVICE SILENT BIND VALUES GROUP BY ORDER HAVING LIMIT OFFSET DISTINCT REDUCED AS ASC DESC NOT EXISTS IN INSERT DELETE DATA WITH USING NAMED FROM DEFAULT ALL LOAD CLEAR DROP CREATE ADD MOVE COPY TO INTO UNDEF COUNT SUM MIN MAX AVG SAMPLE GROUP_CONCAT SEPARATOR STR LANG LANGMATCHES DATATYPE IRI URI BNODE RAND ABS CEIL FLOOR ROUND CONCAT STRLEN UCASE LCASE ENCODE_FOR_URI CONTAINS STRSTARTS STRENDS STRBEFORE STRAFTER YEAR MONTH DAY HOURS MINUTES SECONDS TIMEZONE TZ NOW UUID STRUUID MD5 SHA1 SHA256 SHA384 SHA512 COALESCE IF STRLANG STRDT SAMETERM ISIRI ISURI ISBLANK ISLITERAL ISNUMERIC REGEX SUBSTR REPLACE BOUND TRUE FALSE'.split(' '));
const BLOCK = new Set(['FILTER', 'OPTIONAL', 'BIND', 'VALUES', 'GRAPH', 'MINUS', 'SERVICE']);
const CLAUSE = new Set(['SELECT', 'CONSTRUCT', 'DESCRIBE', 'ASK', 'INSERT', 'DELETE', 'WITH', 'USING', 'FROM', 'GROUP', 'ORDER', 'HAVING', 'LIMIT', 'OFFSET', 'LOAD', 'CLEAR', 'DROP', 'CREATE', 'ADD', 'MOVE', 'COPY']);
const RE = new RegExp([
  '(#[^\\n]*)',
  '(\\s+)',
  '(<[^<>"{}|^`\\\\\\s]*>)',
  '("""[\\s\\S]*?"""|\'\'\'[\\s\\S]*?\'\'\'|"(?:[^"\\\\\\n]|\\\\.)*"|\'(?:[^\'\\\\\\n]|\\\\.)*\')',
  '(@[A-Za-z]+(?:-[A-Za-z0-9]+)*)',
  '(\\^\\^)',
  '([?$][A-Za-z0-9_\\u00B7-\\uFFFF]+)',
  '(_:[A-Za-z0-9_][\\w.\\-]*)',
  '([+-]?(?:\\d+\\.\\d*(?:[eE][+-]?\\d+)?|\\.\\d+(?:[eE][+-]?\\d+)?|\\d+[eE][+-]?\\d+|\\d+))',
  '((?:[A-Za-z][\\w.\\-]*)?:(?:[\\w\\-:%]|\\\\.|\\.(?=[\\w\\-:%]))*)',
  '([A-Za-z_][A-Za-z0-9_]*)',
  '(\\|\\||&&|!=|<=|>=|[{}()\\[\\];,.*=<>!+\\-/|^])',
  '([\\s\\S])',
].join('|'), 'g');
const KINDS = ['c', 'ws', 'iri', 'str', 'lang', 'dt', 'var', 'bn', 'num', 'pn', 'word', 'p', 'x'];

function tokens(src) {
  const out = [];
  RE.lastIndex = 0;
  let m;
  while ((m = RE.exec(src))) {
    let k = 1;
    while (m[k] === undefined) k++;
    let kind = KINDS[k - 1];
    const t = m[0];
    if (kind === 'word') kind = t === 'a' || KW.has(t.toUpperCase()) ? 'k' : 'w';
    if (kind === 'lang' && (t === '@prefix' || t === '@base')) { let j = out.length - 1; while (j >= 0 && out[j].kind === 'ws') j--; if (j < 0 || out[j].kind !== 'str') kind = 'k'; }
    out.push({ kind, t });
  }
  return out;
}

const esc = (s) => s.replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
const CLS = { c: 'hl-c', iri: 'hl-i', str: 'hl-s', lang: 'hl-l', dt: 'hl-l', var: 'hl-v', bn: 'hl-b', num: 'hl-n', k: 'hl-k', p: 'hl-u' };
function span(tok, afterDt) {
  if (tok.kind === 'pn') {
    const i = tok.t.indexOf(':');
    const cls = afterDt ? 'hl-l' : 'hl-pn';
    return `<span class="${cls}"><span class="hl-px">${esc(tok.t.slice(0, i + 1))}</span>${esc(tok.t.slice(i + 1))}</span>`;
  }
  if (tok.kind === 'iri' && afterDt) return `<span class="hl-l">${esc(tok.t)}</span>`;
  const c = CLS[tok.kind];
  return c ? `<span class="${c}">${esc(tok.t)}</span>` : esc(tok.t);
}
function render(toks) {
  let h = '', dt = false;
  for (const tok of toks) {
    h += span(tok, dt);
    if (tok.kind !== 'ws') dt = tok.kind === 'dt';
  }
  return h;
}
function highlight(src) { return render(tokens(src)); }

const TERM = new Set(['iri', 'pn', 'str', 'num', 'var', 'bn', 'lang']);
const LOCAL = /^[A-Za-z0-9_](?:[A-Za-z0-9_\-:.]*[A-Za-z0-9_\-:])?$/;
function compact(iri, pairs, used) {
  for (const [n, base] of pairs) {
    if (iri.startsWith(base) && iri.length > base.length) {
      const local = iri.slice(base.length);
      if (LOCAL.test(local)) { used.add(n); return n + ':' + local; }
    }
  }
  return null;
}

function format(src, prefixes, turtle) {
  const all = tokens(src).filter((t) => t.kind !== 'ws');
  const declared = new Map();
  const body = [], lead = [];
  for (let i = 0; i < all.length; i++) {
    const t = all[i];
    const T = t.kind === 'k' ? t.t.toUpperCase() : '';
    if ((T === 'PREFIX' || T === '@PREFIX') && all[i + 1] && all[i + 2] && all[i + 2].kind === 'iri') {
      declared.set(all[i + 1].t.replace(/:$/, ''), all[i + 2].t.slice(1, -1));
      i += 2;
      if (T === '@PREFIX' && all[i + 1] && all[i + 1].t === '.') i++;
      continue;
    }
    if ((T === 'BASE' || T === '@BASE') && all[i + 1] && all[i + 1].kind === 'iri') { lead.push(t, all[i + 1]); i += 1; if (T === '@BASE' && all[i + 1] && all[i + 1].t === '.') i++; continue; }
    body.push(t);
  }
  const map = new Map(Object.entries(prefixes || {}));
  for (const [k, v] of declared) map.set(k, v);
  const pairs = [...map.entries()].sort((a, b) => b[1].length - a[1].length);
  const used = new Set();
  for (const t of body) {
    if (t.kind === 'pn') used.add(t.t.slice(0, t.t.indexOf(':')));
    if (t.kind === 'iri') {
      const q = compact(t.t.slice(1, -1), pairs, used);
      if (q) { t.kind = 'pn'; t.t = q; }
    }
  }
  const lines = [];
  const head = [...used].filter((n) => map.has(n)).sort();
  for (let i = 0; i < lead.length; i += 2) lines.push(turtle ? [{ kind: 'k', t: '@base' }, { kind: 'ws', t: ' ' }, lead[i + 1], { kind: 'ws', t: ' ' }, { kind: 'p', t: '.' }] : [{ kind: 'k', t: 'BASE' }, { kind: 'ws', t: ' ' }, lead[i + 1]]);
  for (const n of head) lines.push(turtle ? [{ kind: 'k', t: '@prefix' }, { kind: 'ws', t: ' ' }, { kind: 'pn', t: n + ':' }, { kind: 'ws', t: ' ' }, { kind: 'iri', t: '<' + map.get(n) + '>' }, { kind: 'ws', t: ' ' }, { kind: 'p', t: '.' }] : [{ kind: 'k', t: 'PREFIX' }, { kind: 'ws', t: ' ' }, { kind: 'pn', t: n + ':' }, { kind: 'ws', t: ' ' }, { kind: 'iri', t: '<' + map.get(n) + '>' }]);
  if (head.length || lead.length) lines.push([]);
  const top = turtle ? 0 : 1;

  let cur = [], depth = 0, paren = 0, brack = 0, cont = 0, afterClose = false;
  const ind = () => '  '.repeat(depth) + ' '.repeat(cont);
  const flush = () => { if (cur.length) { lines.push(cur); cur = []; } };
  const nl = () => { flush(); };
  const put = (tok, space) => {
    if (!cur.length) { const s = ind(); if (s) cur.push({ kind: 'ws', t: s }); }
    else if (space) cur.push({ kind: 'ws', t: ' ' });
    cur.push(tok);
  };
  let prev = null, subjStart = -1;
  for (let i = 0; i < body.length; i++) {
    const t = body[i];
    const T = t.kind === 'k' ? t.t.toUpperCase() : '';
    if (afterClose) {
      afterClose = false;
      if (!(t.t === '.' || t.t === ';' || t.t === ',' || T === 'UNION' || t.t === ')' || t.t === '}')) nl();
    }
    if (t.kind === 'c') { put(t, cur.length > 0); nl(); prev = t; continue; }
    if (paren === 0 && brack === 0 && depth > 0 && !turtle && BLOCK.has(T) && cur.length && prev && prev.t !== '{') { if (TERM.has(prev.kind) || prev.t === ']') put({ kind: 'p', t: '.' }, true); nl(); cont = 0; }
    if (paren === 0 && brack === 0 && depth === 0 && !turtle && CLAUSE.has(T) && cur.length && !(prev && prev.kind === 'k' && (prev.t.toUpperCase() === 'INSERT' || prev.t.toUpperCase() === 'DELETE' || prev.t.toUpperCase() === 'GROUP' || prev.t.toUpperCase() === 'ORDER'))) nl();
    if (t.t === '{' && t.kind === 'p') {
      put(t, cur.length > 0);
      nl(); depth++; cont = 0; prev = t; continue;
    }
    if (t.t === '}' && t.kind === 'p') {
      if (prev && paren === 0 && brack === 0 && (TERM.has(prev.kind) || prev.t === ']') && cur.length) put({ kind: 'p', t: '.' }, true);
      nl(); cont = 0; depth = Math.max(0, depth - 1);
      put(t, false); afterClose = true; prev = t; continue;
    }
    if (t.t === '(') { const sp = !(prev && (prev.kind === 'k' || prev.kind === 'pn' || prev.kind === 'iri' || prev.t === '(' || prev.t === '!')) && cur.length > 0; put(t, sp || (prev && prev.kind === 'k' && BLOCK.has(prev.t.toUpperCase()))); paren++; prev = t; continue; }
    if (t.t === ')') { put(t, false); paren = Math.max(0, paren - 1); prev = t; continue; }
    if (t.t === '[') { put(t, cur.length > 0); brack++; prev = t; continue; }
    if (t.t === ']') { put(t, prev && prev.t !== '['); brack = Math.max(0, brack - 1); prev = t; continue; }
    if (paren || brack) {
      const tight = t.t === ',' || t.kind === 'lang' || t.kind === 'dt' || (prev && (prev.t === '(' || prev.t === '!' || prev.kind === 'dt'));
      put(t, !tight); prev = t; continue;
    }
    if (t.t === '.' && t.kind === 'p') { put(t, true); nl(); cont = 0; subjStart = -1; if (turtle && depth === 0) lines.push([]); prev = t; continue; }
    if (t.t === ';' && t.kind === 'p') {
      put(t, true); nl();
      if (depth < top) { lines.push([]); cont = 0; }
      else cont = subjStart >= 0 ? subjStart : 2;
      prev = t; continue;
    }
    if (t.t === ',' && t.kind === 'p') { put(t, false); prev = t; continue; }
    if (t.kind === 'lang' || t.kind === 'dt' || (prev && prev.kind === 'dt')) { put(t, false); prev = t; continue; }
    const startTriple = depth >= top && (!cur.length || (prev && (prev.t === '{' || prev.t === '.'))) && cont === 0;
    put(t, cur.length > 0 && !(cur.length === 1 && cur[0].kind === 'ws'));
    if (startTriple && (t.kind === 'pn' || t.kind === 'iri' || t.kind === 'var' || t.kind === 'bn')) subjStart = t.t.length + 1 <= 40 ? t.t.length + 1 : 2;
    prev = t;
  }
  flush();
  while (lines.length && !lines[lines.length - 1].length) lines.pop();
  const text = lines.map((l) => l.map((x) => x.t).join('')).join('\n');
  const html = lines.map((l) => render(l)).join('\n');
  return { text, html };
}

function jsonHtml(v, opts) {
  opts = opts || {};
  const E = (x) => String(x).replace(/[&<>"]/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
  const P = (x) => `<span class="js-p">${x}</span>`;
  const str = (x) => `<span class="js-s">${E(JSON.stringify(x))}</span>`;
  const out = [];
  const walk = (x, ind, iriOk) => {
    if (x === null) { out.push('<span class="js-b">null</span>'); return; }
    if (typeof x === 'boolean') { out.push(`<span class="js-b">${x}</span>`); return; }
    if (typeof x === 'number') { out.push(`<span class="js-n">${x}</span>`); return; }
    if (typeof x === 'string') { out.push(iriOk && opts.iri ? opts.iri(x, E(JSON.stringify(x))) : str(x)); return; }
    const pad = '  '.repeat(ind + 1), end = '  '.repeat(ind);
    if (Array.isArray(x)) {
      if (!x.length) { out.push(P('[]')); return; }
      out.push(P('['), '\n');
      x.forEach((y, i) => { out.push(pad); walk(y, ind + 1, false); out.push(i < x.length - 1 ? P(',') : '', '\n'); });
      out.push(end, P(']'));
      return;
    }
    const ks = Object.keys(x);
    if (!ks.length) { out.push(P('{}')); return; }
    const uri = x.type === 'uri' && typeof x.value === 'string';
    out.push(P('{'), '\n');
    ks.forEach((k, i) => { out.push(pad, `<span class="js-k">${E(JSON.stringify(k))}</span>`, P(':'), ' '); walk(x[k], ind + 1, uri && k === 'value'); out.push(i < ks.length - 1 ? P(',') : '', '\n'); });
    out.push(end, P('}'));
  };
  walk(v, 0, false);
  return out.join('');
}

window.RdfFmt = { tokens, highlight, format, json: jsonHtml };
})();
