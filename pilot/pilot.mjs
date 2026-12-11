import http from "node:http";
import https from "node:https";
import zlib from "node:zlib";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import crypto from "node:crypto";
import { spawn, spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import { parseArgs } from "node:util";
import pgmod from "pg";
import { chromium } from "playwright";
import * as N3 from "n3";
import jsonld from "jsonld";

const ROOT = path.dirname(path.dirname(fileURLToPath(import.meta.url)));
const MODE = { san: false };
const PROCS = new Set();

function quadra_bin() {
  return process.env.PILOT_QUADRA_BIN || path.join(ROOT, MODE.san ? "build-san" : "build", "bin", "quadra");
}

function cli_cmd(...args) {
  return [quadra_bin(), ...args];
}

function mcp_cmd() {
  return [quadra_bin(), ["mcp"]];
}

function engine_app(run) {
  return "quadra-run:%" + run;
}
const SHOTS = path.join(ROOT, "var", "pilot");
const T0 = "2026-11-11T16:00:00+00:00";
const GROUPS = ["api", "rules", "reindex", "notfound", "ui", "nav", "narrow", "mcp", "busy", "detail", "offline", "fmt", "qback", "sclear", "inst", "selects", "termload", "rowclick", "vdiff", "approve", "codelinks", "terms", "gvis", "account"];

const FAILS = [];
const PASSES = [0];

function check(cond, what) {
  if (truthy(cond)) PASSES[0] += 1;
  else {
    FAILS.push(what);
    console.log("  FAIL", what);
  }
  return cond;
}

function truthy(x) {
  if (x == null || x === false || x === 0 || x === "" || Number.isNaN(x)) return false;
  if (Array.isArray(x) || typeof x === "string") return x.length > 0;
  if (x instanceof Map || x instanceof Set) return x.size > 0;
  if (typeof x === "object" && Object.getPrototypeOf(x) === Object.prototype) return Object.keys(x).length > 0;
  return true;
}

function eq(a, b) {
  if (a === b) return true;
  if (a == null || b == null) return a == b;
  if (typeof a === "number" && typeof b === "boolean") return a === +b;
  if (typeof a === "boolean" && typeof b === "number") return +a === b;
  if (typeof a !== "object" || typeof b !== "object") return false;
  if (Array.isArray(a) !== Array.isArray(b)) return false;
  if (Array.isArray(a)) return a.length === b.length && a.every((x, i) => eq(x, b[i]));
  if (a instanceof Set && b instanceof Set) return a.size === b.size && [...a].every((x) => b.has(x));
  const ka = Object.keys(a), kb = Object.keys(b);
  return ka.length === kb.length && ka.every((k) => Object.prototype.hasOwnProperty.call(b, k) && eq(a[k], b[k]));
}

function py_in(x, c) {
  if (c == null) throw new TypeError("argument of type 'NoneType' is not iterable");
  if (typeof c === "string") return c.includes(x);
  if (Array.isArray(c)) return c.some((y) => eq(x, y));
  if (c instanceof Set || c instanceof Map) return c.has(x);
  return Object.prototype.hasOwnProperty.call(c, x);
}

function pyrepr(x) {
  if (x === undefined) return "None";
  if (typeof x === "string") return x;
  try {
    const s = JSON.stringify(x, (k, v) => (v instanceof Set ? [...v] : v instanceof Map ? Object.fromEntries(v) : typeof v === "bigint" ? String(v) : v));
    return s === undefined ? String(x) : s;
  } catch {
    return String(x);
  }
}

function cmp(a, b) {
  if (Array.isArray(a) && Array.isArray(b)) {
    for (let i = 0; i < Math.min(a.length, b.length); i++) {
      const c = cmp(a[i], b[i]);
      if (c) return c;
    }
    return a.length - b.length;
  }
  if (a == null && b == null) return 0;
  return a < b ? -1 : a > b ? 1 : 0;
}

function sorted(it, key, reverse) {
  const a = [...it];
  const k = key || ((x) => x);
  a.sort((x, y) => cmp(k(x), k(y)));
  if (reverse) a.reverse();
  return a;
}

function range(a, b, step = 1) {
  if (b === undefined) [a, b] = [0, a];
  const out = [];
  if (step > 0) for (let i = a; i < b; i += step) out.push(i);
  else for (let i = a; i > b; i += step) out.push(i);
  return out;
}

function zip(...xs) {
  const n = Math.min(...xs.map((x) => x.length));
  return range(n).map((i) => xs.map((x) => x[i]));
}

function sum(a) {
  let s = 0;
  for (const x of a) s += +x;
  return s;
}

function count(s, sub) {
  if (!sub) return s.length + 1;
  let n = 0, i = 0;
  while ((i = s.indexOf(sub, i)) !== -1) {
    n++;
    i += sub.length;
  }
  return n;
}

function split(s, sep, max) {
  if (sep == null) {
    const parts = s.trim().split(/\s+/).filter((x) => x);
    return parts;
  }
  const parts = s.split(sep);
  if (max != null && parts.length > max + 1) return [...parts.slice(0, max), parts.slice(max).join(sep)];
  return parts;
}

function splitlines(s) {
  const a = s.split(/\r\n|\r|\n/);
  if (a.length && a[a.length - 1] === "") a.pop();
  return a;
}

function mono() {
  return performance.now() / 1000;
}

function asleep(sec) {
  return new Promise((r) => setTimeout(r, sec * 1000));
}

async function wait_for(p, sec) {
  let t;
  try {
    return await Promise.race([p, new Promise((_, rej) => (t = setTimeout(() => rej(new TimeoutError(`timed out after ${sec}s`)), sec * 1000)))]);
  } finally {
    clearTimeout(t);
  }
}

class TimeoutError extends Error {
  constructor(m) {
    super(m);
    this.name = "TimeoutError";
  }
}

class Event {
  constructor() {
    this._set = false;
    this._w = [];
  }
  set() {
    this._set = true;
    for (const w of this._w.splice(0)) w();
  }
  clear() {
    this._set = false;
  }
  is_set() {
    return this._set;
  }
  wait() {
    return this._set ? Promise.resolve(true) : new Promise((r) => this._w.push(() => r(true)));
  }
}

function sha256(s, n) {
  const h = crypto.createHash("sha256").update(s).digest("hex");
  return n ? h.slice(0, n) : h;
}

function md5(s) {
  return crypto.createHash("md5").update(s).digest("hex");
}

function quote(s, safe = "/") {
  const ok = /[A-Za-z0-9_.\-~]/;
  let out = "";
  for (const b of Buffer.from(String(s), "utf8")) {
    const c = String.fromCharCode(b);
    out += b < 128 && (ok.test(c) || safe.includes(c)) ? c : "%" + b.toString(16).toUpperCase().padStart(2, "0");
  }
  return out;
}

function quote_plus(s, safe = "") {
  return quote(String(s), safe + " ").replace(/ /g, "+");
}

function qv(v) {
  if (v === true) return "true";
  if (v === false) return "false";
  if (v == null) return "";
  return String(v);
}

function urlencode(params) {
  const out = [];
  for (const [k, v] of Array.isArray(params) ? params : Object.entries(params)) {
    if (Array.isArray(v)) for (const x of v) out.push(quote_plus(k) + "=" + quote_plus(qv(x)));
    else out.push(quote_plus(k) + "=" + quote_plus(qv(v)));
  }
  return out.join("&");
}

function parse_qs(q) {
  const out = {};
  for (const [k, v] of new URLSearchParams(q)) (out[k] ||= []).push(v);
  return out;
}

function read(p) {
  return fs.readFileSync(p, "utf8");
}

function write(p, s) {
  fs.writeFileSync(p, s);
}

function makedirs(d) {
  fs.mkdirSync(d, { recursive: true });
}

function rmtree(d) {
  fs.rmSync(d, { recursive: true, force: true });
}

function mkdtemp(prefix) {
  return fs.mkdtempSync(path.join(os.tmpdir(), prefix));
}

function which(cmd) {
  const r = spawnSync("sh", ["-c", `command -v ${cmd}`], { encoding: "utf8" });
  return r.status === 0 ? r.stdout.trim() : null;
}

function port_free(port) {
  const r = spawnSync("lsof", ["-nP", `-iTCP:${port}`, "-sTCP:LISTEN"], { encoding: "utf8" });
  return !(r.stdout || "").trim();
}

class Headers_ {
  constructor(raw) {
    this.raw = raw || {};
  }
  get(k, d) {
    const v = this.raw[k.toLowerCase()];
    if (v === undefined) return d === undefined ? null : d;
    return Array.isArray(v) ? v.join(", ") : String(v);
  }
  get_list(k) {
    const v = this.raw[k.toLowerCase()];
    return v === undefined ? [] : Array.isArray(v) ? v : [String(v)];
  }
  has(k) {
    return this.raw[k.toLowerCase()] !== undefined;
  }
  items() {
    return Object.entries(this.raw);
  }
}

class Cookies {
  constructor(src) {
    this.m = new Map();
    if (src instanceof Cookies) for (const [k, v] of src.m) this.m.set(k, v);
    else if (src) for (const [k, v] of Object.entries(src)) this.m.set(k, v);
  }
  get(k, d) {
    return this.m.has(k) ? this.m.get(k) : d === undefined ? null : d;
  }
  set(k, v) {
    this.m.set(k, v);
  }
  delete(k) {
    this.m.delete(k);
  }
  clear() {
    this.m.clear();
  }
  has(k) {
    return this.m.has(k);
  }
  keys() {
    return [...this.m.keys()];
  }
  get size() {
    return this.m.size;
  }
  header() {
    return [...this.m].map(([k, v]) => `${k}=${v}`).join("; ");
  }
  absorb(setCookies) {
    for (const sc of setCookies) {
      const [kv, ...attrs] = sc.split(";");
      const i = kv.indexOf("=");
      const k = kv.slice(0, i).trim(), v = kv.slice(i + 1).trim();
      let gone = false;
      for (const a of attrs) {
        const [ak, av] = a.trim().split("=");
        if (ak.toLowerCase() === "max-age" && +av <= 0) gone = true;
        if (ak.toLowerCase() === "expires" && Date.parse(av) < Date.now()) gone = true;
      }
      if (gone) this.m.delete(k);
      else this.m.set(k, v);
    }
  }
}

class Resp {
  constructor(status, headers, body, url) {
    this.status_code = status;
    this.headers = new Headers_(headers);
    this.content = body;
    this.url = url;
    this._text = null;
    this.cookies = new Cookies();
    this.cookies.absorb(this.headers.get_list("set-cookie"));
  }
  get text() {
    if (this._text === null) this._text = this.content.toString("utf8");
    return this._text;
  }
  json() {
    return JSON.parse(this.text);
  }
  get is_success() {
    return this.status_code >= 200 && this.status_code < 300;
  }
}

class HTTPError extends Error {
  constructor(m, cause) {
    super(m);
    this.name = "HTTPError";
    this.cause = cause;
  }
}

function decoder(enc) {
  if (enc === "gzip" || enc === "x-gzip") return zlib.createGunzip();
  if (enc === "deflate") return zlib.createInflate();
  if (enc === "br") return zlib.createBrotliDecompress();
  return null;
}

class StreamResp {
  constructor(res, req, url, timer) {
    this.res = res;
    this.req = req;
    this.status_code = res.statusCode;
    this.headers = new Headers_(res.headers);
    this.url = url;
    this.timer = timer;
    const d = decoder(res.headers["content-encoding"]);
    this.body = d ? res.pipe(d) : res;
  }
  async *aiter_bytes() {
    for await (const c of this.body) yield c;
  }
  async *aiter_lines() {
    let buf = "";
    for await (const c of this.body) {
      buf += c.toString("utf8");
      let i;
      while ((i = buf.search(/\r\n|\n|\r/)) !== -1) {
        const m = buf.match(/\r\n|\n|\r/);
        yield buf.slice(0, i);
        buf = buf.slice(i + m[0].length);
      }
    }
    if (buf) yield buf;
  }
  async aread() {
    const chunks = [];
    for await (const c of this.body) chunks.push(c);
    this.content = Buffer.concat(chunks);
    return this.content;
  }
  get text() {
    return (this.content || Buffer.alloc(0)).toString("utf8");
  }
  json() {
    return JSON.parse(this.text);
  }
  aclose() {
    clearTimeout(this.timer);
    this.req.destroy();
    this.res.destroy();
  }
}

class Http {
  constructor(o = {}) {
    this.base = o.base_url || "";
    this.hdrs = o.headers || {};
    this.timeout = o.timeout ?? 5;
    this.cookies = new Cookies(o.cookies);
    this.verify = o.verify;
    this.agents = { "http:": new http.Agent({ keepAlive: true }), "https:": new https.Agent({ keepAlive: true, ca: o.verify && o.verify !== true ? fs.readFileSync(o.verify) : undefined }) };
  }
  _prep(method, p, o = {}) {
    let url = /^https?:\/\//.test(p) ? p : this.base.replace(/\/$/, "") + (p.startsWith("/") || !p ? p : "/" + p);
    if (o.params && (Array.isArray(o.params) ? o.params.length : Object.keys(o.params).length)) url += (url.includes("?") ? "&" : "?") + urlencode(o.params);
    const h = {};
    const put = (k, v) => {
      for (const x of Object.keys(h)) if (x.toLowerCase() === k.toLowerCase()) delete h[x];
      if (v != null) h[k] = String(v);
    };
    put("Accept", "*/*");
    put("Accept-Encoding", "gzip, deflate");
    put("User-Agent", "pilot");
    for (const [k, v] of Object.entries(this.hdrs)) put(k, v);
    let body = null;
    if (o.json !== undefined) {
      body = Buffer.from(JSON.stringify(o.json));
      put("Content-Type", "application/json");
    } else if (o.data !== undefined) {
      if (typeof o.data === "string" || Buffer.isBuffer(o.data)) body = Buffer.from(o.data);
      else {
        body = Buffer.from(urlencode(o.data));
        put("Content-Type", "application/x-www-form-urlencoded");
      }
    } else if (o.content !== undefined) body = Buffer.isBuffer(o.content) ? o.content : Buffer.from(String(o.content));
    for (const [k, v] of Object.entries(o.headers || {})) put(k, v);
    const jar = o.cookies ? new Cookies(o.cookies) : this.cookies;
    if (jar.size && !Object.keys(h).some((k) => k.toLowerCase() === "cookie")) put("Cookie", jar.header());
    if (body !== null || ["POST", "PUT", "PATCH"].includes(method.toUpperCase())) put("Content-Length", body ? body.length : 0);
    return { url, h, body, timeout: (o.timeout ?? this.timeout) * 1000 };
  }
  _send(method, p, o, stream) {
    const { url, h, body, timeout } = this._prep(method, p, o);
    const u = new URL(url);
    const mod = u.protocol === "https:" ? https : http;
    return new Promise((resolve, reject) => {
      let done = false;
      const fail = (e) => {
        if (!done) {
          done = true;
          clearTimeout(timer);
          reject(e instanceof HTTPError ? e : new HTTPError(`${method} ${url}: ${e.message || e.code}`, e));
        }
      };
      const req = mod.request(u, { method: method.toUpperCase(), headers: h, agent: this.agents[u.protocol] }, (res) => {
        this.cookies.absorb([].concat(res.headers["set-cookie"] || []));
        if (stream) {
          done = true;
          resolve(new StreamResp(res, req, url, timer));
          return;
        }
        const d = decoder(res.headers["content-encoding"]);
        const src = d ? res.pipe(d) : res;
        const chunks = [];
        src.on("data", (c) => chunks.push(c));
        src.on("end", () => {
          if (!done) {
            done = true;
            clearTimeout(timer);
            resolve(new Resp(res.statusCode, res.headers, Buffer.concat(chunks), url));
          }
        });
        src.on("error", fail);
        res.on("error", fail);
      });
      const timer = setTimeout(() => {
        fail(new TimeoutError(`${method} ${url} timed out after ${timeout / 1000}s`));
        req.destroy();
      }, timeout);
      req.on("error", fail);
      if (body) req.write(body);
      req.end();
    });
  }
  request(method, p, o = {}) {
    return this._send(method, p, o, false);
  }
  stream(method, p, o = {}) {
    return this._send(method, p, o, true);
  }
  get(p, o) {
    return this.request("GET", p, o);
  }
  post(p, o) {
    return this.request("POST", p, o);
  }
  put(p, o) {
    return this.request("PUT", p, o);
  }
  patch(p, o) {
    return this.request("PATCH", p, o);
  }
  delete(p, o) {
    return this.request("DELETE", p, o);
  }
  head(p, o) {
    return this.request("HEAD", p, o);
  }
  options(p, o) {
    return this.request("OPTIONS", p, o);
  }
  aclose() {
    for (const a of Object.values(this.agents)) a.destroy();
  }
}

class Api {
  constructor(base) {
    this.base = base;
    this.c = new Map();
  }
  as_(token, h = {}) {
    const key = JSON.stringify([token, Object.entries(h).sort()]);
    if (!this.c.has(key)) this.c.set(key, new Http({ base_url: this.base, headers: { Authorization: `Bearer ${token}`, ...h }, timeout: 60 }));
    return this.c.get(key);
  }
  async close() {
    for (const c of this.c.values()) c.aclose();
  }
}

async function j(r) {
  try {
    return r.json();
  } catch {
    return { _text: r.text };
  }
}

class CalledProcessError extends Error {
  constructor(cmd, r) {
    super(`command ${cmd.join(" ")} exited ${r.returncode}: ${(r.stderr || "").slice(-500)}`);
    this.name = "CalledProcessError";
    this.returncode = r.returncode;
    this.stdout = r.stdout;
    this.stderr = r.stderr;
  }
}

function run(cmd, o = {}) {
  return new Promise((resolve, reject) => {
    const p = spawn(cmd[0], cmd.slice(1), { cwd: o.cwd || ROOT, env: o.env || process.env, stdio: [o.input != null ? "pipe" : "ignore", "pipe", "pipe"] });
    PROCS.add(p);
    const out = [], err = [];
    p.stdout.on("data", (c) => out.push(c));
    p.stderr.on("data", (c) => err.push(c));
    let timer = null;
    if (o.timeout) timer = setTimeout(() => p.kill("SIGKILL"), o.timeout * 1000);
    p.on("error", (e) => {
      PROCS.delete(p);
      reject(e);
    });
    p.on("close", (code, sig) => {
      PROCS.delete(p);
      clearTimeout(timer);
      const r = { returncode: code ?? -1, signal: sig, stdout_bytes: Buffer.concat(out), stdout: Buffer.concat(out).toString("utf8"), stderr: Buffer.concat(err).toString("utf8") };
      if (o.check && r.returncode !== 0) reject(new CalledProcessError(cmd, r));
      else resolve(r);
    });
    if (o.input != null) {
      p.stdin.on("error", () => {});
      p.stdin.end(o.input);
    }
  });
}

function run_sync(cmd, o = {}) {
  const r = spawnSync(cmd[0], cmd.slice(1), { cwd: o.cwd || ROOT, env: o.env || process.env, input: o.input, encoding: "utf8", maxBuffer: 1 << 30, stdio: [o.input != null ? "pipe" : "ignore", "pipe", "pipe"] });
  const res = { returncode: r.status ?? -1, stdout: r.stdout || "", stderr: r.stderr || "" };
  if (o.check && res.returncode !== 0) throw new CalledProcessError(cmd, res);
  return res;
}

class Proc {
  constructor(cmd, o = {}) {
    const out = o.log ? fs.openSync(o.log, "w") : o.stdout === "pipe" ? "pipe" : "ignore";
    const err = o.log ? out : o.stderr === "pipe" ? "pipe" : "ignore";
    this.p = spawn(cmd[0], cmd.slice(1), { cwd: o.cwd || ROOT, env: o.env || process.env, stdio: [o.stdin === "pipe" ? "pipe" : "ignore", out, err] });
    if (o.log) fs.closeSync(out);
    PROCS.add(this.p);
    this.pid = this.p.pid;
    this.returncode = null;
    this.stdin = this.p.stdin;
    this.stdout = this.p.stdout;
    this.stderr = this.p.stderr;
    this._out = [];
    this._err = [];
    if (this.stdout) this.stdout.on("data", (c) => this._out.push(c));
    if (this.stderr) this.stderr.on("data", (c) => this._err.push(c));
    this._exit = new Promise((r) => {
      this.p.on("exit", (code, sig) => {
        this.returncode = code ?? (sig ? -1 : 0);
        PROCS.delete(this.p);
        r(this.returncode);
      });
      this.p.on("error", () => {
        this.returncode = -1;
        PROCS.delete(this.p);
        r(-1);
      });
    });
  }
  poll() {
    return this.returncode;
  }
  terminate() {
    if (this.returncode === null) this.p.kill("SIGTERM");
  }
  kill() {
    if (this.returncode === null) this.p.kill("SIGKILL");
  }
  async wait(timeout) {
    if (timeout == null) return this._exit;
    return wait_for(this._exit, timeout);
  }
  async stop(timeout = 5) {
    this.terminate();
    try {
      await this.wait(timeout);
    } catch {
      this.kill();
      await this._exit;
    }
  }
  async communicate(input, timeout) {
    if (this.stdin) this.stdin.end(input ?? "");
    await (timeout == null ? this._exit : wait_for(this._exit, timeout));
    await new Promise((r) => setImmediate(r));
    return [Buffer.concat(this._out).toString("utf8"), Buffer.concat(this._err).toString("utf8")];
  }
}

function popen(cmd, o = {}) {
  return new Proc(cmd, o);
}

function rss_kb(pid) {
  const r = spawnSync("ps", ["-o", "rss=", "-p", String(pid)], { encoding: "utf8" });
  return parseInt((r.stdout || "").trim() || "0", 10);
}

pgmod.types.setTypeParser(20, (v) => parseInt(v, 10));
pgmod.types.setTypeParser(1700, (v) => parseFloat(v));
pgmod.types.setTypeParser(1016, (v) => pgmod.types.getTypeParser(1007)(v));
pgmod.types.setTypeParser(1231, (v) => pgmod.types.getTypeParser(1022)(v));

function pg_sql(sql, params) {
  if (params == null) return [sql, undefined];
  const vals = [];
  if (Array.isArray(params)) {
    let i = 0;
    const s = sql.replace(/%%|%s/g, (m) => (m === "%%" ? "%" : (vals.push(params[i++]), "$" + vals.length)));
    return [s, vals];
  }
  const idx = {};
  const s = sql.replace(/%%|%\((\w+)\)s/g, (m, k) => {
    if (m === "%%") return "%";
    if (!(k in idx)) {
      vals.push(params[k]);
      idx[k] = vals.length;
    }
    return "$" + idx[k];
  });
  return [s, vals];
}

class Db {
  constructor(url, o = {}) {
    this.client = new pgmod.Client({ connectionString: url, options: o.options });
    this.autocommit = o.autocommit ?? false;
    this.intx = false;
    this.client.on("error", () => {});
    this.notices = [];
    this.client.on("notice", (n) => this.notices.push(n));
  }
  async connect() {
    await this.client.connect();
    return this;
  }
  async execute(sql, params) {
    if (!this.autocommit && !this.intx) {
      await this.client.query("BEGIN");
      this.intx = true;
    }
    const [s, v] = pg_sql(sql, params);
    const r = await this.client.query({ text: s, values: v, rowMode: "array" });
    const rr = Array.isArray(r) ? r[r.length - 1] : r;
    return new DbResult(rr);
  }
  async one(sql, params) {
    return (await this.execute(sql, params)).fetchone();
  }
  async all(sql, params) {
    return (await this.execute(sql, params)).fetchall();
  }
  async commit() {
    if (this.intx) {
      this.intx = false;
      await this.client.query("COMMIT");
    }
  }
  async rollback() {
    if (this.intx) {
      this.intx = false;
      await this.client.query("ROLLBACK");
    }
  }
  async close() {
    try {
      await this.client.end();
    } catch {}
  }
}

class DbResult {
  constructor(r) {
    this.rows = r.rows || [];
    this.rowcount = r.rowCount ?? -1;
    this.fields = (r.fields || []).map((f) => f.name);
  }
  fetchone() {
    return this.rows.length ? this.rows[0] : null;
  }
  fetchall() {
    return this.rows;
  }
}

async function pg_connect(url, o = {}) {
  return new Db(url, o).connect();
}

async function with_db(url, o, fn) {
  const c = await pg_connect(url, o);
  try {
    const r = await fn(c);
    await c.commit();
    return r;
  } catch (e) {
    await c.rollback().catch(() => {});
    throw e;
  } finally {
    await c.close();
  }
}

function mcp_env() {
  const e = {};
  for (const k of ["HOME", "LOGNAME", "PATH", "SHELL", "TERM", "USER"]) if (process.env[k] !== undefined) e[k] = process.env[k];
  return e;
}

class McpSession {
  constructor(o) {
    this.p = spawn(o.command, o.args || [], { cwd: o.cwd || ROOT, env: o.env || mcp_env(), stdio: ["pipe", "pipe", "inherit"] });
    PROCS.add(this.p);
    this.p.on("exit", () => {
      PROCS.delete(this.p);
      for (const w of this.wait.values()) w.reject(new Error("mcp server exited"));
      this.wait.clear();
    });
    this.p.stdin.on("error", () => {});
    this.id = 0;
    this.wait = new Map();
    let buf = "";
    this.p.stdout.on("data", (c) => {
      buf += c.toString("utf8");
      let i;
      while ((i = buf.indexOf("\n")) !== -1) {
        const ln = buf.slice(0, i);
        buf = buf.slice(i + 1);
        let m;
        try {
          m = JSON.parse(ln);
        } catch {
          continue;
        }
        if (m && m.id != null && this.wait.has(m.id)) {
          const w = this.wait.get(m.id);
          this.wait.delete(m.id);
          if (m.error) {
            const e = new Error(m.error.message || pyrepr(m.error));
            e.mcp = m.error;
            w.reject(e);
          } else w.resolve(m.result);
        }
      }
    });
  }
  send(method, params) {
    const id = ++this.id;
    return new Promise((resolve, reject) => {
      this.wait.set(id, { resolve, reject });
      this.p.stdin.write(JSON.stringify({ jsonrpc: "2.0", id, method, params }) + "\n");
    });
  }
  notify(method, params) {
    this.p.stdin.write(JSON.stringify({ jsonrpc: "2.0", method, params }) + "\n");
  }
  async initialize() {
    const r = await this.send("initialize", { protocolVersion: "2025-06-18", capabilities: {}, clientInfo: { name: "pilot", version: "1" } });
    this.notify("notifications/initialized", {});
    return r;
  }
  call_tool(name, args) {
    return this.send("tools/call", { name, arguments: args || {} });
  }
  list_tools() {
    return this.send("tools/list", {});
  }
  list_resources() {
    return this.send("resources/list", {});
  }
  read_resource(uri) {
    return this.send("resources/read", { uri });
  }
  list_prompts() {
    return this.send("prompts/list", {});
  }
  get_prompt(name, args) {
    return this.send("prompts/get", { name, arguments: args || {} });
  }
  async close() {
    try {
      this.p.stdin.end();
    } catch {}
    const exited = new Promise((r) => (this.p.exitCode !== null || this.p.signalCode !== null ? r() : this.p.once("exit", r)));
    try {
      await wait_for(exited, 2);
    } catch {
      this.p.kill("SIGTERM");
      try {
        await wait_for(exited, 2);
      } catch {
        this.p.kill("SIGKILL");
      }
    }
  }
}

async function mcp_session(o) {
  return new McpSession(o);
}

async function rdf_count(text, fmt) {
  if (fmt === "json-ld") return (await jsonld.toRDF(JSON.parse(text), {})).length;
  const format = { turtle: "text/turtle", nt: "application/n-triples", nquads: "application/n-quads", trig: "application/trig" }[fmt];
  return new N3.Parser({ format }).parse(text).length;
}

function is_fn_body(s) {
  return /^\s*(async\s+)?(function\b|[A-Za-z_$][\w$]*\s*=>|\([^()]*\)\s*=>)/.test(s);
}

function as_fn(x) {
  return typeof x === "string" && is_fn_body(x) ? new Function("return (" + x + ")")() : x;
}

let PATCHED = false;

function patch_pw(objs) {
  if (PATCHED) return;
  PATCHED = true;
  const seen = new Set();
  for (const o of objs) {
    for (let proto = Object.getPrototypeOf(o); proto && proto !== Object.prototype; proto = Object.getPrototypeOf(proto)) {
      if (seen.has(proto)) continue;
      seen.add(proto);
      for (const [m, at] of [["evaluate", 0], ["evaluateHandle", 0], ["waitForFunction", 0], ["evaluateAll", 0], ["$eval", 1], ["$$eval", 1]]) {
        if (!Object.prototype.hasOwnProperty.call(proto, m)) continue;
        const orig = proto[m];
        proto[m] = function (...a) {
          a[at] = as_fn(a[at]);
          return orig.apply(this, a);
        };
      }
    }
  }
}

async function launch() {
  const browser = await chromium.launch({ headless: true });
  const ctx = await browser.newContext();
  const pg = await ctx.newPage();
  await pg.setContent("<p>x</p>");
  const el = await pg.$("p");
  const h = await pg.evaluateHandle(() => window);
  patch_pw([pg, pg.mainFrame(), pg.locator("p"), el, h]);
  await ctx.close();
  return browser;
}

const FIXTURE_CONFIG = "pilot/fixture/config.yaml";
const SEEDS = { pilot: [FIXTURE_CONFIG, "pilot/fixture"], dgs_fw: ["examples/two-teams/firmware.yaml", "examples/two-teams/firmware"],
  dgs_ce: ["examples/two-teams/ce.yaml", "examples/two-teams/ce"], pilot_ixboot: [FIXTURE_CONFIG, "pilot/fixture"],
  pilot_ixfw: ["examples/two-teams/firmware.yaml", "examples/two-teams/firmware"] };
const TEAM_GROUPS = ["ontology", "graphs", "catalog", "federate", "teamui", "wb", "teammcp", "pin", "deploy", "vector"];
const BULK_GROUPS = ["bulk", "stream"];
const QUERY_GROUPS = ["qvalid", "qacl", "qvis", "qfilter"];
const QPERF_GROUPS = ["qperf", "qjoin"];

function walk(d) {
  const out = [];
  const go = (p) => {
    for (const n of fs.readdirSync(p).sort()) {
      const f = path.join(p, n);
      if (fs.statSync(f).isDirectory()) go(f);
      else out.push(f);
    }
  };
  go(d);
  return out;
}

function seed_hash(schema = "pilot") {
  const [cfg, ex] = SEEDS[schema];
  const h = crypto.createHash("sha256");
  const srcs = ["changes.c", "seed.c", "rules.c", "config.c", "update.c", "load.c", "ix.c", "ontology.c", "catalog.c", "validate.c", "terms.c", "yaml.c"].map((n) => "quadra/" + n);
  h.update("c");
  for (const rel of [cfg, ex + "/seed.yaml", "quadra/sql/schema.sql", ...srcs]) h.update(fs.readFileSync(path.join(ROOT, rel)));
  for (const sub of ["data", "files"]) {
    const d = path.join(ROOT, ex, sub);
    if (fs.existsSync(d) && fs.statSync(d).isDirectory()) for (const n of fs.readdirSync(d).sort()) h.update(fs.readFileSync(path.join(d, n)));
  }
  if (schema !== "pilot") {
    const od = path.join(ROOT, "examples/two-teams/ontologies");
    for (const f of walk(od)) {
      h.update(path.relative(od, f));
      h.update(fs.readFileSync(f));
    }
  }
  return h.digest("hex").slice(0, 16);
}

async function meta_get(db, schema, key) {
  try {
    return await with_db(db, { autocommit: true }, async (c) => {
      const r = await c.one(`select val from ${schema}.meta where key = %s`, [key]);
      return r ? r[0] : null;
    });
  } catch {
    return null;
  }
}

async function meta_set(db, schema, key, val) {
  await with_db(db, { autocommit: true }, (c) => c.execute(`insert into ${schema}.meta values (%s, %s) on conflict (key) do update set val = excluded.val`, [key, val]));
}

async function ensure_seed(env, db, schema = "pilot") {
  const [cfg, ex] = SEEDS[schema];
  const want = seed_hash(schema);
  const have = await meta_get(db, schema, "pilot_seed");
  if (have === want) return false;
  console.log(`seeding ${schema} schema`);
  await run(cli_cmd("--schema", schema, "--config", cfg, "init", "--reset", "--example", ex), { cwd: ROOT, env, check: true });
  await with_db(db, { autocommit: true }, async (c) => {
    await c.execute(`insert into ${schema}.meta values ('pilot_seed', %s) on conflict (key) do update set val = excluded.val`, [want]);
    await c.execute(`delete from ${schema}.admin_mark where name <> 'seed'`);
    for (const [t] of await c.all("select tablename from pg_tables where schemaname = %s", [schema])) await c.execute(`analyze ${schema}.${t}`);
  });
  return true;
}

async function wait_ready(pg, view, after) {
  try {
    await pg.waitForFunction(([v, a]) => {
      const r = document.documentElement.dataset.ready || "";
      const [n, s] = r.split(":");
      return n === v && +s > a;
    }, [view, after], { timeout: 8000 });
  } catch (e) {
    const cur = await pg.evaluate("document.documentElement.dataset.ready").catch(() => "?");
    const err = await pg.evaluate("(document.querySelector('.banner.red, .err, .qerr') || {}).textContent || ''").catch(() => "");
    throw new Error(`waiting for ${view} after ${after} at ${pg.url()}: ready=${cur} ${err}`);
  }
}

async function seq(pg) {
  const r = await pg.evaluate("document.documentElement.dataset.ready || ':0'");
  return parseInt(r.split(":")[1] || "0", 10) || 0;
}

async function nav(pg, base, p, view) {
  const s = await seq(pg);
  await pg.goto(base + p);
  await wait_ready(pg, view, s === 0 ? 0 : -1);
}

async function click_wait(pg, selector, view) {
  const s = await seq(pg);
  await pg.click(selector);
  await wait_ready(pg, view, s);
}

function errmsg(e) {
  return `${e && e.name ? e.name : "Error"}: ${String(e && e.message !== undefined ? e.message : e).slice(0, 300)}${e && e.stack ? " at " + e.stack.split("\n").filter((l) => l.includes("pilot.mjs")).map((l) => (l.match(/:(\d+):\d+\)?$/) || [, "?"])[1]).join(",") : ""}`;
}
async function g_notfound(A, base) {
  const is_dict = (x) => x !== null && typeof x === "object" && !Array.isArray(x);
  const tb = A.as_("dev-admin");
  for (const [m, path] of [["GET", "/api/export"], ["GET", "/api/nonexistent"], ["POST", "/api/nope/deeper"], ["DELETE", "/api/x"], ["GET", "/sparql/extra"]]) {
    const r = await tb.request(m, path);
    const b = await j(r);
    check(r.status_code === 404 && r.headers.get("content-type", "").startsWith("application/json") && is_dict(b) && b.error === "not found", `notfound: ${m} ${path} -> 404 JSON (${r.status_code} ${pyrepr(r.headers.get("content-type"))})`);
  }
  let r = await tb.post("/api/changesets/counts");
  let b = await j(r);
  check(r.status_code === 405 && is_dict(b) && py_in("error", b), `notfound: POST on GET-only API route -> 405 JSON (${r.status_code})`);
  r = await tb.get("/api/changesets/counts");
  check(r.status_code === 200 && r.headers.get("content-type", "").startsWith("application/json"), "notfound: known API route still answers");
  for (const [path, params, param] of [["/api/diff", { to: 1 }, "from"], ["/api/diff", { from: 0 }, "to"], ["/api/diff", { from: "x", to: 1 }, "from"],
    ["/api/diff", { from: 0, to: 99999 }, "to"], ["/api/diff", { from: -1, to: 1 }, "from"], ["/api/diff", { from: 0, to: 1, size: "big" }, "size"],
    ["/api/diff", { from: 0, to: 1, after: "1.2" }, "after"], ["/api/diff/count", { from: 0 }, "to"], ["/api/diff/count", { from: 0, to: "y" }, "to"]]) {
    const r = await tb.get(path, { params });
    const b = await j(r);
    check(r.status_code === 400 && r.headers.get("content-type", "").startsWith("application/json") && is_dict(b) && truthy(b.error) && b.param === param,
      `notfound: ${path} ${pyrepr(params)} -> 400 JSON param=${param} (${r.status_code} ${pyrepr(b)})`);
  }
  r = await tb.get("/api/diff", { params: { from: 0, to: 1, size: 5 } });
  b = await j(r);
  check(r.status_code === 200 && b.items.length <= 5, "notfound: valid diff still answers");
  for (const path of ["/audit", "/terms/x/y"]) {
    const r = await tb.get(path);
    check(r.status_code === 200 && r.headers.get("content-type", "").includes("text/html"), `notfound: SPA fallback serves ${path}`);
  }
  r = await tb.get("/sparql", { params: { query: "ASK {}" }, headers: { Accept: "application/sparql-results+json" } });
  check(r.status_code === 200, `notfound: /sparql endpoint still answers (${r.status_code})`);
}

async function g_api(A, base) {
  const tb = A.as_("dev-admin");
  const km = A.as_("dev-steward2");
  const av = A.as_("dev-contributor");
  const ag = A.as_("dev-moda-fw-agent", { "X-Onto-Model": "pilot-model", "X-Onto-Prompt-Hash": "abc123" });
  const ci = A.as_("dev-coverage-ci");
  const cl = A.as_("dev-code-linker");
  const rg = A.as_("dev-regdb-ingest");
  const od = A.as_("dev-onto-demo");
  const s = await j(await tb.get("/api/session"));
  check(s.instance.name === "Example Firmware" && truthy(s.person.board), "session: instance name from config, admin on board");
  const head0 = s.head;
  let r = await j(await tb.get("/api/search", { params: { q: "rail", prefix: "moda" } }));
  check(r.total > 0 && r.items.every((i) => i.prefix === "moda"), "search: prefix filter");
  check(r.facets.prefix.some((f) => f.value === "moda") && r.facets.prefix.length > 1, "search: facet counts ignore own filter");
  const r2 = await j(await av.get("/api/search", { params: { q: "rail" } }));
  check(r2.items.every((i) => i.marking === ""), "markings: contributor without spec group sees no spec terms");
  const r3 = await j(await tb.get("/api/search", { params: { size: 2, page: 2 } }));
  check(r3.page === 2 && r3.items.length === 2 && r3.total > 1000, "search: paging over thousands of terms");
  let t = await j(await tb.get("/api/terms", { params: { iri: "https://example.org/fw/moda/rail-up-gating" } }));
  check(t.label === "Core array clock gating, debug only" && t.facts.items.length >= 5 && t.owner_label === "Module A firmware team", "term: facts and owner from config");
  check(truthy(t.open_changeset) && t.open_changeset.ref === "CS-5", "term: open change set shown");
  const t403 = await av.get("/api/terms", { params: { iri: "https://example.org/fw/moda/rail-up-gating" } });
  check(t403.status_code === 403, "term: restricted for contributor without marking");
  const q = "PREFIX lc: <https://example.org/lifecycle/> SELECT (COUNT(?r) AS ?n) WHERE { ?r a lc:Requirement }";
  r = await tb.post("/sparql", { content: q, headers: { "Content-Type": "application/sparql-query", Accept: "application/sparql-results+json" } });
  const nreq = parseInt(r.json().results.bindings[0].n.value, 10);
  check(r.status_code === 200 && nreq > 200, `sparql: protocol POST JSON (${nreq} requirements)`);
  r = await tb.get("/sparql", { params: { query: "SELECT ?s WHERE { GRAPH ?g { ?s a <https://example.org/fw/Register> } } LIMIT 3" }, headers: { Accept: "text/csv" } });
  check(r.status_code === 200 && r.text.startsWith("s\r\n") && count(r.text, "\r\n") === 4, "sparql: GET CSV");
  r = await tb.post("/sparql", { data: { query: "CONSTRUCT { ?s ?p ?o } WHERE { GRAPH ?g { ?s ?p ?o } } LIMIT 5" }, headers: { Accept: "text/turtle" } });
  check(r.status_code === 200 && r.text.includes("@prefix"), "sparql: CONSTRUCT as Turtle with stored prefixes");
  r = await tb.post("/sparql", { data: { query: "ASK { ?s <https://example.org/fw/reg/width> 32 }" }, headers: { Accept: "application/sparql-results+xml" } });
  check(r.text.includes("<boolean>true</boolean>"), "sparql: ASK as XML");
  r = await tb.post("/api/query", { json: { query: "SELECT ?s WHERE { SERVICE <http://x/> { ?s ?p ?o } }" } });
  check(r.status_code === 400, "sparql: SERVICE rejected");
  r = await tb.post("/api/query", { json: { query: "SELECT ?s WHERE { ?s ?p " } });
  let b = await j(r);
  check(r.status_code === 400 && eq(b?.line, 1), "sparql: syntax error with line and column");
  const many = range(31).map((i) => `?s${i} ?p${i} ?o${i}`).join(" . ");
  r = await ag.post("/api/query", { json: { query: `SELECT * WHERE { ${many} }` } });
  check(r.status_code === 400 && py_in("patterns", (await j(r)).error ?? ""), "sparql: pattern limit");
  r = await tb.post("/api/query", { json: { query: "SELECT ?l WHERE { GRAPH ?g { <https://example.org/fw/moda/rail-up-gating> <http://www.w3.org/2000/01/rdf-schema#label> ?l } }", version: 3 } });
  check((await j(r)).rows[0][0].value === "Core array clock gating, debug only", "sparql: as-of version");
  r = await tb.post("/api/query", { json: { query: "SELECT ?l WHERE { ?x <http://www.w3.org/2000/01/rdf-schema#label> ?l } LIMIT 1", version: "2026.11-rc1" } });
  check(r.status_code === 200, "sparql: release name as version");
  const cq = "SELECT ?s WHERE { ?s a <https://example.org/fw/Register> } LIMIT 5";
  const [ct, ca] = [await j(await tb.post("/api/query", { json: { query: cq } })), await j(await ag.post("/api/query", { json: { query: cq } }))];
  check(ct.cost === null && ca.cost > 0 && ct.rows?.length > 0 && ca.form === "select", `sparql: cost checked for agents, skipped for trusted roles ${ct.cost} ${ca.cost}`);

  const up = 'INSERT DATA { GRAPH <https://example.org/fw/graph/feature/moda> { <https://example.org/fw/moda/rail-up-gating> <http://www.w3.org/2004/02/skos/core#note> "pilot note" } }';
  r = await tb.post("/sparql", { content: up, headers: { "Content-Type": "application/sparql-update" } });
  b = await j(r);
  check(r.status_code === 202 && b.changeset.startsWith("CS-") && b.status === "proposed" && b.adds === 1, "sparql update: 202 change set, nothing applied");
  const up_cs = b.changeset;
  r = await tb.post("/api/query", { json: { query: 'ASK { ?s <http://www.w3.org/2004/02/skos/core#note> "pilot note" }' } });
  check((await j(r)).boolean === false, "sparql update: not visible before approval");
  r = await tb.post("/api/query", { json: { query: 'ASK { ?s <http://www.w3.org/2004/02/skos/core#note> "pilot note" }', changeset: up_cs } });
  check((await j(r)).boolean === true, "sparql: preview with changeset staged");
  r = await ag.post("/sparql", { content: up, headers: { "Content-Type": "application/sparql-update" } });
  check(r.status_code === 403, "sparql update: off for agent role");
  r = await tb.post("/sparql", { content: "LOAD <http://example.org/x.ttl>", headers: { "Content-Type": "application/sparql-update" } });
  check(r.status_code === 400 && py_in("allowlist", (await j(r)).error), "sparql update: LOAD allowlist");
  r = await tb.post(`/api/changesets/${up_cs}/approve`, { json: {} });
  check(r.status_code === 403, "approvals: author cannot approve");
  r = await A.as_("dev-fw-coverage").post(`/api/changesets/${up_cs}/approve`, { json: {} });
  check(r.status_code === 403 && py_in("agent approver", (await j(r)).error), "approvals: agent outside approval rule cannot approve");
  const wd = await j(await tb.post(`/api/changesets/${up_cs}/withdraw`, { json: {} }));
  check(wd.status === "withdrawn", "change set: author withdraws");

  r = await j(await ag.post("/api/changesets", { json: { action: "fw.setRequirementValue", params: { requirement: "https://example.org/fw/moda/rail-up-gating",
    property: "https://example.org/fw/settleLimitUs", value: "2500", source: "https://example.org/fw/moda/source/rail-up-clear-gating-override" }, note: "pilot",
    origin: { app: "onto-demo", client_ref: "pilot-1" } } }));
  const cs1 = r.ref;
  check(r.author_kind === "agent" && r.origin.url.endsWith("/changes/pilot-1") && r.required[0].group === "moda-fw-owners",
    "propose: domain action from config, agent, origin link, steward routing");
  check(truthy(r.external_checks) && r.external_checks[0].name === "fw-coverage", "required external check from rule");
  const au = await j(await tb.get("/api/audit", { params: { person: "moda-fw-agent" } }));
  check(au.items.some((a) => a.model === "pilot-model" && a.prompt_hash === "abc123"), "audit: agent model and prompt hash");
  const am = await j(await ag.post(`/api/changesets/${cs1}/amend`, { json: { params: { requirement: "https://example.org/fw/moda/rail-up-gating", property: "https://example.org/fw/settleLimitUs",
    value: "2600", source: "https://example.org/fw/moda/source/rail-up-clear-gating-override" } } }));
  check(am.status === "proposed" && am.edits.some((e) => py_in("2600", e.o)), "amend: author amends own set");
  const ap = await j(await tb.post(`/api/changesets/${cs1}/approve`, { json: { note: "ok" } }));
  check(ap.status === "approved" && truthy(ap.waiting_on_checks), "approve: approved, waiting on checks");
  const ev0 = (await j(await tb.get("/api/events", { params: { since: 0 } }))).cursor;
  const rr = await j(await ci.post(`/api/changesets/${cs1}/checks`, { json: { name: "fw-coverage", state: "success", summary: "0 new gaps" } }));
  check(rr.status === "applied" && rr.applied_version === head0 + 1, "external check success applies the set");
  const ev = await j(await tb.get("/api/events", { params: { since: ev0, origin: "onto-demo" } }));
  const kinds = ev.events.map((e) => e.kind);
  check(kinds.includes("cs.applied") && kinds.includes("head.moved"), "events: state changes and head moves filtered by origin");
  const h = await j(await tb.get("/api/versions/head", { params: { wait_after: head0 } }));
  check(h.version === head0 + 1 && truthy(h.ready), "ready signal: versions/head wait_after");
  t = await j(await tb.get("/api/terms/facts", { params: { iri: "https://example.org/fw/moda/rail-up-gating", pred: "https://example.org/fw/settleLimitUs" } }));
  check(t.items.some((f) => f.p.iri === "https://example.org/fw/settleLimitUs" && f.value.value === "2600"), "applied value in term facts");

  const T = "https://example.org/fw/moda/cg-fine";
  const SK = "http://www.w3.org/2004/02/skos/core#";

  const prop = async (action, p, v) => await j(await km.post("/api/changesets", { json: { action, params: { term: T, property: SK + p, value: v } } }));

  const ok = async (ref) => {
    await tb.post(`/api/changesets/${ref}/approve`, { json: {} });
    return await j(await ci.post(`/api/changesets/${ref}/checks`, { json: { name: "fw-coverage", state: "success" } }));
  };

  const x1 = await prop("addValue", "note", "a"), x2 = await prop("addValue", "editorialNote", "b");
  await ok(x1.ref);
  const y = await ok(x2.ref);
  check(y.status === "applied" && y.base < y.applied_version - 1, "replay: base moved, same edits apply");
  const x3 = await prop("setValue", "note", "c"), x4 = await prop("setValue", "note", "d");
  await ok(x3.ref);
  const z = await ok(x4.ref);
  check(z.status === "proposed" && z.review_note === "Edits differ on latest" && z.required[0].have === 0, "replay: changed edits return to review, approvals reset");
  const r4 = x4;
  const ret = await j(await ci.post(`/api/changesets/${r4.ref}/checks`, { json: { name: "fw-coverage", state: "failure", summary: "gap" } }));
  const rt = await ci.post(`/api/changesets/${r4.ref}/return`, { json: { note: "coverage gap" } });
  check(rt.status_code === 200 && (await j(rt)).review_note === "coverage gap", "check owner returns set to review");
  const cnt = await j(await tb.get("/api/changesets/counts"));
  check(cnt.states.failing >= 1, "external failure counts under Checks failing");

  const dep = await j(await km.post("/api/changesets", { json: { action: "deprecate", params: { term: "https://example.org/fw/regdb/field:BLK_A.PWR_CTRL.PWR_CTRL0.PD_hard_reset_b",
    replacedBy: "https://example.org/fw/regdb/field:BLK_A.PWR_CTRL.PWR_CTRL0.PD_DS", reason: "pilot" } } }));
  const groups = {};
  for (const r of dep.required) groups[r.group] = r.quorum;
  check(dep.class === "breaking" && groups["regdb-owners"] === 2 && py_in("ontology-board", groups), "breaking regdb change: quorum 2 and board");
  const d1 = await j(await tb.post(`/api/changesets/${dep.ref}/approve`, { json: {} }));
  check(d1.status === "proposed", "quorum: one approval is not enough");
  const rj = await j(await tb.post(`/api/changesets/${dep.ref}/reject`, { json: { note: "not yet" } }));
  check(rj.status === "rejected", "reject");
  const ro = await km.post("/api/changesets", { json: { action: "addValue", params: { term: "https://example.org/lifecycle/Requirement", property: "http://www.w3.org/2004/02/skos/core#note", value: "x" } } });
  const rob = await j(ro);
  check(ro.status_code === 201 && rob.checks.some((c) => c.name === "Rules" && c.state === "failure") && rob.required.some((x) => x.group === "ontology-board"),
    "external vocabulary graph is read-only and board-owned");
  const rg1 = await j(await rg.post("/api/changesets", { json: { action: "addValue", params: { term: "https://example.org/fw/regdb/register:BLK_A.PWR_CTRL.PWR_CTRL0",
    property: "https://example.org/fw/reg/headerMnemonic", value: "PWR_CTRL0_PILOT" } } }));
  check(rg1.status === "applied" && truthy(rg1.standing_rule), "standing rule: register ingest auto-applies within predicate allowlist");
  const rg2 = await j(await rg.post("/api/changesets", { json: { action: "addValue", params: { term: "https://example.org/fw/regdb/register:BLK_A.PWR_CTRL.PWR_CTRL0",
    property: "http://www.w3.org/2004/02/skos/core#note", value: "outside" } } }));
  check(rg2.status === "proposed" && !truthy(rg2.standing_rule), "standing rule: predicate outside allowlist needs review");
  const ed = await j(await cl.post("/api/changesets", { json: { edits: [["+", "<https://example.org/fw/graph/source/moda-code>", "<https://example.org/fw/moda/rail-up-gating>",
    "<https://example.org/lifecycle/fulfilledBy>", "<https://example.org/fw/moda/code/pilot-span>"]], title: "Link pilot span" } }));
  check(ed.status === "applied" && ed.rule_views[0].name === "Code links", "code links auto-apply under rule Code links (client edits)");

  const parent = await j(await od.post("/api/changesets", { json: { action: "attachSource", params: { term: "https://example.org/fw/moda/rail-up-gating",
    source: "https://example.org/fw/moda/source/pilot-src" }, origin: { app: "onto-demo", client_ref: "ws-1" } } }));
  await tb.post(`/api/changesets/${parent.ref}/approve`, { json: {} });
  await ci.post(`/api/changesets/${parent.ref}/checks`, { json: { name: "fw-coverage", state: "success" } });
  const pv = await j(await tb.get(`/api/changesets/${parent.ref}`));
  check(["applied", "approved"].includes(pv.status), "parent approved");
  const der = await od.post(`/api/changesets/${pv.ref}/derived`, { json: { action: "addValue", params: { term: "https://example.org/fw/moda/rail-up-gating",
    property: "http://www.w3.org/2004/02/skos/core#editorialNote", value: "derived" } } });
  if (pv.status === "approved") {
    const dv = await j(der);
    check(eq(dv.workspace, (await j(await tb.get(`/api/changesets/${pv.ref}`))).workspace), "derived set joins parent's workspace");
  } else {
    check(der.status_code === 400, "derived set on applied parent rejected");
  }

  const ws_parent = await j(await od.post("/api/changesets", { json: { action: "attachSource", params: { term: "https://example.org/fw/moda/cg-fine",
    source: "https://example.org/fw/moda/source/rail-up-clear-gating-override" }, origin: { app: "onto-demo", client_ref: "ws-2" } } }));
  await tb.post(`/api/changesets/${ws_parent.ref}/approve`, { json: {} });
  const dv = await j(await od.post(`/api/changesets/${ws_parent.ref}/derived`, { json: { action: "addValue", params: { term: "https://example.org/fw/moda/cg-fine",
    property: "http://www.w3.org/2004/02/skos/core#editorialNote", value: "derived" } } }));
  const hb = (await j(await tb.get("/api/session"))).head;
  await ci.post(`/api/changesets/${ws_parent.ref}/checks`, { json: { name: "fw-coverage", state: "success" } });
  const p1 = await j(await tb.get(`/api/changesets/${ws_parent.ref}`));
  check(p1.status === "approved", "workspace: parent waits for derived member");
  await tb.post(`/api/changesets/${dv.ref}/approve`, { json: {} });
  await ci.post(`/api/changesets/${dv.ref}/checks`, { json: { name: "fw-coverage", state: "success" } });
  const p2 = await j(await tb.get(`/api/changesets/${ws_parent.ref}`));
  const p3 = await j(await tb.get(`/api/changesets/${dv.ref}`));
  check(p2.status === "applied" && eq(p2.applied_version, p3.applied_version) && eq(p3.applied_version, hb + 1), "workspace applies as one version");

  const rv = await j(await tb.post(`/api/changesets/${cs1}/revert`, { json: {} }));
  check(rv.action === "revert" && rv.retires >= 1, "revert proposes the inverse");
  const df = await j(await tb.get("/api/diff", { params: { from: head0, to: head0 + 1 } }));
  const dc = await j(await tb.get("/api/diff/count", { params: { from: head0, to: head0 + 1 } }));
  check(df.items.length >= 2 && df.next === null && dc.adds >= 2 && !truthy(dc.capped), "diff lists the version's net facts");
  const rl = await tb.post("/api/releases", { json: { name: "pilot-rel", version: head0 + 1 } });
  check(rl.status_code === 201, "release named");
  const mg = await km.post("/api/admin/migrate", { json: { items: [] } });
  check(mg.status_code === 403, "migration: board only");
  const sc = await j(await tb.get("/api/schema", { params: { module: "core" } }));
  check(sc.classes.some((c) => c.qname === "fw:Behavior"), "schema: classes per module");
  const sim = await j(await tb.get("/api/similar", { params: { text: "Core array clock gating" } }));
  check(truthy(sim) && sim[0].iri === "https://example.org/fw/moda/rail-up-gating", "similar terms");
  const im = await j(await tb.get("/api/impact", { params: { iri: "https://example.org/fw/moda/rail-up-gating" } }));
  check(im.consumers.some((c) => c.kind === "code-span"), "impact: consumers from data");
  const pr = await j(await av.post("/api/changesets", { json: { action: "promote", params: { term: "https://example.org/team/spec/Component", target: "https://example.org/fw/Component" } } }));
  check(pr.class === "breaking" && pr.required.some((r) => r.group === "ontology-board"), "promotion: board approval");
  let got = null;
  const sse = await tb.stream("GET", "/api/events", { params: { since: 0 }, headers: { Accept: "text/event-stream" } });
  try {
    for await (const line of sse.aiter_lines()) {
      if (line.startsWith("event:")) {
        got = line;
        break;
      }
    }
  } finally {
    sse.aclose();
  }
  check(truthy(got) && got.startsWith("event: "), "events: SSE stream");
}

function ix_build_sql() {
  const src = read(path.join(ROOT, "quadra", "ix.c"));
  const start = src.indexOf("#define IX_BUILD_SQL");
  const body = src.slice(start, src.indexOf("\n\n", start));
  return [...body.matchAll(/"((?:[^"\\]|\\.)*)"/g)].map((m) => m[1].replace(/\\n/g, "\n")).join("");
}

const IX_PREDS = { pilot: [["http://www.w3.org/2000/01/rdf-schema#label", "http://www.w3.org/2004/02/skos/core#prefLabel"],
  ["http://www.w3.org/2004/02/skos/core#definition", "https://example.org/lifecycle/description", "http://www.w3.org/2000/01/rdf-schema#comment"]] };

async function ix_drift(db, schema = "pilot") {
  return await with_db(db, {}, async (c) => {
    const lib = await c.one(`select val from ${schema}.meta where key = 'lib'`);
    await c.execute(`set search_path = ${schema}` + (lib ? `, ${lib[0]}` : "") + ", public");
    const ids = async (iris) => (await c.all("select id from term where kind = 1 and lex = any(%s) order by array_position(%s, lex)", [iris, iris])).map((r) => r[0]);
    const [lp, dp] = IX_PREDS[schema];
    const sub = { "{LP}": `'{${(await ids(lp)).map(String).join(",")}}'::bigint[]`, "{DP}": `'{${(await ids(dp)).map(String).join(",")}}'::bigint[]` };
    for (const [k, iri] of [["{TY}", "http://www.w3.org/1999/02/22-rdf-syntax-ns#type"], ["{ST}", "http://www.w3.org/2003/06/sw-vocab-status/ns#term_status"],
      ["{DE}", "http://www.w3.org/2002/07/owl#deprecated"], ["{RB}", "http://purl.org/dc/terms/isReplacedBy"]]) {
      const v = await ids([iri]);
      sub[k] = String((truthy(v) ? v : [-1])[0]);
    }
    sub["{KEYS}"] = "select 0::bigint as g, term from ix_todo";
    sub["{GJ}"] = "";
    let sql = ix_build_sql();
    for (const [k, v] of Object.entries(sub)) sql = sql.split(k).join(v);
    const live = (await c.one("select count(*) from ix"))[0];
    await c.execute("create temp table ix_todo as select distinct s as term from " + schema + ".quad_head");
    await c.execute(sql);
    const n = (await c.one(`select count(*) from ${schema}.ix a full join pg_temp.ix_b b using (term) where a.term is null or b.term is null
                          or (a.iri, a.qname, a.label, a.definition, a.types, a.prefix, a.graph, a.status, a.owner, a.marking, a.replaced_by, a.since, a.search::text)
                          is distinct from (b.iri, b.qname, b.label, b.definition, b.types, b.prefix, b.graph, b.status, b.owner, b.marking, b.replaced_by, b.since, b.search::text)`))[0];
    await c.rollback();
    return [n, live];
  });
}

async function g_reindex(A, db) {
  const tb = A.as_("dev-admin");
  const km = A.as_("dev-steward2");
  const ci = A.as_("dev-coverage-ci");
  const G = "https://example.org/fw/graph/feature/moda";
  const C = "https://example.org/fw/moda/PilotProbeClass", X = "https://example.org/fw/moda/pilot-probe";
  const RT = "http://www.w3.org/1999/02/22-rdf-syntax-ns#type", RL = "http://www.w3.org/2000/01/rdf-schema#label";

  const apply = async (up) => {
    const b = await j(await km.post("/sparql", { content: up, headers: { "Content-Type": "application/sparql-update" } }));
    const ref = b?.changeset ?? null;
    await tb.post(`/api/changesets/${ref}/approve`, { json: {} });
    let r = await j(await ci.post(`/api/changesets/${ref}/checks`, { json: { name: "fw-coverage", state: "success" } }));
    if (r?.status !== "applied") r = await j(await tb.get(`/api/changesets/${ref}`));
    return r;
  };

  const term = async (iri) => await j(await tb.get("/api/terms", { params: { iri } }));

  const sparql_n = async (cls) => {
    const r = await j(await tb.post("/api/query", { json: { query: `SELECT (COUNT(*) AS ?n) WHERE { GRAPH ?g { ?i a <${cls}> } }` } }));
    return parseInt(r.rows[0][0].value, 10);
  };

  const [n0, live0] = await ix_drift(db);
  check(n0 === 0 && live0 > 1000, `reindex: index matches a full rebuild before edits (${n0} rows differ of ${live0})`);
  let r = await apply(`INSERT DATA { GRAPH <${G}> { <${C}> a <http://www.w3.org/2002/07/owl#Class> ; <${RL}> "Pilot probe class" . <${X}> a <${C}> ; <${RL}> "Pilot reindex probe" } }`);
  check(r?.status === "applied", `reindex: add class and typed term applied ${pyrepr(r?.status)} ${r?.review_note ?? ""}`);
  let s = await j(await tb.get("/api/search", { params: { q: "Pilot reindex probe" } }));
  const it = s.items.filter((i) => i.iri === X);
  check(truthy(it) && eq(it[0].types.map((t) => t.iri), [C]) && !truthy(it[0].has_instances), "reindex: new term searchable with its type right after apply");
  s = await j(await tb.get("/api/search", { params: { q: "Pilot probe class" } }));
  check(s.items.some((i) => i.iri === C && truthy(i.has_instances)), "reindex: new class row flags instances");
  check(truthy((await term(C)).has_instances) && (await sparql_n(C)) === 1, "reindex: class page flags instances, SPARQL counts 1");
  check((await ix_drift(db))[0] === 0, "reindex: index matches a full rebuild after add");
  r = await apply(`DELETE DATA { GRAPH <${G}> { <${X}> <${RT}> <${C}> } }`);
  check(r?.status === "applied", "reindex: remove type applied");
  let t = await term(X);
  check(eq(t.types, []) && !truthy((await term(C)).has_instances) && (await sparql_n(C)) === 0, "reindex: removing the type clears it from term and class");
  check((await ix_drift(db))[0] === 0, "reindex: index matches a full rebuild after type removal");
  const d0 = await j(await tb.get("/api/deprecations"));
  r = await apply(`INSERT DATA { GRAPH <${G}> { <${X}> <http://www.w3.org/2002/07/owl#deprecated> true } }`);
  t = await term(X);
  const d1 = await j(await tb.get("/api/deprecations"));
  check(r?.status === "applied" && t.status === "deprecated" && d1.total === d0.total + 1, `reindex: deprecate updates status and deprecations (${d0.total} -> ${d1.total})`);
  s = await j(await tb.get("/api/search", { params: { status: "deprecated" } }));
  check(s.items.some((i) => i.iri === X) && s.facets.status.some((f) => f.value === "deprecated"), "reindex: status filter finds deprecated term");
  check((await ix_drift(db))[0] === 0, "reindex: index matches a full rebuild after deprecate");
  await tb.post("/api/admin/reset", { json: { mark: "seed" } });
  const gone = await j(await tb.get("/api/search", { params: { q: "Pilot reindex probe" } }));
  const [n1, live1] = await ix_drift(db);
  check(!gone.items.some((i) => [X, C].includes(i.iri)) && n1 === 0 && live1 === live0, `reindex: reset to seed drops probe terms, index matches rebuild (${n1} differ, ${live1} rows)`);
  s = await j(await tb.get("/api/search"));
  check(s.total_capped === false && 1000 < s.total && s.total <= s.cap && s.facets.status.every((f) => f.capped === false), "reindex: totals and facets below the cap are exact");
}

const EMBED_DIR = path.join(ROOT, "pilot", "fixture", "embed");

function esc_line(s) {
  return s.replaceAll("\\", "\\\\").replaceAll("\n", "\\n").replaceAll("\t", "\\t").replaceAll("\r", "\\r");
}

async function sh(args, inp = "") {
  const p = await run(args, { cwd: ROOT, input: inp });
  return [p.returncode, p.stdout, p.stderr];
}

const TLS_SAN = "subjectAltName=DNS:localhost,IP:127.0.0.1\nbasicConstraints=CA:FALSE\nextendedKeyUsage=serverAuth\n";

function tls_certs(d) {
  const ossl = (...a) => run_sync(["openssl", ...a], { cwd: d, check: true });
  ossl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-keyout", "ca.key", "-out", "ca.pem", "-days", "2", "-subj", "/CN=Pilot Test CA");
  for (const [name, san] of [["srv", TLS_SAN], ["other", TLS_SAN.replace("DNS:localhost,IP:127.0.0.1", "DNS:other.test")]]) {
    write(path.join(d, `${name}.ext`), san);
    ossl("req", "-newkey", "rsa:2048", "-nodes", "-keyout", `${name}.key`, "-out", `${name}.csr`, "-subj", `/CN=${name}`);
    ossl("x509", "-req", "-in", `${name}.csr`, "-CA", "ca.pem", "-CAkey", "ca.key", "-CAcreateserial", "-out", `${name}.pem`, "-days", "2", "-extfile", `${name}.ext`);
  }
}

function tls_server(d, cert, port) {
  const srv = https.createServer({ key: fs.readFileSync(path.join(d, `${cert}.key`)), cert: fs.readFileSync(path.join(d, `${cert}.pem`)) }, (req, res) => {
    if (req.method !== "GET") {
      res.writeHead(501);
      res.end();
      return;
    }
    const body = Buffer.from(JSON.stringify({ tls: true, path: req.url, auth: req.headers.authorization ?? null, mcp: { tools: ["*"] }, pad: "x".repeat(300000) }));
    res.writeHead(200, { "Content-Type": "application/json", "Content-Length": String(body.length) });
    res.end(body);
  });
  srv.listen(port, "127.0.0.1");
  srv.shutdown = () => {
    srv.close();
    srv.closeAllConnections?.();
  };
  return srv;
}

async function mcp_tool(url, token, name, args, ...flags) {
  const lines = [{ jsonrpc: "2.0", id: 1, method: "initialize", params: { protocolVersion: "2025-06-18", capabilities: {}, clientInfo: { name: "pilot", version: "1" } } },
    { jsonrpc: "2.0", id: 2, method: "tools/call", params: { name, arguments: args } }];
  const [exe, a] = mcp_cmd();
  const p = await wait_for(run([exe, ...a, ...flags], { cwd: ROOT, env: { ...process.env, QUADRA_URL: url, QUADRA_TOKEN: token }, input: lines.map((x) => JSON.stringify(x) + "\n").join("") }), 30);
  const out = p.stdout, err = p.stderr;
  for (const ln of splitlines(out)) {
    let m;
    try {
      m = JSON.parse(ln);
    } catch {
      continue;
    }
    if (m !== null && typeof m === "object" && !Array.isArray(m) && m.id === 2) {
      const txt = ((m.result ?? {}).content ?? []).map((c) => c.text ?? "").join("");
      try {
        return JSON.parse(txt);
      } catch {
        return { text: txt };
      }
    }
  }
  return { error: err.slice(-300) };
}

async function mcp_over(url, env) {
  const lines = [{ jsonrpc: "2.0", id: 1, method: "initialize", params: { protocolVersion: "2025-06-18", capabilities: {}, clientInfo: { name: "pilot", version: "1" } } },
    { jsonrpc: "2.0", id: 2, method: "tools/call", params: { name: "quadra_audit", arguments: {} } }];
  const [exe, args] = mcp_cmd();
  const p = await wait_for(run([exe, ...args], { cwd: ROOT, env: { ...env, QUADRA_URL: url, QUADRA_TOKEN: "pilot-tls" }, input: lines.map((x) => JSON.stringify(x) + "\n").join("") }), 30);
  const out = p.stdout, err = p.stderr;
  let first = {};
  for (const ln of splitlines(out + "\n" + err)) {
    let m;
    try {
      m = JSON.parse(ln);
    } catch {
      continue;
    }
    const is_d = m !== null && typeof m === "object" && !Array.isArray(m);
    if (!truthy(first) && is_d && truthy(m.error) && !("jsonrpc" in m)) first = m;
    if (m?.id === 2) {
      const txt = ((m.result ?? {}).content ?? []).map((c) => c.text ?? "").join("");
      try {
        return [JSON.parse(txt), err];
      } catch {
        return [{ text: txt }, err];
      }
    }
  }
  return [first, err];
}

async function g_tls() {
  const d = mkdtemp("pilot-tls-");
  tls_certs(d);
  const ports = [];
  let p = 18443;
  while (ports.length < 2) {
    if (port_free(p)) ports.push(p);
    p += 1;
  }
  const good = tls_server(d, "srv", ports[0]), other = tls_server(d, "other", ports[1]);
  const env = {};
  for (const [k, v] of Object.entries(process.env)) if (k !== "SSL_CERT_FILE") env[k] = v;
  const ca = { ...env, SSL_CERT_FILE: path.join(d, "ca.pem") };
  try {
    const r = await Promise.all([mcp_over(`https://127.0.0.1:${ports[0]}`, ca), mcp_over(`https://localhost:${ports[0]}`, ca),
      mcp_over(`https://127.0.0.1:${ports[0]}`, env), mcp_over(`https://127.0.0.1:${ports[1]}`, ca)]);
    const [[ip], [host], [sysroots], [mism]] = r;
    check(ip?.tls === true && (ip?.path ?? "").startsWith("/api/audit") && ip?.auth === "Bearer pilot-tls" && (ip?.pad ?? "").length === 300000,
      `tls: the HTTP client fetches a 300 KB JSON body over https from a server whose IP is in the certificate ${pyrepr(ip).slice(0, 200)}`);
    check(host?.tls === true && (host?.pad ?? "").length === 300000, `tls: https by host name verifies the DNS name in the certificate ${pyrepr(host).slice(0, 200)}`);
    check(pyrepr(sysroots?.error ?? "").includes("certificate verify failed") && !py_in("tls", sysroots),
      `tls: a certificate from an unknown CA is rejected with the system roots ${pyrepr(sysroots).slice(0, 300)}`);
    check(pyrepr(mism?.error ?? "").includes("certificate verify failed") && pyrepr(mism?.error ?? "").includes("CN") && !py_in("tls", mism),
      `tls: a certificate for another host name is rejected ${pyrepr(mism).slice(0, 300)}`);
  } finally {
    good.shutdown();
    other.shutdown();
    rmtree(d);
  }
}

async function fake_embedder(dim) {
  const srv = http.createServer((req, res) => {
    if (req.method !== "POST") {
      res.writeHead(501);
      res.end();
      return;
    }
    const chunks = [];
    req.on("data", (c) => chunks.push(c));
    req.on("end", () => {
      const raw = Buffer.concat(chunks).toString("utf8");
      const body = JSON.parse(raw || "{}");
      const data = [];
      (body.input ?? []).forEach((t, i) => {
        const seed = parseInt(sha256(t).slice(0, 8), 16);
        data.push({ index: i, embedding: range(dim).map((k) => ((seed * (k + 7)) % 2003) / 2003.0 - 0.5) });
      });
      const out = Buffer.from(JSON.stringify({ data }));
      res.writeHead(200, { "Content-Type": "application/json", "Content-Length": String(out.length) });
      res.end(out);
    });
  });
  await new Promise((r) => srv.listen(0, "127.0.0.1", r));
  srv.server_address = ["127.0.0.1", srv.address().port];
  srv.shutdown = () => {
    srv.close();
    srv.closeAllConnections?.();
  };
  return srv;
}

async function run_rss(args, env) {
  const darwin = process.platform === "darwin";
  const p = await run(["/usr/bin/time", darwin ? "-l" : "-v", ...args], { cwd: ROOT, env });
  const out = p.stdout;
  let rss = 0;
  if (darwin) {
    const ms = [...p.stderr.matchAll(/^\s*(\d+)\s+maximum resident set size\s*$/gm)];
    if (ms.length) rss = parseInt(ms.at(-1)[1], 10);
  } else {
    const ms = [...p.stderr.matchAll(/Maximum resident set size \(kbytes\):\s*(\d+)/g)];
    if (ms.length) rss = parseInt(ms.at(-1)[1], 10) * 1024;
  }
  let res;
  try {
    const ls = splitlines(out.trim());
    if (!ls.length) throw new Error("IndexError");
    res = JSON.parse(ls.at(-1));
  } catch {
    res = { raw: out.slice(-300) };
  }
  return [p.returncode, res, rss / 1048576];
}

async function g_vecmem(db) {
  const dim = 768;
  const emb = await fake_embedder(dim);
  const d = path.join(SHOTS, "vecmem");
  rmtree(d);
  makedirs(d);
  const cfg = path.join(d, "vecmem.yaml");
  let src = read(path.join(ROOT, "pilot", "fixture", "vectors.yaml"));
  const repl = `embeddings:\n  url: http://127.0.0.1:${emb.address().port}/v1\n  model: mem-768\n  dim: ${dim}\n  document_prefix: ""\n  query_prefix: ""\n`;
  src = src.replace(/embeddings:\n(  .*\n)+/g, () => repl);
  write(cfg, src);
  const env = { ...process.env, QUADRA_PG_URL: db };
  delete env.QUADRA_EMBED_MODEL;
  const base = ["--schema", "vecmem", "--config", cfg];
  try {
    await run(cli_cmd(...base, "init", "--reset"), { cwd: ROOT, env, check: true });

    const terms = (a, b) => {
      const f = path.join(d, `terms-${a}-${b}.ttl`);
      let s = "@prefix t: <https://example.org/vec/ticket/> .\n@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .\n";
      for (const i of range(a, b)) s += `t:M-${i} rdfs:label "Memory check ticket ${i} about rail ${i % 97} and widget ${i % 13}" .\n`;
      write(f, s);
      return f;
    };

    const vecs = (n, tag) => {
      const f = path.join(d, `vec-${tag}.jsonl`);
      const parts = [];
      for (const i of range(n)) parts.push(JSON.stringify({ node: `https://example.org/vec/chunk/${tag}-${i}`, hash: `h${i}`, vector: range(dim).map((k) => Number((((i * 31 + k * 17) % 1009) / 1009.0 - 0.5).toFixed(6))) }) + "\n");
      write(f, parts.join(""));
      return f;
    };

    const small_t = terms(0, 300), big_t = terms(300, 2100);
    const small_v = vecs(2000, "a"), big_v = vecs(5000, "b");
    const r = {};
    for (const [name, args] of [["load_small", ["load", small_t, "--graph", "tickets"]], ["embed_small", ["embed"]],
      ["load_big", ["load", big_t, "--graph", "tickets"]], ["embed_big", ["embed"]],
      ["vec_small", ["vectors", "load", "--model", "ext-768", small_v]], ["vec_big", ["vectors", "load", "--model", "ext-768", big_v]]]) {
      r[name] = await run_rss(cli_cmd(...base, ...args), env);
    }
    const es = r.embed_small, eb = r.embed_big, vs = r.vec_small, vb = r.vec_big;
    console.log(`  vecmem peak RSS: embed 300 terms ${es[2].toFixed(1)} MB, 1800 more ${eb[2].toFixed(1)} MB; vectors load 2000 ${vs[2].toFixed(1)} MB, 5000 ${vb[2].toFixed(1)} MB`);
    check(es[0] === 0 && eb[0] === 0 && (eb[1].terms ?? 0) >= 2100, `vecmem: embed covers every term in batches ${pyrepr(es.slice(0, 2))} ${pyrepr(eb.slice(0, 2))}`);
    check(eb[2] - es[2] < 12, `vecmem: embedding 6x the terms keeps peak memory flat (${es[2].toFixed(1)} MB vs ${eb[2].toFixed(1)} MB)`);
    check(vs[0] === 0 && vb[0] === 0 && vb[1].inserted === 5000 && vs[1].inserted === 2000, `vecmem: vectors load inserts every row ${pyrepr(vs.slice(0, 2))} ${pyrepr(vb.slice(0, 2)).slice(0, 200)}`);
    check(vb[2] - vs[2] < 12, `vecmem: loading 2.5x the vectors keeps peak memory flat (${vs[2].toFixed(1)} MB vs ${vb[2].toFixed(1)} MB)`);
  } finally {
    emb.shutdown();
  }
}

function cosine(a, b) {
  return sum(zip(a, b).map(([x, y]) => x * y)) / Math.sqrt(sum(a.map((x) => x * x)) * sum(b.map((y) => y * y)));
}

function vecs(out) {
  return splitlines(out).map((ln) => split(ln).map((x) => parseFloat(x)));
}

let EMBED_BUILT = null;

async function g_embed() {
  const t = mono();
  EMBED_BUILT ??= run(["make", "-s", "-C", "embed", "all", "asan"], { cwd: ROOT, check: true });
  await EMBED_BUILT;
  console.log(`  embed build ${(mono() - t).toFixed(1)}s`);
  const items = JSON.parse(read(path.join(EMBED_DIR, "texts.json")));
  const ref = JSON.parse(read(path.join(EMBED_DIR, "ollama.json")));
  const inp = items.map((i) => `${{ document: "d", query: "q", none: "r" }[i.task]}\t${esc_line(i.text)}\n`).join("");
  const qb = "build/bin/qembed", asan = "build/embed/asan/qembed";
  const bench = range(200).map((i) => esc_line(`Module ${String.fromCharCode(65 + (i % 26))} ${i}\nReads rail_ctrl register ${i * 7} and raises a voltage alarm past the limit set by widget ${i % 13}.`) + "\n").join("");
  const runs = await Promise.all([
    sh([qb, "--info"]),
    sh([qb, "--task", "lines"], inp),
    sh([qb, "--task", "lines", "--cpu", "-j", "4"], inp),
    sh([qb, "--task", "lines", "--cpu", "-j", "4", "--batch", "1"], inp),
    sh([asan, "--task", "lines", "--cpu", "-j", "4"], inp),
    sh([qb, "--model", "build/models/absent.gguf"], "x\n"),
    sh([qb, "--dim", "512"], "x\n"),
    sh([qb, "--task", "lines"], "no task here\n"),
    sh([qb, "--bench", "3"], bench),
    sh([qb, "--help"])]);
  const [info, dflt, cpu, one, san, absent, dim, notask, bn, hlp] = runs;
  const d = JSON.parse(truthy(info[1]) ? info[1] : "{}");
  check(d.dim === 768 && d.model === "nomic-embed-text", `embed: info ${pyrepr(info)}`);
  const gpu = process.platform === "darwin" ? "metal" : null;
  check(gpu === null || (d.backend === gpu && /\(MTL\d+\)$/.test(d.device ?? "")), `embed: --info names the ${gpu} backend and its device ${pyrepr([d.backend, d.device])}`);
  check(d.hash === ref.blob, `embed: model hash ${pyrepr(d.hash)} vs ${pyrepr(ref.blob)}`);
  for (const [name, [rc, out, err]] of [["default", dflt], ["cpu", cpu], ["asan", san]]) {
    const vs = vecs(out);
    if (!truthy(check(rc === 0 && vs.length === items.length, `embed: ${name} run rc=${rc} n=${vs.length} ${err.slice(-300)}`))) continue;
    const cs = zip(vs, ref.vectors).map(([a, b]) => cosine(a, b));
    check(Math.min(...cs) >= 0.999, `embed: ${name} vs Ollama min cosine ${Math.min(...cs).toFixed(6)} at ${cs.indexOf(Math.min(...cs))}`);
    check(vs.every((v) => Math.abs(Math.sqrt(sum(v.map((x) => x * x))) - 1) < 1e-4), `embed: ${name} vectors not unit length`);
    console.log(`  embed ${name} vs Ollama min cosine ${Math.min(...cs).toFixed(7)}`);
  }
  check(!san[2].includes("runtime error") && !san[2].includes("Sanitizer"), `embed: sanitizer finding ${san[2].slice(-600)}`);
  if (cpu[0] === 0 && one[0] === 0) {
    const cs = zip(vecs(cpu[1]), vecs(one[1])).map(([a, b]) => cosine(a, b));
    check(cs.length === items.length && Math.min(...cs) >= 0.99999, `embed: batched vs single min cosine ${Math.min(...(truthy(cs) ? cs : [0])).toFixed(7)}`);
  }
  check(absent[0] === 1 && absent[2].includes("cannot read model"), `embed: absent model ${pyrepr(absent)}`);
  check(dim[0] === 1 && dim[2].includes("dimensions"), `embed: dim mismatch ${pyrepr(dim)}`);
  check(notask[0] === 2 && notask[2].includes("no task"), `embed: line without task ${pyrepr(notask)}`);
  check(hlp[0] === 0 && hlp[1].includes("usage: qembed"), "embed: --help");
  const b = bn[0] === 0 ? JSON.parse(splitlines(bn[2].trim()).at(-1)) : {};
  check(b.texts === 200, `embed: bench ${pyrepr(bn)}`);
  console.log(`  embed speed ${pyrepr(b.texts_per_s)} texts/s on ${pyrepr(b.backend)} ${pyrepr(b.device)}, load ${pyrepr(b.load_s)}s`);
  const ci = await sh([qb, "--info", "--cpu"]);
  check(ci[0] === 0 && JSON.parse(ci[1] || "{}").backend === "cpu" && JSON.parse(ci[1] || "{}").device === "CPU", `embed: --cpu runs on the CPU ${pyrepr(ci)}`);
  const strip = { ...process.env, PATH: "/usr/bin:/bin", PKG_CONFIG_PATH: "", VULKAN_SDK: "" };
  const miss = await run(["make", "-s", "-C", "embed", "lib", "VULKAN=1", "TARGET=Linux", `EB=${path.join(ROOT, "build", "embed-vkmiss")}`], { cwd: ROOT, env: strip });
  check(miss.returncode !== 0 && miss.stderr.includes("VULKAN=1 needs the Vulkan SDK; missing glslc"), `embed: VULKAN=1 without the Vulkan SDK fails naming what is missing ${pyrepr(miss.stderr.slice(-300))}`);
  const be = await run(["make", "-s", "-C", "embed", "backend", "VULKAN=1"], { cwd: ROOT });
  if (!be.stdout.startsWith("vulkan")) {
    console.log(`  embed vulkan skipped: ${be.stdout.trim()}`);
    return;
  }
  const vt = mono();
  const vb = await run(["make", "-s", "-C", "embed", "lib", "cli", "VULKAN=1", `EB=${path.join(ROOT, "build", "embed-vk")}`, `BIN=${path.join(ROOT, "build", "vk-bin")}`], { cwd: ROOT });
  console.log(`  embed vulkan build ${(mono() - vt).toFixed(1)}s`);
  if (!truthy(check(vb.returncode === 0, `embed: VULKAN=1 builds qembed on the Vulkan backend ${(vb.stderr + vb.stdout).slice(-600)}`))) return;
  const vq = "build/vk-bin/qembed";
  const nodev = { ...process.env, VK_DRIVER_FILES: "/nonexistent.json", VK_ICD_FILENAMES: "/nonexistent.json" };
  const [vi, vv, vbn, vcpu] = await Promise.all([sh([vq, "--info"]), sh([vq, "--task", "lines"], inp), sh([vq, "--bench", "3"], bench),
    run([vq, "--task", "lines"], { cwd: ROOT, input: inp, env: nodev }).then((p) => [p.returncode, p.stdout, p.stderr])]);
  const vd = JSON.parse(vi[0] === 0 ? vi[1] : "{}");
  check(vd.backend === "vulkan" && /\(Vulkan\d+\)$/.test(vd.device ?? ""), `embed: the Vulkan build names the vulkan backend and its device ${pyrepr(vi)}`);
  for (const [name, [rc, out, err]] of [["vulkan", vv], ["vulkan without a device", vcpu]]) {
    const vs = vecs(out);
    if (!truthy(check(rc === 0 && vs.length === items.length, `embed: ${name} run rc=${rc} n=${vs.length} ${err.slice(-300)}`))) continue;
    const cs = zip(vs, ref.vectors).map(([a, b]) => cosine(a, b));
    check(Math.min(...cs) >= 0.999, `embed: ${name} vs Ollama min cosine ${Math.min(...cs).toFixed(6)}`);
    console.log(`  embed ${name} vs Ollama min cosine ${Math.min(...cs).toFixed(7)}`);
  }
  const ni = await run([vq, "--info"], { cwd: ROOT, env: nodev });
  check(ni.returncode === 0 && JSON.parse(ni.stdout || "{}").backend === "cpu", `embed: the Vulkan build falls back to the CPU when no Vulkan device is found ${pyrepr(ni.stdout + ni.stderr.slice(-200))}`);
  const vbj = vbn[0] === 0 ? JSON.parse(splitlines(vbn[2].trim()).at(-1)) : {};
  check(vbj.texts === 200 && vbj.backend === "vulkan", `embed: vulkan bench ${pyrepr(vbn)}`);
  console.log(`  embed vulkan speed ${pyrepr(vbj.texts_per_s)} texts/s on ${pyrepr(vbj.device)}`);
}

async function g_gvis(A) {
  const ad = A.as_("dev-admin"), co = A.as_("dev-contributor");
  const L = "<http://www.w3.org/2000/01/rdf-schema#label>", T = "<http://www.w3.org/1999/02/22-rdf-syntax-ns#type>";
  const w = "gvisword" + Date.now().toString(36).replace(/[0-9]/g, (d) => "abcdefghij"[d]);
  const pub = `https://example.org/fw/component/GvisPub_${w}`, sec = `https://example.org/fw/regdb/GvisSecret_${w}`, inst = `https://example.org/fw/regdb/GvisInst_${w}`;
  const link = "https://example.org/fw/regdb/gvisLink";
  const load = (g, nt) => ad.post(`/api/load?graph=${g}`, { content: Buffer.from(nt), headers: { "Content-Type": "application/n-triples" } });
  const find = async (c, q) => j(await c.get("/api/search", { params: { q } }));
  const a0 = await find(ad, w), a0b = await find(ad, w);
  check(a0.total === 0 && eq(a0, a0b), `gvis: repeated search returns the same result (${pyrepr(a0.total)})`);
  let r = await load("hw/power", `<${pub}> ${L} "${w} public" .\n`);
  check(r.status_code < 300, `gvis: load public term ${r.status_code} ${r.text.slice(0, 200)}`);
  const a1 = await find(ad, w);
  check(a1.total === 1 && a1.items[0]?.iri === pub && a1.items[0]?.has_instances === false, `gvis: search after a load shows the new term ${pyrepr(a1.items.map((i) => i.iri))}`);
  r = await load("hw/regdb", `<${sec}> ${L} "${w} secret" .\n<${pub}> <${link}> <${sec}> .\n<${inst}> ${T} <${pub}> .\n`);
  check(r.status_code < 300, `gvis: load restricted terms ${r.status_code} ${r.text.slice(0, 200)}`);
  const a2 = await find(ad, w), c2 = await find(co, w);
  const ap = a2.items.find((i) => i.iri === pub), cp = c2.items.find((i) => i.iri === pub);
  const has = (l, i) => l.items.some((o) => o.iri === i);
  check(has(a2, sec) && ap?.has_instances === true, `gvis: reader of restricted graph sees both terms and instances ${pyrepr(a2.items.map((i) => [i.iri, i.has_instances]))}`);
  check(!has(c2, sec) && !has(c2, inst) && cp?.has_instances === false, `gvis: other reader sees only the public term, no instances ${pyrepr(c2.items.map((i) => [i.iri, i.has_instances]))}`);
  const an = await j(await ad.get("/api/graph/node", { params: { iri: pub } })), cn = await j(await co.get("/api/graph/node", { params: { iri: pub } }));
  const lk = (n) => (n?.groups || []).some((g) => JSON.stringify(g).includes("gvisLink"));
  check(lk(an) && !lk(cn), `gvis: graph node shows the restricted link only to its readers ${pyrepr([lk(an), lk(cn)])}`);
  const anb = await j(await ad.get("/api/graph/nb", { params: { iri: pub } })), cnb = await j(await co.get("/api/graph/nb", { params: { iri: pub } }));
  const hs = (n) => JSON.stringify([n?.rows || [], n?.terms || []]).includes("GvisSecret");
  check(hs(anb) && !hs(cnb), `gvis: neighbours list the restricted term only to its readers ${pyrepr([anb?.total, cnb?.total])}`);
  const af = await j(await ad.get("/api/terms/count", { params: { iri: pub, tab: "facts" } })), cf = await j(await co.get("/api/terms/count", { params: { iri: pub, tab: "facts" } }));
  check(af?.n > cf?.n, `gvis: facts count hides restricted facts ${pyrepr([af, cf])}`);
  const all = await j(await ad.get("/api/search"));
  const sum = (l) => (l || []).reduce((a, o) => a + o.n, 0);
  check(all.total_capped || sum(all.facets.prefix) === all.total, `gvis: namespace facet adds up to the total ${sum(all.facets.prefix)} vs ${all.total}`);
  check(all.total_capped || sum(all.facets.status) === all.total, `gvis: status facet adds up to the total ${sum(all.facets.status)} vs ${all.total}`);
  const st = all.facets.status.reduce((a, b) => (b.n < a.n ? b : a));
  const fs = await j(await ad.get("/api/search", { params: { status: st.value } }));
  check(fs.total === st.n && eq(fs.facets.status, all.facets.status), `gvis: status filter keeps its own facet and matches its count ${fs.total} vs ${st.n}`);
  check(fs.total_capped || sum(fs.facets.prefix) === fs.total, `gvis: other facets follow the status filter ${sum(fs.facets.prefix)} vs ${fs.total}`);
  const ty = all.facets.type.find((o) => o.n > 0);
  const ft = await j(await ad.get("/api/search", { params: { type: ty.value } }));
  check(ft.total === ty.n && eq(ft.facets.type, all.facets.type) && ft.items.every((i) => i.types.some((t) => t.iri === ty.value)),
    `gvis: type filter keeps the type facet and matches its count ${ft.total} vs ${ty.n}`);
}

async function g_rules(A, base) {
  const tb = A.as_("dev-admin");
  const av = A.as_("dev-contributor");
  const cl = A.as_("dev-code-linker");
  let rl = await j(await tb.get("/api/rules", { params: { q: "code" } }));
  const code = rl.items.find((r) => r.name === "Code links");
  check(!truthy(code.review_required) && eq(code.writers, ["code-linker"]) && code.applied >= 1, "rules: Code links no review, applied count");
  const nr = await j(await tb.get("/api/rules", { params: { state: "no_review" } }));
  check(nr.items.every((r) => !truthy(r.review_required)) && nr.counts.all > nr.counts.no_review, "rules: filter by review state");
  const ch = await j(await av.post("/api/changesets", { json: { action: "setRule", params: { id: code.id, review_required: true, approver_group: "moda-fw-owners" } } }));
  check(ch.status === "proposed" && ch.required[0].group === "ontology-board", "rule change needs board approval");
  const pend = await j(await tb.get(`/api/rules/${code.ref}`));
  check(eq(pend.pending, ch.ref), "rule shows pending change");
  const ok = await j(await cl.post("/api/changesets", { json: { edits: [["+", "<https://example.org/fw/graph/source/moda-code>", "<https://example.org/fw/moda/cg-fine>",
    "<https://example.org/lifecycle/fulfilledBy>", "<https://example.org/fw/moda/code/pilot-span-2>"]] } }));
  check(ok.status === "applied", "rule still in force while change is pending");
  await tb.post(`/api/changesets/${ch.ref}/approve`, { json: {} });
  const after = await j(await tb.get(`/api/rules/${code.ref}`));
  check(truthy(after.review_required) && after.approver_group === "moda-fw-owners" && !truthy(after.pending), "approved rule change takes effect");
  const ok2 = await j(await cl.post("/api/changesets", { json: { edits: [["+", "<https://example.org/fw/graph/source/moda-code>", "<https://example.org/fw/moda/cg-fine>",
    "<https://example.org/lifecycle/fulfilledBy>", "<https://example.org/fw/moda/code/pilot-span-3>"]] } }));
  check(ok2.status === "proposed" && ok2.required[0].group === "moda-fw-owners", "code links now need review");
  const bad = await av.post("/api/changesets", { json: { action: "setRule", params: { name: "x", pattern: "feature/*", review_required: true } } });
  check(bad.status_code === 400, "rule validation: review needs approver group");

  const ag = A.as_("dev-moda-fw-agent");
  const fc = A.as_("dev-fw-coverage");
  rl = await j(await tb.get("/api/rules", { params: { q: "Module A feature graph" } }));
  const moda = rl.items.find((r) => r.name === "Module A feature graph");
  check(eq(moda.agent_approvers, ["moda-fw-agent"]), "rules: agent approvers seeded from config");
  const nm = await j(await ag.get("/api/changesets", { params: { state: "needs_me" } }));
  const refs = nm.items.map((c) => c.ref);
  check(refs.includes("CS-7") && !refs.includes("CS-6") && !refs.includes("CS-5"), "agent queue: only sets its rules let it decide");
  const own = await ag.post("/api/changesets/CS-5/approve", { json: {} });
  check(own.status_code === 403, "agent cannot approve its own change set");
  const no = await ag.post("/api/changesets/CS-6/approve", { json: {} });
  const nb = await j(no);
  check(no.status_code === 403 && nb.error.includes("Register DB") && nb.error.includes("R-"), "agent refused outside its rules, rule named: " + (nb.error ?? "").slice(0, 120));
  const no2 = await fc.post("/api/changesets/CS-5/approve", { json: {} });
  check(no2.status_code === 403 && py_in(moda.ref, (await j(no2)).error), "unlisted agent refused under the rule");
  const okv = await j(await ag.post("/api/changesets/CS-7/approve", { json: { note: "citation matches the source" } }));
  check(py_in("status", okv), "agent approve response: " + pyrepr(okv).slice(0, 300));
  check(okv.status === "applied" && okv.agent_decision === "approve" && okv.required.some((r) => py_in("moda-fw-agent", r.by_agent)),
    "agent approval counts toward quorum and applies");
  const full = await j(await tb.get("/api/changesets/CS-7"));
  check(full.approvals.some((a) => a.kind === "agent" && a.person === "moda-fw-agent"), "approval records agent kind");
  const au = await j(await tb.get("/api/audit", { params: { kind: "agent", action: "changeset.approve" } }));
  const okrow = au.items.filter((x) => x.result === "ok" && x.target === "CS-7");
  const norow = au.items.filter((x) => x.result === "rejected" && x.target === "CS-6");
  check(truthy(okrow) && okrow[0].rule === moda.ref && truthy(norow) && truthy(norow[0].rule), "audit: agent decisions with rule");
  const cand = await j(await av.post("/api/changesets", { json: { action: "addValue", params: { term: "https://example.org/fw/moda/rail-switch",
    property: "http://www.w3.org/2004/02/skos/core#note", value: "pilot reject" } } }));
  const rjv = await j(await ag.post(`/api/changesets/${cand.ref}/reject`, { json: { note: "duplicate note" } }));
  check(rjv.status === "rejected" && rjv.agent_decision === "reject", "agent rejects under its rule");
  const bad2 = await av.post("/api/changesets", { json: { action: "setRule", params: { id: moda.id, agent_approvers: ["admin"] } } });
  check(bad2.status_code === 400, "rule validation: agent approvers must be agents");
  const ch2 = await j(await av.post("/api/changesets", { json: { action: "setRule", params: { id: moda.id, agent_approvers: ["moda-fw-agent", "fw-coverage"] } } }));
  check((await ag.post(`/api/changesets/${ch2.ref}/approve`, { json: {} })).status_code === 403, "agents cannot approve rule changes");
  await tb.post(`/api/changesets/${ch2.ref}/approve`, { json: {} });
  const ok5 = await fc.post("/api/changesets/CS-5/approve", { json: {} });
  check(ok5.status_code === 200 && (await j(ok5)).agent_decision === "approve", "added agent approver may approve after rule change");
}
async function g_ui(browser, base, A) {
  const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 } });
  ctx.setDefaultTimeout(8000);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  await pg.goto(base + "/search");
  await wait_ready(pg, "login", 0);
  const names = sorted(await pg.locator(".login .who b").allInnerTexts());
  check(eq(names, ["Admin", "Contributor", "Second steward"]), `ui: sign-in lists humans only ${pyrepr(names)}`);
  let s = await seq(pg);
  await pg.click(".login .who:has-text('Admin')");
  await wait_ready(pg, "search", s);
  check((await pg.title()).includes("Example Firmware"), "ui: instance name from config");
  const card = await pg.getAttribute("#me", "aria-label");
  check(card === "Admin" && (await pg.innerText("#me .qr-av")).trim() === "A", `ui: rail account button names the person ${pyrepr(card)}`);
  await pg.fill("#q", "rail");
  s = await seq(pg);
  await pg.press("#q", "Enter");
  await wait_ready(pg, "search", s);
  const total = parseInt((await pg.innerText("#total")).replaceAll(",", ""), 10);
  check(total > 50, "ui 1A: search results count");
  s = await seq(pg);
  await pg.click(".fopt:has-text('moda:') input");
  await wait_ready(pg, "search", s);
  const t2 = parseInt((await pg.innerText("#total")).replaceAll(",", ""), 10);
  check(0 < t2 && t2 < total && (await pg.locator(".tag:has-text('moda:')").count()) === 1, "ui 1A: namespace facet filters, chip shown");
  await pg.hover(".row >> nth=1");
  await pg.waitForSelector("#preview h2");
  check((await pg.locator(".row.sel").count()) === 1 && (await pg.locator("#preview .kv .r").count()) >= 1, "ui 1A: hover shows preview pane");
  await pg.focus("#results");
  await pg.keyboard.press("ArrowDown");
  await pg.waitForFunction("document.querySelectorAll('.row')[2].classList.contains('sel')");
  check(true, "ui 1A: arrow keys move selection");
  await pg.screenshot({ path: path.join(SHOTS, "1A.png") });
  await nav(pg, base, "/term?iri=https://example.org/fw/moda/rail-up-gating", "term");
  check((await pg.innerText(".th h1")) === "Core array clock gating, debug only" && (await pg.locator("table.facts tbody tr").count()) >= 5, "ui 2A: term facts");
  check((await pg.locator(".cs-card").count()) === 1, "ui 2A: open change set card");
  s = await seq(pg);
  await pg.click("[data-tab=history]");
  await wait_ready(pg, "term", s);
  check((await pg.locator("table.facts tbody tr").count()) >= 2, "ui 2A: history tab");
  s = await seq(pg);
  await pg.click("[data-tab=consumers]");
  await wait_ready(pg, "term", s);
  check((await pg.locator("table.facts tbody tr").count()) >= 1, "ui 2A: consumers tab");
  await pg.screenshot({ path: path.join(SHOTS, "2A.png") });
  await pg.click("#propose");
  await pg.waitForSelector(".sheet");
  await pg.selectOption("#pa", "addValue");
  await pg.fill("[data-p=term]", "https://example.org/fw/moda/rail-up-gating");
  await pg.fill("[data-p=property]", "http://www.w3.org/2004/02/skos/core#example");
  await pg.fill("[data-p=value]", "ui example");
  await pg.click("#pcheck");
  await pg.waitForSelector("#pv .diff .d.add");
  check((await pg.innerText("#pv")).includes("ui example"), "ui 2A: proposal checks edits");
  s = await seq(pg);
  await pg.click("#psubmit");
  await wait_ready(pg, "approvals", s);
  const ref = await pg.innerText(".det-h .mono");
  check(ref.startsWith("CS-") && (await pg.innerText(".diff")).includes("ui example"), "ui 3A: submitted set opens in review");
  check((await pg.locator(".det-f [data-a=withdraw]").count()) === 1 && (await pg.locator(".det-f [data-a=approve]").count()) === 0, "ui 3A: author sees amend/withdraw, not approve");
  await nav(pg, base, "/approvals/CS-5", "approvals");
  check((await pg.locator(".csrow .chip.agent").count()) >= 1, "ui 3A: Agent badge");
  check((await pg.locator(".csrow .chip:text-is('Human')").count()) === 0, "ui 3A: no Human badge");
  check((await pg.locator(".det-b .qchip:has-text('Approval rule')").count()) >= 1, "ui 3A: approval rule indicator");
  await pg.screenshot({ path: path.join(SHOTS, "3A.png") });
  await pg.fill("#cnote", "looks right");
  s = await seq(pg);
  await pg.click("[data-a=approve]");
  await wait_ready(pg, "approvals", s);
  await nav(pg, base, "/approvals/CS-5?state=approved", "approvals");
  check((await pg.innerText(".det-h .chip.approved")).trim() === "Approved" && (await pg.locator(".det-f [data-a=approve]").count()) === 0, "ui 3A: header badge Approved, Approve gone");
  await A.as_("dev-coverage-ci").post("/api/changesets/CS-5/checks", { json: { name: "fw-coverage", state: "success" } });
  await nav(pg, base, "/changesets/CS-5/page", "changeset");
  check((await pg.innerText(".page")).includes("Applied"), "ui 3B: applied after external check");
  await A.as_("dev-moda-fw-agent").post("/api/changesets/CS-7/approve", { json: {} });
  await nav(pg, base, "/approvals/CS-7?state=applied", "approvals");
  check((await pg.locator(".csrow [data-agent-decision]").count()) >= 1 && (await pg.locator(".det-b [data-agent-approver='moda-fw-agent']").count()) === 1,
    "ui 3A: agent approval shown with Agent badge");
  await nav(pg, base, "/audit?kind=agent", "audit");
  check((await pg.innerText("#view")).includes("changeset.approve") && (await pg.locator("tbody .chip.agent").count()) >= 1, "ui: audit filtered to agents");
  await nav(pg, base, "/approvals?state=auto", "approvals");
  check((await pg.locator(".csrow").count()) >= 1 && (await pg.innerText(".csrow")).includes("Auto-applied"), "ui 3A: Auto-applied filter");
  await nav(pg, base, "/changesets/CS-4/page", "changeset");
  const body = await pg.innerText(".page");
  check(body.includes("Auto-applied") && body.includes("No review") && body.includes("Code links"), "ui 6B: auto-applied set shows its rule and steps");
  await pg.screenshot({ path: path.join(SHOTS, "6B.png") });
  const qreqs = [];
  const on_req = (rq) => (rq.url().endsWith("/api/query") ? qreqs.push(rq.url()) : null);
  pg.on("request", on_req);
  await pg.goto(base + "/query");
  await wait_ready(pg, "query", 0);
  check(!truthy(qreqs) && (await pg.locator("#qres *").count()) === 0 && (await pg.inputValue("#qtext")).includes("SELECT"), "ui 4A: open loads saved query without running");
  const sqs = pg.locator(".sq");
  if ((await sqs.count()) > 1) {
    s = await seq(pg);
    await sqs.nth(1).click();
    await wait_ready(pg, "query", s);
    const name = await pg.innerText(".sq.on .n");
    check(!truthy(qreqs) && (await pg.locator("#qres *").count()) === 0 && (await pg.inputValue("#qname")) === name, "ui 4A: selecting a saved query loads only");
    s = await seq(pg);
    await pg.locator(".sq").nth(0).click();
    await wait_ready(pg, "query", s);
  }
  check(!truthy(qreqs), "ui 4A: no run request before Run");
  s = await seq(pg);
  await pg.click("#qrun");
  await wait_ready(pg, "query-result", s);
  pg.removeListener("request", on_req);
  const rows = await pg.innerText(".rbar b");
  check(qreqs.length === 1 && rows.includes("rows") && (await pg.locator("table.res tbody tr").count()) > 10, "ui 4A: Run executes saved query");
  await pg.fill("#qtext", "SELECT ?s WHERE { ?s ?p }");
  s = await seq(pg);
  await pg.click("#qrun");
  await wait_ready(pg, "query-error", s);
  check((await pg.innerText(".qerr")).includes("1:"), "ui 4A: error with position");
  await pg.fill("#qtext", "PREFIX fw: <https://example.org/fw/>\nSELECT ?r ?w WHERE { ?r a fw:Register ; <https://example.org/fw/reg/width> ?w } ORDER BY ?r");
  s = await seq(pg);
  await pg.click("#qrun");
  await wait_ready(pg, "query-result", s);
  check((await pg.locator("table.res tbody tr").count()) > 20 && (await pg.locator("#cost").isHidden()), "ui 4A: run, cost hidden for trusted roles");
  await pg.screenshot({ path: path.join(SHOTS, "4A.png") });
  await nav(pg, base, "/versions", "versions");
  check((await pg.locator(".vrow").count()) >= 5 && (await pg.locator(".dsub").count()) >= 1, "ui 5A: versions and diff");
  check((await pg.locator(".vrow .chip.rel").count()) >= 1, "ui 5A: release tag");
  s = await seq(pg);
  await pg.click(".vrow >> nth=2");
  await wait_ready(pg, "versions", s);
  check((await pg.locator(".vrow.sel").count()) === 1, "ui 5A: pick version");
  await pg.screenshot({ path: path.join(SHOTS, "5A.png") });
  await nav(pg, base, "/rules", "rules");
  check((await pg.locator(".rrow").count()) >= 10 && (await pg.locator(".rrow:has-text('Code links')").count()) === 1, "ui 6A: rules table");
  s = await seq(pg);
  await pg.click(".rrow:has-text('Code links')");
  await wait_ready(pg, "rules", s);
  check((await pg.innerText("#rdet")).includes("No review") && (await pg.locator("#rdet .irow").count()) >= 1, "ui 6A: drawer shows rule and applied sets");
  await pg.screenshot({ path: path.join(SHOTS, "6A.png") });
  await pg.click("#me");
  await pg.waitForSelector(".qr-menu");
  s = await seq(pg);
  await pg.click(".qr-menu button:has-text('Second steward')");
  await wait_ready(pg, "rules", s);
  check((await pg.getAttribute("#me", "aria-label")) === "Second steward", "ui: switch fixture person");
  s = await seq(pg);
  await pg.click(".rrow:has-text('Register DB, breaking')");
  await wait_ready(pg, "rules", s);
  s = await seq(pg);
  await pg.click("#redit");
  await wait_ready(pg, "rules", s);
  await pg.fill("#rquo", "3");
  await pg.selectOption("#radda", "fw-coverage");
  check((await pg.locator("#ragents .tag:has-text('fw-coverage')").count()) === 1, "ui 6A: add agent approver");
  s = await seq(pg);
  await pg.click("#rsubmit");
  await wait_ready(pg, "approvals", s);
  const db = await pg.innerText(".det-b");
  check((await pg.innerText(".det-h h2")).toLowerCase().includes("rule") && db.includes("3"), "ui 6A: rule change submitted as change set");
  check(db.includes("Agent approvers") && db.includes("fw-coverage"), "ui 6A: agent approvers in rule change");
  check(!truthy(errs), "ui: no page errors " + errs.slice(0, 3).join("; "));
  await ctx.close();
}

const SLOW_Q = "SELECT (COUNT(*) AS ?n) WHERE { ?a <http://www.w3.org/2000/01/rdf-schema#label> ?c . " +
  "?d <http://www.w3.org/2000/01/rdf-schema#label> ?f FILTER(STR(?c) < STR(?f)) }";

class Hold {
  constructor() {
    this.routes = [];
    this.hit = new Event();
    this.handler = (route, request) => this.__call__(route, request);
  }
  async __call__(route) {
    this.routes.push(route);
    this.hit.set();
  }
  async release() {
    for (const r of this.routes) {
      try {
        await r.continue();
      } catch {}
    }
    this.routes = [];
  }
}

async function elapsed(pg, sel) {
  const t = (await pg.innerText(sel)).trim();
  return parseFloat(split(t)[0]);
}

async function g_detail(browser, base, A) {
  const tb = A.as_("dev-admin");
  const c8 = await j(await tb.get("/api/changesets/CS-8"));
  const sh = c8.checks.filter((c) => c.name === "SHACL")[0];
  const v = truthy(sh.details) ? sh.details[0] : {};
  check(sh.state === "failure" && v.focus === "spec:RailSettleLimit" && v.path === "lc:contributesToSpec"
    && v.constraint === "sh:minCount 1" && truthy(v.shape_label) && truthy(v.message) && truthy(v.lines), `detail: API violation fields (${pyrepr(v)})`);
  const lined = (v.lines ?? []).map((i) => c8.edits[i]);
  check(truthy(lined) && lined.every((e) => e.s === v.focus), "detail: violation lines point at the focus node's facts");
  const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 } });
  await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));

  const panes = async (label) => {
    const lv = (await pg.isVisible(".csl")) && (await pg.locator(".csrow").count()) > 0;
    const dv = await pg.isVisible("#det .det-h");
    check(lv && dv, `detail: ${label}: list and detail both visible`);
  };

  await nav(pg, base, "/approvals", "approvals");
  let s = await seq(pg);
  await pg.click('.qr-sect a[data-sect="changesets"]');
  await wait_ready(pg, "changesets", s);
  let on = await pg.$$eval(".qchip.on", "els => els.map(e => e.dataset.st)");
  check(pg.url().endsWith("/changesets") && eq(on, ["open"]), `detail: nav Change sets defaults to Open chip (${pg.url()}, ${pyrepr(on)})`);
  let lo, refs;
  for (const _ of range(3)) {
    lo = await j(await tb.get("/api/changesets?state=open"));
    refs = await pg.$$eval(".csrow", "els => els.map(e => e.dataset.cs)");
    if (eq(refs, lo.items.map((x) => x.ref))) break;
    s = await seq(pg);
    await pg.evaluate("location.reload()");
    await wait_ready(pg, "changesets", 0);
  }
  check(lo.total > 0 && eq(refs, lo.items.map((x) => x.ref)), `detail: default list is the open list (${pyrepr(refs)})`);
  for (const k of ["all", "applied", "open"]) {
    s = await seq(pg);
    await pg.click(`.qchip[data-st="${k}"]`);
    await wait_ready(pg, "changesets", s);
    on = await pg.$$eval(".qchip.on", "els => els.map(e => e.dataset.st)");
    check(pg.url().includes(`state=${k}`) && eq(on, [k]), `detail: ${k} chip selectable, URL state=${k} (${pg.url()}, ${pyrepr(on)})`);
  }
  for (const [base_path, kind, q] of [["/approvals", "approvals", "?state=all"], ["/changesets", "changesets", "?state=all"]]) {
    await nav(pg, base, base_path + q, kind);
    await panes(`${base_path} load`);
    const rows = pg.locator(".csrow");
    const cnt = await rows.count();
    refs = [];
    for (const i of [1, 2]) {
      if (i >= cnt) break;
      const ref = await rows.nth(i).getAttribute("data-cs");
      refs.push(ref);
      s = await seq(pg);
      await rows.nth(i).click();
      await wait_ready(pg, kind, s);
      await panes(`${base_path} click ${ref}`);
      check(pg.url().includes(`${base_path}/${ref}`) && (await pg.locator(`.csrow.sel[data-cs="${ref}"]`).count()) === 1
        && (await pg.innerText("#det .det-h")).includes(ref), `detail: ${base_path} click ${ref}: URL, highlight, detail match`);
    }
    if (refs.length === 2) {
      s = await seq(pg);
      await pg.goBack();
      await wait_ready(pg, kind, s);
      await panes(`${base_path} back`);
      check(pg.url().split("?")[0].endsWith(refs[0]) && (await pg.locator(`.csrow.sel[data-cs="${refs[0]}"]`).count()) === 1, `detail: ${base_path} back selects ${refs[0]}`);
      s = await seq(pg);
      await pg.goForward();
      await wait_ready(pg, kind, s);
      check((await pg.locator(`.csrow.sel[data-cs="${refs[1]}"]`).count()) === 1 && (await pg.innerText("#det .det-h")).includes(refs[1]), `detail: ${base_path} forward selects ${refs[1]}`);
      await pg.reload();
      await wait_ready(pg, kind, 0);
      await panes(`${base_path} reload`);
      check((await pg.innerText("#det .det-h")).includes(refs[1]), `detail: ${base_path} reload keeps ${refs[1]}`);
    }
  }
  await nav(pg, base, "/changesets/CS-8", "changesets");
  await panes("deep link /changesets/CS-8");
  check((await pg.locator('.csrow.sel[data-cs="CS-8"]').count()) === 1 && (await pg.innerText("#det .det-h")).includes("CS-8"), "detail: deep link selects CS-8");
  check((await pg.locator("#det details.viol[open] .vrow").count()) === sh.details.length, "detail: 3A pane lists violations, open");
  const vt = await pg.innerText("#det details.viol");
  check(["spec:RailSettleLimit", "lc:contributesToSpec", "sh:minCount 1", v.message ?? "?"].every((x) => vt.includes(x)), "detail: 3A violation shows focus, path, constraint, message");
  check((await pg.locator("#det .diff .d.bad").count()) === new Set(v.lines).size, "detail: offending fact lines highlighted");
  await pg.click("#det [data-line]");
  check((await pg.locator("#det .diff .d.flash").count()) === 1, "detail: violation links to its line");
  await pg.screenshot({ path: path.join(SHOTS, "detail-cs8.png") });
  check(v.focus_new === true && (await pg.locator("#det details.viol a[data-nav]").count()) === 0, "detail: new-term focus marked new, no dead term link");
  await pg.click("#det details.viol .vv a[data-line]");
  check((await pg.locator("#det .diff .d.flash").count()) === 1, "detail: new-term focus links to its fact line");
  await nav(pg, base, "/changesets/CS-8/page", "changeset");
  check((await pg.locator("details.viol[open] .vrow").count()) >= 1 && (await pg.locator(".diff .d.bad").count()) >= 1, "detail: change set page lists violations");
  await nav(pg, base, "/rules", "rules");
  const rr = pg.locator(".rrow");
  if ((await rr.count()) > 1) {
    s = await seq(pg);
    await rr.nth(1).click();
    await wait_ready(pg, "rules", s);
    check((await pg.isVisible(".rrow")) && (await pg.isVisible("#rdet .det-h")), "detail: rules row keeps list and drawer");
  }
  await nav(pg, base, "/versions", "versions");
  s = await seq(pg);
  await pg.click(".vrow >> nth=1");
  await wait_ready(pg, "versions", s);
  check((await pg.isVisible(".vrow")) && (await pg.isVisible(".dhead")), "detail: versions row keeps list and diff");
  await ctx.close();
  const m = await browser.newContext({ viewport: { width: 390, height: 844 }, isMobile: true, hasTouch: true });
  await m.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  const mp = await m.newPage();
  await nav(mp, base, "/changesets?state=all", "changesets");
  check((await mp.isVisible(".csrow")) && !(await mp.isVisible("#det")), "detail: narrow shows list only");
  s = await seq(mp);
  await mp.locator(".csrow").nth(1).click();
  await wait_ready(mp, "changesets", s);
  check(!(await mp.isVisible(".csl")) && (await mp.isVisible("#det [data-back]")), "detail: narrow row opens detail with back");
  s = await seq(mp);
  await mp.click("#det [data-back]");
  await wait_ready(mp, "changesets", s);
  check((await mp.isVisible(".csrow")) && !(await mp.isVisible("#det")), "detail: narrow back returns to list");
  await m.close();
  check(!truthy(errs), `detail: no page errors ${pyrepr(errs.slice(0, 2))}`);
}

async function g_fmt(browser, base, A) {
  const tb = A.as_("dev-admin");
  const c8 = (await tb.get("/api/changesets/CS-8")).json();
  const raw = c8.update;
  check(!raw.trim().includes("\n") && raw.includes("<http://www.w3.org/2000/01/rdf-schema#label>"), "fmt: stored update text unchanged");
  const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 } });
  await ctx.grantPermissions(["clipboard-read", "clipboard-write"], { origin: base });
  await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  await nav(pg, base, "/changesets/CS-8", "changesets");
  await pg.click("#det details.upd summary");
  const pre = pg.locator("#det details.upd pre.hl");
  const txt = await pre.innerText();
  const lines = txt.split("\n");
  check(["rdfs", "lc", "spec", "skos", "vs"].every((x) => txt.includes(`PREFIX ${x}: <`)), "fmt: PREFIX lines for used prefixes");
  check(lines.includes("INSERT DATA {") && lines.some((l) => l.startsWith("  GRAPH <https://example.org/fw/graph/team/plat> {")), "fmt: one GRAPH block per level, indented");
  const sl = lines.filter((l) => l.startsWith("    spec:RailSettleLimit a lc:Requirement ;"));
  const col = "    spec:RailSettleLimit ".length;
  const cont = lines.filter((l) => l.startsWith(" ".repeat(col)) && /^\p{L}$/u.test(l.trim().slice(0, 1)));
  check(sl.length === 1 && cont.length === 3 && cont.every((l) => l[col] !== " "), "fmt: one predicate-object per line, predicates aligned");
  check(cont.some((l) => l.trimEnd().endsWith(" ;")) && lines[lines.map((l, i) => [i, l]).filter(([i, l]) => l.trim()).map(([i]) => i).at(-3)].trimEnd().endsWith("."), "fmt: ; and . terminate lines");
  check(lines.some((l) => l.includes('"Maximum time firmware waits for a rail to reach regulation before reporting a fault."')), "fmt: long literal kept whole");
  check(!txt.includes("<http://www.w3.org/2000/01/rdf-schema#label>") && txt.includes("rdfs:label"), "fmt: IRIs compacted");
  const cnt = {};
  for (const k of ["hl-k", "hl-pn", "hl-i", "hl-s", "hl-u", "hl-px"]) cnt[k] = await pre.locator(`.${k}`).count();
  check(Object.values(cnt).every((v) => v > 0), `fmt: highlight spans ${pyrepr(cnt)}`);
  await pg.click("#det details.upd [data-copy]");
  const clip = await pg.evaluate("navigator.clipboard.readText()");
  check(clip === txt.replace(/\n+$/, "") || clip === txt, "fmt: Copy copies formatted text");
  check((await pg.locator("#det .diff .d .hl-pn").count()) > 0, "fmt: facts diff highlighted");
  await pg.screenshot({ path: path.join(SHOTS, "fmt-cs8.png") });
  await nav(pg, base, "/changesets/CS-8/page", "changeset");
  await pg.click("details.upd summary");
  check((await pg.locator("details.upd pre.hl .hl-k").count()) > 0, "fmt: change set page shows formatted update");
  await nav(pg, base, "/query", "query");
  const hl = await pg.evaluate("[document.querySelector('#hl').textContent, document.querySelector('#qtext').value]");
  check(hl[0] === hl[1] + "\n" && (await pg.locator("#hl .hl-k").count()) > 0 && (await pg.locator("#hl .hl-v").count()) > 0, "fmt: query editor highlighted, text identical");
  check(!truthy(errs), `fmt: no page errors ${pyrepr(errs.slice(0, 2))}`);
  const m = await browser.newContext({ viewport: { width: 390, height: 844 }, isMobile: true, hasTouch: true });
  await m.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  const mp = await m.newPage();
  await nav(mp, base, "/changesets/CS-8", "changesets");
  await mp.click("#det details.upd summary");
  const ov = await mp.evaluate("(function () { const p = document.querySelector('#det details.upd pre.hl'); return [p.scrollWidth, p.clientWidth, document.documentElement.scrollWidth, innerWidth]; })()");
  check(ov[0] <= ov[1] + 1 && ov[2] <= ov[3] + 1, `fmt: narrow wraps without horizontal overflow ${pyrepr(ov)}`);
  await mp.locator("#det details.upd").screenshot({ path: path.join(SHOTS, "fmt-narrow.png") });
  await m.close();
  await ctx.close();
}

const QBACK_Q = "SELECT ?s ?l WHERE { ?s <http://www.w3.org/2000/01/rdf-schema#label> ?l } ORDER BY ?s LIMIT 25";

async function g_sclear(browser, base) {
  const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 } });
  await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  const total = () => pg.innerText("#total");
  const shown = () => pg.isVisible("#qclear");
  await nav(pg, base, "/search", "search");
  const t_all = await total();
  check(!(await shown()), "sclear: clear control hidden when box empty");
  await nav(pg, base, "/search?q=rail", "search");
  const t_q = await total();
  check((await pg.inputValue("#q")) === "rail" && (await shown()) && t_q !== t_all, `sclear: typed search shows clear control (${t_q} of ${t_all})`);
  let s = await seq(pg);
  await pg.click("#qclear");
  await wait_ready(pg, "search", s);
  check(!pg.url().includes("q=") && (await pg.inputValue("#q")) === "" && (await total()) === t_all && !(await shown()), "sclear: clear empties box and reruns search");
  check((await pg.evaluate("document.activeElement.id")) === "q", "sclear: focus stays in box after clear");
  s = await seq(pg);
  await pg.goBack();
  await wait_ready(pg, "search", s);
  check((await pg.inputValue("#q")) === "rail" && (await total()) === t_q && (await shown()), "sclear: Back restores typed search");
  s = await seq(pg);
  await pg.goForward();
  await wait_ready(pg, "search", s);
  check((await pg.inputValue("#q")) === "" && (await total()) === t_all, "sclear: Forward returns to cleared search");
  await pg.fill("#q", "standby");
  s = await seq(pg);
  await pg.press("#q", "Enter");
  await wait_ready(pg, "search", s);
  const t_l = await total();
  check(pg.url().includes("q=standby") && t_l !== t_all, "sclear: Enter runs search");
  s = await seq(pg);
  await pg.press("#q", "Escape");
  await wait_ready(pg, "search", s);
  check(!pg.url().includes("q=") && (await pg.inputValue("#q")) === "" && (await total()) === t_all, "sclear: Esc empties box and reruns search");
  s = await seq(pg);
  await pg.goBack();
  await wait_ready(pg, "search", s);
  check((await pg.inputValue("#q")) === "standby" && (await total()) === t_l, "sclear: Back after Esc restores search");
  await nav(pg, base, "/search?q=rail&status=active", "search");
  s = await seq(pg);
  await pg.click("#qclear");
  await wait_ready(pg, "search", s);
  check(pg.url().includes("status=active") && !pg.url().includes("q="), "sclear: clear keeps other filters");
  await nav(pg, base, "/versions", "versions");
  const url = pg.url();
  await pg.fill("#q", "abc");
  check(await shown(), "sclear: clear control appears while typing");
  await pg.press("#q", "Escape");
  check((await pg.inputValue("#q")) === "" && pg.url() === url && !(await shown()), "sclear: Esc off search page clears text only");
  await pg.setViewportSize({ width: 390, height: 844 });
  await nav(pg, base, "/search?q=rail", "search");
  const bx = await pg.locator(".sbox").boundingBox();
  const cb = await pg.locator("#qclear").boundingBox();
  check(cb && bx && cb.x + cb.width <= bx.x + bx.width && bx.x + bx.width <= 390, "sclear: narrow clear control inside box");
  s = await seq(pg);
  await pg.click("#qclear");
  await wait_ready(pg, "search", s);
  check(!pg.url().includes("q="), "sclear: narrow clear reruns search");
  check(!truthy(errs), `sclear: no page errors ${pyrepr(errs.slice(0, 2))}`);
  await ctx.close();
}

async function g_inst(browser, base) {
  const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 } });
  await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  const qreqs = [];
  pg.on("request", (rq) => (rq.url().endsWith("/api/query") ? qreqs.push(rq.postData()) : null));
  const rows = () => pg.evaluate(() => [...document.querySelectorAll("table.res tbody tr")].map((r) => r.innerText));
  await nav(pg, base, "/search", "search");
  const api = (p) => pg.evaluate("(u) => fetch(u, {credentials: 'same-origin'}).then((r) => r.json())", p);
  const fac = (await api("/api/search?size=1")).facets.type;
  const cls = fac.reduce((a, b) => (b.n > a.n ? b : a)).value;
  const t = await api("/api/terms?iri=" + quote(cls, ""));
  const cnt = await pg.evaluate("(q) => fetch('/api/session', {credentials: 'same-origin'}).then((r) => r.json()).then((s) => fetch('/api/query', {method: 'POST', credentials: 'same-origin', headers: {'Content-Type': 'application/json', 'X-CSRF-Token': s.csrf || ''}, body: JSON.stringify({query: q})})).then((r) => r.json())",
    `SELECT (COUNT(*) AS ?n) WHERE { GRAPH ?g { ?i a <${cls}> } }`);
  const cn = parseInt(cnt.rows[0][0].value, 10);
  qreqs.length = 0;
  check(t.has_instances === true && !("instances" in t) && cn > 100, `inst: term API flags instances of ${cls} without a count (${cn} in SPARQL)`);
  const label = t.label;
  const want = `SELECT ?instance ?g WHERE {\n  GRAPH ?g { ?instance a <${cls}> }\n}\nLIMIT 100`;
  await nav(pg, base, `/search?q=${quote(label)}`, "search");
  const row = pg.locator(`.row[data-iri="${cls}"]`);
  check((await row.count()) === 1, `inst: class ${label} found by search`);
  const link = row.locator("a.inst");
  check((await link.count()) === 1 && (await link.innerText()).trim() === "Instances", "inst: class row shows Instances link, no count");
  check((await pg.locator(".row:not(:has(a.inst))").count()) > 0, "inst: rows without instances have no Instances link");
  let s = await seq(pg);
  await link.click();
  await wait_ready(pg, "query-result", s);
  check(pg.url().includes("/query") && (await pg.inputValue("#qtext")) === want, "inst: Instances opens Query with prefilled instance query");
  check(qreqs.length === 1 && (await pg.inputValue("#qname")) === "Instances of " + label, "inst: instance query runs right away");
  const first = await rows();
  const bar = await pg.innerText(".rbar b");
  check(first.length === 100 && bar.replaceAll(",", "").startsWith("100"), `inst: instance query shows 100 rows (${bar})`);
  s = await seq(pg);
  await pg.goBack();
  await wait_ready(pg, "search", s);
  check((await pg.inputValue("#q")) === label && (await pg.locator(`.row[data-iri="${cls}"] a.inst`).count()) === 1, "inst: Back returns to class search");
  s = await seq(pg);
  await pg.goForward();
  await wait_ready(pg, "query", s);
  check(eq(await rows(), first) && qreqs.length === 1, "inst: Forward restores instance results without re-running");
  await nav(pg, base, "/term?iri=" + quote(cls, ""), "term");
  const tl = pg.locator("#instq");
  check((await tl.count()) === 1 && (await tl.innerText()).trim() === "Instances", "inst: class page has Instances link, no count");
  s = await seq(pg);
  await tl.click();
  await wait_ready(pg, "query-result", s);
  check((await pg.inputValue("#qtext")) === want && eq(await rows(), first) && qreqs.length === 2, "inst: class page Instances runs instance query");
  s = await seq(pg);
  await pg.locator("table.res tbody tr a[data-nav]").first().click();
  await wait_ready(pg, "term", s);
  check(pg.url().includes("/term") && (await pg.locator("#instq").count()) === 0, "inst: result link opens instance term without Instances link");
  s = await seq(pg);
  await pg.goBack();
  await wait_ready(pg, "query", s);
  check(eq(await rows(), first) && (await pg.inputValue("#qtext")) === want && qreqs.length === 2, "inst: Back restores instance query and results");
  s = await seq(pg);
  await pg.goBack();
  await wait_ready(pg, "term", s);
  check((await pg.locator("#instq").count()) === 1 && pg.url().endsWith(quote(cls, "")), "inst: Back returns to class page");
  s = await seq(pg);
  await pg.goForward();
  await wait_ready(pg, "query", s);
  check(eq(await rows(), first) && qreqs.length === 2, "inst: Forward to query keeps results");
  s = await seq(pg);
  await pg.locator(".sq").first().click();
  await wait_ready(pg, "query", s);
  check(!pg.url().includes("run=") && !pg.url().includes("name=") && qreqs.length === 2 && (await pg.locator("#qres *").count()) === 0, "inst: saved query from instance query loads only");
  await nav(pg, base, `/search?q=${quote(label)}&sel=${quote(cls, "")}`, "search");
  const pv = pg.locator("#pvinst");
  check((await pv.count()) === 1 && (await pv.innerText()).trim() === "Instances", "inst: preview shows Instances link");
  await pg.setViewportSize({ width: 390, height: 844 });
  await nav(pg, base, `/search?q=${quote(label)}`, "search");
  const nl = pg.locator(`.row[data-iri="${cls}"] a.inst`);
  const nb = await nl.boundingBox();
  check(nb && nb.x + nb.width <= 390, "inst: narrow Instances link fits");
  s = await seq(pg);
  await nl.click();
  await wait_ready(pg, "query-result", s);
  check(eq(await rows(), first), "inst: narrow Instances link runs instance query");
  check(!truthy(errs), `inst: no page errors ${pyrepr(errs.slice(0, 2))}`);
  await ctx.close();
}

const SELECT_JS = `() => [...document.querySelectorAll('select')].filter((e) => e.offsetParent).map((e) => {
  const cs = getComputedStyle(e);
  return {id: e.id || e.dataset.flt || e.dataset.p || e.className, app: cs.appearance, img: cs.backgroundImage.includes('svg'), x: cs.backgroundPositionX,
          y: cs.backgroundPositionY, pr: parseFloat(cs.paddingRight), boxed: parseFloat(cs.borderRightWidth) > 0, w: e.getBoundingClientRect().width};
})`;

const NET_SQL = `with e as (select * from pilot.edit where version > %(lo)s and version <= %(hi)s),
f as (select distinct on (g, s, p, o) g, s, p, o, op from e order by g, s, p, o, version, seq),
l as (select distinct on (g, s, p, o) g, s, p, o, op from e order by g, s, p, o, version desc, seq desc)
select count(*) filter (where l.op = 1) as a, count(*) filter (where l.op <> 1) as r from l join f using (g, s, p, o) where l.op = f.op`;

async function g_vdiff(browser, base, A, db) {
  const tb = A.as_("dev-admin");
  const net = await with_db(db, {}, async (c) => {
    const out = {};
    for (const [k, [lo, hi]] of Object.entries({ v1: [0, 1], v3: [0, 3], v23: [2, 4] })) out[k] = await c.one(NET_SQL, { lo, hi });
    return out;
  });

  const walk = async (lo, hi, size) => {
    let items = [], after = null, pages = 0;
    while (true) {
      const d = await j(await tb.get("/api/diff", { params: { from: lo, to: hi, size, ...(truthy(after) ? { after } : {}) } }));
      items = items.concat(d.items);
      pages += 1;
      after = d.next;
      if (!truthy(after)) return [items, pages];
    }
  };

  const runs = (items) => {
    const seen = new Set();
    let prev = null;
    for (const x of items) {
      if (x.s_iri !== prev) {
        if (seen.has(x.s_iri)) return false;
        seen.add(x.s_iri);
        prev = x.s_iri;
      }
    }
    return true;
  };

  const [one] = await walk(0, 1, 200);
  const c1 = await j(await tb.get("/api/diff/count", { params: { from: 0, to: 1 } }));
  check(one.length === net.v1[0] && net.v1[1] === 0 && one.every((x) => x.op === "+") && eq([c1.adds, c1.retires, c1.capped], [net.v1[0], 0, false]),
    `vdiff: v1 against empty v0 lists every v1 fact as added (${one.length} of ${net.v1[0]}, count ${pyrepr(c1)})`);
  for (const [[lo, hi], k] of [[[0, 3], "v3"], [[2, 4], "v23"]]) {
    const [items, pages] = await walk(lo, hi, 100);
    const ca = items.filter((x) => x.op === "+").length;
    check(pages > 3 && eq([ca, items.length - ca], net[k]) && runs(items) && new Set(items.map((x) => JSON.stringify([x.op, x.s, x.p, x.o]))).size === items.length,
      `vdiff: v${lo}->v${hi} keyset pages (${pages}) add up to the net diff, grouped by subject (${ca}/${items.length - ca} vs ${pyrepr(net[k])})`);
  }
  const vs = await j(await tb.get("/api/versions", { params: { size: 50 } }));
  const errs = [];
  for (const [w, h] of [[1440, 900], [390, 844]]) {
    const ctx = await browser.newContext({ viewport: { width: w, height: h } });
    await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
    const pg = await ctx.newPage();
    pg.on("pageerror", (e) => errs.push(e.message));
    await nav(pg, base, "/versions?a=0&b=1", "versions");
    await pg.waitForFunction("(document.querySelector('#dcnt') || {}).textContent");
    const cnt = (await pg.innerText("#dcnt")).trim();
    const nadd = await pg.locator("#vdiff .dsub .d.add").count(), ndel = await pg.locator("#vdiff .dsub .d.del").count();
    let checked = await pg.evaluate(() => [...document.querySelectorAll(".vrow")].filter((r) => r.querySelector("input").checked).map((r) => +r.dataset.v));
    check(nadd === net.v1[0] && ndel === 0 && cnt === `+${net.v1[0]} −0` && eq(checked, [1]) && (await pg.locator("#vdiff .dsub").count()) >= 1
      && (await pg.isVisible("#vdiff .dsub .sh a")), `vdiff ${w}: only v1 checked shows v1 against empty v0, all added (${nadd}+ ${ndel}- '${cnt}' checked ${pyrepr(checked)})`);
    const rel = (await pg.innerText(".vhead .t")).replaceAll("\n", " ");
    const want = `${vs.releases} release` + (vs.releases === 1 ? "" : "s");
    check(new RegExp(`\\b${want}\\b(?!s)`).exec(rel) !== null, `vdiff ${w}: release count wording '${rel}'`);
    await pg.screenshot({ path: path.join(SHOTS, `vdiff-${w}.png`) });
    await nav(pg, base, "/versions?a=0&b=3", "versions");
    const n1 = await pg.locator("#vdiff .dsub .d").count();
    check((await pg.getAttribute("#dlist", "data-pages")) === "1" && 200 <= n1 && n1 < 400 && (await pg.isVisible("#dnext")), `vdiff ${w}: large diff loads its first page only (${n1} facts)`);
    let s = await seq(pg);
    await pg.evaluate("document.querySelector('#dnext').click()");
    await wait_ready(pg, "diff-page", s);
    const n2 = await pg.locator("#vdiff .dsub .d").count();
    const subs = await pg.evaluate(() => [...document.querySelectorAll("#vdiff .dsub")].map((x) => x.dataset.s));
    check((await pg.getAttribute("#dlist", "data-pages")) === "2" && n2 > n1 && subs.length === new Set(subs).size, `vdiff ${w}: More appends the next page, subjects stay grouped (${n1}->${n2})`);
    s = await seq(pg);
    await pg.evaluate("document.querySelector('#dlist').scrollTop = document.querySelector('#dlist').scrollHeight");
    await wait_ready(pg, "diff-page", s);
    check((await pg.getAttribute("#dlist", "data-pages")) === "3", `vdiff ${w}: scrolling to the end loads the next page`);
    const wide = await pg.evaluate("document.documentElement.scrollWidth <= window.innerWidth");
    check(wide, `vdiff ${w}: no horizontal overflow`);
    await pg.screenshot({ path: path.join(SHOTS, `vdiff-paged-${w}.png`) });
    if (w > 400) {
      await nav(pg, base, "/versions?a=2&b=3", "versions");
      s = await seq(pg);
      await pg.click(".vrow[data-v='2'] input");
      await wait_ready(pg, "versions", s);
      const q = parse_qs(new URL(pg.url()).search.slice(1));
      checked = await pg.evaluate(() => [...document.querySelectorAll(".vrow")].filter((r) => r.querySelector("input").checked).map((r) => +r.dataset.v));
      const ft = (await pg.innerText("#vdiff .dhead .ft")).replaceAll(" ", "");
      check(eq(q.a, ["3"]) && eq(q.b, ["3"]) && eq(checked, [3]) && ft.includes("v2") && ft.includes("v3"), `vdiff ${w}: unchecking leaves one version, diffed against its previous (${pg.url()} ${pyrepr(checked)} ${ft})`);
    }
    await ctx.close();
  }
  check(!truthy(errs), `vdiff: no page errors ${pyrepr(errs.slice(0, 2))}`);
}

async function g_rowclick(browser, base) {
  const errs = [];

  const opens = async (pg, i, label) => {
    const row = pg.locator(`.row >> nth=${i}`);
    const iri = await row.getAttribute("data-iri");
    const s = await seq(pg);
    await row.click();
    await wait_ready(pg, "term", s);
    const got = (parse_qs(new URL(pg.url()).search.slice(1)).iri ?? [""])[0];
    check(new URL(pg.url()).pathname === "/term" && got === iri && (await pg.isVisible(".th h1")), `rowclick: ${label} (${pg.url()})`);
  };

  for (const [w, h] of [[1440, 900], [1024, 768]]) {
    const ctx = await browser.newContext({ viewport: { width: w, height: h } });
    await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
    const pg = await ctx.newPage();
    pg.on("pageerror", (e) => errs.push(e.message));
    await nav(pg, base, "/search?q=rail", "search");
    check((await pg.locator(".row").count()) >= 3, `rowclick ${w}: search rows`);
    await opens(pg, 0, `${w} one click opens the term page`);
    if (w === 1440) {
      await nav(pg, base, "/search?q=rail", "search");
      const lab1 = (await pg.innerText(".row >> nth=1 >> .lbl")).trim();
      await pg.hover(".row >> nth=1");
      await pg.waitForFunction("(l) => (document.querySelector('#preview h2') || {}).textContent === l", lab1);
      check((await pg.locator(".row.sel").count()) === 1 && new URL(pg.url()).pathname === "/search", "rowclick: hover previews without leaving search");
      await opens(pg, 2, "one click on another row while a preview shows");
      await nav(pg, base, "/search?q=rail", "search");
      await pg.hover(".row >> nth=1");
      await pg.waitForFunction("(l) => (document.querySelector('#preview h2') || {}).textContent === l", lab1);
      await opens(pg, 1, "one click on the previewed row");
      await nav(pg, base, "/search?q=rail", "search");
      await pg.focus("#results");
      await pg.keyboard.press("ArrowDown");
      await pg.waitForFunction("document.querySelectorAll('.row')[1].classList.contains('sel')");
      check(new URL(pg.url()).pathname === "/search", "rowclick: arrow keys move selection in place");
      const s = await seq(pg);
      await pg.keyboard.press("Enter");
      await wait_ready(pg, "term", s);
      check(new URL(pg.url()).pathname === "/term", "rowclick: Enter opens the selected row");
    }
    await ctx.close();
  }
  check(!truthy(errs), `rowclick: no page errors ${pyrepr(errs.slice(0, 2))}`);
}

async function g_approve(A, base) {
  const tb = A.as_("dev-admin"), demo = A.as_("dev-onto-demo"), ci = A.as_("dev-coverage-ci");
  const F = "<https://example.org/fw/moda/rail-up-gating>";
  const errs = [];
  const browser = await launch();
  try {
    for (const [w, h] of [[1440, 900], [390, 844]]) {
      const edits = [["+", "", F, "<http://www.w3.org/2004/02/skos/core#altLabel>", `"pilot approve ${w}"`]];
      const r = await demo.post("/api/changesets", { json: { action: "edits", edits, title: `pilot approve ${w}`, origin: { app: "onto-demo", client_ref: `ap-${w}` } } });
      const c = await j(r);
      check(r.status_code === 201 && c.status === "proposed", `approve ${w}: proposed ${r.status_code}`);
      const h0 = (await j(await tb.get("/api/session"))).head;
      const ctx = await browser.newContext({ viewport: { width: w, height: h } });
      await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
      const pg = await ctx.newPage();
      pg.on("pageerror", (e) => errs.push(e.message));
      await nav(pg, base, `/approvals/${c.ref}`, "approvals");
      const btn = pg.locator(".det-f [data-a=approve]");
      check((await btn.count()) === 1 && (await btn.isVisible()), `approve ${w}: Approve shown before approving`);
      const s = await seq(pg);
      await btn.click();
      await wait_ready(pg, "approvals", s);
      await pg.waitForSelector(".det-h .chip.approved");
      const parts = [];
      for (const x of [".det-h", ".det-b", ".det-f"]) parts.push(await pg.innerText(x));
      const body = parts.join(" ").toLowerCase();
      check((await pg.locator(".det-f [data-a=approve]").count()) === 0 && (await pg.innerText(".det-h .chip.approved")).trim() === "Approved",
        `approve ${w}: header badge Approved, Approve gone`);
      check(!body.includes("waiting on checks") && !body.includes("you approved") && count(body, "approved") === 1
        && (await pg.locator(".det-f [data-a=reject]").count()) === 1, `approve ${w}: approval status stated once, Reject kept`);
      check((await pg.locator(".ctile:has-text('waiting')").count()) >= 1, `approve ${w}: pending check shown in its card`);
      await pg.screenshot({ path: path.join(SHOTS, `approve-${w}.png`) });
      const r2 = await tb.post(`/api/changesets/${c.ref}/approve`, { json: {} });
      check(r2.status_code === 409 && ((await j(r2)).error ?? "").includes("already approved"), `approve ${w}: second approve is a real error ${r2.status_code}`);
      await ci.post(`/api/changesets/${c.ref}/checks`, { json: { name: "fw-coverage", state: "pending", summary: "Regenerated · +121 −107", details_url: base + "/" } });
      await nav(pg, base, `/approvals/${c.ref}`, "approvals");
      const lay = await pg.evaluate(`() => { const t = [...document.querySelectorAll('.ctile')].find((x) => x.textContent.includes('+121')); if (!t) return null;
              const seg = [...t.querySelectorAll('.ct-seg')].find((x) => x.textContent.includes('+121')); const a = t.querySelector('a');
              const lines = (e) => new Set([...e.getClientRects()].map((r) => Math.round(r.top))).size;
              const lh = parseFloat(getComputedStyle(a).lineHeight) || 16;
              return { seg: lines(seg), link: lines(a), linkh: a.getBoundingClientRect().height, lh, over: t.scrollWidth > t.clientWidth + 1 }; }`);
      check(lay !== null && lay.seg === 1 && lay.link === 1 && lay.linkh <= lay.lh * 1.5 && !lay.over, `approve ${w}: check card keeps diff counts and Details on one line ${pyrepr(lay)}`);
      await pg.screenshot({ path: path.join(SHOTS, `ctile-${w}.png`) });
      await ci.post(`/api/changesets/${c.ref}/checks`, { json: { name: "fw-coverage", state: "failure", summary: "pilot gap" } });
      await nav(pg, base, `/approvals/${c.ref}`, "approvals");
      check((await pg.locator(".ctile.failure").count()) >= 1 && (await pg.locator(".det-f [data-a=approve]").count()) === 0, `approve ${w}: failed check shown, no dead Approve`);
      await ci.post(`/api/changesets/${c.ref}/checks`, { json: { name: "fw-coverage", state: "success", summary: "0 new gaps" } });
      const m = await j(await tb.get(`/api/changesets/${c.ref}`));
      const h1 = (await j(await tb.get("/api/session"))).head;
      check(m.status === "applied" && eq(m.applied_version, h1) && eq(h1, h0 + 1), `approve ${w}: applies as a new version ${m.status} ${h0}->${h1}`);
      await nav(pg, base, `/approvals/${c.ref}?state=applied`, "approvals");
      check((await pg.innerText(".det-h")).toLowerCase().includes("applied") && (await pg.locator(".det-f [data-a=approve]").count()) === 0, `approve ${w}: page shows Applied`);
      await ctx.close();
    }
  } finally {
    await browser.close();
  }
  check(!truthy(errs), `approve: no page errors ${pyrepr(errs.slice(0, 2))}`);
}

async function g_termload(browser, base, A) {
  const tb = A.as_("dev-admin");
  const T = "https://example.org/fw/moda/rail-up-gating";
  const t = await j(await tb.get("/api/terms", { params: { iri: T } }));
  const gone = ["incoming", "incoming_capped", "consumers_n", "watchers", "comments_n", "history", "sources", "mappings", "open_changesets"].filter((k) => k in t);
  check(!truthy(gone) && !("total" in t.facts) && !("capped" in t.facts), `termload: term load has no counts or tab data (${pyrepr(gone)})`);
  check(truthy(t.label) && truthy(t.types) && "release" in t && "redirects_in" in t && typeof t.watching === "boolean" && t.facts.items.length <= 50,
    "termload: term load is header, release, redirects, watching and first facts");
  const allf = await j(await tb.get("/api/terms/facts", { params: { iri: T, size: 500 } }));
  let walk = [], cur = null, pages = 0;
  while (true) {
    const pr = { iri: T, size: 2 };
    if (truthy(cur)) pr.after = cur;
    const pg_ = await j(await tb.get("/api/terms/facts", { params: pr }));
    walk = walk.concat(pg_.items);
    pages += 1;
    cur = pg_.next;
    if (!truthy(cur) || pages > 100) break;
  }
  const key = (f) => [f.p.iri, f.value.nt, f.graph];
  check(allf.items.length >= 5 && eq(walk.map(key), allf.items.map(key)) && pages === Math.floor((allf.items.length + 1) / 2),
    `termload: facts keyset pages of 2 walk every fact once (${walk.length} in ${pages} pages)`);
  const cls = (await j(await tb.get("/api/search", { params: { size: 1 } }))).facets.type.reduce((a, b) => (b.n > a.n ? b : a)).value;
  const l1 = await j(await tb.get("/api/terms/facts", { params: { iri: cls, dir: "in" } }));
  const l2 = await j(await tb.get("/api/terms/facts", { params: { iri: cls, dir: "in", after: l1.next } }));
  const k1 = new Set(l1.items.map((f) => JSON.stringify(key(f)))), k2 = new Set(l2.items.map((f) => JSON.stringify(key(f))));
  check(l1.items.length === 50 && truthy(l1.next) && l2.items.length > 0 && ![...k1].some((x) => k2.has(x)), "termload: links page 2 continues after page 1 without overlap");
  const h1 = await j(await tb.get("/api/terms/history", { params: { iri: T, size: 1 } }));
  const h2 = truthy(h1.next) ? await j(await tb.get("/api/terms/history", { params: { iri: T, size: 1, before: h1.next } })) : { items: [] };
  const hall = await j(await tb.get("/api/terms/history", { params: { iri: T } }));
  check(h1.items.length === 1 && truthy(h2.items) && h2.items[0].version < h1.items[0].version && eq(hall.items.map((h) => h.version), sorted(hall.items.map((h) => h.version), undefined, true)),
    "termload: history newest first, pages by version");
  const cs = await j(await tb.get("/api/terms/changesets", { params: { iri: T } }));
  check(cs.items.some((c) => c.ref === "CS-5") && "next" in cs, "termload: change sets tab lists change sets touching the term");
  const co = await j(await tb.get("/api/terms/consumers", { params: { iri: T } }));
  check(co.items.some((c) => c.kind === "code-span") && "next" in co, "termload: consumers tab lists consumers");
  const pv = await j(await tb.get("/api/terms/preview", { params: { iri: T } }));
  check(pv.label === t.label && truthy(pv.types) && 0 < pv.facts.length && pv.facts.length <= 6 && "has_instances" in pv && "watching" in pv
    && !pv.facts.some((f) => ["rdf:type", "rdfs:label"].includes(f.p.qname)), "termload: preview is term row, types and a few facts");
  const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 } });
  await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  const reqs = [];
  pg.on("request", (rq) => (rq.url().includes("/api/") ? reqs.push(rq.url().split("?")[0].replaceAll(base, "")) : null));
  await nav(pg, base, "/search", "search");
  reqs.length = 0;
  let s = await seq(pg);
  await pg.hover(".row >> nth=1");
  await pg.waitForSelector("#preview h2");
  check(reqs.includes("/api/terms/preview") && !reqs.includes("/api/terms"), `termload: search preview uses the light endpoint (${pyrepr(sorted(new Set(reqs)))})`);
  reqs.length = 0;
  await nav(pg, base, "/term?iri=" + quote(T, ""), "term");
  const tail = reqs.filter((r) => r.startsWith("/api/terms") || r.startsWith("/api/impact") || r.startsWith("/api/comments"));
  check(eq(tail, ["/api/terms", "/api/terms/count"]), `termload: term page load makes the term request, then the open tab's count (${pyrepr(tail)})`);
  const tabs = await pg.evaluate(() => [...document.querySelectorAll(".tabs button")].map((b) => [b.dataset.tab, (b.querySelector(".n") || {}).textContent || ""]));
  const fc = await j(await tb.get("/api/terms/count", { params: { iri: T, tab: "facts" } }));
  check(eq(tabs.filter((x) => truthy(x[1])), [["facts", fc.n.toLocaleString("en-US")]]) && fc.n === allf.items.length && !truthy(fc.capped),
    `termload: only the open Facts tab shows its count (${pyrepr(tabs)}, ${pyrepr(fc)})`);
  const ph = await pg.evaluate("(document.querySelector('#tmain .tph') || {}).innerText || ''");
  check(ph.includes("Facts") && ph.includes(fc.n.toLocaleString("en-US")), `termload: Facts panel header shows the count (${pyrepr(ph)})`);
  const exp = { links: ["facts", { dir: "in" }], history: ["history", {}], changesets: ["changesets", {}], consumers: ["consumers", {}], comments: null };
  for (const [tab, spec] of Object.entries(exp)) {
    const c = await j(await tb.get("/api/terms/count", { params: { iri: T, tab } }));
    if (truthy(spec)) {
      const [ep, extra] = spec;
      let got = 0, cur = null;
      for (const _ of range(50)) {
        const pr = { iri: T, ...extra, ...(truthy(cur) ? { [["facts", "consumers"].includes(ep) ? "after" : "before"]: cur } : {}) };
        const pg_ = await j(await tb.get(`/api/terms/${ep}`, { params: pr }));
        got += pg_.items.length;
        cur = pg_.next;
        if (!truthy(cur)) break;
      }
      check(c.n === got && !truthy(c.capped), `termload: ${tab} count matches its rows (${c.n} vs ${got})`);
    } else {
      const cm = await j(await tb.get("/api/comments", { params: { target: T, limit: 200 } }));
      check(c.n === cm.length, `termload: comments count matches (${c.n} vs ${cm.length})`);
    }
  }
  for (const tab of ["sources", "mappings"]) {
    const c = await j(await tb.get("/api/terms/count", { params: { iri: T, tab } }));
    const rows = await j(await tb.get("/api/terms/facts", { params: { iri: T, set: tab, size: 500 } }));
    check(c.n === rows.items.length, `termload: ${tab} count matches (${c.n} vs ${rows.items.length})`);
  }
  const bad = await tb.get("/api/terms/count", { params: { iri: T, tab: "nope" } });
  check(bad.status_code === 400, `termload: unknown tab count is 400 (${bad.status_code})`);
  const big = await j(await tb.get("/api/terms/count", { params: { iri: cls, tab: "links" } }));
  check(big.n > 50 && big.cap >= 10000, `termload: links count of a class spans pages (${pyrepr(big)})`);
  const want = { links: "/api/terms/facts", sources: "/api/terms/facts", mappings: "/api/terms/facts", history: "/api/terms/history",
    changesets: "/api/terms/changesets", consumers: "/api/terms/consumers", comments: "/api/comments" };
  for (const [tab, ep] of Object.entries(want)) {
    reqs.length = 0;
    s = await seq(pg);
    await pg.click(`[data-tab=${tab}]`);
    await wait_ready(pg, "term", s);
    const got = reqs.filter((r) => r.startsWith("/api/terms") || r.startsWith("/api/comments") || r.startsWith("/api/impact"));
    check(eq(sorted(got), sorted([ep, "/api/terms/count"])), `termload: ${tab} tab queries ${ep} and its count only when opened (${pyrepr(got)})`);
    const lab = await pg.evaluate(() => [...document.querySelectorAll(".tabs button")].filter((b) => b.querySelector(".n")).map((b) => b.dataset.tab));
    const hd = await pg.evaluate("(document.querySelector('#tmain .tph .n') || {}).textContent || ''");
    const lt = await pg.evaluate(`(document.querySelector('.tabs [data-tab=${tab}] .n') || {}).textContent || ''`);
    check(lab.includes(tab) && truthy(hd) && hd === lt, `termload: ${tab} tab label and panel header show its count (${pyrepr(lab)}, ${pyrepr(hd)}, ${pyrepr(lt)})`);
  }
  s = await seq(pg);
  await pg.click("[data-tab=changesets]");
  await wait_ready(pg, "term", s);
  check((await pg.locator("table[data-list=changesets] a:has-text('CS-5')").count()) === 1, "termload: change sets tab shows CS-5");
  await nav(pg, base, "/term?tab=links&iri=" + quote(cls, ""), "term");
  const ln = await pg.evaluate("(document.querySelector('.tabs [data-tab=links] .n') || {}).textContent || ''");
  const lh = await pg.evaluate("(document.querySelector('#tmain .tph') || {}).innerText || ''");
  check(ln === big.n.toLocaleString("en-US") + (truthy(big.capped) ? "+" : "") && lh.includes("Links") && lh.includes(ln), `termload: ?tab=links URL shows the links count (${pyrepr(ln)}, ${pyrepr(lh)})`);
  const n1 = await pg.locator("table[data-list=links] tbody tr").count();
  reqs.length = 0;
  s = await seq(pg);
  await pg.click("[data-more]");
  await wait_ready(pg, "term-more", s);
  const n2 = await pg.locator("table[data-list=links] tbody tr").count();
  check(n1 === 50 && n2 > 50 && eq(reqs, ["/api/terms/facts"]), `termload: More appends the next links page (${n1} -> ${n2})`);
  await pg.setViewportSize({ width: 390, height: 844 });
  await nav(pg, base, "/term?tab=history&iri=" + quote(T, ""), "term");
  await pg.screenshot({ path: path.join(SHOTS, "termload-390.png") });
  check((await pg.locator("table[data-list=history] tbody tr").count()) >= 2, "termload: narrow history tab");
  check(!truthy(errs), `termload: no page errors ${pyrepr(errs.slice(0, 2))}`);
  await ctx.close();
}

const TK9 = "urn:pilot:ticket:T-9001";
const JR = "urn:pilot:jira#";
const T9_DESC = "h2. Summary\nRail sequencing hangs after *resume*.\nSecond line {{rail_ctrl}}\n\nh3. Steps\n# Suspend the board\n# Resume it\n## Watch the rail\n" +
  "* see [log|https://example.org/log/1]\n\n{code:c}\nwhile (!ready) {}\n{code}\n\n" + range(1, 25).map((i) => `Observation ${i}: rail held high for ${i * 10} ms`).join("\n");

function nt_lit(v) {
  return '"' + v.replaceAll("\\", "\\\\").replaceAll('"', '\\"').replaceAll("\n", "\\n") + '"';
}

const TERMS_NONE = ["alpha", "beta", "gamma"].map((k) => `<urn:pilot:none:${k}> <http://www.w3.org/2000/01/rdf-schema#label> "Unprefixed ${k}" .\n`).join("") + [
  [`<${TK9}>`, "<http://www.w3.org/1999/02/22-rdf-syntax-ns#type>", "<https://example.org/lifecycle/JiraIssue>"],
  [`<${TK9}>`, "<http://www.w3.org/2000/01/rdf-schema#label>", nt_lit("T-9001 Rail sequencing hangs")],
  [`<${TK9}>`, "<https://example.org/lifecycle/description>", nt_lit(T9_DESC)],
  [`<${TK9}>`, `<${JR}environment>`, nt_lit("Board: A0\nFirmware: 1.2.3")],
  [`<${TK9}>`, `<${JR}priority>`, nt_lit("High")],
  [`<${TK9}>`, `<${JR}hasComment>`, `<${TK9}/c1>`],
  [`<${TK9}>`, `<${JR}hasComment>`, `<${TK9}/c2>`],
  [`<${TK9}/c1>`, "<http://www.w3.org/1999/02/22-rdf-syntax-ns#type>", `<${JR}Comment>`],
  [`<${TK9}/c1>`, `<${JR}body>`, nt_lit("Reproduced on A0.\nLog attached.")],
  [`<${TK9}/c1>`, `<${JR}author>`, nt_lit("Ana Diaz")],
  [`<${TK9}/c1>`, `<${JR}created>`, nt_lit("2026-01-02T10:00:00Z")],
  [`<${TK9}/c2>`, "<http://www.w3.org/1999/02/22-rdf-syntax-ns#type>", `<${JR}Comment>`],
  [`<${TK9}/c2>`, `<${JR}body>`, nt_lit("*Fixed* in build 7")],
  [`<${TK9}/c2>`, `<${JR}author>`, "<urn:pilot:person:ben>"],
  [`<${TK9}/c2>`, `<${JR}created>`, nt_lit("2026-01-03T09:30:00Z")],
  ["<urn:pilot:person:ben>", "<http://www.w3.org/2000/01/rdf-schema#label>", nt_lit("Ben Ortiz")],
  [`<${TK9}/c3>`, "<http://www.w3.org/1999/02/22-rdf-syntax-ns#type>", `<${JR}Comment>`],
  [`<${TK9}/c3>`, `<${JR}issue>`, `<${TK9}>`],
  [`<${TK9}/c3>`, `<${JR}body>`, nt_lit("First look: rail stays high")],
  [`<${TK9}/c3>`, `<${JR}author>`, nt_lit("Cy")],
  [`<${TK9}/c3>`, `<${JR}created>`, nt_lit("2026-01-01T08:00:00Z")],
].map(([s, p, o]) => `${s} ${p} ${o} .\n`).join("");

function fsorted(lst) {
  const keys = lst.map((o) => [Buffer.from(o.label || "").map((b) => (b >= 65 && b <= 90 ? b + 32 : b)), Buffer.from(o.value || "")]);
  for (let i = 1; i < keys.length; i++) {
    const c = Buffer.compare(keys[i - 1][0], keys[i][0]) || Buffer.compare(keys[i - 1][1], keys[i][1]);
    if (c > 0) return false;
  }
  return true;
}

async function rects(pg, sels) {
  return await pg.evaluate("(ss) => ss.map((s) => { const e = document.querySelector(s); if (!e) return null; const r = e.getBoundingClientRect(); return [Math.round(r.left), Math.round(r.top), Math.round(r.width)]; })", sels);
}
async function g_terms(browser, base, A, db = null) {
  const c = A.as_("dev-admin");
  for (const q of ["", "rail", "register"]) {
    const r = await j(await c.get("/api/search", { params: q ? { q } : {} }));
    const fs = truthy(r?.facets) ? r.facets : {};
    for (const d of ["prefix", "type", "status", "owner"]) {
      const lst = truthy(fs?.[d]) ? fs[d] : [];
      check(fsorted(lst), `terms: ${d} facet sorted by label for q=${pyrepr(q)} ${pyrepr(lst.map((o) => o?.label ?? null).slice(0, 8))}`);
    }
  }
  const r = await j(await c.get("/api/search"));
  check(["prefix", "type", "owner"].every((d) => r.facets[d].length >= 2), `terms: facets list several values ${pyrepr(Object.keys(r.facets).map((d) => r.facets[d].length))}`);
  const none = r.facets.prefix.find((o) => o.value === "") ?? null;
  check(truthy(none) && none.label === "(none)" && none.n > 0, `terms: namespace facet lists (none) ${pyrepr(none)}`);
  const nr = await j(await c.get("/api/search", { params: { prefix: "" } }));
  check(truthy(none) && eq(nr.total, none.n) && nr.items.every((i) => i.prefix === ""), `terms: (none) namespace filters to terms without a prefix (${pyrepr(nr?.total)} vs ${pyrepr(none)})`);
  const mix = r.facets.prefix.find((o) => truthy(o.value)) ?? null;
  const mr = await j(await c.get("/api/search", { params: [["prefix", ""], ["prefix", mix.value]] }));
  check(truthy(none) && eq(mr.total, Math.min(none.n + mix.n, mr.cap)), `terms: (none) combines with a namespace (${pyrepr(mr?.total)} vs ${truthy(none) ? none.n : 0}+${mix.n})`);
  const ctx = await browser.newContext({ viewport: { width: 1440, height: 520 } });
  ctx.setDefaultTimeout(8000);
  await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  await nav(pg, base, "/search", "search");
  if (truthy(none)) {
    let s = await seq(pg);
    await pg.click('.fgroup[data-fg=prefix] .fopt[data-v=""] input');
    await wait_ready(pg, "search", s);
    const tot = parseInt((await pg.innerText("#total")).replaceAll(",", "").replace(/\++$/, ""), 10);
    const chips = (await pg.locator(".rhead .tag").allInnerTexts()).map((x) => x.trim());
    check(tot === none.n && eq(chips, ["(none)"]), `terms: UI (none) namespace shows ${tot} terms (facet ${none.n}), chip ${pyrepr(chips)}`);
    s = await seq(pg);
    await pg.click(".rhead .tag [data-rm]");
    await wait_ready(pg, "search", s);
    check((await pg.locator(".rhead .tag").count()) === 0 && !pg.url().includes("prefix="), "terms: (none) chip x clears the filter");
  }
  await nav(pg, base, "/search?more=1", "search");
  const ui = await pg.evaluate("() => Object.fromEntries([...document.querySelectorAll('.fgroup')].map((g) => [g.dataset.fg, [...g.querySelectorAll('.fopt .k')].map((k) => k.textContent)]))");
  const keyed = (xs) => xs.map((x) => Buffer.from(x, "utf8").toString("latin1").replace(/[A-Z]/g, (ch) => ch.toLowerCase()));
  check(["prefix", "type", "owner"].every((d) => eq(keyed(truthy(ui?.[d]) ? ui[d] : []), sorted(keyed(truthy(ui?.[d]) ? ui[d] : [])))), `terms: UI facet lists alphabetical ${pyrepr(ui)}`);
  const scroll = await pg.evaluate("() => { const f = document.querySelector('.facets'); f.__mark = 1; f.scrollTop = f.scrollHeight; return [f.scrollTop, f.scrollHeight - f.clientHeight]; }");
  check(scroll[0] > 40, `terms: facet column scrolls ${pyrepr(scroll)}`);
  const fstate = "() => { const f = document.querySelector('.facets'); return {top: f.scrollTop, mark: f.__mark || 0, vals: [...f.querySelectorAll('.fopt')].map((l) => l.dataset.v)}; }";
  const rowtop = "(v) => { const l = [...document.querySelectorAll('.fopt')].find((x) => x.dataset.v === v); return l ? Math.round(l.getBoundingClientRect().top) : null; }";
  const picks = await pg.evaluate("() => { const out = []; for (const g of ['owner', 'status', 'prefix']) { const l = [...document.querySelectorAll(`.fgroup[data-fg=${g}] .fopt`)].reverse().find((x) => { const r = x.getBoundingClientRect(); return r.top > 0 && r.bottom < innerHeight; }); if (l) out.push([g, l.dataset.v]); } return out; }");
  check(picks.length >= 2, `terms: visible facet rows to toggle ${pyrepr(picks)}`);
  const seq_ = [picks[0], picks.length > 1 ? picks[1] : picks[0], picks[0]];
  for (const [i, [g, v]] of seq_.entries()) {
    const b = await pg.evaluate(fstate);
    const y0 = await pg.evaluate(rowtop, v);
    const sel = `.fgroup[data-fg=${g}] .fopt[data-v="${v}"] input`;
    const was = await pg.isChecked(sel);
    const s = await seq(pg);
    await pg.click(sel);
    await wait_ready(pg, "search", s);
    const a = await pg.evaluate(fstate);
    const y1 = await pg.evaluate(rowtop, v);
    check(a.top === b.top && a.mark === 1, `terms: facet toggle ${i} keeps column node and scrollTop ${b.top} -> ${a.top} mark=${a.mark}`);
    check(y0 === y1 && y0 !== null, `terms: toggled row ${g}=${v} stays put ${pyrepr(y0)} -> ${pyrepr(y1)}`);
    check(eq(a.vals, b.vals), `terms: facet rows keep order and set on toggle ${i}`);
    check((await pg.isChecked(sel)) !== was, `terms: toggle ${i} applied ${pg.url()}`);
  }
  {
    const hold = new Hold();
    await pg.route("**/api/search?*", (route, req) => hold.__call__(route, req));
    const [g, v] = picks[0];
    const b = await pg.evaluate(fstate);
    const r0 = await rects(pg, ["#view", ".rhead", `.fopt[data-v="${v}"]`]);
    const s = await seq(pg);
    await pg.click(`.fgroup[data-fg=${g}] .fopt[data-v="${v}"] input`);
    await wait_ready(pg, "nav-busy", s);
    const r1 = await rects(pg, ["#view", ".rhead", `.fopt[data-v="${v}"]`]);
    check(eq(r0, r1) && (await pg.isVisible("#navbusy")), `terms: busy strip overlays, layout unchanged ${pyrepr(r0)} -> ${pyrepr(r1)}`);
    await hold.release();
    await pg.unroute("**/api/search?*");
    await wait_ready(pg, "search", s);
    const a = await pg.evaluate(fstate);
    check(a.top === b.top && eq(await rects(pg, ["#view", ".rhead", `.fopt[data-v="${v}"]`]), r0), "terms: held facet toggle keeps scroll and layout");
  }
  await nav(pg, base, "/term?iri=https://example.org/fw/moda/rail-up-gating", "term");
  await pg.evaluate("() => { const p = document.querySelector('.page'); p.scrollTop = 60; }");
  const ptop = await pg.evaluate("document.querySelector('.page').scrollTop");
  const tsel = [".tabs", "#tmain"];
  for (const tab of ["history", "links", "facts"]) {
    const r0 = await rects(pg, tsel);
    const hold = new Hold();
    await pg.route("**/api/terms/**", (route, req) => hold.__call__(route, req));
    const s = await seq(pg);
    await pg.click(`.tabs [data-tab=${tab}]`);
    await wait_ready(pg, "tab-busy", s);
    const r1 = await rects(pg, tsel);
    const busy = await pg.isVisible("#tmain > .tbusy");
    await hold.release();
    await pg.unroute("**/api/terms/**");
    await wait_ready(pg, "term", s);
    const r2 = await rects(pg, tsel);
    check(busy && eq(r0, r1) && eq(r0.map((x) => x.slice(0, 2)), r2.map((x) => x.slice(0, 2))), `terms: tab ${tab} loading overlays, tab bar and panel stay put ${pyrepr(r0)} ${pyrepr(r1)} ${pyrepr(r2)}`);
    check((await pg.evaluate("document.querySelector('.page').scrollTop")) === ptop && pg.url().includes(`tab=${tab}`) && (await pg.locator(`.tabs [data-tab=${tab}].on`).count()) === 1,
      `terms: tab ${tab} keeps page scroll ${ptop}`);
    check((await pg.locator(`table.facts[data-list=${tab}], #tmain .empty`).count()) >= 1, `terms: tab ${tab} content shown`);
  }
  await pg.screenshot({ path: path.join(SHOTS, "terms-tabs.png") });
  check(!truthy(errs), `terms: no page errors ${pyrepr(errs.slice(0, 2))}`);
  await ctx.close();
  const cls = r.facets.type.reduce((m, o) => (o.n > m.n ? o : m)).value;
  const label = (await j(await c.get("/api/terms", { params: { iri: cls } }))).label;
  for (const [w, h] of [[1440, 900], [390, 844]]) {
    for (const theme of ["dark", "light"]) {
      await terms_inst(browser, base, cls, label, w, h, theme);
    }
  }
  const rsplit1 = (s, sep) => {
    const k = s.lastIndexOf(sep);
    if (k < 0) throw new Error("IndexError: list index out of range");
    return s.slice(k + sep.length);
  };
  const th = await j(await c.get("/api/terms/thread", { params: { iri: TK9 } }));
  const its = truthy(th?.items) ? th.items : [];
  check(eq(its.map((i) => rsplit1(i.iri, "/")), ["c3", "c1", "c2"]) && th.total === 3 && th.next === null, `terms text: thread lists comments by created date ${pyrepr(its.map((i) => i?.iri ?? null))} ${pyrepr(th?.total)}`);
  check(eq(its.map((i) => i.author), ["Cy", "Ana Diaz", "Ben Ortiz"]) && its[2].author_iri === "urn:pilot:person:ben" && its[1].body.includes("\n") && its[0].created === "2026-01-01T08:00:00Z",
    `terms text: comment author, body and date ${pyrepr(its)}`);
  const p1 = await j(await c.get("/api/terms/thread", { params: { iri: TK9, size: 2 } }));
  const p2 = await j(await c.get("/api/terms/thread", { params: { iri: TK9, size: 2, after: truthy(p1?.next) ? p1.next : "" } }));
  check(p1.items.length === 2 && p1.next === "2" && eq(p2.items.map((i) => i.iri), [its[2].iri]) && p2.next === null, `terms text: thread pages ${pyrepr(p1?.next)} ${(p2?.items ?? []).length}`);
  const plain = await j(await c.get("/api/terms/thread", { params: { iri: "https://example.org/fw/moda/rail-up-gating" } }));
  check(eq(plain.items, []) && plain.total === 0, "terms text: plain term has no thread");
  const sess = await j(await c.get("/api/session"));
  check(py_in("https://example.org/lifecycle/description", truthy(sess.instance?.text_preds) ? sess.instance.text_preds : []), "terms text: text predicates come from config");
  for (const [w, h, theme] of [[1440, 900, "dark"], [390, 844, "light"]]) {
    await terms_text(browser, base, w, h, theme);
  }
  if (truthy(db)) {
    await terms_scale(browser, db, parseInt(rsplit1(base, ":"), 10) + 950);
  }
}

async function terms_text(browser, base, w, h, theme) {
  const tag = `${w} ${theme}`;
  const ctx = await browser.newContext({ viewport: { width: w, height: h } });
  ctx.setDefaultTimeout(8000);
  await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  await ctx.addInitScript(`try { localStorage.setItem('quadra.theme', '${theme}') } catch (_) {}`);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  await nav(pg, base, "/term?iri=" + quote(TK9, ""), "term");
  const keys = await pg.evaluate("[...document.querySelectorAll('.tsec[data-sec=text] .titem')].map((x) => x.dataset.p)");
  check(eq(sorted(keys), sorted(["https://example.org/lifecycle/description", JR + "environment"])), `terms text ${tag}: Text section holds description and multi-line values ${pyrepr(keys)}`);
  const d = '.titem[data-p="https://example.org/lifecycle/description"]';
  const st = await pg.evaluate(`(d) => { const e = document.querySelector(d); const b = e.querySelector('.txb');
      return {h: e.querySelectorAll('.jh').length, li: e.querySelectorAll('ol li').length, code: (e.querySelector('pre.tcode') || {}).textContent || '', link: !!e.querySelector('a[href="https://example.org/log/1"]'),
              strong: !!e.querySelector('strong'), raw: b.textContent.includes('h2.') || b.textContent.includes('{code'), folded: e.querySelector('.tx').classList.contains('folded'), clip: b.scrollHeight > b.clientHeight + 2,
              more: !!e.querySelector('.txmore')}; }`, d);
  check(st.h >= 2 && st.li >= 3 && st.code.includes("while (!ready)") && truthy(st.link) && truthy(st.strong) && !truthy(st.raw), `terms text ${tag}: Jira markup rendered ${pyrepr(st)}`);
  check(truthy(st.folded) && truthy(st.clip) && truthy(st.more), `terms text ${tag}: long text folds with a control ${pyrepr(st)}`);
  await pg.screenshot({ path: path.join(SHOTS, `terms-text-${w}-${theme}.png`) });
  await pg.click(d + " .txmore");
  const op = await pg.evaluate("(d) => { const e = document.querySelector(d); const b = e.querySelector('.txb'); return {open: e.querySelector('.tx').classList.contains('open'), clip: b.scrollHeight > b.clientHeight + 2, btn: e.querySelector('.txmore').textContent}; }", d);
  check(truthy(op.open) && !truthy(op.clip) && op.btn === "Show less", `terms text ${tag}: expand shows the full text ${pyrepr(op)}`);
  const env = await pg.evaluate(`document.querySelector('.titem[data-p="${JR}environment"] .txb').innerHTML`);
  check(env.includes("<br>") && env.includes("Firmware: 1.2.3"), `terms text ${tag}: line breaks kept ${env.slice(0, 80)}`);
  const cms = await pg.evaluate("[...document.querySelectorAll('.tsec[data-sec=comments] .tcm')].map((x) => [x.dataset.cm.split('/').pop(), x.querySelector('.tcmh b').textContent, x.querySelector('.txb').innerHTML])");
  check(eq(cms.map((x) => x[0]), ["c3", "c1", "c2"]) && eq(cms.map((x) => x[1]), ["Cy", "Ana Diaz", "Ben Ortiz"]) && cms[1][2].includes("<br>") && cms[2][2].includes("<strong>Fixed</strong>"),
    `terms text ${tag}: comments listed in order with author and body ${pyrepr(cms)}`);
  const ps = await pg.evaluate("[...document.querySelectorAll('table[data-list=facts] tbody td.p')].map((x) => x.textContent)");
  check(!ps.some((x) => x.includes("description") || x.includes("environment") || x.includes("hasComment")) && ps.some((x) => x.includes("priority")), `terms text ${tag}: text and comment links stay out of Facts rows ${pyrepr(ps)}`);
  const ov = await pg.evaluate("[document.scrollingElement.scrollWidth, innerWidth, (() => { const p = document.querySelector('.page'); return p.scrollWidth - p.clientWidth; })()]");
  check(ov[0] <= ov[1] && ov[2] <= 1, `terms text ${tag}: no horizontal overflow ${pyrepr(ov)}`);
  await pg.screenshot({ path: path.join(SHOTS, `terms-text-open-${w}-${theme}.png`), fullPage: true });
  if (w >= 1240) {
    await nav(pg, base, "/search?q=" + quote("T-9001 Rail"), "search");
    await pg.hover(`.row[data-iri="${TK9}"]`);
    await pg.waitForSelector("#preview .tx");
    const pv = await pg.evaluate("[document.querySelectorAll('#preview .tx .jh').length, [...document.querySelectorAll('#preview .kv .k')].map((x) => x.textContent), (document.querySelector(`.row[data-iri=\"" + TK9 + "\"] .def`) || {}).textContent || '']");
    check(pv[0] >= 1 && !pv[1].some((k) => k.toLowerCase().includes("description") || k.toLowerCase().includes("environment")) && !pv[2].includes("h2.") && !pv[2].includes("{code"), `terms text ${tag}: preview renders the text once, row shows plain text ${pyrepr(pv)}`);
  }
  check(!truthy(errs), `terms text ${tag}: no page errors ${pyrepr(errs.slice(0, 2))}`);
  await ctx.close();
}

const INST_STYLE = `(el) => { const b = document.createElement('button'); b.className = 'btn'; document.body.append(b); const ref = getComputedStyle(b).borderTopLeftRadius; b.remove();
  el.getAnimations().forEach((a) => a.finish()); const s = getComputedStyle(el); const chip = el.closest('.row').querySelector('.chip'); const c = chip ? getComputedStyle(chip) : {};
  return {radius: s.borderTopLeftRadius, ref, h: el.getBoundingClientRect().height, border: s.borderTopStyle, bw: parseFloat(s.borderTopWidth), cursor: s.cursor, bg: s.backgroundColor, bc: s.borderTopColor,
          chipBorder: c.borderTopStyle, chipRadius: c.borderTopLeftRadius, chipBg: c.backgroundColor, tab: el.tabIndex, fv: el.matches(':focus-visible'), outline: s.outlineStyle, visible: el.getBoundingClientRect().width > 0}; }`;

async function terms_inst(browser, base, cls, label, w, h, theme) {
  const tag = `${w} ${theme}`;
  const ctx = await browser.newContext({ viewport: { width: w, height: h } });
  ctx.setDefaultTimeout(8000);
  await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  await ctx.addInitScript(`try { localStorage.setItem('quadra.theme', '${theme}') } catch (_) {}`);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  await nav(pg, base, `/search?q=${quote(label)}`, "search");
  check((await pg.evaluate("document.documentElement.dataset.theme || 'dark'")) === theme, `terms inst ${tag}: theme applied`);
  const link = pg.locator(`.row[data-iri="${cls}"] a.inst`);
  check((await link.count()) === 1, `terms inst ${tag}: class row has an Instances button`);
  const st = await link.evaluate(INST_STYLE);
  check(truthy(st.visible) && st.radius === st.ref && parseFloat(st.radius.slice(0, -2)) < st.h / 2 && st.h >= 26, `terms inst ${tag}: button radius matches .btn, not a pill ${pyrepr(st)}`);
  check(st.border === "solid" && st.bw >= 1 && st.cursor === "pointer" && st.tab >= 0, `terms inst ${tag}: bordered, pointer, focusable ${pyrepr(st)}`);
  check(!eq([st.chipBorder, st.chipRadius], [st.border, st.radius]) && st.chipBg !== st.bg, `terms inst ${tag}: button differs from the badges ${pyrepr(st)}`);
  await pg.screenshot({ path: path.join(SHOTS, `terms-inst-${w}-${theme}.png`) });
  await link.hover();
  const hv = await link.evaluate(INST_STYLE);
  check(hv.bg !== st.bg && hv.bc !== st.bc, `terms inst ${tag}: hover changes background and border (${st.bg} ${st.bc} -> ${hv.bg} ${hv.bc})`);
  await pg.mouse.move(0, h - 1);
  await link.focus();
  await pg.keyboard.press("Shift+Tab");
  await pg.keyboard.press("Tab");
  const fv = await link.evaluate(INST_STYLE);
  check((await link.evaluate("(el) => document.activeElement === el")) && truthy(fv.fv) && fv.outline === "solid", `terms inst ${tag}: keyboard focus shows an outline ${pyrepr(fv)}`);
  let s = await seq(pg);
  await pg.keyboard.press("Enter");
  await wait_ready(pg, "query-result", s);
  check(pg.url().includes("/query") && (await pg.inputValue("#qname")) === "Instances of " + label, `terms inst ${tag}: Enter opens instances`);
  await nav(pg, base, `/search?q=${quote(label)}`, "search");
  s = await seq(pg);
  await pg.locator(`.row[data-iri="${cls}"] a.inst`).click();
  await wait_ready(pg, "query-result", s);
  check(pg.url().includes("/query") && (await pg.inputValue("#qname")) === "Instances of " + label, `terms inst ${tag}: click opens instances`);
  check(!truthy(errs), `terms inst ${tag}: no page errors ${pyrepr(errs.slice(0, 2))}`);
  await ctx.close();
}

async function g_selects(browser, base) {
  const views = [["search", "/search", "search", null], ["approvals", "/approvals", "approvals", null], ["changesets", "/changesets", "changesets", null],
    ["query", "/query", "query", null], ["versions", "/versions", "versions", null], ["rules", "/rules", "rules", null],
    ["rule-edit", "/rules?sel=R-001&edit=1", "rules", "#rgrp"], ["audit", "/audit", "audit", null],
    ["propose", "/term?iri=" + quote("https://example.org/fw/moda/rail-up-gating", ""), "term", "#propose"]];
  const seen = new Set();
  for (const [w, h] of [[1440, 900], [390, 844]]) {
    const ctx = await browser.newContext({ viewport: { width: w, height: h } });
    await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
    const pg = await ctx.newPage();
    for (const [name, path_, ready, extra] of views) {
      if (extra === "#propose" && w < 760) continue;
      await nav(pg, base, path_, ready);
      if (extra === "#propose") {
        await pg.click("#propose");
        await pg.waitForSelector("#pa");
      } else if (truthy(extra)) {
        await pg.waitForSelector(extra);
      }
      const sels = await pg.evaluate(SELECT_JS);
      await pg.screenshot({ path: path.join(SHOTS, `selects-${name}-${w}.png`) });
      for (const x of sels) {
        seen.add(x.id);
        const inset = truthy(x.boxed) ? "12px" : "0px";
        const want_x = truthy(x.boxed) ? ["calc(100% - 12px)", "right 12px"] : ["100%", "right 0px", "right 0%"];
        const ok = x.app === "none" && truthy(x.img) && py_in(x.x, want_x) && py_in(x.y, ["50%", "center"]) && x.pr >= (truthy(x.boxed) ? 30 : 14);
        check(ok, `selects: ${name} ${w}px ${x.id} chevron inset ${inset}, text clear of it (${pyrepr(x)})`);
      }
    }
    await ctx.close();
  }
  for (const want of ["sort", "pa", "qat", "vns", "rgrp", "radda", "kind", "result"]) {
    check(seen.has(want), `selects: ${want} select checked`);
  }
}

async function g_qback(browser, base) {
  const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 } });
  await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  const qreqs = [];
  pg.on("request", (rq) => (rq.url().endsWith("/api/query") ? qreqs.push(rq.url()) : null));
  const rows = () => pg.evaluate("[...document.querySelectorAll('table.res tbody tr')].map((r) => r.innerText)");
  await nav(pg, base, "/query", "query");
  await pg.fill("#qtext", QBACK_Q);
  await pg.fill("#qname", "Labels");
  let s = await seq(pg);
  await pg.click("#qrun");
  await wait_ready(pg, "query-result", s);
  const before = await rows();
  const bar = await pg.innerText(".rbar b");
  check(before.length === 25 && qreqs.length === 1, `qback: query ran ${before.length} rows`);
  const link = pg.locator("table.res tbody tr a[data-nav]").first();
  const href = await link.getAttribute("href");
  s = await seq(pg);
  await link.click();
  await wait_ready(pg, "term", s);
  check(pg.url().includes("/term"), `qback: result link opens term ${href}`);
  s = await seq(pg);
  await pg.goBack();
  await wait_ready(pg, "query", s);
  const after = await rows();
  check(eq(after, before) && (await pg.innerText(".rbar b")) === bar, "qback: Back restores results table with same rows");
  check((await pg.inputValue("#qtext")) === QBACK_Q && (await pg.inputValue("#qname")) === "Labels", "qback: Back restores query text and name");
  check(qreqs.length === 1, "qback: Back restores without re-running");
  await pg.fill("#qtext", QBACK_Q.replaceAll("LIMIT 25", "LIMIT 5"));
  s = await seq(pg);
  await pg.locator("table.res tbody tr a[data-nav]").nth(1).click();
  await wait_ready(pg, "term", s);
  s = await seq(pg);
  await pg.goBack();
  await wait_ready(pg, "query", s);
  check((await pg.inputValue("#qtext")).includes("LIMIT 5") && eq(await rows(), before), "qback: edited text kept across link and Back");
  s = await seq(pg);
  await pg.goForward();
  await wait_ready(pg, "term", s);
  s = await seq(pg);
  await pg.goBack();
  await wait_ready(pg, "query", s);
  check(eq(await rows(), before) && qreqs.length === 1, "qback: Forward then Back keeps results");
  s = await seq(pg);
  await pg.locator(".sq").first().click();
  await wait_ready(pg, "query", s);
  const name = await pg.innerText(".sq.on .n");
  check(qreqs.length === 1 && (await pg.locator("#qres *").count()) === 0 && (await pg.inputValue("#qname")) === name, "qback: selecting a saved query loads only");
  s = await seq(pg);
  await pg.goBack();
  await wait_ready(pg, "query", s);
  check(eq(await rows(), before) && qreqs.length === 1, "qback: Back from saved query restores results");
  s = await seq(pg);
  await pg.goForward();
  await wait_ready(pg, "query", s);
  check((await pg.locator("#qres *").count()) === 0, "qback: Forward to saved query shows it unrun");
  s = await seq(pg);
  await pg.click("#qrun");
  await wait_ready(pg, "query-result", s);
  const srows = await rows();
  check(qreqs.length === 2 && srows.length > 0, "qback: Run executes saved query");
  s = await seq(pg);
  await pg.locator("table.res tbody tr a[data-nav]").first().click();
  await wait_ready(pg, "term", s);
  s = await seq(pg);
  await pg.goBack();
  await wait_ready(pg, "query", s);
  check(eq(await rows(), srows) && qreqs.length === 2, "qback: saved query results restored on Back");
  await pg.reload();
  await wait_ready(pg, "query", -1);
  check(eq(await rows(), srows), "qback: reload keeps results");
  check(!truthy(errs), `qback: no page errors ${pyrepr(errs.slice(0, 2))}`);
  await ctx.close();
}

async function g_offline(browser, base) {
  const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 } });
  await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  const pg = await ctx.newPage();
  await nav(pg, base, "/audit", "audit");
  let s = await seq(pg);
  await pg.route("**/api/**", (r) => r.abort("connectionrefused"));
  await pg.evaluate("history.pushState(null, '', '/audit?page=1'); dispatchEvent(new PopStateEvent('popstate'))");
  await wait_ready(pg, "unreachable", s);
  const t = await pg.innerText("#view");
  check(t.includes("Server unreachable") && !t.includes("Failed to fetch") && (await pg.locator("#view [data-retry]").count()) === 1, "offline: route shows Server unreachable with Retry");
  await pg.screenshot({ path: path.join(SHOTS, "offline.png") });
  await pg.unroute("**/api/**");
  s = await seq(pg);
  await pg.click("#view [data-retry]");
  await wait_ready(pg, "audit", s);
  check((await pg.locator("#view [data-unreachable]").count()) === 0, "offline: Retry reloads the view");
  const pg2 = await ctx.newPage();
  await pg2.route("**/api/**", (r) => r.abort("connectionrefused"));
  await pg2.goto(base + "/audit");
  await wait_ready(pg2, "unreachable", -1);
  check((await pg2.innerText("#app")).includes("Server unreachable") && (await pg2.locator("#app [data-retry]").count()) === 1, "offline: first load shows Server unreachable with Retry");
  await pg2.unroute("**/api/**");
  await pg2.click("#app [data-retry]");
  await wait_ready(pg2, "audit", -1);
  check((await pg2.locator("#view").count()) === 1, "offline: Retry boots the app");
  await ctx.close();
}

async function g_busy(browser, base, A, db) {
  const tb = A.as_("dev-admin");
  const t0 = mono();
  const task = tb.post("/api/query", { json: { query: SLOW_Q, run: "slow1" } });
  let seen = false;
  while (mono() - t0 < 5 && !seen) {
    seen = await with_db(db, { autocommit: true }, async (c) => truthy(await c.one("select 1 from pg_stat_activity where application_name like %s and state = 'active' and query not like '%%pg_stat_activity%%'", [engine_app("slow1")])));
    if (!seen) {
      await asleep(0.02);
    }
  }
  check(seen, "busy: slow query reaches Postgres");
  const cr = await tb.post("/api/query/cancel", { json: { run: "slow1" } });
  let r = await task;
  const dt = mono() - t0;
  check(cr.status_code === 200 && truthy(cr.json().was_running) && r.status_code === 400 && truthy(r.json().cancelled) && dt < 5,
    `busy: cancel stops the running Postgres query (${dt.toFixed(1)}s)`);
  r = await tb.post("/api/query", { json: { query: "SELECT ?s WHERE { ?s ?p ?o } LIMIT 1", run: "after" } });
  check(r.status_code === 200 && eq(r.json().total, 1), "busy: engine usable after cancel");
  await tb.post("/api/query/cancel", { json: { run: "early" } });
  r = await tb.post("/api/query", { json: { query: SLOW_Q, run: "early" } });
  check(r.status_code === 400 && truthy(r.json().cancelled), "busy: cancel before start refuses the run");

  const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 }, acceptDownloads: true });
  ctx.setDefaultTimeout(8000);
  await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  await pg.clock.install();
  const cancels = [];
  pg.on("request", (rq) => (rq.url().endsWith("/api/query/cancel") ? cancels.push(rq.postDataJSON()) : null));
  const hfn = (h) => (route, req) => h.__call__(route, req);

  let hold = new Hold();
  await pg.route("**/api/query", hfn(hold));
  await pg.goto(base + "/query?text=" + quote("SELECT ?s ?p ?o WHERE { GRAPH ?g { ?s ?p ?o } } LIMIT 5"));
  await wait_ready(pg, "query", 0);
  check(!truthy(hold.routes) && (await pg.locator("#qres *").count()) === 0, "busy: query link loads without running");
  await pg.clock.pauseAt((await pg.evaluate("Date.now()")) + 1000);
  let s = await seq(pg);
  await pg.click("#qrun");
  await wait_ready(pg, "query-running", s);
  check((await pg.isDisabled("#qrun")) && (await pg.locator("#qrun .spin").count()) === 1 && (await pg.innerText("#qrun")).includes("Running"),
    "busy: Run shows spinner and is disabled");
  check((await pg.locator("#qres .rbar .spin").count()) === 1 && (await pg.locator("#qres [data-cancel]").count()) === 1, "busy: running bar with Cancel");
  const e0 = await elapsed(pg, "#qres .rbar .el");
  await pg.clock.runFor(2000);
  const e1 = await elapsed(pg, "#qres .rbar .el");
  check(e0 < 1 && 1.85 <= e1 - e0 && e1 - e0 <= 2.15, `busy: elapsed time follows the clock (${e0}→${e1})`);
  await pg.screenshot({ path: path.join(SHOTS, "busy-query.png") });
  await pg.clock.resume();
  let body = {};
  if (truthy(hold.routes)) {
    const pj = hold.routes[0].request().postDataJSON();
    body = truthy(pj) ? pj : {};
  }
  s = await seq(pg);
  await pg.click("#qres [data-cancel]");
  await wait_ready(pg, "query-cancelled", s);
  check((await pg.innerText("#qres .rbar")).includes("Cancelled") && !(await pg.isDisabled("#qrun")) && (await pg.locator("#qrun .spin").count()) === 0,
    "busy: Cancel stops the run and re-enables Run");
  check(cancels.some((c) => truthy(c) && eq(c.run ?? null, body.run ?? null)) && body.run, "busy: Cancel tells the server which run to stop");
  await hold.release();
  await pg.unroute("**/api/query");
  s = await seq(pg);
  await pg.click("#qrun");
  await wait_ready(pg, "query-result", s);
  const bar = await pg.innerText("#qres .rbar");
  check(bar.includes("5 rows") && bar.includes(" ms"), `busy: finish shows row count and duration (${bar.trim().slice(0, 40)})`);
  await pg.fill("#qtext", "SELEC ?s WHERE { ?s ?p ?o }");
  s = await seq(pg);
  await pg.click("#qrun");
  await wait_ready(pg, "query-error", s);
  check((await pg.isVisible("#qerr .qerr")) && !(await pg.isDisabled("#qrun")) && (await pg.locator(".spin").count()) === 0, "busy: error shown inline, Run ready again");

  hold = new Hold();
  await pg.route("**/api/search?*", hfn(hold));
  s = await seq(pg);
  await pg.fill("#q", "rail");
  await pg.press("#q", "Enter");
  await wait_ready(pg, "nav-busy", s);
  check((await pg.innerText("#navbusy")).includes("Searching") && (await pg.locator(".sbox.busy").count()) === 1 && (await pg.locator("#navbusy [data-cancel]").count()) === 1,
    "busy: search shows Searching, spinner and Cancel");
  await pg.screenshot({ path: path.join(SHOTS, "busy-search.png") });
  s = await seq(pg);
  await pg.click("#navbusy [data-cancel]");
  await wait_ready(pg, "nav-cancelled", s);
  check((await pg.innerText("#navbusy")).includes("Cancelled") && (await pg.locator(".sbox.busy").count()) === 0, "busy: search cancelled");
  await hold.release();
  await pg.unroute("**/api/search?*");
  s = await seq(pg);
  await pg.press("#q", "Enter");
  await wait_ready(pg, "search", s);
  check(!(await pg.isVisible("#navbusy")) && (await pg.locator(".row").count()) >= 1, "busy: search finishes, strip cleared");

  hold = new Hold();
  await pg.route("**/api/diff?*", hfn(hold));
  await pg.goto(base + "/versions");
  await wait_ready(pg, "diff-running", 0);
  check((await pg.innerText("#dbusy")).includes("Comparing") && (await pg.locator("#dbusy .spin").count()) === 1, "busy: diff shows Comparing with spinner");
  s = await seq(pg);
  await pg.click("#dbusy [data-cancel]");
  await wait_ready(pg, "diff-cancelled", s);
  check((await pg.innerText("#dbusy")).includes("Cancelled"), "busy: diff cancelled");
  await hold.release();
  await pg.unroute("**/api/diff?*");
  await nav(pg, base, "/versions", "versions");
  check((await pg.locator("#vdiff .dsub").count()) >= 1, "busy: diff loads after cancel");

  await pg.screenshot({ path: path.join(SHOTS, "busy.png") });
  check(!truthy(errs), "busy: no page errors " + errs.slice(0, 3).join("; "));
  await ctx.close();
}

const NAV_ROUTES = [["/", "wb", "workbench", null], ["/graph", "gv", "graph", null], ["/search", "search", "terms", null], ["/query", "query", "workbench", null],
  ["/approvals", "approvals", "review", "approvals"], ["/changesets", "changesets", "review", "changesets"], ["/workspaces", "workspaces", "review", "workspaces"],
  ["/promotions", "promotions", "review", "promotions"], ["/versions", "versions", "history", "versions"], ["/audit", "audit", "history", "audit"],
  ["/deprecations", "deprecations", "history", "deprecations"], ["/rules", "rules", "admin", "rules"], ["/settings/access", "access", "admin", "access"],
  ["/settings/users", "users", "admin", "users"], ["/settings/roles", "roles", "admin", "roles"]];
const NAV_SHOTS = ["/", "/graph", "/changesets", "/settings/users"];
const NAV_JS = `() => {
  const vis = (e) => !!e && getComputedStyle(e).display !== 'none' && e.getBoundingClientRect().width > 0;
  const rail = document.querySelector('.qr-rail'), tabs = document.querySelector('.qr-tabs');
  return { rail: vis(rail), tabs: vis(tabs), on: [...document.querySelectorAll('.qr-rail .qr-it.on')].map((e) => e.dataset.rail),
    tab: [...document.querySelectorAll('.qr-tabs .qr-tab.on')].map((e) => e.dataset.rail || 'more'),
    sect: [...document.querySelectorAll('.qr-sect .qr-si.on')].map((e) => e.dataset.sect), sects: document.querySelectorAll('.qr-sect').length,
    sectVis: vis(document.querySelector('.qr-sect')), switchers: document.querySelectorAll('.gv-nav, .au-tabs, [data-burger], .side, .tabbar').length,
    railW: rail ? rail.getBoundingClientRect().width : 0, over: document.documentElement.scrollWidth - innerWidth,
    badge: (document.querySelector((vis(rail) ? '.qr-rail' : '.qr-tabs') + ' [data-rail=review] .qr-badge') || {}).textContent || '',
    theme: document.documentElement.dataset.theme };
}`;

async function g_nav(browser, base, A) {
  const out = path.join(SHOTS, "nav");
  makedirs(out);
  const one = async (w, h, theme) => {
    const ctx = await browser.newContext({ viewport: { width: w, height: h } });
    ctx.setDefaultTimeout(8000);
    await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
    await ctx.addInitScript(`if (!sessionStorage.getItem('pilot-init')) { sessionStorage.setItem('pilot-init', '1'); localStorage.setItem('quadra.theme', '${theme}'); }`);
    const pg = await ctx.newPage();
    const errs = [];
    pg.on("pageerror", (e) => errs.push(e.message.slice(0, 200)));
    const tag = `${w} ${theme}`;
    const phone = w <= 760;
    try {
      await nav(pg, base, "/", "wb");
      const sess = await pg.evaluate("fetch('/api/session').then((r) => r.json())");
      const who = truthy(sess?.me) ? sess.me : truthy(sess?.person) ? sess.person : {};
      const admin = truthy(who?.admin);
      const routes = NAV_ROUTES.filter((r) => admin || !r[0].startsWith("/settings"));
      for (const [path_, ready_n, rail, item] of (theme === "dark" ? routes : routes.filter((r) => NAV_SHOTS.includes(r[0]) || (!admin && r[0] === "/rules")))) {
        const need0 = (await pg.evaluate("fetch('/api/session').then((r) => r.json())")).counts.needs_me;
        await nav(pg, base, path_, ready_n);
        const r = await pg.evaluate(NAV_JS);
        const need = (await pg.evaluate("fetch('/api/session').then((r) => r.json())")).counts.needs_me;
        check(r.rail !== phone && r.tabs === phone, `nav ${tag} ${path_}: ${phone ? "tab bar" : "rail"} shown ${pyrepr(r)}`);
        if (phone) {
          check(eq(r.tab, [["workbench", "graph", "terms", "review"].includes(rail) ? rail : "more"]), `nav ${tag} ${path_}: tab ${pyrepr(r.tab)}`);
        } else {
          check(eq(r.on, [rail]) && r.railW === 76, `nav ${tag} ${path_}: rail marks ${rail} ${pyrepr(r.on)} ${r.railW}`);
        }
        check(eq(r.sect, truthy(item) ? [item] : []) && r.sects === (truthy(item) ? 1 : 0) && r.sectVis === truthy(item), `nav ${tag} ${path_}: section list ${pyrepr(r.sect)} ${r.sects}`);
        check(r.switchers === 0, `nav ${tag} ${path_}: no top-level switcher (${r.switchers})`);
        check(r.over <= 1, `nav ${tag} ${path_}: fits the viewport (${r.over})`);
        check(new Set([need0, need].map((n) => (truthy(n) ? n.toLocaleString("en-US") : ""))).has(r.badge), `nav ${tag} ${path_}: Review badge ${pyrepr(r.badge)} vs ${need0}/${need}`);
        if (NAV_SHOTS.includes(path_)) {
          await pg.screenshot({ path: path.join(out, `${path_.replace(/^\/+|\/+$/g, "").replaceAll("/", "-") || "workbench"}-${w}-${theme}.png`) });
        }
      }
      if (theme !== "dark") {
        return;
      }
      if (phone) {
        let s = await seq(pg);
        await pg.click(".qr-tabs [data-qrmore]");
        await wait_ready(pg, "more", s);
        const links = await pg.$$eval(".qr-sheet a[data-nav] > span:first-child", "els => els.map((e) => e.textContent)");
        check(eq(links, ["Versions", "Audit", "Deprecations", "Approval rules", ...(admin ? ["Access", "Users", "Roles"] : [])]), `nav ${tag}: More lists History and Admin ${pyrepr(links)}`);
        await pg.screenshot({ path: path.join(out, `more-${w}-${theme}.png`) });
        s = await seq(pg);
        await pg.click(".qr-sheet a[href='/versions']");
        await wait_ready(pg, "versions", s);
        const r = await pg.evaluate(NAV_JS);
        check(eq(r.tab, ["more"]) && eq(r.sect, ["versions"]) && (await pg.locator(".qr-sheet").count()) === 0, `nav ${tag}: More opens Versions ${pyrepr(r)}`);
        s = await seq(pg);
        await pg.click(".qr-tabs [data-rail=graph]");
        await wait_ready(pg, "gv", s);
        check((await pg.locator(".qr-tabs [data-rail=graph].on").count()) === 1 && pg.url().includes("/graph"), `nav ${tag}: Graph tab opens the graph`);
      } else {
        for (const [rail, href, ready_n] of [["graph", "/graph", "gv"], ["review", "/approvals", "approvals"], ["history", "/versions", "versions"], ["admin", "/rules", "rules"], ["workbench", "/", "wb"]]) {
          const s = await seq(pg);
          await pg.click(`.qr-rail a[data-rail=${rail}]`);
          await wait_ready(pg, ready_n, s);
          check(pg.url().split("?")[0] === base + href && (await pg.locator(`.qr-rail a[data-rail=${rail}].on`).count()) === 1, `nav ${tag}: rail ${rail} opens ${href} (${pg.url()})`);
        }
        const s = await seq(pg);
        await pg.click(".qr-rail a[data-rail=admin]");
        await wait_ready(pg, "rules", s);
        const sects = await pg.$$eval(".qr-sect a[data-sect]", "els => els.map((e) => e.dataset.sect)");
        check(eq(sects, ["rules", ...(admin ? ["access", "users", "roles"] : [])]), `nav ${tag}: Admin section lists ${pyrepr(sects)}`);
        await pg.click("#qrtheme");
        check((await pg.getAttribute("html", "data-theme")) === "light" && (await pg.locator(".qr-rail a[data-rail=admin].on").count()) === 1, `nav ${tag}: theme toggle keeps the rail`);
        await pg.click("#qrtheme");
      }
      check(!truthy(errs), `nav ${tag}: no page errors ${pyrepr(errs.slice(0, 3))}`);
    } finally {
      await ctx.close();
    }
  };
  const jobs = [];
  for (const [w, h] of [[1440, 900], [1024, 768], [390, 844]]) for (const th of ["dark", "light"]) jobs.push(one(w, h, th));
  await Promise.all(jobs);
}

const ACCT_BOX = `() => {
  const r = (s) => { const e = document.querySelector(s); return e ? e.getBoundingClientRect() : null; };
  const rail = r('.qr-rail'), panel = r('.au-apanel'), nav = r('.au-anav');
  const links = [...document.querySelectorAll('.au-alinks a')].map((a) => Math.round(a.getBoundingClientRect().top));
  return { railR: rail && rail.width ? rail.right : 0, pl: panel.left, pr: panel.right, pt: panel.top, nl: nav.left, nb: nav.bottom, w: innerWidth,
    over: document.documentElement.scrollWidth - innerWidth, row: new Set(links).size === 1, secs: [...document.querySelectorAll('[data-asec]')].map((a) => a.dataset.asec),
    on: [...document.querySelectorAll('[data-asec].on')].map((a) => a.dataset.asec) };
}`;

async function g_account(browser, base, env) {
  const out = path.join(SHOTS, "account");
  makedirs(out);
  const box_ok = (b, phone) => phone ? b.pl >= 12 && b.pr <= b.w - 12 && b.pt > b.nb : b.nl - b.railR >= 16 && b.pl > b.nl && b.pr <= b.w - 16;
  const fixture = async (w, h, theme) => {
    const ctx = await browser.newContext({ viewport: { width: w, height: h } });
    ctx.setDefaultTimeout(8000);
    await ctx.addCookies([{ name: "quadra_token", value: "dev-steward2", url: base }]);
    await ctx.addInitScript(`if (!sessionStorage.getItem('pilot-init')) { sessionStorage.setItem('pilot-init', '1'); localStorage.setItem('quadra.theme', '${theme}'); }`);
    const pg = await ctx.newPage();
    const errs = [];
    pg.on("pageerror", (e) => errs.push(e.message.slice(0, 200)));
    const tag = `account fixture ${w} ${theme}`;
    try {
      await nav(pg, base, "/account", "account");
      const ms = await pg.evaluate("fetch('/api/me/sessions').then((r) => r.json())");
      check(ms.total === 1 && ms.items.length === 1 && ms.items[0].current === true, `${tag}: fixture sign-in lists its own session ${pyrepr(ms)}`);
      const b = await pg.evaluate(ACCT_BOX);
      check(eq(b.secs, ["sessions"]) && eq(b.on, ["sessions"]), `${tag}: fixture sign-in shows only Sessions ${pyrepr(b.secs)}`);
      check((await pg.locator("[data-sessions] .au-arow.cur .au-this").count()) === 1 && (await pg.locator("[data-sessions] .au-arow").count()) === 1, `${tag}: the current session is listed as this device`);
      check(!(await pg.isVisible("[data-others]")), `${tag}: no sign-out-others with one session`);
      check(b.over <= 1 && box_ok(b, w <= 860), `${tag}: padded layout inside the viewport ${pyrepr(b)}`);
      await pg.screenshot({ path: path.join(out, `fixture-${w}-${theme}.png`), fullPage: true });
      check(!truthy(errs), `${tag}: no page errors ${pyrepr(errs.slice(0, 3))}`);
    } finally {
      await ctx.close();
    }
  };
  const logins = [];
  const uid = "acct" + Date.now().toString(36);
  try {
    const r = await run(cli_cmd("user", "add", uid, "--name", "Alex Moreno", "--role", "steward", "--role", "contributor", "--password-stdin"), { cwd: ROOT, env, input: PW + "\n" });
    check(r.returncode === 0, `account: create user ${r.stderr.slice(-200)}`);
    for (let i = 0; i < 4; i++) {
      const c = new Http({ base_url: base, timeout: 60, headers: { "User-Agent": i ? "Mozilla/5.0 (Windows NT 10.0) Firefox/120.0" : "pilot" } });
      const lr = await c.post("/api/login", { json: { username: uid, password: PW } });
      c.hdrs["X-CSRF-Token"] = (await j(lr)).csrf;
      logins.push(c);
    }
    const me = logins[0];
    const ids = [];
    for (let i = 0; i < 25; i++) ids.push((await j(await me.post("/api/tokens", { json: { name: `tok-${String(i).padStart(2, "0")}`, roles: ["contributor"], expires_days: 30 } }))).id);
    for (const id of ids.slice(0, 2)) await me.delete(`/api/tokens/${id}`);
    const tl = (await me.get("/api/tokens?state=active&size=20")).json();
    check(tl.total === 23 && tl.items.length === 20 && tl.counts.active === 23 && tl.counts.revoked === 2 && tl.counts.all === 25, `account: token list pages with per-state counts ${pyrepr({ ...tl, items: tl.items.length })}`);
    const tq = (await me.get("/api/tokens?q=TOK-2")).json();
    check(tq.total === 5 && tq.counts.all === 5, `account: token search by name ${pyrepr(tq).slice(0, 300)}`);
    const cookie = me.cookies.get("quadra_session");
    const one = async (w, h, flow) => {
      const ctx = await browser.newContext({ viewport: { width: w, height: h } });
      ctx.setDefaultTimeout(8000);
      await ctx.addCookies([{ name: "quadra_session", value: cookie, url: base }]);
      const pg = await ctx.newPage();
      const errs = [];
      pg.on("pageerror", (e) => errs.push(e.message.slice(0, 200)));
      const tag = `account ${w}`;
      const phone = w <= 860;
      try {
        await nav(pg, base, "/account", "account");
        let b = await pg.evaluate(ACCT_BOX);
        check(eq(b.secs, ["password", "tokens", "sessions"]) && eq(b.on, ["password"]) && (await pg.isVisible("[data-pwform] #cp-cur")), `${tag}: Password opens first ${pyrepr(b)}`);
        check(b.over <= 1 && box_ok(b, phone) && (!phone || b.row), `${tag}: padded layout ${phone ? "with section tabs" : "with section list"} ${pyrepr(b)}`);
        check((await pg.innerText("[data-n=tokens]")) === "25" && (await pg.innerText("[data-n=sessions]")) === "4", `${tag}: section counts`);
        await pg.screenshot({ path: path.join(out, `password-${w}.png`), fullPage: true });
        await click_wait(pg, "[data-asec=tokens]", "account");
        check(pg.url().endsWith("/account?s=tokens") && (await pg.locator("[data-tokens] .au-arow").count()) === 20 && (await pg.isVisible("[data-tpager]")), `${tag}: tokens page 1 of 2`);
        check((await pg.innerText("[data-tseg]")).replace(/\s+/g, " ").trim() === "Active 23 Expired 0 Revoked 2", `${tag}: state counts ${await pg.innerText("[data-tseg]")}`);
        b = await pg.evaluate(ACCT_BOX);
        check(b.over <= 1, `${tag}: tokens fit ${b.over}`);
        await pg.screenshot({ path: path.join(out, `tokens-${w}.png`), fullPage: true });
        if (flow) {
          await click_wait(pg, "[data-tpager] [data-pg='2']", "account");
          check((await pg.locator("[data-tokens] .au-arow").count()) === 3, `${tag}: page 2 has the rest`);
          await click_wait(pg, "[data-ts=revoked]", "account");
          check((await pg.locator("[data-tokens] .au-arow").count()) === 2 && (await pg.locator("[data-revtok]").count()) === 0 && !(await pg.isVisible("[data-tpager]")), `${tag}: revoked filter ${await pg.locator("[data-tokens] .au-arow").count()} ${await pg.locator("[data-revtok]").count()} ${await pg.isVisible("[data-tpager]")}`);
          await click_wait(pg, "[data-ts=active]", "account");
          let s = await seq(pg);
          await pg.fill("[data-tq]", "tok-1");
          await wait_ready(pg, "account", s);
          check((await pg.locator("[data-tokens] .au-arow").count()) === 10, `${tag}: search narrows the list`);
          s = await seq(pg);
          await pg.fill("[data-tq]", "");
          await wait_ready(pg, "account", s);
          await click_wait(pg, "[data-tokens] [data-revtok] >> nth=0", "account");
          check((await pg.innerText("[data-tseg] [data-ts=revoked]")).includes("3") && (await pg.innerText("[data-n=tokens]")) === "25", `${tag}: revoke moves a token to Revoked`);
          await pg.click("[data-issue]");
          await pg.fill("#tk-name", "pilot-issued");
          await click_wait(pg, "[data-tokform] button[type=submit]", "account");
          check((await pg.isVisible("[data-newtok] [data-secret]")) && (await pg.innerText("[data-n=tokens]")) === "26", `${tag}: issue shows the secret once and updates counts`);
        }
        await click_wait(pg, "[data-asec=sessions]", "account");
        check((await pg.locator("[data-sessions] .au-arow").count()) === 4 && (await pg.locator("[data-sessions] .au-arow.cur").count()) === 1, `${tag}: sessions list marks this device`);
        check((await pg.innerText("[data-others]")) === "Sign out 3 others", `${tag}: sign-out-others names the count`);
        await pg.screenshot({ path: path.join(out, `sessions-${w}.png`), fullPage: true });
        if (flow) {
          await click_wait(pg, "[data-others]", "account");
          check((await pg.locator("[data-sessions] .au-arow").count()) === 1 && !(await pg.isVisible("[data-others]")) && (await pg.innerText("[data-n=sessions]")) === "1", `${tag}: sign out others leaves this device`);
        }
        check(!truthy(errs), `${tag}: no page errors ${pyrepr(errs.slice(0, 3))}`);
      } finally {
        await ctx.close();
      }
    };
    const jobs = [];
    for (const [w, h] of [[1440, 900], [1024, 768], [390, 844]]) for (const th of ["dark", "light"]) jobs.push(fixture(w, h, th));
    jobs.push(one(390, 844, false), one(1024, 768, false));
    await Promise.all(jobs);
    await one(1440, 900, true);
  } finally {
    for (const c of logins) c.aclose();
  }
}

async function g_narrow(browser, base, A) {
  const ctx = await browser.newContext({ viewport: { width: 390, height: 844 }, isMobile: true, hasTouch: true });
  ctx.setDefaultTimeout(8000);
  await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  await nav(pg, base, "/search?q=rail", "search");
  check(!(await pg.isVisible(".qr-rail")) && (await pg.isVisible(".qr-tabs")) && (await pg.isVisible(".mfacets")), "narrow: tab bar and facet chips, no rail");
  check(!(await pg.isVisible("#preview")) && (await pg.isVisible(".row")), "narrow: results only");
  let sw = await pg.evaluate("document.documentElement.scrollWidth");
  check(sw <= 392, `narrow: no horizontal overflow (${sw})`);
  await pg.screenshot({ path: path.join(SHOTS, "narrow-search.png") });
  await pg.click(".mfacets [data-mf=prefix]");
  await pg.waitForSelector(".sheet");
  await pg.click(".sheet .fopt:has-text('moda:') input");
  let s = await seq(pg);
  await pg.click("[data-apply]");
  await wait_ready(pg, "search", s);
  check((await pg.innerText(".mfacets")).includes("Namespace 1"), "narrow: facet sheet applies filter");
  s = await seq(pg);
  await pg.click(".row >> nth=0");
  await wait_ready(pg, "term", s);
  check(await pg.isVisible(".th h1"), "narrow: row opens term");
  await pg.screenshot({ path: path.join(SHOTS, "narrow-term.png") });
  await nav(pg, base, "/approvals", "approvals");
  check((await pg.isVisible(".csrow")) && !(await pg.isVisible("#det")), "narrow: queue list first");
  sw = await pg.evaluate("document.documentElement.scrollWidth");
  check(sw <= 392, `narrow: approvals fit (${sw})`);
  for (const [path_, view] of [["/versions", "versions"], ["/query", "query"], ["/rules", "rules"]]) {
    await nav(pg, base, path_, view);
    sw = await pg.evaluate("document.documentElement.scrollWidth");
    check(sw <= 392, `narrow: ${path_} fits (${sw})`);
  }
  const ctx2 = await browser.newContext({ viewport: { width: 1024, height: 768 } });
  await ctx2.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  const p2 = await ctx2.newPage();
  await nav(p2, base, "/search?q=rail", "search");
  check(!(await p2.isVisible("#preview")) && (await p2.isVisible(".facets")), "1024: preview drops, facets stay");
  await ctx2.close();
  check(!truthy(errs), "narrow: no page errors " + errs.slice(0, 3).join("; "));
  await ctx.close();
}

async function g_mcp(base) {
  const tools_for = async (token, env = {}) => {
    const e = { ...process.env, QUADRA_URL: base, QUADRA_TOKEN: token, ...env };
    const params = { command: mcp_cmd()[0], args: mcp_cmd()[1], env: e, cwd: ROOT };
    return params;
  };

  let cs_mcp;
  let params = await tools_for("dev-admin");
  {
    const s = await mcp_session(params);
    try {
      await s.initialize();
      const names = new Set((await s.list_tools()).tools.map((t) => t.name));
      check(names.has("quadra_sparql_update") && names.has("quadra_rule_change"), "mcp: steward gets SPARQL Update and rule changes");
      let res = await s.call_tool("quadra_sparql_update", { update: 'INSERT DATA { GRAPH <https://example.org/fw/graph/feature/moda> { <https://example.org/fw/moda/rail-switch> <http://www.w3.org/2004/02/skos/core#note> "mcp" } }' });
      let data = JSON.parse(res.content[0].text);
      check(data?.status === "proposed" && eq(data?.adds, 1), "mcp: quadra_sparql_update makes a change set");
      cs_mcp = data?.ref ?? null;
      check(["quadra_release", "quadra_audit", "quadra_admin_reset", "quadra_approve", "quadra_rule"].every((x) => names.has(x)) && names.size >= 50, `mcp: steward gets every op (${names.size})`);
      res = await s.call_tool("quadra_changeset_status", { changeset: "CS-8" });
      const v8 = (JSON.parse(res.content[0].text).checks ?? []).filter((c) => c.name === "SHACL").flatMap((c) => c.details ?? []);
      check(truthy(v8) && ["focus", "path", "constraint", "shape", "message", "lines"].every((k) => truthy(v8[0]?.[k])), `mcp: change set status lists shape violations (${pyrepr(v8.slice(0, 1))})`);
      res = await s.call_tool("quadra_audit", { kind: "agent" });
      check(py_in("items", JSON.parse(res.content[0].text)), "mcp: quadra_audit");
      for (const [args, param] of [[{ from_version: 0, to_version: 99999 }, "to"], [{ from_version: -1, to_version: 1 }, "from"], [{ from_version: 0, to_version: 1, after: "zz" }, "after"],
        [{ from_version: 0, to_version: 1, size: 0 }, "size"]]) {
        res = await s.call_tool("quadra_diff", args);
        data = JSON.parse(res.content[0].text);
        check(!truthy(res.isError) && truthy(data?.error) && data?.param === param, `mcp: quadra_diff ${pyrepr(args)} -> error param=${param} (${pyrepr(data)})`);
      }
      res = await s.call_tool("quadra_diff", { from_version: "x", to_version: 1 });
      check(truthy(res.isError) && res.content[0].text.includes("from_version"), `mcp: quadra_diff non-integer version refused (${res.content[0].text.slice(0, 120)})`);
      res = await s.call_tool("quadra_diff", { from_version: 0, to_version: 1, size: 5 });
      data = JSON.parse(res.content[0].text);
      check(py_in("items", data) && data.items.length <= 5, "mcp: quadra_diff pages");
    } finally {
      await s.close();
    }
  }

  params = await tools_for("dev-moda-fw-agent", { QUADRA_MODEL: "pilot-mcp", QUADRA_PROMPT_HASH: "feed01" });
  {
    const s = await mcp_session(params);
    try {
      await s.initialize();
      const names = new Set((await s.list_tools()).tools.map((t) => t.name));
      check(names.has("quadra_sparql") && names.has("quadra_propose") && !names.has("quadra_sparql_update") && !names.has("quadra_rule_change"),
        "mcp: agent tools follow config, SPARQL Update off");
      check(["quadra_approve", "quadra_reject", "quadra_revert", "quadra_versions", "quadra_rules", "quadra_amend"].every((x) => names.has(x))
        && !["quadra_release", "quadra_admin_reset", "quadra_migrate", "quadra_audit"].some((x) => names.has(x)), "mcp: agent role list filters ops");
      let res = await s.call_tool("quadra_approve", { changeset: cs_mcp });
      let data = JSON.parse(res.content[0].text);
      check(data?.status === "approved" && truthy(data?.waiting_on_checks) && (data?.approvals ?? []).some((a) => a.kind === "agent" && truthy(a.rule)), "mcp: agent approves under its rule");
      res = await s.call_tool("quadra_approve", { changeset: "CS-6" });
      data = JSON.parse(res.content[0].text);
      check((data?.error ?? "").includes("Register DB"), "mcp: agent approve refused, rule named");
      res = await s.call_tool("quadra_versions", { size: 3 });
      check(JSON.parse(res.content[0].text).items.length === 3, "mcp: quadra_versions");
      res = await s.call_tool("quadra_changesets", { state: "needs_me" });
      check(py_in("total", JSON.parse(res.content[0].text)), "mcp: quadra_changesets");
      res = await s.call_tool("quadra_search", { q: "rail", size: 3 });
      data = JSON.parse(res.content[0].text);
      check(data.total > 0, "mcp: quadra_search");
      res = await s.call_tool("quadra_sparql", { query: "SELECT (COUNT(*) AS ?n) WHERE { GRAPH ?g { ?s a <https://example.org/lifecycle/Requirement> } }" });
      data = JSON.parse(res.content[0].text);
      check(data.form === "select" && parseInt(data.rows[0][0].value, 10) > 200, "mcp: quadra_sparql");
      res = await s.call_tool("quadra_propose", { action: "attachSource", params: { term: "https://example.org/fw/moda/rail-switch", source: "https://example.org/fw/moda/source/rail-up-clear-gating-override" } });
      data = JSON.parse(res.content[0].text);
      check(data?.author_kind === "agent" && data?.model === "pilot-mcp", "mcp: quadra_propose records agent model");
      res = await s.call_tool("quadra_rules", { q: "code" });
      data = JSON.parse(res.content[0].text);
      check(data.items.some((x) => x.name === "Code links"), "mcp: quadra_rules");
      const prompts = new Set((await s.list_prompts()).prompts.map((p) => p.name));
      check(prompts.has("requirements-by-spec"), "mcp: saved queries as prompts");
    } finally {
      await s.close();
    }
  }
}

function cl_tree(work) {
  if (fs.existsSync(work) && fs.statSync(work).isDirectory()) {
    rmtree(work);
  }
  const fw = path.join(work, "fw");
  makedirs(path.join(fw, "src"));
  makedirs(path.join(work, "code"));
  makedirs(path.join(work, "base"));
  const g = (...a) => run_sync(["git", "-C", fw, ...a], { check: true });
  g("init", "-q");
  g("config", "user.email", "pilot@example.org");
  g("config", "user.name", "pilot");
  const foot = range(1, 7).map((i) => `int f${i};`);
  const v1 = ["int a0;", "void boot(void)", "{", "  x = 1;", "  y = 2;", "}", "void down(void)", "{", "  z = 3;", "}", "void idle(void)", "{", "  w = 4;", "}", ...foot];
  const v2 = ["int pre1;", "int pre2;", "int a0;", "void boot(void)", "{", "  x = 1;", "  y = 2;", "}", "void down(void)", "{", "  z = 5;", "}", ...foot, "void idle(void)", "{", "  w = 4;", "}"];
  for (const [v, m] of [[v1, "one"], [v2, "two"]]) {
    write(path.join(fw, "src", "a.c"), v.join("\n") + "\n");
    g("add", "-A");
    g("commit", "-qm", m);
  }
  write(path.join(work, "shipmap.src.yaml"), "aliases: {}\nrefs:\n  boot: [src/a.c:4-5]\n  down: [src/a.c:9-9]\n  idle: [src/a.c:11-14]\n  gone: [src/a.c:1-1]\nnone: {}\n");
  write(path.join(work, "onto.ttl"), `@prefix pf: <urn:pilot:fw:> .
@prefix owl: <http://www.w3.org/2002/07/owl#> .
@prefix dct: <http://purl.org/dc/terms/> .
@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .
pf:boot rdfs:label "Boot" .
pf:down rdfs:label "Down" .
pf:idle rdfs:label "Idle" .
pf:added rdfs:label "Added" .
pf:new-name rdfs:label "New name" .
pf:old-name owl:deprecated true ; dct:isReplacedBy pf:new-name .
pf:retired owl:deprecated true .
`);
  const base = ["void f(void)", "{", "  a = 1; /* @fact pf:boot */", "}"];
  const nw = ["void f(void)", "{", "  a = 1; /* @fact pf:boot */", "  b = 2; /* @fact pf:old-name */", "  c = 3;", "  d = 4; /* @fact pf:retired */", "  e = 5; /* @fact pf:nope */", "}"];
  write(path.join(work, "base", "gen.c"), base.join("\n") + "\n");
  write(path.join(work, "code", "gen.c"), nw.join("\n") + "\n");
  return fw;
}

async function g_codelinks(base) {
  const work = path.join(SHOTS, "codelinks");
  const fw = cl_tree(work);
  const env = { ...process.env, QUADRA_CONFIG: path.join(ROOT, FIXTURE_CONFIG) };

  const cli = (...a) => {
    const r = run_sync(cli_cmd("code", ...a, "--repo", "pilot-fw", "--work", work), { cwd: ROOT, env });
    try {
      return [r.returncode, JSON.parse(splitlines(r.stdout.trim()).at(-1))];
    } catch (e) {
      if (!(e instanceof SyntaxError)) throw e;
      return [r.returncode, { error: (r.stderr || r.stdout).slice(-300) }];
    }
  };

  let [rc, l0] = cli("lint", "--base", path.join(work, "base"));
  const rules = (d) => sorted((d?.failures ?? []).map((f) => f.rule));
  check(rc === 3 && eq(rules(l0), ["code-tag-dangling", "code-tag-deprecated", "code-tag-renamed", "code-untagged"]), `codelinks: lint before link reports untagged, dangling, deprecated and renamed tags (${rc} ${pyrepr(rules(l0))} ${l0?.error ?? ""})`);
  check((l0?.failures ?? []).every((f) => f.by === "code" && truthy(f?.hint)) && (l0?.failures ?? []).some((f) => f.line === 5 && f.rule === "code-untagged"), "codelinks: code failures carry by=code, the line and a hint for the generator");
  let k;
  [rc, k] = cli("link", "--from-tree", `git:${fw}@HEAD~1`, "--to-tree", `git:${fw}@HEAD`, "--exempt", "pf:added");
  const sh = truthy(k?.shipping) ? k.shipping : {};
  const gen = read(path.join(work, "code", "gen.c"));
  check(rc === 0 && eq((k?.renames ?? []).map((r) => [r.old, r.new]), [["pf:old-name", "pf:new-name"]]) && gen.includes("@fact pf:new-name") && !gen.includes("pf:old-name"),
    `codelinks: link applies the old to new IRI map to tags (${pyrepr(truthy(k?.error) ? k.error : k?.renames)})`);
  const mv = {};
  for (const m of sh?.moves ?? []) mv[m.key] = [m.to, m.how];
  check(eq(mv.boot, ["src/a.c:6-7", "git diff"]) && eq(mv.idle, ["src/a.c:19-22", "stored text"]) && eq((sh?.gaps ?? []).map((g) => g.key), ["down"]) && eq(sh?.pruned, ["gone"]) && eq(sh?.exempted, ["added"]),
    `codelinks: link moves shipping ranges by git diff, falls back to stored text, flags the edited range as a gap (${pyrepr(mv)} gaps ${pyrepr((sh?.gaps ?? []).map((g) => g.key))} pruned ${pyrepr(sh?.pruned)})`);
  const sm = read(path.join(work, "shipmap.yaml"));
  const lt = read(path.join(work, "links.ttl"));
  check(sm.includes("src/a.c:6-7") && sm.includes("reanchor_gaps") && sm.includes("added:") && lt.includes("<urn:pilot:fw:new-name> <https://example.org/lifecycle/fulfilledBy>") && eq(k?.tags, 4),
    `codelinks: link writes the moved map and rebuilds the gutter map from @fact tags (${pyrepr(k?.summary)})`);
  let l1;
  [rc, l1] = cli("lint", "--base", path.join(work, "base"));
  check(rc === 3 && eq(rules(l1), ["code-tag-dangling", "code-tag-deprecated", "code-untagged", "ship-range-gap"]), `codelinks: lint after link drops the renamed tag and reports the shipping gap (${pyrepr(rules(l1))})`);
  let l2;
  [rc, l2] = cli("lint", "--base", path.join(work, "base"), "--tree", `git:${fw}@HEAD~1`);
  check((l2?.failures ?? []).filter((f) => f.rule === "ship-range-stale").length === 2 && l2.failures.filter((f) => f.rule.startsWith("ship-")).every((f) => f.by === "map"), `codelinks: lint flags shipping ranges whose firmware text changed since link (${pyrepr(rules(l2))})`);
  write(path.join(work, "code", "gen.c"), "void f(void)\n{\n  a = 1; /* @fact pf:boot */\n  b = 2; /* @fact pf:new-name */\n}\n");
  write(path.join(work, "shipmap.yaml"), sm.split("reanchor_gaps")[0]);
  let l3;
  [rc, l3] = cli("lint", "--base", path.join(work, "base"));
  check(rc === 0 && eq(l3?.failures, []) && (l3?.summary ?? "").startsWith("0 failures"), `codelinks: clean code and map lint with 0 failures (${pyrepr(l3?.summary)})`);
  const snap = Object.fromEntries(["shipmap.yaml", "code/gen.c"].map((p) => [p, read(path.join(work, p))]));
  cli("lint");
  check(Object.entries(snap).every(([p, v]) => read(path.join(work, p)) === v), "codelinks: lint leaves code and map untouched");

  for (const [tok, who] of [["dev-admin", "steward"], ["dev-moda-fw-agent", "agent"]]) {
    const params = { command: mcp_cmd()[0], args: mcp_cmd()[1], env: { ...env, QUADRA_URL: base, QUADRA_TOKEN: tok }, cwd: ROOT };
    const s = await mcp_session(params);
    try {
      await s.initialize();
      const names = new Set((await s.list_tools()).tools.map((t) => t.name));
      check(["quadra_code_lint", "quadra_code_link"].every((x) => names.has(x)), `codelinks: ${who} MCP lists quadra_code_lint and quadra_code_link`);
      const res = JSON.parse((await s.call_tool("quadra_code_lint", { repo: "pilot-fw", work, base: path.join(work, "base") })).content[0].text);
      check(eq(res?.failures, []) && py_in("summary", res), `codelinks: ${who} MCP quadra_code_lint matches the CLI (${pyrepr(truthy(res?.summary) ? res.summary : res?.error)})`);
    } finally {
      await s.close();
    }
  }
  const params = { command: mcp_cmd()[0], args: mcp_cmd()[1], env: { ...env, QUADRA_URL: base, QUADRA_TOKEN: "dev-admin" }, cwd: ROOT };
  const s = await mcp_session(params);
  try {
    await s.initialize();
    const res = JSON.parse((await s.call_tool("quadra_code_link", { repo: "pilot-fw", work, renames: { "pf:boot": "pf:idle" } })).content[0].text);
    check(eq((res?.renames ?? []).map((x) => [x.old, x.new]), [["pf:boot", "pf:idle"]]) && !py_in("spans", res), `codelinks: MCP quadra_code_link applies an explicit rename map (${pyrepr(truthy(res?.error) ? res.error : res?.summary)})`);
  } finally {
    await s.close();
  }
}
const UP = "https://example.org/onto/upper#";
const CEO = "https://example.org/onto/ce#";
const FWO = "https://example.org/onto/firmware#";
const TK = "https://example.org/data/ce/ticket/";
const FWD = "https://example.org/data/firmware/";
const REL = FWD + "release/";
const RDFS_LABEL = "http://www.w3.org/2000/01/rdf-schema#label";

function free_port(p) {
  while (!port_free(p)) p += 1;
  return p;
}

async function wait_http(url, proc = null, n = 600, log = null) {
  const upath = new URL(url).pathname;
  const c = new Http();
  try {
    for (const _ of range(n)) {
      if (proc !== null && proc.poll() !== null) return false;
      try {
        if ((await c.get(url)).status_code < 500 && (!truthy(log) || read(log).includes(`api GET ${upath} `))) return true;
      } catch (e) {
        if (!(e instanceof HTTPError)) throw e;
      }
      await asleep(0.025);
    }
  } finally {
    c.aclose();
  }
  return false;
}

class Teams {
  constructor(db, port) {
    this.db = db;
    this.procs = {};
    this.repos = path.join(SHOTS, "ontologies");
    this.cat_port = free_port(port);
    this.fw_port = free_port(this.cat_port + 1);
    this.ce_port = free_port(this.fw_port + 1);
    this.cat = `http://127.0.0.1:${this.cat_port}`;
    this.fw = `http://127.0.0.1:${this.fw_port}`;
    this.ce = `http://127.0.0.1:${this.ce_port}`;
    this.env = { ...process.env, QUADRA_PG_URL: db, DGS_ONTOLOGY_REPOS: this.repos, DGS_ONTOLOGY_CACHE: path.join(SHOTS, "ontology-cache"),
      DGS_CATALOG_URL: this.cat, DGS_CATALOG_TOKEN: "pilot-catalog", DGS_PEER_TOKEN: "dev-peer",
      DGS_FIRMWARE_URL: this.fw, DGS_CE_URL: this.ce };
  }

  async cli(...args) {
    let env = null;
    if (args.length && args.at(-1) !== null && typeof args.at(-1) === "object") {
      const last = args.pop();
      env = eq(Object.keys(last), ["env"]) ? last.env : last;
    } else if (args.length && args.at(-1) === null) args.pop();
    return await run(cli_cmd(...args), { cwd: ROOT, env: truthy(env) ? env : this.env });
  }

  spawn(name, args, env = null) {
    this.procs[name] = popen(cli_cmd(...args), { cwd: ROOT, env: truthy(env) ? env : this.env, log: path.join(SHOTS, `server-${name}.log`) });
    return this.procs[name];
  }

  async stop(name) {
    const p = this.procs[name] ?? null;
    delete this.procs[name];
    if (p) await p.stop(5);
  }

  async serve(name, schema, cfg, port, env = null) {
    const p = this.spawn(name, ["--schema", schema, "--config", cfg, "serve", "--port", String(port)], env);
    const ok = await wait_http(`http://127.0.0.1:${port}/api/login/fixtures`, p);
    if (!ok) throw new Error(`${name} server did not start: ${read(path.join(SHOTS, `server-${name}.log`)).slice(-800)}`);
  }

  async start() {
    let r = await this.cli("example-repos", "--out", this.repos);
    check(r.returncode === 0 && r.stdout.includes("v1.1.0"), `teams: example-repos builds tagged ontology repos ${r.stdout.slice(-300)} ${r.stderr.slice(-300)}`);
    this.spawn("catalog", ["catalog", "--port", String(this.cat_port), "--catalog-schema", "pilot_catalog", "--token", "pilot-catalog"]);
    await wait_http(this.cat + "/catalog", this.procs["catalog"]);
    const c = new Http();
    try {
      for (const sid of ["firmware", "ce"]) await c.request("DELETE", `${this.cat}/catalog/${sid}`, { headers: { Authorization: "Bearer pilot-catalog" } });
    } finally {
      c.aclose();
    }
    const fw_seeded = await ensure_seed(this.env, this.db, "dgs_fw");
    await this.serve("firmware", "dgs_fw", "examples/two-teams/firmware.yaml", this.fw_port);
    const ce_seeded = await ensure_seed(this.env, this.db, "dgs_ce");
    await this.serve("ce", "dgs_ce", "examples/two-teams/ce.yaml", this.ce_port);
    this.A = new Api(this.fw);
    this.B = new Api(this.ce);
    for (const [api, tok] of [[this.A, "dev-fw-lead"], [this.B, "dev-ce-lead"]]) {
      r = await api.as_(tok).post("/api/admin/reset", { json: { mark: "seed" } });
      check(r.status_code === 200, `teams: reset ${api.base} to seed (${r.status_code} ${r.text.slice(0, 200)})`);
    }
    await this.registered();
    return fw_seeded || ce_seeded;
  }

  async registered(want = ["ce", "firmware"], n = 400) {
    let d;
    const c = new Http();
    try {
      for (const _ of range(n)) {
        d = (await c.get(this.cat + "/catalog")).json();
        const eps = {};
        for (const e of d.servers) eps[e.server] = e.endpoint;
        if (want.every((s) => (eps[s] ?? "").startsWith(s === "firmware" ? this.fw : this.ce))) return d;
        await asleep(0.025);
      }
    } finally {
      c.aclose();
    }
    check(false, `teams: both servers register in the catalog ${pyrepr(d)}`);
    return d;
  }

  async close() {
    for (const api of [this.A ?? null, this.B ?? null]) {
      if (api) await api.close();
    }
    for (const n of Object.keys(this.procs)) await this.stop(n);
  }
}

async function propose(c, action, params, kw = {}) {
  const r = await c.post("/api/changesets", { json: { action, params, ...kw } });
  return [r.status_code, await j(r)];
}

async function g_ontology(T) {
  const ce = T.B.as_("dev-ce-lead");
  const o = await j(await ce.get("/api/ontology"));
  const pins = {};
  for (const p of o.pins ?? []) pins[p.name] = [p.ref, p.upper];
  check(eq(pins, { ce: ["v1.0.0", false], upper: ["v1.0.0", true] }) && o.terms.classes === 6, `ontology: CE pins ce@v1.0.0 and the upper ontology it imports ${pyrepr(pins)} ${pyrepr(o.terms)}`);
  const g = await j(await ce.get("/api/graphs"));
  const ro = {};
  for (const x of g.items) ro[x.key] = x.read_only;
  check(eq(ro, { logs: false, tickets: false, "ontology/ce": true, "ontology/upper": true }), `ontology: ontology graphs listed read-only beside data graphs ${pyrepr(ro)}`);
  const q = await j(await ce.post("/api/query", { json: { query: `ASK { GRAPH ?g { <${CEO}Ticket> <http://www.w3.org/2000/01/rdf-schema#subClassOf> <${UP}Ticket> } }` } }));
  check(q?.boolean === true, `ontology: pinned ontology is queryable with SPARQL ${pyrepr(q)}`);
  const cases = [
    ["createTerm", { iri: TK + "Kind", type: "http://www.w3.org/2002/07/owl#Class", label: "Kind" }, "schema"],
    ["sparqlUpdate", { update: `INSERT DATA { GRAPH <https://example.org/data/ce/graph/tickets> { <${CEO}Escalated> <http://www.w3.org/2000/01/rdf-schema#subClassOf> <${CEO}Ticket> } }` }, "schema"],
    ["sparqlUpdate", { update: `INSERT DATA { GRAPH <https://example.org/data/ce/graph/ontology/ce> { <${CEO}High> <${RDFS_LABEL}> "Urgent" } }` }, "read-only"],
    ["addValue", { term: TK + "T-1001", property: CEO + "priority", value: "P1" }, "not defined"],
    ["setValue", { term: TK + "T-1002", property: CEO + "severity", value: CEO + "Critical" }, "not defined"],
    ["createTerm", { iri: TK + "T-1009", type: CEO + "Escalation", label: "x" }, "not defined"],
  ];
  let st, d;
  for (const [action, params, why] of cases) {
    [st, d] = await propose(ce, action, params);
    check(st === 400 && py_in(why, truthy(d?.error) ? d.error : ""), `ontology: ${action} ${why} rejected (${st} ${pyrepr(d).slice(0, 240)})`);
  }
  [st, d] = await propose(ce, "sparqlUpdate", { update: `INSERT DATA { GRAPH <https://example.org/data/ce/graph/tickets> { <${TK}T-1004> a <${CEO}Ticket> ; <${RDFS_LABEL}> "Fan curve ignores profile" ; <${CEO}severity> <${CEO}Low> } }` });
  const shacl = (d.checks ?? []).filter((c) => c.name === "SHACL");
  check(st === 201 && truthy(shacl) && shacl[0].state === "failure" && shacl[0].details.some((v) => py_in("observed in", v.message ?? "")),
    `ontology: a ticket without a release fails the pinned SHACL shape (${st} ${pyrepr(shacl).slice(0, 300)})`);
  const art = await j(await ce.post("/api/artifacts", { content: Buffer.from(`<${TK}T-1005> a <${CEO}Ticket> ; <${RDFS_LABEL}> "x" ; <${CEO}severity> <${CEO}Low> .\n`),
    headers: { "content-type": "application/octet-stream" } }));
  [st, d] = await propose(ce, "importRdf", { artifact: art?.artifact, filename: "bad.nt" });
  check(st === 400 && py_in("observed in", truthy(d?.error) ? d.error : ""), `ontology: a load that breaks a shape is refused whole (${st} ${pyrepr(d).slice(0, 240)})`);
  const r = await ce.post("/api/admin/migrate", { json: { items: [{ message: "bad", update: `INSERT DATA { GRAPH <https://example.org/data/ce/graph/tickets> { <${TK}T-1006> <${CEO}flavor> "x" } }` }] } });
  check(r.status_code === 400 && r.text.includes("not defined"), `ontology: admin bulk loads are validated too (${r.status_code} ${r.text.slice(0, 200)})`);
  const t = await j(await ce.get("/api/terms", { params: { iri: CEO + "Ticket" } }));
  d = await j(await ce.get("/api/terms", { params: { iri: TK + "T-1001" } }));
  check(t?.read_only === true && d?.read_only === false, `ontology: ontology terms are read-only, data terms editable ${pyrepr(t?.read_only)} ${pyrepr(d?.read_only)}`);
  const s = await j(await ce.get("/api/session"));
  check(s.instance.prefixes?.ce === CEO && s.instance.prefixes?.up === UP, "ontology: ontology prefixes come from the ontology repos");
  await ce.post("/api/admin/reset", { json: { mark: "seed" } });
}

async function g_graphs(T) {
  const fw = T.A.as_("dev-fw-lead");
  let g = await j(await fw.get("/api/graphs", { params: { kind: "release" } }));
  check(eq(g.items.map((x) => x.key), ["release/1.2.2", "release/1.2.3", "release/1.2.4"]) && g.items.every((x) => x.triples > 0)
    && eq(g.items.map((x) => x.label), ["Release 1.2.2", "Release 1.2.3", "Release 1.2.4"]), `graphs: one data graph per release, labels from config ${pyrepr(g.items)}`);
  check(eq(g.kinds, [{ kind: "release", label: "Release", multiple: true }]), `graphs: graph kinds from config ${pyrepr(g.kinds)}`);
  let q = await j(await fw.post("/api/query", { json: { query: `SELECT ?g (COUNT(?f) AS ?n) WHERE { GRAPH ?g { ?f a <${FWO}Function> } } GROUP BY ?g ORDER BY ?g` } }));
  const counts = (q.rows ?? []).map((r) => parseInt(r[1].value, 10));
  check(eq(counts, [2, 3, 4]), `graphs: the same feature map differs per release graph ${pyrepr(counts)}`);
  let [st, d] = await propose(fw, "setValue", { term: FWD + "feature-rail-gating", property: RDFS_LABEL, value: "x" });
  check(st === 400 && py_in("name the graph", truthy(d?.error) ? d.error : ""), `graphs: edits to per-release data name their graph (${st} ${pyrepr(d).slice(0, 200)})`);
  [st, d] = await propose(T.A.as_("dev-fw-engineer"), "setValue", { graph: "release/1.2.3", term: FWD + "feature-rail-gating", property: RDFS_LABEL, value: "Rail gating v2" });
  check(st === 201 && eq(d?.graphs, ["release/1.2.3"]) && eq((d.required ?? []).map((r) => r.group), ["firmware-leads"]),
    `graphs: engineer's edit touches only release/1.2.3 and needs the release steward (${st} ${pyrepr(d?.graphs)} ${pyrepr(d?.required)})`);
  const a = await j(await fw.post(`/api/changesets/${d?.ref ?? "None"}/approve`, { json: {} }));
  check(a?.status === "applied", `graphs: steward approval applies the edit (${pyrepr(a?.status)})`);
  q = await j(await fw.post("/api/query", { json: { query: `SELECT ?g ?l WHERE { GRAPH ?g { <${FWD}feature-rail-gating> <${RDFS_LABEL}> ?l } } ORDER BY ?g` } }));
  const labels = q.rows.map((r) => r[1].value);
  check(eq(labels, ["Rail gating", "Rail gating v2", "Rail gating"]), `graphs: other release graphs keep their label ${pyrepr(labels)}`);
  const nt = Buffer.from(`<${REL}1.2.5> a <${FWO}FirmwareRelease> ; <${RDFS_LABEL}> "Release 1.2.5" ; <${FWO}version> "1.2.5" .\n`
    + `<${FWD}feature-rail-gating> a <${FWO}Feature> ; <${RDFS_LABEL}> "Rail gating" .\n`);
  const bot = T.A.as_("dev-fw-release-bot");
  let art = await j(await bot.post("/api/artifacts", { content: nt, headers: { "content-type": "application/octet-stream" } }));
  const sha = art?.artifact;
  [st, d] = await propose(bot, "importRdf", { artifact: sha, graph: "release/1.2.5", filename: "release-1.2.5.nt" });
  check(st === 201 && d?.status === "applied" && eq(d?.graphs, ["release/1.2.5"]), `graphs: release bot loads a new release graph without review (${st} ${pyrepr(d?.status)} ${pyrepr(d?.graphs)} ${pyrepr(d?.error).slice(0, 200)})`);
  g = await j(await fw.get("/api/graphs", { params: { kind: "release" } }));
  check(g.items.map((x) => x.key).includes("release/1.2.5"), "graphs: the new release graph is listed");
  let cat = await T.registered();
  let fwe = cat.servers.find((e) => e.server === "firmware") ?? {};
  for (const _ of range(200)) {
    if ((fwe.graphs ?? []).map((x) => x.key).includes("release/1.2.5")) break;
    await asleep(0.025);
    const hc = new Http();
    try {
      cat = (await hc.get(T.cat + "/catalog")).json();
    } finally {
      hc.aclose();
    }
    fwe = cat.servers.find((e) => e.server === "firmware") ?? {};
  }
  check((fwe.graphs ?? []).map((x) => x.key).includes("release/1.2.5"), `graphs: catalog lists the new release graph ${pyrepr((fwe.graphs ?? []).map((x) => x.key))}`);
  const bad = Buffer.from(`<${REL}1.2.6> a <${FWO}FirmwareRelease> ; <${RDFS_LABEL}> "Release 1.2.6" ; <${FWO}version> "v1.2" .\n`);
  art = await j(await bot.post("/api/artifacts", { content: bad, headers: { "content-type": "application/octet-stream" } }));
  [st, d] = await propose(bot, "importRdf", { artifact: art?.artifact, graph: "release/1.2.6" });
  check(st === 400 && ((truthy(d?.error) ? d.error : "").toLowerCase() + pyrepr(d?.checks)).includes("pattern"), `graphs: a release whose version breaks the shape is refused (${st} ${pyrepr(d).slice(0, 240)})`);
  [st, d] = await propose(bot, "importRdf", { artifact: sha, graph: "release/bad name" });
  check(st === 400, `graphs: graph names are checked (${st})`);
  await fw.post("/api/admin/reset", { json: { mark: "seed" } });
  g = await j(await fw.get("/api/graphs", { params: { kind: "release" } }));
  check(eq(g.items.map((x) => x.key), ["release/1.2.2", "release/1.2.3", "release/1.2.4"]), `graphs: reset to seed drops graphs created after it ${pyrepr(g.items.map((x) => x.key))}`);
}

async function g_catalog(T) {
  let d, rz;
  const c = new Http();
  try {
    d = (await c.get(T.cat + "/catalog")).json();
    const r = await c.put(T.cat + "/catalog/x", { json: { server: "x" } });
    check(r.status_code === 401, `catalog: registration needs the catalog token (${r.status_code})`);
    rz = (await c.get(T.cat + "/catalog/resolve", { params: { iri: REL + "1.2.3" } })).json();
  } finally {
    c.aclose();
  }
  const by = {};
  for (const e of d.servers) by[e.server] = e;
  check(eq(new Set(Object.keys(by)), new Set(["firmware", "ce"])) && by.firmware.endpoint === T.fw + "/sparql" && by.ce.endpoint === T.ce + "/sparql",
    `catalog: both servers list their SPARQL endpoints ${pyrepr(Object.entries(by).map(([k, v]) => [k, v?.endpoint]))}`);
  check(eq(by.ce.graphs.map((g) => g.key), ["logs", "tickets"]) && eq(by.firmware.namespaces, [FWD]), `catalog: graphs and namespaces per server ${pyrepr(by.ce.graphs.map((g) => g.key))} ${pyrepr(by.firmware.namespaces)}`);
  check(eq(new Set(by.ce.ontology.map((p) => JSON.stringify([p.name, p.ref, p.upper]))), new Set([JSON.stringify(["ce", "v1.0.0", false]), JSON.stringify(["upper", "v1.0.0", true])]))
    && eq(new Set(by.ce.ontology.filter((p) => p.name === "upper").map((p) => p.commit)), new Set(by.firmware.ontology.filter((p) => p.name === "upper").map((p) => p.commit))),
    "catalog: both teams pin the same upper ontology commit");
  check(rz?.server === "firmware", `catalog: resolves an IRI to the server that owns it ${pyrepr(rz)}`);
  const ce = T.B.as_("dev-ce-lead");
  const api = await j(await ce.get("/api/catalog"));
  check(api?.registered === true && (api.servers ?? []).length === 2, `catalog: /api/catalog shows registration and peers ${pyrepr(api).slice(0, 200)}`);
  const cases = [[REL + "1.9.9", "does not exist in Firmware"], ["https://elsewhere.example.net/release/1", "no namespace listed in the catalog"]];
  let st, dd;
  for (const [iri, why] of cases) {
    [st, dd] = await propose(ce, "addValue", { term: TK + "T-1003", property: UP + "fixedIn", value: iri });
    check(st === 400 && py_in(why, truthy(dd?.error) ? dd.error : ""), `catalog: link to ${iri} refused (${st} ${pyrepr(dd).slice(0, 200)})`);
  }
  [st, dd] = await propose(ce, "addValue", { term: TK + "T-1003", property: UP + "fixedIn", value: REL + "1.2.4" });
  const links = (dd.checks ?? []).filter((x) => x.name === "Links");
  check(st === 201 && truthy(links) && links[0].state === "success", `catalog: link to a release the firmware server holds passes (${st} ${pyrepr(links)})`);
  [st, dd] = await propose(ce, "addValue", { term: TK + "T-1003", property: CEO + "similarTo", value: TK + "T-1001" });
  check(st === 201, `catalog: links inside the team need no catalog (${st} ${pyrepr(dd).slice(0, 200)})`);
  await T.stop("firmware");
  [st, dd] = await propose(ce, "addValue", { term: TK + "T-1002", property: UP + "about", value: FWD + "feature-clock-ramp" });
  check(st === 400 && py_in("did not answer", truthy(dd?.error) ? dd.error : ""), `catalog: link checks fail closed when the owner is down (${st} ${pyrepr(dd).slice(0, 200)})`);
  await T.serve("firmware", "dgs_fw", "examples/two-teams/firmware.yaml", T.fw_port);
  await ce.post("/api/admin/reset", { json: { mark: "seed" } });
}

const FED_Q = `PREFIX up: <${UP}>
PREFIX fw: <${FWO}>
SELECT ?t ?rel ?fn ?file WHERE {
  ?t up:observedIn ?rel ; up:about ?feat .
  SERVICE <%s> { GRAPH ?g { ?rel a fw:FirmwareRelease . ?fn fw:implements ?feat ; fw:sourceFile ?file } }
} ORDER BY ?t ?fn`;

async function g_federate(T) {
  const ce = T.B.as_("dev-ce-lead");
  const tail = (s, sep) => s.slice(s.lastIndexOf(sep) + 1);
  let r = await j(await ce.post("/api/query", { json: { query: FED_Q.replace("%s", () => T.fw + "/sparql") } }));
  const rows = (r.rows ?? []).map((x) => [tail(x[0].iri, "/"), tail(x[1].iri, "/"), tail(x[2].iri, "-")]);
  check(eq(rows, [["T-1001", "1.2.3", "rail_enable"], ["T-1001", "1.2.3", "rail_gate_wake"], ["T-1002", "1.2.2", "rail_enable"],
    ["T-1003", "1.2.4", "clk_ramp_limit"], ["T-1003", "1.2.4", "clk_ramp_step"]]),
  `federate: SERVICE joins each ticket to the functions of the release it was seen on ${pyrepr(rows)} ${pyrepr(r?.error)}`);
  r = await j(await ce.post("/api/query", { json: { query: FED_Q.replace("%s", () => "http://127.0.0.1:9/sparql") } }));
  check(py_in("not a catalog endpoint", truthy(r?.error) ? r.error : ""), `federate: SERVICE only reaches catalog endpoints ${pyrepr(r?.error)}`);
  let q = FED_Q.replace("SERVICE <%s>", "SERVICE SILENT <%s>").replace("%s", () => "http://127.0.0.1:9/sparql");
  r = await j(await ce.post("/api/query", { json: { query: q } }));
  check((truthy(r?.rows) ? r.rows : []).length === 3 && r.rows.every((x) => x[2] === null) && !truthy(r?.error), `federate: SERVICE SILENT on a failing endpoint joins as one empty solution ${pyrepr(r).slice(0, 200)}`);
  q = `PREFIX up: <${UP}> SELECT ?t ?n WHERE { ?t up:observedIn ?rel . OPTIONAL { SERVICE <${T.fw}/sparql> { ?rel <${FWO}version> ?n . FILTER(?n = "1.2.3") } } } ORDER BY ?t`;
  r = await j(await ce.post("/api/query", { json: { query: q } }));
  const got = (r.rows ?? []).map((x) => [tail(x[0].iri, "/"), (truthy(x[1]) ? x[1] : {}).value ?? null]);
  check(eq(got, [["T-1001", "1.2.3"], ["T-1002", null], ["T-1003", null]]), `federate: SERVICE inside OPTIONAL keeps unmatched tickets ${pyrepr(got)} ${pyrepr(r?.error)}`);
  const c = new Http();
  try {
    let rr = await c.post(T.ce + "/sparql", { data: { query: FED_Q.replace("%s", () => T.fw + "/sparql") }, headers: { Authorization: "Bearer dev-peer", Accept: "application/sparql-results+json" } });
    const b = rr.status_code === 200 ? rr.json() : {};
    check((b.results ?? {}).bindings?.length === 5, `federate: the SPARQL endpoint answers federated queries for peers (${rr.status_code} ${rr.text.slice(0, 200)})`);
    rr = await c.post(T.ce + "/sparql", { data: { update: `INSERT DATA { GRAPH <https://example.org/data/ce/graph/tickets> { <${TK}T-1001> <${RDFS_LABEL}> "x" } }` },
      headers: { Authorization: "Bearer dev-peer" } });
    check(rr.status_code === 403, `federate: peer token reads only (${rr.status_code} ${rr.text.slice(0, 120)})`);
  } finally {
    c.aclose();
  }
  q = `SELECT ?n WHERE { SERVICE <${T.ce}/sparql> { SERVICE <${T.fw}/sparql> { <${REL}1.2.4> <${FWO}version> ?n } } }`;
  r = await j(await ce.post("/api/query", { json: { query: q } }));
  check(eq((r.rows ?? []).map((x) => x[0].value), ["1.2.4"]), `federate: nested SERVICE runs at the remote ${pyrepr(r).slice(0, 200)}`);
}

async function g_teamui(T) {
  const browser = await launch();
  try {
    const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 } });
    await ctx.addCookies([{ name: "quadra_token", value: "dev-ce-lead", url: T.ce }]);
    const pg = await ctx.newPage();
    const errs = [];
    pg.on("pageerror", (e) => errs.push(e.message));
    await nav(pg, T.ce, "/term?iri=" + quote(CEO + "Ticket"), "term");
    const gm = async () => await pg.$$eval("#tgraph [data-gm]", (els) => els.map((e) => [e.dataset.gm, new URL(e.href).searchParams.get("mode"), new URL(e.href).searchParams.get("iri")]));
    let m = await gm();
    check(eq(m, [["s", "s", CEO + "Ticket"]]) && (await pg.isVisible(".th h1")), `teamui: ontology class page jumps to the Schema graph ${pyrepr(m)}`);
    await nav(pg, T.ce, "/term?iri=" + quote(TK + "T-1001"), "term");
    m = await gm();
    check(eq(m, [["i", "i", TK + "T-1001"], ["s", "s", CEO + "Ticket"]]), `teamui: ticket page jumps to its Instance graph or its class Schema ${pyrepr(m)}`);
    await pg.screenshot({ path: path.join(SHOTS, "teamui-ticket.png") });
    await nav(pg, T.ce, "/search?q=rail", "search");
    check((await pg.locator(".row").count()) >= 2, "teamui: search finds tickets");
    await ctx.close();
    await browser.close();
    check(!truthy(errs), `teamui: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    if (browser.isConnected()) await browser.close();
  }
}
const WB_CONTRAST_JS = String.raw`
() => {
  const cv = document.createElement('canvas'); cv.width = cv.height = 1;
  const cx = cv.getContext('2d', { willReadFrequently: true });
  const cache = new Map();
  const rgba = (c) => {
    if (cache.has(c)) return cache.get(c);
    cx.clearRect(0, 0, 1, 1); cx.fillStyle = '#000'; cx.fillStyle = c; cx.fillRect(0, 0, 1, 1);
    const d = cx.getImageData(0, 0, 1, 1).data;
    const v = [d[0], d[1], d[2], d[3] / 255];
    cache.set(c, v);
    return v;
  };
  const over = (top, bot) => { const a = top[3] + bot[3] * (1 - top[3]); if (!a) return [0, 0, 0, 0]; return [0, 1, 2].map((i) => (top[i] * top[3] + bot[i] * bot[3] * (1 - top[3])) / a).concat([a]); };
  const lum = (c) => { const f = (v) => { v /= 255; return v <= 0.03928 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4); }; return 0.2126 * f(c[0]) + 0.7152 * f(c[1]) + 0.0722 * f(c[2]); };
  const bgOf = (el) => {
    const layers = [];
    for (let e = el; e && e.nodeType === 1; e = e.parentElement) {
      const c = rgba(getComputedStyle(e).backgroundColor);
      if (c[3] > 0) layers.push(c);
      if (c[3] >= 1) break;
    }
    let acc = rgba(getComputedStyle(document.body).backgroundColor);
    if (acc[3] < 1) acc = over(acc, [255, 255, 255, 1]);
    for (let i = layers.length - 1; i >= 0; i--) acc = over(layers[i], acc);
    return acc;
  };
  const fails = [];
  let n = 0;
  const walker = document.createTreeWalker(document.body, NodeFilter.SHOW_TEXT);
  const seen = new Set();
  while (walker.nextNode()) {
    const t = walker.currentNode;
    if (!t.nodeValue.trim()) continue;
    const el = t.parentElement;
    if (!el || seen.has(el) || el.closest('svg, [disabled], [aria-hidden="true"], option, .hidden')) continue;
    seen.add(el);
    if (!el.checkVisibility({ opacityProperty: true, visibilityProperty: true })) continue;
    const r = el.getBoundingClientRect();
    if (!r.width || !r.height || r.bottom < 0 || r.top > innerHeight || r.right < 0 || r.left > innerWidth) continue;
    const cs = getComputedStyle(el);
    if (cs.color === 'rgba(0, 0, 0, 0)' || parseFloat(cs.opacity) < 1) continue;
    const bg = bgOf(el);
    const fg = over(rgba(cs.color), bg);
    const a = lum(fg), b = lum(bg);
    const ratio = (Math.max(a, b) + 0.05) / (Math.min(a, b) + 0.05);
    const size = parseFloat(cs.fontSize), bold = +cs.fontWeight >= 700;
    const need = size >= 24 || (size >= 18.66 && bold) ? 3 : 4.5;
    n++;
    if (ratio < need - 0.005) fails.push({ text: t.nodeValue.trim().slice(0, 40), ratio: +ratio.toFixed(2), need, cls: (el.className && el.className.baseVal === undefined ? el.className : '') || el.tagName, color: cs.color });
  }
  return { n, fails };
}
`;

const WB_FORM_JS = String.raw`
() => {
  const cv = document.createElement('canvas'); cv.width = cv.height = 1;
  const cx = cv.getContext('2d', { willReadFrequently: true });
  const rgba = (c) => { cx.clearRect(0, 0, 1, 1); cx.fillStyle = '#000'; cx.fillStyle = c; cx.fillRect(0, 0, 1, 1); const d = cx.getImageData(0, 0, 1, 1).data; return [d[0], d[1], d[2], d[3] / 255]; };
  const over = (t, b) => { const a = t[3] + b[3] * (1 - t[3]); if (!a) return [0, 0, 0, 0]; return [0, 1, 2].map((i) => (t[i] * t[3] + b[i] * b[3] * (1 - t[3])) / a).concat([a]); };
  const lum = (c) => { const f = (v) => { v /= 255; return v <= 0.03928 ? v / 12.92 : Math.pow((v + 0.055) / 1.055, 2.4); }; return 0.2126 * f(c[0]) + 0.7152 * f(c[1]) + 0.0722 * f(c[2]); };
  const ratio = (a, b) => { const x = lum(a), y = lum(b); return (Math.max(x, y) + 0.05) / (Math.min(x, y) + 0.05); };
  const bgOf = (el) => { const L = []; for (let e = el; e && e.nodeType === 1; e = e.parentElement) { const c = rgba(getComputedStyle(e).backgroundColor); if (c[3] > 0) L.push(c); if (c[3] >= 1) break; } let acc = rgba(getComputedStyle(document.body).backgroundColor); if (acc[3] < 1) acc = over(acc, [255, 255, 255, 1]); for (let i = L.length - 1; i >= 0; i--) acc = over(L[i], acc); return acc; };
  const gray = (c) => c[3] > 0 && Math.max(c[0], c[1], c[2]) - Math.min(c[0], c[1], c[2]) <= 3 && c[0] < 250;
  const accent = rgba(getComputedStyle(document.documentElement).getPropertyValue('--accent').trim());
  const fails = [];
  let n = 0, focused = 0;
  const els = [...document.querySelectorAll('input:not([type=hidden]), select, textarea')].filter((e) => e.checkVisibility({ opacityProperty: true, visibilityProperty: true }) && e.getBoundingClientRect().width > 0);
  for (const el of els) {
    n++;
    const id = el.id || el.getAttribute('placeholder') || el.className || el.tagName;
    const cs = getComputedStyle(el);
    const own = rgba(cs.backgroundColor);
    if (gray(own)) fails.push({ id, what: 'gray background', c: cs.backgroundColor });
    const box = el.type === 'checkbox' || el.type === 'radio';
    if (box) { if (cs.appearance !== 'none') fails.push({ id, what: 'native ' + el.type }); continue; }
    const bg = bgOf(el);
    if (gray(bg)) fails.push({ id, what: 'gray field', c: bg.join(',') });
    const fg = rgba(cs.color);
    if (!el.disabled && fg[3] > 0 && (el.value || el.tagName === 'SELECT')) { const r = ratio(over(fg, bg), bg); if (r < 4.495) fails.push({ id, what: 'text', r: +r.toFixed(2) }); }
    if (!el.disabled && el.placeholder && !el.value) { const pc = rgba(getComputedStyle(el, '::placeholder').color); const r = ratio(over(pc, bg), bg); if (r < 4.495) fails.push({ id, what: 'placeholder', r: +r.toFixed(2) }); }
    if (!el.disabled && parseFloat(cs.borderTopWidth) > 0 && cs.borderTopStyle !== 'none' && !el.style.border) {
      el.focus({ preventScroll: true });
      const b = rgba(getComputedStyle(el).borderTopColor);
      el.blur();
      focused++;
      if ([0, 1, 2].some((i) => Math.abs(b[i] - accent[i]) > 2)) fails.push({ id, what: 'focus border', c: b.join(',') });
    }
  }
  return { n, focused, fails };
}
`;

const WB_VIEWS = [["workbench", "/", "wb"], ["search", "/search?q=rail", "search"], ["term", "/term?iri=" + quote("https://example.org/data/ce/ticket/T-1001"), "term"],
  ["approvals", "/approvals", "approvals"], ["changesets", "/changesets", "changesets"], ["query", "/query", "query"], ["versions", "/versions", "versions"],
  ["rules", "/rules", "rules"], ["workspaces", "/workspaces", "workspaces"], ["deprecations", "/deprecations", "deprecations"], ["audit", "/audit", "audit"]];
const WB_SIZES = [[1440, 900], [1024, 768], [390, 844]];

function wb_rsplit1(s, sep) {
  const i = s.lastIndexOf(sep);
  return s.slice(i + 1);
}

function wb_err_str(e) {
  return String(e && e.message !== undefined ? e.message : e);
}

async function pseq(pg, p) {
  return Math.trunc(Number(await pg.evaluate(`+(document.querySelector('[data-p=${p}]') || {dataset: {}}).dataset.seq || 0`)));
}

async function wait_p(pg, p, after, timeout = 8000) {
  await pg.waitForFunction(`([a]) => +(document.querySelector('[data-p=${p}]') || {dataset: {}}).dataset.seq > a`, [after], { timeout });
}

async function wb_ctx(browser, base, w, h, theme) {
  const ctx = await browser.newContext({ viewport: { width: w, height: h }, acceptDownloads: true });
  ctx.setDefaultTimeout(8000);
  await ctx.addCookies([{ name: "quadra_token", value: "dev-ce-lead", url: base }]);
  await ctx.addInitScript(`if (!sessionStorage.getItem('pilot-init')) { sessionStorage.setItem('pilot-init', '1'); localStorage.clear(); localStorage.setItem('quadra.theme', '${theme}'); }`);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  return [ctx, pg, errs];
}

async function wb_open(pg, base, p = "/") {
  const s = await seq(pg);
  await pg.goto(base + p);
  await wait_ready(pg, "wb", s === 0 ? 0 : -1);
}

async function wb_cells(pg, col = 0) {
  return await pg.$$eval(`#wbout tbody tr td:nth-child(${col + 1})`, "els => els.map(e => e.textContent.trim())");
}

async function g_wb_flow(browser, base, ce) {
  const [ctx, pg, errs] = await wb_ctx(browser, base, 1440, 900, "dark");
  try {
    await wb_open(pg, base);
    check((await pg.getAttribute("html", "data-theme")) === "dark", "wb: dark theme is the default");
    const stats = await pg.innerText("#wbstats");
    const g = await j(await ce.get("/api/graphs"));
    const want = sum((g.items ?? []).map((x) => x.triples ?? 0));
    check(stats === `${want.toLocaleString("en-US")} triples · ${sum((g.items ?? []).map((x) => x.graphs ?? 1)).toLocaleString("en-US")} graphs`, `wb: header counts triples and named graphs from /api/graphs ${pyrepr(stats)}`);
    check((await pg.innerText("#wbdsid")) === "ce" && (await pg.innerText("#wbdsat")).startsWith("@ v"), "wb: dataset pill shows the server and version");

    const api_count = async (qs) => {
      const r = await j(await ce.post("/api/query", { json: { query: qs } }));
      return parseInt(r.rows[0][0].value, 10);
    };
    const n_cls = await api_count('SELECT (COUNT(DISTINCT ?x) AS ?n) WHERE { { ?x a <http://www.w3.org/2002/07/owl#Class> } UNION { ?x a <http://www.w3.org/2000/01/rdf-schema#Class> } UNION { ?i a ?x FILTER(!STRSTARTS(STR(?x), "http://www.w3.org/")) } }');
    const n_ind = await api_count('SELECT (COUNT(DISTINCT ?x) AS ?n) WHERE { ?x a ?c FILTER(!STRSTARTS(STR(?c), "http://www.w3.org/") && isIRI(?x)) }');
    const sec = await pg.$$eval("#wbcat .wb-sec", "els => Object.fromEntries(els.map(e => [e.dataset.sec, +e.querySelector('[data-count]').textContent.replace(/,/g, '')]))");
    check(sec?.classes === n_cls && sec?.individuals === n_ind && parseInt((await pg.innerText("#wbcattotal")).replace(",", ""), 10) === sum(Object.values(sec)),
      `wb: catalog section counts match SPARQL counts and add up to the header ${pyrepr(sec)} ${n_cls} ${n_ind}`);
    let tk = pg.locator(`#wbcat [data-kind=classes][data-item='${CEO}Ticket'] .n`);
    check((await tk.count()) === 1 && (await tk.innerText()) === "3", "wb: ce:Ticket lists its 3 instances");
    const peek = await pg.locator("#wbcat [data-sec=individuals] .wb-item").count();
    check(peek === Math.min(5, n_ind) && (n_ind <= 5 || (await pg.locator("#wbcat [data-all=individuals]").count()) === 1), `wb: sections show the first rows and an All link ${peek}`);
    let s = await pseq(pg, "catalog");
    await pg.click("#wbcat [data-all=individuals]");
    await wait_p(pg, "catalog", s);
    check((await pg.locator("#wbcat .wb-item").count()) === Math.min(n_ind, 50) && (await pg.locator("#wbcat [data-back]").count()) === 1, "wb: All opens the full section list");
    s = await pseq(pg, "catalog");
    await pg.click("#wbcat [data-back]");
    await wait_p(pg, "catalog", s);
    s = await pseq(pg, "catalog");
    await pg.fill("#wbcatq", "ticket");
    await wait_p(pg, "catalog", s);
    let names = await pg.$$eval("#wbcat .wb-item", "els => els.map(e => e.title.toLowerCase())");
    check(truthy(names) && names.every((x) => x.includes("ticket")), `wb: catalog search filters every section ${pyrepr(names.slice(0, 4))}`);
    s = await pseq(pg, "catalog");
    await pg.fill("#wbcatq", "");
    await wait_p(pg, "catalog", s);
    s = await pseq(pg, "catalog");
    await pg.click("#wbpfx");
    await pg.click(".wb-menu.pfx [data-pv='log']");
    await wait_p(pg, "catalog", s);
    names = await pg.$$eval("#wbcat .wb-item .nm", "els => els.map(e => e.textContent)");
    check(truthy(names) && names.every((x) => x.startsWith("log:")), `wb: prefix choice keeps that namespace ${pyrepr(names.slice(0, 4))}`);
    s = await pseq(pg, "catalog");
    await pg.click("#wbpfx");
    await pg.click(".wb-menu.pfx [data-pv='!unused']");
    await wait_p(pg, "catalog", s);
    check((await pg.locator("#wbcat [data-sec=individuals]").count()) === 0 && (await pg.locator("#wbcat [data-sec=classes]").count()) === 1, "wb: Unused lists declared terms only");
    s = await pseq(pg, "catalog");
    await pg.click("#wbpfx");
    await pg.click(".wb-menu.pfx [data-pv='']");
    await wait_p(pg, "catalog", s);

    s = await pseq(pg, "query");
    await pg.click(`#wbcat [data-kind=classes][data-item='${CEO}Ticket']`);
    await wait_p(pg, "query", s);
    const active = await pg.innerText("#wbtabs .wb-tab.on .nm");
    const rows = await wb_cells(pg);
    check(active === "Instances of ce:Ticket" && eq(sorted(rows), ["t:T-1001", "t:T-1002", "t:T-1003"]) && (await pg.innerText("#wbcnt")) === "3 rows",
      `wb: a catalog class opens and runs its instance query ${pyrepr(active)} ${pyrepr(rows)}`);
    const pv_tabs = await pg.locator("#wbtabs .wb-tab").count();
    check((await pg.locator("#wbtabs .wb-tab.on.pv").count()) === 1 && (await pg.$eval("#wbtabs .wb-tab.on .nm", "e => getComputedStyle(e).fontStyle")) === "italic" && (await pg.locator("#wbgraph.hidden").count()) === 1,
      "wb: a catalog click opens an italic preview tab");
    s = await pseq(pg, "query");
    await pg.click("#wbcat [data-sec=individuals] .wb-item >> nth=0");
    await wait_p(pg, "query", s);
    const pv_nm = await pg.innerText("#wbtabs .wb-tab.on .nm");
    check((await pg.locator("#wbtabs .wb-tab").count()) === pv_tabs && pv_nm.startsWith("Facts of ") && (await pg.locator("#wbtabs .wb-tab.on.pv").count()) === 1 && (await wb_cells(pg)).length > 0,
      `wb: the next catalog click replaces the preview tab and runs it ${pyrepr(pv_nm)}`);

    s = await pseq(pg, "query");
    await pg.click("#wbnew");
    await wait_p(pg, "query", s);
    const tabs = await pg.locator("#wbtabs .wb-tab").count();
    await pg.fill("#wbsrc", "SELECT ?s ?p ?o WHERE { ?s ?p ?o }");
    check((await pg.locator("#wbhl .hl-k").count()) >= 2 && (await pg.innerText("#wbgut")).trim() === "1", "wb: editor highlights SPARQL with line numbers");
    s = await pseq(pg, "query");
    await pg.press("#wbsrc", "Control+Enter");
    await wait_p(pg, "query", s);
    const total = parseInt(split(await pg.innerText("#wbcnt"))[0].replace(/,/g, ""), 10);
    let r = await j(await ce.post("/api/query", { json: { query: "SELECT (COUNT(*) AS ?n) WHERE { ?s ?p ?o }" } }));
    check(total === parseInt(r.rows[0][0].value, 10) && (await pg.locator("#wbout tbody tr").count()) === 50 && tabs >= 2,
      `wb: Ctrl+Enter runs the query; total from the server, 50 rows a page ${total}`);
    check((await pg.innerText("#wbpager [data-range]")) === `1–50 of ${total.toLocaleString("en-US")}` && (await pg.locator("#wbpager [data-pg]").count()) >= 4, "wb: results pager shows the range and pages");
    s = await pseq(pg, "query");
    await pg.click("#wbpager [data-pg='2']");
    await wait_p(pg, "query", s);
    check((await pg.innerText("#wbpager [data-range]")).startsWith("51–"), "wb: page 2 shows rows 51 onward");
    s = await pseq(pg, "query");
    await pg.click("#wbout th [data-sort=s]");
    await wait_p(pg, "query", s);
    const col = await pg.$$eval("#wbout tbody tr td:first-child a", "els => els.map(e => e.title)");
    check(eq(col, sorted(col)) && (await pg.innerText("#wbpager [data-range]")).startsWith("1–"), `wb: a column header sorts on the server from page 1 ${pyrepr(col.slice(0, 3))}`);
    s = await pseq(pg, "query");
    await pg.fill("#wbfilter", "t-100");
    await wait_p(pg, "query", s);
    const fr = await pg.$$eval("#wbout tbody tr", "els => els.map(e => e.textContent.toLowerCase())");
    const n_f = parseInt(split(await pg.innerText("#wbcnt"))[0].replace(/,/g, ""), 10);
    check(truthy(fr) && n_f < total && fr.every((x) => x.includes("t-100")), `wb: Filter rows filters the whole result on the server ${n_f}`);
    await pg.click("#wbview [data-v=json]");
    const js = JSON.parse(await pg.innerText("#wbout .wb-json"));
    check(eq(js.head.vars, ["s", "p", "o"]) && js.results.bindings.length === Math.min(n_f, 50), "wb: JSON view shows SPARQL JSON bindings");
    await pg.click("#wbview [data-v=graph]");
    await pg.waitForSelector("#wbout .wb-graph .qg:not([data-lay]) canvas");
    const gs = await pg.evaluate("document.querySelector('#wbout .wb-graph').__qg.state()");
    check(gs.shown >= 2 && gs.edges >= 1 && gs.labels.every((l) => truthy(l) && !l.startsWith("?")), `wb: Graph view draws nodes and predicate-labelled edges ${pyrepr(gs.labels.slice(0, 4))}`);
    await pg.click("#wbview [data-v=table]");
    const [d] = await Promise.all([pg.waitForEvent("download"), pg.click("#wbcsv")]);
    const csv = splitlines(read(await d.path()));
    check(csv[0].trim() === "s,p,o" && csv.length - 1 === n_f, `wb: CSV downloads the filtered result ${pyrepr(csv.slice(0, 2))} ${csv.length}`);
    s = await pseq(pg, "query");
    await pg.fill("#wbsrc", "SELECT ?x WHERE { ?x ?y }");
    await pg.click("#wbrun");
    await wait_p(pg, "query", s);
    check((await pg.locator("#wbout .wb-err").count()) === 1, "wb: a parse error shows in the results");
    await pg.dblclick("#wbtabs .wb-tab.on");
    await pg.fill("#wbtabs .wb-rename", "Scratch");
    await pg.press("#wbtabs .wb-rename", "Enter");
    check((await pg.innerText("#wbtabs .wb-tab.on .nm")) === "Scratch", "wb: double-click renames a tab");

    await ce.post("/api/admin/embed");
    const emb = await j(await ce.get("/api/embeddings"));
    check((await pg.innerText("#wbmodel")) === `${emb.model} · ${emb.dim}d`, "wb: vector panel names the embedding model");
    s = await pseq(pg, "vector");
    await pg.fill("#wbvq", "the power rail does not switch off when the device sleeps");
    await pg.press("#wbvq", "Enter");
    await wait_p(pg, "vector", s);
    let ids = await pg.$$eval("#wbmatches .wb-match", "els => els.map(e => e.dataset.m)");
    let sc = (await pg.$$eval("#wbmatches .sc", "els => els.map(e => e.textContent)")).map((x) => parseFloat(x));
    const vt = parseInt((await pg.innerText("#wbvcount")).replace(",", ""), 10);
    check(truthy(ids.slice(0, 2)) && eq(new Set(ids.slice(0, 2).map((i) => wb_rsplit1(i, "/"))), new Set(["T-1001", "T-1002"])) && eq(sc, sorted(sc, undefined, true)) && vt >= ids.length,
      `wb: vector search ranks the rail tickets first by quadra:similar() ${pyrepr(ids.slice(0, 3))} ${pyrepr(sc.slice(0, 3))}`);
    check((await pg.locator("#wbmatches .wb-match.first").count()) === 1, "wb: the best match is marked");
    const m_tabs = await pg.locator("#wbtabs .wb-tab").count();
    s = await pseq(pg, "query");
    await pg.click("#wbmatches .wb-match >> nth=0 >> .sc");
    await wait_p(pg, "query", s);
    const nm0 = wb_rsplit1(ids[0], "/");
    const tab = await pg.innerText("#wbtabs .wb-tab.on .nm");
    const cells = [...(await wb_cells(pg)), ...(await wb_cells(pg, 2))];
    check(tab.startsWith("Node ") && tab.includes(nm0) && cells.length > 0 && cells.some((x) => x.includes(nm0)) && (await pg.locator("#wbmatches .wb-match.sel").count()) === 1,
      `wb: clicking a match opens its node triples in a query tab and selects the row ${tab} ${cells.length}`);
    s = await pseq(pg, "query");
    await pg.focus("#wbmatches .wb-match >> nth=1");
    await pg.keyboard.press("Enter");
    await wait_p(pg, "query", s);
    const nm1 = wb_rsplit1(ids[1], "/");
    check((await pg.innerText("#wbtabs .wb-tab.on .nm")).includes(nm1) && (await pg.getAttribute("#wbmatches .wb-match >> nth=1", "aria-selected")) === "true", "wb: Enter on a focused match opens its node");
    check((await pg.locator("#wbtabs .wb-tab").count()) === m_tabs && (await pg.locator("#wbtabs .wb-tab.pv").count()) === 1 && (await pg.locator("#wbtabs .wb-tab.on.pv").count()) === 1 && (await pg.getAttribute("#wbgraph", "href")).includes(encodeURIComponent(ids[1])),
      `wb: match clicks reuse the one preview tab and keep the graph link ${m_tabs}`);
    await pg.dblclick("#wbmatches .wb-match >> nth=1");
    check((await pg.locator("#wbtabs .wb-tab.pv").count()) === 0 && (await pg.innerText("#wbtabs .wb-tab.on .nm")).includes(nm1), "wb: double-clicking a match keeps its tab");
    s = await pseq(pg, "query");
    await pg.click("#wbmatches .wb-match >> nth=0");
    await wait_p(pg, "query", s);
    const pv_st = await pg.evaluate("() => JSON.parse(localStorage.getItem('quadra.wb'))");
    check((await pg.locator("#wbtabs .wb-tab").count()) === m_tabs + 1 && (await pg.locator("#wbtabs .wb-tab.on.pv").count()) === 1 && pv_st.tabs.find((t) => t.id === pv_st.active)?.preview === true,
      "wb: the next match opens a new saved preview tab");
    await pg.focus("#wbsrc");
    await pg.keyboard.press("Control+End");
    await pg.keyboard.type(" ");
    check((await pg.locator("#wbtabs .wb-tab.pv").count()) === 0, "wb: editing the preview query keeps the tab");
    s = await pseq(pg, "query");
    await pg.click("#wbcat [data-sec=individuals] .wb-item >> nth=0");
    await wait_p(pg, "query", s);
    await pg.dblclick("#wbtabs .wb-tab.on");
    await pg.press("#wbtabs .wb-rename", "Escape");
    check((await pg.locator("#wbtabs .wb-tab").count()) === m_tabs + 2 && (await pg.locator("#wbtabs .wb-tab.pv").count()) === 0, "wb: double-clicking the preview tab keeps it");
    await pg.screenshot({ path: path.join(SHOTS, "wb", "match-select-1440.png") });
    s = await pseq(pg, "vector");
    await pg.click("#wbvsort");
    await wait_p(pg, "vector", s);
    const sc2 = (await pg.$$eval("#wbmatches .sc", "els => els.map(e => e.textContent)")).map((x) => parseFloat(x));
    check(eq(sc2, sorted(sc2)) && (await pg.innerText("#wbvsort")) === "Score ↑", "wb: Score toggles ascending");
    s = await pseq(pg, "vector");
    await pg.click("#wbvsort");
    await wait_p(pg, "vector", s);
    await pg.click("#wbvchips [data-addf]");
    await pg.waitForSelector(`.wb-menu [data-pick='${CEO}Ticket']`);
    s = await pseq(pg, "vector");
    await pg.click(`.wb-menu [data-pick='${CEO}Ticket']`);
    await wait_p(pg, "vector", s);
    ids = await pg.$$eval("#wbmatches .wb-match", "els => els.map(e => e.dataset.m)");
    check(ids.length === 3 && ids.every((i) => i.startsWith(TK)) && (await pg.innerText("#wbvchips")).includes("Class = ce:Ticket"), `wb: Class filter keeps tickets ${pyrepr(ids)}`);
    await pg.click("#wbvchips [data-addf]");
    await pg.click(".wb-menu [data-ft=min]");
    await pg.fill(".wb-menu [data-min]", "0.6");
    s = await pseq(pg, "vector");
    await pg.press(".wb-menu [data-min]", "Enter");
    await wait_p(pg, "vector", s);
    sc = (await pg.$$eval("#wbmatches .sc", "els => els.map(e => e.textContent)")).map((x) => parseFloat(x));
    check(truthy(sc) && sc.every((x) => x >= 0.595) && sc.length < 3, `wb: Score filter drops weak matches ${pyrepr(sc)}`);
    s = await pseq(pg, "query");
    await pg.click("#wbvpager [data-openq]");
    await wait_p(pg, "query", s);
    const src = await pg.inputValue("#wbsrc");
    check(src.includes("quadra:similar(?node") && src.includes("FILTER(?class = <") && (await wb_cells(pg)).length === sc.length, "wb: Open as query opens the vector SPARQL in a tab and runs it");
    s = await pseq(pg, "vector");
    await pg.click(".wb-vtabs [data-vt=indexes]");
    await wait_p(pg, "vector", s);
    check((await pg.innerText("#wbvindexes")).includes(emb.model), "wb: Indexes lists the embedding models");
    await pg.click(".wb-vtabs [data-vt=search]");
    await pg.screenshot({ path: path.join(SHOTS, "wb", "flow-1440.png") });

    await pg.click("#wbds");
    await pg.waitForSelector(".wb-menu [data-ver='2']");
    s = await pseq(pg, "catalog");
    await pg.click(".wb-menu [data-ver='2']");
    await wait_p(pg, "catalog", s);
    tk = pg.locator(`#wbcat [data-kind=classes][data-item='${CEO}Ticket'] .n`);
    check((await pg.innerText("#wbdsat")) === "@ v2" && ((await tk.count()) === 0 || (await tk.innerText()) === "0"), "wb: picking a version re-reads the catalog at that version");
    await pg.click("#wbds");
    s = await pseq(pg, "catalog");
    await pg.click(".wb-menu [data-ver='']");
    await wait_p(pg, "catalog", s);

    await pg.click("#qrtheme");
    check((await pg.getAttribute("html", "data-theme")) === "light", "wb: theme toggle switches to light");
    await wb_open(pg, base);
    check((await pg.getAttribute("html", "data-theme")) === "light" && (await pg.innerText("#wbtabs .wb-tab.on .nm")).startsWith("Similar to"), "wb: theme and tabs survive a reload");
    await pg.click("#qrtheme");
    s = await seq(pg);
    await pg.click(".qr-rail a[data-rail=terms]");
    await wait_ready(pg, "search", s);
    check((await pg.locator(".qr-rail a[data-rail=terms].on").count()) === 1, "wb: Terms opens the term views with the rail kept");
    s = await seq(pg);
    await pg.click(".qr-rail a[data-rail=workbench]");
    await wait_ready(pg, "wb", s);
    check((await pg.locator(".wb").count()) === 1, "wb: the Workbench nav item returns to the workbench");
    check(!truthy(errs), `wb: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    await ctx.close();
  }
}

function wb_form_states(refs) {
  const term = "/term?iri=" + quote("https://example.org/data/ce/ticket/T-1001");
  return [["comment", term + "&tab=comments", "term", "#cmt"], ["review", `/approvals/${refs.cs}`, "approvals", "#cnote"],
    ["propose", term, "term", "#propose"], ["rule", `/rules?sel=${refs.rule}&edit=1`, "rules", "#rgrp"],
    ["facets", "/search?q=rail", "search", "#q"], ["score", "/", "wb", "score"]];
}

async function g_wb_combo(browser, base, theme, w, h) {
  const tag = `wb combo ${theme} ${w}`;
  const [ctx, pg, errs] = await wb_ctx(browser, base, w, h, theme);
  try {
    await wb_open(pg, base);
    if (w < 820) {
      await pg.click("#wbswitch [data-to=catalog]");
    }
    await pg.waitForFunction("+(document.querySelector('[data-p=catalog]') || {dataset: {}}).dataset.seq > 0");
    const box = await pg.evaluate(`() => { const f = document.querySelector('.wb-catf'), q = document.querySelector('.wb-catf .wb-sbox').getBoundingClientRect(), b = document.querySelector('#wbpfx').getBoundingClientRect(), p = document.querySelector('.wb-cat').getBoundingClientRect();
          return {h: f.getBoundingClientRect().height, row: Math.abs(q.top - b.top) < 2 && Math.abs(q.bottom - b.bottom) < 2, inside: b.right <= p.right + 1 && b.left >= p.left, pills: document.querySelectorAll('.wb-catf .wb-chip, #wbchips').length, label: document.querySelector('#wbpfxv').textContent}; }`);
    check(box.h <= 64 && box.row && box.inside && box.pills === 0 && box.label === "All", `${tag}: one-row search and prefix combo ${pyrepr(box)}`);
    await pg.click("#wbpfx");
    const m = await pg.evaluate(`() => { const m = document.querySelector('.wb-menu.pfx'); if (!m) return null; const l = m.querySelector('[data-pl]');
          return {focus: document.activeElement === m.querySelector('[data-pq]'), opts: [...l.querySelectorAll('[data-pv]')].map((b) => b.dataset.pv), on: (l.querySelector('[data-pv].on') || {}).dataset?.pv, exp: document.querySelector('#wbpfx').getAttribute('aria-expanded'),
                  scroll: getComputedStyle(l).overflowY, right: m.getBoundingClientRect().right <= innerWidth}; }`);
    check(truthy(m) && m.focus && m.opts[0] === "" && m.opts.at(-1) === "!unused" && m.opts.includes("log") && m.on === "" && m.exp === "true" && m.scroll === "auto" && m.right,
      `${tag}: combo opens a filterable list with All first and Unused last ${pyrepr(m)}`);
    await pg.screenshot({ path: path.join(SHOTS, "wb", `combo-${w}-${theme}.png`) });
    await pg.keyboard.type("lo");
    const f = await pg.$$eval(".wb-menu.pfx [data-pv]", "els => els.map((b) => b.dataset.pv)");
    check(truthy(f) && f.every((x) => x.includes("lo")) && f.includes("log"), `${tag}: typing filters the prefixes ${pyrepr(f)}`);
    const i = f.indexOf("log");
    if (i < 0) throw new Error("'log' is not in list");
    for (const _ of range(i)) {
      await pg.keyboard.press("ArrowDown");
    }
    let s = await pseq(pg, "catalog");
    await pg.keyboard.press("Enter");
    await wait_p(pg, "catalog", s);
    const names = await pg.$$eval("#wbcat .wb-item .nm", "els => els.map(e => e.textContent)");
    let st = await pg.evaluate("[document.querySelector('#wbpfxv').textContent, !!document.querySelector('.wb-menu.pfx'), document.activeElement.id, document.querySelector('#wbpfx').getAttribute('aria-expanded')]");
    check(eq(st, ["log", false, "wbpfx", "false"]) && truthy(names) && names.every((x) => x.startsWith("log:")), `${tag}: arrows and Enter pick a prefix and filter the catalog ${pyrepr(st)} ${pyrepr(names.slice(0, 3))}`);
    await pg.keyboard.press("ArrowDown");
    await pg.waitForSelector(".wb-menu.pfx");
    await pg.keyboard.type("unu");
    s = await pseq(pg, "catalog");
    await pg.keyboard.press("Enter");
    await wait_p(pg, "catalog", s);
    check((await pg.innerText("#wbpfxv")) === "log · Unused" && (await pg.locator("#wbcat [data-sec=individuals]").count()) === 0, `${tag}: Unused combines with the prefix`);
    await pg.click("#wbpfx");
    await pg.keyboard.press("Escape");
    st = await pg.evaluate("[!!document.querySelector('.wb-menu.pfx'), document.activeElement.id]");
    check(eq(st, [false, "wbpfx"]), `${tag}: Esc closes the list and returns focus ${pyrepr(st)}`);
    await pg.click("#wbpfx");
    s = await pseq(pg, "catalog");
    await pg.click(".wb-menu.pfx [data-pv='']");
    await wait_p(pg, "catalog", s);
    check((await pg.innerText("#wbpfxv")) === "All", `${tag}: All clears the prefix and Unused`);
    await pg.click("#wbpfx");
    await pg.click(".wb-cat .wb-ph .wb-h");
    check((await pg.locator(".wb-menu.pfx").count()) === 0 && (await pg.getAttribute("#wbpfx", "aria-expanded")) === "false", `${tag}: outside click closes the list`);
    check(!truthy(errs), `${tag}: no page errors ${pyrepr(errs.slice(0, 2))}`);
  } finally {
    await ctx.close();
  }
}

async function g_wb_sizes(browser, base, theme, w, h, refs) {
  const [ctx, pg, errs] = await wb_ctx(browser, base, w, h, theme);
  const out = {};
  try {
    for (const [name, p, view] of WB_VIEWS) {
      const s = await seq(pg);
      await pg.goto(base + p);
      await wait_ready(pg, view, -1);
      if (name === "workbench") {
        const over = await pg.evaluate("document.scrollingElement.scrollWidth - innerWidth");
        let vis = await pg.$$eval(".wb-panel", "els => els.filter(e => e.checkVisibility()).map(e => e.dataset.p)");
        const want = w >= 1240 ? ["query", "catalog", "vector"] : w >= 820 ? ["query", "catalog"] : ["query"];
        check(over <= 0 && eq(vis, want), `wb ${theme} ${w}: panels ${pyrepr(vis)} fit without horizontal scroll (${over})`);
        if (w < 820) {
          await pg.click("#wbswitch [data-to=vector]");
          vis = await pg.$$eval(".wb-panel", "els => els.filter(e => e.checkVisibility()).map(e => e.dataset.p)");
          check(eq(vis, ["vector"]), `wb ${theme} ${w}: the switch shows one panel at a time ${pyrepr(vis)}`);
          await pg.click("#wbswitch [data-to=query]");
        } else if (w < 1240) {
          await pg.click("#wbswitch [data-to=vector]");
          vis = await pg.$$eval(".wb-panel", "els => els.filter(e => e.checkVisibility()).map(e => e.dataset.p)");
          check(eq(vis, ["query", "vector"]), `wb ${theme} ${w}: the switch swaps the side panel ${pyrepr(vis)}`);
          await pg.click("#wbswitch [data-to=catalog]");
        }
      }
      const f = path.join(SHOTS, "wb", `${name}-${w}-${theme}.png`);
      await pg.screenshot({ path: f });
      const fm = await pg.evaluate(WB_FORM_JS);
      check(!truthy(fm.fails), `wb forms ${name} ${theme} ${w}: ${fm.n} controls use theme fields ${pyrepr(fm.fails.slice(0, 4))}`);
      if (w === 1440) {
        const c = await pg.evaluate(WB_CONTRAST_JS);
        out[name] = c;
      }
    }
    for (let [name, p, view, sel] of wb_form_states(refs)) {
      await nav(pg, base, p, view);
      if (sel === "#propose") {
        if (w < 760) continue;
        await pg.click("#propose");
        sel = "#pa";
      } else if (sel === "score") {
        if (w < 1240) {
          await pg.click("#wbswitch [data-to=vector]");
        }
        await pg.click("#wbvchips [data-addf]");
        await pg.click(".wb-menu [data-ft=min]");
        sel = ".wb-menu [data-min]";
      }
      try {
        await pg.waitForSelector(sel, { state: "visible" });
      } catch (e) {
        check(false, `wb forms ${name} ${theme} ${w}: ${sel} shows ${wb_err_str(e).slice(0, 80)}`);
        continue;
      }
      const fm = await pg.evaluate(WB_FORM_JS);
      check(fm.n > 0 && !truthy(fm.fails), `wb forms ${name} ${theme} ${w}: ${fm.n} controls, ${fm.focused} focus borders, theme fields and AA text ${pyrepr(fm.fails.slice(0, 4))}`);
      await pg.screenshot({ path: path.join(SHOTS, "wb", `form-${name}-${w}-${theme}.png`) });
      if (w === 1440) {
        out["form-" + name] = await pg.evaluate(WB_CONTRAST_JS);
      }
    }
    const auto = await pg.evaluate("() => ([...document.styleSheets].flatMap((s) => { try { return [...s.cssRules]; } catch (e) { return []; } }).some((r) => (r.selectorText || '').includes('-webkit-autofill') && r.style.boxShadow.includes('--field')))");
    check(auto, `wb ${theme} ${w}: autofilled fields keep the theme field color`);
    check(!truthy(errs), `wb ${theme} ${w}: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    await ctx.close();
  }
  return out;
}

async function g_wb_cols(browser, base, theme, w, h) {
  const [ctx, pg, errs] = await wb_ctx(browser, base, w, h, theme);
  const widths = "() => Object.fromEntries(['q', 'cat', 'vec'].map((k) => { const e = document.querySelector('.wb-' + k); return [k, e.checkVisibility() ? Math.round(e.getBoundingClientRect().width) : 0]; }))";
  const rzs = "() => [...document.querySelectorAll('.wb-rz')].filter((e) => e.checkVisibility()).length";
  try {
    await wb_open(pg, base);
    if (w < 820) {
      check((await pg.evaluate(rzs)) === 0, `wb cols ${theme} ${w}: stacked layout hides the resize handles`);
      await pg.screenshot({ path: path.join(SHOTS, "wb", `cols-${w}-${theme}.png`) });
      return;
    }
    const right = await pg.evaluate("() => (Math.max(...[...document.querySelectorAll('.wb-panel')].filter((e) => e.checkVisibility()).map((e) => e.getBoundingClientRect().right)))");
    check(right <= w - 8, `wb cols ${theme} ${w}: the rightmost column fits in the window (${right})`);
    const want = w >= 1240 ? 2 : 1;
    check((await pg.evaluate(rzs)) === want, `wb cols ${theme} ${w}: ${want} resize handles`);
    const h0 = pg.locator(".wb-rz").nth(want - 1);
    const a = await pg.evaluate(widths);
    let b = await h0.boundingBox();
    let x = b.x + b.width / 2, y = b.y + b.height / 2;
    await pg.mouse.move(x, y);
    await pg.mouse.down();
    await pg.mouse.move(x - 60, y, { steps: 4 });
    await pg.mouse.up();
    const c = await pg.evaluate(widths);
    if (w >= 1240) {
      check(Math.abs((c.cat - a.cat) + 60) <= 2 && Math.abs((c.vec - a.vec) - 60) <= 2 && Math.abs(c.q - a.q) <= 2, `wb cols ${theme} ${w}: dragging the Catalog/Vector handle moves width between them ${pyrepr(a)} ${pyrepr(c)}`);
    } else {
      check(Math.abs((c.cat - a.cat) - 60) <= 2 && Math.abs((c.q - a.q) + 60) <= 2, `wb cols ${theme} ${w}: dragging the handle widens the side column ${pyrepr(a)} ${pyrepr(c)}`);
    }
    await wb_open(pg, base);
    const d = await pg.evaluate(widths);
    check(Object.keys(d).every((k) => Math.abs(d[k] - c[k]) <= 2), `wb cols ${theme} ${w}: widths persist after reload ${pyrepr(c)} ${pyrepr(d)}`);
    await h0.focus();
    await pg.keyboard.press("ArrowRight");
    await pg.keyboard.press("ArrowRight");
    const e = await pg.evaluate(widths);
    const moved = w >= 1240 ? (e.cat - d.cat) : (d.cat - e.cat);
    check(moved === 32, `wb cols ${theme} ${w}: arrow keys resize by 16px steps ${pyrepr(d)} ${pyrepr(e)}`);
    const h1 = pg.locator(".wb-rz").nth(0);
    b = await h1.boundingBox();
    x = b.x + b.width / 2;
    y = b.y + b.height / 2;
    await pg.mouse.move(x, y);
    await pg.mouse.down();
    await pg.mouse.move(x - 3000, y, { steps: 3 });
    await pg.mouse.up();
    const f = await pg.evaluate(widths);
    check(f.q >= 359, `wb cols ${theme} ${w}: the query column keeps its minimum width ${pyrepr(f)}`);
    b = await h1.boundingBox();
    x = b.x + b.width / 2;
    await pg.mouse.move(x, y);
    await pg.mouse.down();
    await pg.mouse.move(x + 3000, y, { steps: 3 });
    await pg.mouse.up();
    const g = await pg.evaluate(widths);
    check(g.cat >= 239 && (w < 1240 || g.cat <= 241) && (w >= 1240 || g.cat <= 261), `wb cols ${theme} ${w}: the side column stops at its minimum width ${pyrepr(g)}`);
    await h1.hover();
    await pg.screenshot({ path: path.join(SHOTS, "wb", `cols-${w}-${theme}.png`) });
    await h1.dblclick();
    const r = await pg.evaluate(widths);
    await pg.evaluate("localStorage.removeItem('quadra.cols')");
    await wb_open(pg, base);
    const dflt = await pg.evaluate(widths);
    check(Object.keys(r).every((k) => Math.abs(r[k] - dflt[k]) <= 2), `wb cols ${theme} ${w}: double-click resets the default widths ${pyrepr(r)} ${pyrepr(dflt)}`);
    check(!truthy(errs), `wb cols ${theme} ${w}: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    await ctx.close();
  }
}

const WB_LAYWORKER_JS = String.raw`async () => {
  const out = [];
  for (const n of [300, 1200, 2000]) {
    const nodes = [...Array(n)].map((_, i) => ({ id: 'n' + i, label: 'n' + i, g: i % 5 }));
    const edges = nodes.map((_, i) => ({ s: 'n' + i, t: 'n' + ((i * 7 + 3) % n), label: '' }));
    const host = document.createElement('div');
    host.style.cssText = 'position:fixed;left:0;top:0;width:900px;height:600px;visibility:hidden';
    document.body.appendChild(host);
    const t0 = performance.now();
    const qg = QuadraGraph.mount(host, { nodes, edges }, { max: 2000 });
    const mount = performance.now() - t0;
    const lay = host.firstChild.hasAttribute('data-lay');
    let gap = 0, last = performance.now(), on = true;
    const tick = () => { const t = performance.now(); gap = Math.max(gap, t - last); last = t; if (on) requestAnimationFrame(tick); };
    requestAnimationFrame(tick);
    await qg.ready;
    on = false;
    const ready = performance.now() - t0;
    const lw = host.firstChild.hasAttribute('data-lay') ? 1 : 0;
    const got = qg.world(true);
    const ref = nodes.map((p) => Object.assign({}, p));
    const ix = new Map(ref.map((p) => [p.id, p]));
    const re = edges.map((e) => ({ s: ix.get(e.s), t: ix.get(e.t) }));
    const t1 = performance.now();
    const v = qg.view();
    QuadraGraph.layout(ref, re, v.w / v.h);
    const sync = performance.now() - t1;
    const same = ref.every((p) => got[p.id] && got[p.id][0] === p.x && got[p.id][1] === p.y);
    qg.destroy();
    host.remove();
    out.push({ n, mount: Math.round(mount), gap: Math.round(gap), ready: Math.round(ready), sync: Math.round(sync), lay, lw, same });
  }
  return out;
}`;

const WBQG = "document.querySelector('#wbout .wb-graph').__qg.state()";

async function g_wb_graph(browser, base, theme, w, h) {
  const ctx = await browser.newContext({ viewport: { width: w, height: h }, hasTouch: w < 820 });
  ctx.setDefaultTimeout(8000);
  await ctx.addCookies([{ name: "quadra_token", value: "dev-ce-lead", url: base }]);
  await ctx.addInitScript(`if (!sessionStorage.getItem('pilot-init')) { sessionStorage.setItem('pilot-init', '1'); localStorage.clear(); localStorage.setItem('quadra.theme', '${theme}'); }`);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  const tag = `wb graph ${theme} ${w}`;
  try {
    await wb_open(pg, base);
    let s = await pseq(pg, "query");
    await pg.fill("#wbsrc", "SELECT ?subject ?object WHERE { ?subject a ?object } LIMIT 40");
    await pg.click("#wbrun");
    await wait_p(pg, "query", s);
    await pg.click("#wbview [data-v=graph]");
    await pg.waitForSelector("#wbout .wb-graph .qg:not([data-lay]) canvas");
    const a = await pg.evaluate(WBQG);
    const bw = a.box[2] - a.box[0], bh = a.box[3] - a.box[1];
    check(eq(a.labels, ["rdf:type"]), `${tag}: edges carry the query predicate ${pyrepr(a.labels)}`);
    check(!truthy(a.moved) && (bw >= a.w * 0.45 || bh >= a.h * 0.45) && a.box[0] >= 0 && a.box[1] >= 0 && a.box[2] <= a.w && a.box[3] <= a.h, `${tag}: the layout fits and fills the panel ${pyrepr(a.box)} ${a.w}x${a.h}`);
    const cb = await pg.locator("#wbout .wb-graph canvas").boundingBox();
    const empty = await pg.evaluate(`([s]) => { const pts = Object.values(s.nodes); let best = null, bd = 0; for (let x = 20; x < s.w - 60; x += 10) for (let y = 40; y < s.h - 40; y += 10) { const d = Math.min(...pts.map(([px, py]) => Math.hypot(px - x, py - y))); if (d > bd) { bd = d; best = [x, y]; } } return best; }`, [a]);
    const ex = cb.x + empty[0], ey = cb.y + empty[1];
    let cdp = null;
    if (w >= 820) {
      await pg.mouse.move(ex, ey);
      await pg.mouse.down();
      await pg.mouse.move(ex + 60, ey + 30, { steps: 4 });
      await pg.mouse.up();
    } else {
      cdp = await ctx.newCDPSession(pg);
      await cdp.send("Input.dispatchTouchEvent", { type: "touchStart", touchPoints: [{ x: ex, y: ey }] });
      for (const i of range(1, 5)) {
        await cdp.send("Input.dispatchTouchEvent", { type: "touchMove", touchPoints: [{ x: ex + 15 * i, y: ey + 7.5 * i }] });
      }
      await cdp.send("Input.dispatchTouchEvent", { type: "touchEnd", touchPoints: [] });
    }
    const b = await pg.evaluate(WBQG);
    check(Math.abs(b.tx - a.tx - 60) < 2 && Math.abs(b.ty - a.ty - 30) < 2 && b.k === a.k, `${tag}: dragging the background pans ${a.tx.toFixed(0)},${a.ty.toFixed(0)} -> ${b.tx.toFixed(0)},${b.ty.toFixed(0)}`);
    const nid = sorted(Object.keys(b.nodes), (k) => [b.nodes[k][1], k]).at(-1);
    if (nid === undefined) throw new Error("max() arg is an empty sequence");
    const [nx, ny] = b.nodes[nid];
    const other = Object.keys(b.nodes).find((k) => k !== nid);
    if (other === undefined) throw new Error("StopIteration");
    await pg.mouse.move(cb.x + nx, cb.y + ny);
    await pg.mouse.down();
    await pg.mouse.move(cb.x + nx + 40, cb.y + ny - 30, { steps: 4 });
    await pg.mouse.up();
    const c = await pg.evaluate(WBQG);
    check(Math.abs(c.nodes[nid][0] - nx - 40) < 2 && Math.abs(c.nodes[nid][1] - ny + 30) < 2 && eq(c.nodes[other], b.nodes[other]) && c.tx === b.tx, `${tag}: dragging a node moves only that node`);
    let d;
    if (w >= 820) {
      await pg.mouse.move(cb.x + cb.width / 2, cb.y + cb.height / 2);
      await pg.mouse.wheel(0, -400);
      d = await pg.evaluate(WBQG);
      check(d.k > c.k * 1.5, `${tag}: the wheel zooms in ${c.k.toFixed(2)} -> ${d.k.toFixed(2)}`);
    } else {
      const mx = cb.x + cb.width / 2, my = cb.y + cb.height / 2;
      await cdp.send("Input.dispatchTouchEvent", { type: "touchStart", touchPoints: [{ x: mx - 30, y: my, id: 1 }, { x: mx + 30, y: my, id: 2 }] });
      for (const i of range(1, 5)) {
        await cdp.send("Input.dispatchTouchEvent", { type: "touchMove", touchPoints: [{ x: mx - 30 - 7.5 * i, y: my, id: 1 }, { x: mx + 30 + 7.5 * i, y: my, id: 2 }] });
      }
      await cdp.send("Input.dispatchTouchEvent", { type: "touchEnd", touchPoints: [] });
      d = await pg.evaluate(WBQG);
      check(Math.abs(d.k / c.k - 2) < 0.1, `${tag}: pinch zooms ${c.k.toFixed(2)} -> ${d.k.toFixed(2)}`);
    }
    await pg.click("#wbout .qg-ctl [data-z=in]");
    const e = await pg.evaluate(WBQG);
    check(Math.abs(e.k / d.k - 1.4) < 0.01, `${tag}: + zooms in`);
    await pg.click("#wbout .qg-ctl [data-z=out]");
    const e2 = await pg.evaluate(WBQG);
    check(Math.abs(e2.k - d.k) < 1e-6, `${tag}: − zooms out`);
    if (e2.k < 1) {
      for (const _ of range(6)) {
        if ((await pg.evaluate(WBQG)).k >= 1) {
          break;
        }
        await pg.click("#wbout .qg-ctl [data-z=in]");
      }
    }
    const z = await pg.evaluate(WBQG);
    check(z.nodeLabels > 0, `${tag}: node labels show when zoomed in (${z.nodeLabels})`);
    await pg.click("#wbout .qg-ctl [data-z=fit]");
    const f = await pg.evaluate(WBQG);
    check(!truthy(f.moved) && f.box[0] >= 0 && f.box[2] <= f.w && f.box[3] <= f.h, `${tag}: Fit brings every node back into view`);
    const [ox, oy] = f.nodes[other];
    await pg.mouse.click(cb.x + ox, cb.y + oy);
    const g = await pg.evaluate(WBQG);
    check(g.sel === other && (await pg.locator("#wbout .qg-sel a[data-nav]").count()) === 2, `${tag}: clicking a node selects it ${g.sel}`);
    if (w === 1440 && theme === "dark") {
      const lw = await pg.evaluate(WB_LAYWORKER_JS);
      console.log("  layout", lw.map((r) => `${r.n} nodes: in-thread ${r.sync}ms, worker mount ${r.mount}ms, longest frame ${r.gap}ms, ready ${r.ready}ms`).join("; "));
      check(lw.every((r) => r.same && r.lay && r.lw === 0 && r.mount < 40), `${tag}: big layouts run in a worker, keep the main thread free and match the in-thread layout ${pyrepr(lw.map((r) => `${r.n}: in-thread ${r.sync}ms, worker mount ${r.mount}ms, longest frame ${r.gap}ms, ready ${r.ready}ms`))}`);
    }
    await pg.screenshot({ path: path.join(SHOTS, "wb", `graph-${w}-${theme}.png`) });
    await pg.click("#wbview [data-v=json]");
    await pg.waitForSelector("#wbout .wb-json .js-k");
    const kinds = await pg.evaluate("() => (Object.fromEntries(['js-k', 'js-s', 'js-p', 'js-iri'].map((c) => [c, document.querySelectorAll('#wbout .wb-json .' + c).length])))");
    const cols = await pg.evaluate("() => ([...new Set(['.js-k', '.js-s', '.js-p', 'a.js-iri'].map((c) => getComputedStyle(document.querySelector('#wbout .wb-json ' + c)).color))].length)");
    check(Object.values(kinds).every((v) => truthy(v)) && cols === 4, `wb json ${theme} ${w}: keys, strings, punctuation and IRIs are highlighted in distinct colors ${pyrepr(kinds)} ${cols}`);
    if (w === 1440) {
      const ct = await pg.evaluate(WB_CONTRAST_JS);
      check(ct.n > 0 && !truthy(ct.fails), `wb json ${theme} ${w}: highlighted JSON meets WCAG AA ${pyrepr(ct.fails.slice(0, 4))}`);
    }
    await pg.screenshot({ path: path.join(SHOTS, "wb", `json-${w}-${theme}.png`) });
    const u = await pg.getAttribute("#wbout a.js-iri >> nth=0", "data-node");
    s = await pseq(pg, "query");
    await pg.click("#wbout a.js-iri >> nth=0");
    await wait_p(pg, "query", s);
    check((await pg.innerText("#wbtabs .wb-tab.on .nm")).startsWith("Node ") && (await pg.innerText("#wbtabs .wb-tab.on .nm")).includes(wb_rsplit1(wb_rsplit1(u, "/"), "#")), `wb json ${theme} ${w}: an IRI value opens its node tab ${u}`);
    check(!truthy(errs), `${tag}: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    await ctx.close();
  }
}

async function g_wb_pages(ce) {
  const qp = async (query, page, size) => j(await ce.post("/api/query", { json: { query, page, size } }));
  const nts = (r) => (r.rows ?? []).map((row) => row.map((c) => c?.nt ?? null));
  const all = "SELECT ?s ?p ?o WHERE { ?s ?p ?o }";
  const [a, b, ab, past] = [await qp(all, 1, 7), await qp(all, 2, 7), await qp(all, 1, 14), await qp(all, 100000, 7)];
  check(a.total > 14 && a.total === ab.total && b.total === ab.total && eq([...nts(a), ...nts(b)], nts(ab)) && (past.rows ?? []).length === 0 && past.total === ab.total,
    `wb pages: unlimited query pages decode the same rows as one larger page ${a.total} ${ab.total} ${(past.rows ?? []).length}`);
  const bq = "SELECT ?s ?k ?n WHERE { ?s a ?c . BIND(<urn:pilot:pagedecode> AS ?k) BIND(STRLEN(STR(?s)) AS ?n) } LIMIT 5";
  const [p1, p2] = [await qp(bq, 1, 3), await qp(bq, 2, 3)];
  const rows = [...nts(p1), ...nts(p2)];
  check(rows.length === 5 && p2.total === 5 && rows.every(([s, k, n]) => k === "<urn:pilot:pagedecode>" && n === `"${s.length - 2}"^^<http://www.w3.org/2001/XMLSchema#integer>`),
    `wb pages: BIND constants and computed columns decode on every page ${pyrepr(rows.slice(0, 2))}`);
  const cq = "CONSTRUCT { ?s <urn:pilot:pagedecode-p> ?c } WHERE { ?s a ?c } LIMIT 4";
  const c2 = await qp(cq, 2, 2);
  check(c2.total === 4 && nts(c2).length === 2 && nts(c2).every((t) => t[1] === "<urn:pilot:pagedecode-p>" && t[0] && t[2]), `wb pages: CONSTRUCT pages decode template terms ${pyrepr(nts(c2))}`);
}

async function g_wb(T) {
  const d = path.join(SHOTS, "wb");
  rmtree(d);
  makedirs(d);
  const ce = T.B.as_("dev-ce-lead");
  const browser = await launch();
  try {
    const cs = await j(await ce.get("/api/changesets", { params: { state: "open" } }));
    const rl = await j(await ce.get("/api/rules"));
    check(truthy(cs.items) && truthy(rl.items), `wb forms: CE has an open change set and a rule ${cs.items.length} ${rl.items.length}`);
    const refs = { cs: cs.items[0].ref, rule: rl.items[0].ref };
    await g_wb_pages(ce);
    const jobs = [() => g_wb_flow(browser, T.ce, ce)];
    for (const th of ["dark", "light"]) for (const [w, h] of WB_SIZES) jobs.push(() => g_wb_sizes(browser, T.ce, th, w, h, refs));
    for (const th of ["dark", "light"]) for (const [w, h] of [...WB_SIZES, [1280, 800], [1366, 768]]) jobs.push(() => g_wb_cols(browser, T.ce, th, w, h));
    for (const th of ["dark", "light"]) for (const [w, h] of WB_SIZES) jobs.push(() => g_wb_graph(browser, T.ce, th, w, h));
    const combo = [];
    for (const th of ["dark", "light"]) for (const [w, h] of [[1440, 900], [390, 844]]) combo.push(() => g_wb_combo(browser, T.ce, th, w, h));
    let slots = 6;
    const waiters = [];
    const one = async (co) => {
      if (slots > 0) slots -= 1;
      else await new Promise((r) => waiters.push(r));
      try {
        return await co();
      } finally {
        if (waiters.length) waiters.shift()();
        else slots += 1;
      }
    };
    const res = (await Promise.allSettled([...jobs, ...combo].map((co) => one(co)))).map((x) => (x.status === "fulfilled" ? x.value : x.reason instanceof Error ? x.reason : new Error(String(x.reason))));
    for (const r of res) {
      if (r instanceof Error) {
        check(false, `wb raised ${errmsg(r)}`);
      }
    }
    const contrast = new Map();
    const keys = [];
    for (const th of ["dark", "light"]) for (const s of WB_SIZES) keys.push([th, s]);
    for (const [[th], r] of zip(keys, res.slice(1))) {
      if (r && typeof r === "object" && !(r instanceof Error) && !Array.isArray(r)) {
        for (const [v, c] of Object.entries(r)) {
          contrast.set(JSON.stringify([v, th]), [v, th, c]);
        }
      }
    }
    for (const [v, th, c] of sorted([...contrast.values()], (x) => [x[0], x[1]])) {
      check(c.n > 0 && !truthy(c.fails), `wb contrast ${v} ${th}: ${c.n} text runs meet WCAG AA ${pyrepr(c.fails.slice(0, 4))}`);
    }
    const ctx = await browser.newContext({ viewport: { width: 1600, height: 600 } });
    const pg = await ctx.newPage();
    for (const [p, mt] of [["/favicon.ico", "image/x-icon"], ["/apple-touch-icon.png", "image/png"], ["/web/favicon.svg", "image/svg+xml"], ["/web/favicon-32.png", "image/png"], ["/web/favicon-16.png", "image/png"]]) {
      const r = await ce.get(p);
      check(r.status_code === 200 && r.headers.get("content-type", "").split(";")[0] === mt && r.content.length > 100, `wb favicon: ${p} serves ${mt} (${r.status_code} ${r.headers.get("content-type") ?? "None"})`);
    }
    const idx = (await ce.get("/")).text;
    check(idx.includes('rel="icon" href="/favicon.ico"') && /rel="icon" href="\/web\/favicon\.svg(\?v=\w+)?" type="image\/svg\+xml"/.test(idx) && idx.includes('rel="apple-touch-icon" href="/apple-touch-icon.png"'), "wb favicon: index.html links the icons");
    await pg.setViewportSize({ width: 560, height: 460 });
    const cells = ["#FFFFFF", "#202124"].map((bg) => `<div style='display:flex;align-items:center;gap:24px;padding:20px;background:${bg}'>` + [["/web/favicon-16.png", 16], ["/web/favicon.svg", 16], ["/web/favicon-32.png", 32], ["/web/favicon.svg", 32], ["/apple-touch-icon.png", 180]].map(([src, sz]) => `<img src='${T.ce}${src}' width=${sz} height=${sz} style='image-rendering:auto'>`).join("") + "</div>").join("");
    await pg.setContent(`<body style='margin:0'>${cells}</body>`);
    await pg.waitForFunction("() => ([...document.images].every((i) => i.complete && i.naturalWidth > 0))");
    await pg.screenshot({ path: path.join(d, "favicon.png"), fullPage: true });
    for (const name of [...WB_VIEWS.map((v) => v[0]), ...wb_form_states(refs).map((v) => "form-" + v[0])]) {
      for (const [w, h] of WB_SIZES) {
        const [a, b] = ["dark", "light"].map((th) => path.join(d, `${name}-${w}-${th}.png`));
        if (!(fs.existsSync(a) && fs.existsSync(b))) {
          continue;
        }
        const src = [a, b].map((x) => fs.readFileSync(x).toString("base64"));
        await pg.setViewportSize({ width: w * 2 + 24, height: h });
        await pg.setContent(`<body style='margin:0;display:flex;gap:24px;background:#777'>${src.map((s) => `<img src="data:image/png;base64,${s}" width=${w} height=${h}>`).join("")}</body>`);
        await pg.screenshot({ path: path.join(d, `pair-${name}-${w}.png`) });
      }
    }
    await ctx.close();
  } finally {
    await browser.close();
  }
}

async function g_teammcp(T) {
  for (const [tok, want, deny] of [["dev-ce-lead", new Set(["quadra_ontology", "quadra_ontology_check", "quadra_graphs", "quadra_catalog", "quadra_sparql"]), new Set()],
    ["dev-peer", new Set(["quadra_sparql", "quadra_ontology", "quadra_graphs"]), new Set(["quadra_propose", "quadra_catalog"])]]) {
    const e = { ...process.env, QUADRA_URL: T.ce, QUADRA_TOKEN: tok, QUADRA_CONFIG: path.join(ROOT, "examples/two-teams/ce.yaml") };
    const s = await mcp_session({ command: mcp_cmd()[0], args: mcp_cmd()[1], env: e, cwd: ROOT });
    try {
      await s.initialize();
      const names = new Set((await s.list_tools()).tools.map((t) => t.name));
      check([...want].every((x) => names.has(x)) && ![...deny].some((x) => names.has(x)), `teammcp: ${tok} tools ${pyrepr(sorted([...names].filter((x) => want.has(x) || deny.has(x))))}`);
      if (tok === "dev-ce-lead") {
        const o = JSON.parse((await s.call_tool("quadra_ontology", {})).content[0].text);
        check(eq(new Set((o.pins ?? []).map((p) => p.name)), new Set(["ce", "upper"])), "teammcp: quadra_ontology lists the pins");
        const c = JSON.parse((await s.call_tool("quadra_catalog", {})).content[0].text);
        check(eq(new Set((c.servers ?? []).map((x) => x.server)), new Set(["ce", "firmware"])), "teammcp: quadra_catalog lists both servers");
        const k = JSON.parse((await s.call_tool("quadra_ontology_check", { tag: "v1.1.0" })).content[0].text);
        check(k.ok === false && k.undefined_total === 1, `teammcp: quadra_ontology_check dry-runs a tag ${pyrepr(k).slice(0, 200)}`);
        const q = JSON.parse((await s.call_tool("quadra_sparql", { query: FED_Q.replace("%s", T.fw + "/sparql") })).content[0].text);
        check(("rows" in q ? q.rows : (q.results?.bindings ?? [])).length === 5, `teammcp: agents run federated SPARQL ${pyrepr(q).slice(0, 200)}`);
      }
    } finally {
      await s.close();
    }
  }
}

async function g_pin(T) {
  await T.stop("ce");
  let r = await T.cli("--schema", "dgs_ce", "--config", "examples/two-teams/ce.yaml", "ontology", "check", "--tag", "v1.1.0");
  const rep = r.stdout.trim().startsWith("{") ? JSON.parse(r.stdout) : {};
  const und = (rep.undefined ?? []).map((u) => {
    if (!u.term.includes("#")) throw new Error("list index out of range");
    return [wb_rsplit1(u.term, "#"), u.uses];
  });
  let sh = (rep.shacl ?? []).map((v) => [v.focus, v.path, v.kind]);
  check(r.returncode === 3 && eq(und, [["status", 3]]) && eq(sh, [["t:T-1002", "ce:hasLog", "minCount"]]),
    `pin: check v1.1.0 reports the dropped property and the ticket without a log (${r.returncode} ${pyrepr(und)} ${pyrepr(sh)} ${r.stderr.slice(-300)})`);
  const e2 = { ...T.env, DGS_CE_TAG: "v1.1.0" };
  await T.serve("ce", "dgs_ce", "examples/two-teams/ce.yaml", T.ce_port, e2);
  const ce = T.B.as_("dev-ce-lead");
  const o = await j(await ce.get("/api/ontology"));
  check(Object.fromEntries(o.pins.map((p) => [p.name, p.ref])).ce === "v1.0.0" && truthy(o.blocked) && o.blocked.undefined_total === 1
    && o.config.tag === "v1.1.0", `pin: a server configured for v1.1.0 keeps v1.0.0 and reports the breakage ${pyrepr(o.pins.map((p) => [p.name, p.ref]))} ${pyrepr(o.blocked).slice(0, 300)}`);
  let k = await j(await ce.post("/api/ontology/check", { json: { tag: "v1.1.0" } }));
  check(k.ok === false && k.shacl_total === 1, `pin: /api/ontology/check dry-runs a tag ${pyrepr(k).slice(0, 200)}`);
  k = await j(await T.B.as_("dev-ce-triager").post("/api/ontology/check", { json: { tag: "v1.1.0" } }));
  check(k?.error, "pin: contributors cannot run pin checks");
  await T.stop("ce");
  r = await run(cli_cmd("--schema", "dgs_ce", "--config", "examples/two-teams/ce.yaml", "ontology", "apply"), { cwd: ROOT, env: e2 });
  check(r.returncode === 3, `pin: apply refuses a breaking pin (${r.returncode} ${r.stdout.slice(-200)} ${r.stderr.slice(-200)})`);
  r = await run(cli_cmd("--schema", "dgs_ce", "--config", "examples/two-teams/ce.yaml", "ontology", "apply", "--accept-breaking"), { cwd: ROOT, env: e2 });
  let out = r.stdout.trim().startsWith("{") ? JSON.parse(r.stdout) : {};
  check(r.returncode === 0 && out.applied === true, `pin: --accept-breaking moves the pin (${r.returncode} ${r.stdout.slice(-200)} ${r.stderr.slice(-300)})`);
  r = await run(cli_cmd("--schema", "dgs_ce", "--config", "examples/two-teams/ce.yaml", "ontology", "show"), { cwd: ROOT, env: e2 });
  sh = r.stdout.trim().startsWith("{") ? JSON.parse(r.stdout) : {};
  check(Object.fromEntries((sh.pins ?? []).map((p) => [p.name, p.ref])).ce === "v1.1.0" && truthy(sh.last_check?.applied), `pin: show reports v1.1.0 pinned ${pyrepr(sh).slice(0, 200)}`);
  r = await T.cli("--schema", "dgs_ce", "--config", "examples/two-teams/ce.yaml", "ontology", "apply");
  out = r.stdout.trim().startsWith("{") ? JSON.parse(r.stdout) : {};
  check(r.returncode === 0 && out.applied === true && out.report?.ok === true, `pin: moving back to v1.0.0 rechecks clean (${r.returncode} ${r.stdout.slice(-300)} ${r.stderr.slice(-300)})`);
}

async function g_deploy(T) {
  let r = run_sync(cli_cmd("--help"), { cwd: ROOT });
  check(["serve", "init", "ontology", "catalog", "example-repos"].every((x) => r.stdout.includes(x)), "deploy: --help lists the commands");
  if (!which("docker")) {
    check(false, "deploy: docker CLI available for compose config");
    return;
  }
  r = run_sync(["docker", "compose", "config", "--format", "json"], { cwd: ROOT });
  const d = r.returncode === 0 ? JSON.parse(r.stdout) : {};
  const sv = d.services ?? {};
  check(eq(new Set(Object.keys(sv)), new Set(["postgres", "catalog", "firmware", "ce"])) && sv.ce.depends_on.firmware?.condition === "service_healthy"
    && truthy(sv.catalog.build) && !truthy(sv.catalog.build.additional_contexts) && ["firmware", "ce"].every((k) => !("build" in sv[k]) && eq(sv[k].image, sv.catalog.image)), `deploy: compose runs Postgres, the catalog and both team servers ${pyrepr(sorted(Object.keys(sv)))} ${r.stderr.slice(-200)}`);
}

const SIM_PFX = `PREFIX quadra: <urn:quadra:> PREFIX ce: <${CEO}> PREFIX t: <${TK}> `;

async function g_vector(T) {
  const ce = T.B.as_("dev-ce-lead");
  let r = await j(await ce.get("/api/embeddings"));
  check(r.on === true && r.model === "nomic-embed-text" && r.dim === 768 && r.function === "urn:quadra:similar",
    `vector: embeddings on with nomic-embed-text at 768 dimensions ${pyrepr(r)}`);
  check(process.platform !== "darwin" || (["metal", "vulkan"].includes(r.backend) && /\((MTL|Vulkan)\d+\)$/.test(r.device ?? "")), `vector: embeddings name the embedder backend and device ${pyrepr([r.backend, r.device])}`);
  r = await j(await ce.post("/api/admin/embed"));
  check(!truthy(r.error) && (r.terms ?? 0) >= 3, `vector: every indexed term gets an embedding ${pyrepr(r)}`);

  const rows = async (q) => {
    const r = await j(await ce.post("/api/query", { json: { query: SIM_PFX + q } }));
    return [(r.rows ?? []).map((x) => x.map((c) => { const cc = c || {}; return "iri" in cc ? cc.iri : (cc.value ?? null); })), r];
  };

  let [got, rr] = await rows('SELECT ?t ?s WHERE { ?t a ce:Ticket . BIND(quadra:similar(?t, "the power rail does not switch off when the device sleeps") AS ?s) } ORDER BY DESC(?s)');
  const ids = got.map((x) => wb_rsplit1(x[0], "/"));
  const sc = got.filter((x) => x[1] != null).map((x) => parseFloat(x[1]));
  check(ids.length === 3 && ids.at(-1) === "T-1003" && sc.length === 3 && eq(sc, sorted(sc, undefined, true)) && sc.every((x) => 0 < x && x <= 1),
    `vector: similar() to a text ranks the rail tickets above the clock ticket ${pyrepr(got)} ${pyrepr(rr.error)}`);
  [got, rr] = await rows('SELECT ?t WHERE { ?t a ce:Ticket ; ce:status "open" . FILTER(quadra:similar(?t, "clock frequency overshoots when busy") > 0.5) } ORDER BY DESC(quadra:similar(?t, "clock frequency overshoots when busy"))');
  check(eq(got.map((x) => wb_rsplit1(x[0], "/")).slice(0, 1), ["T-1003"]) && got.every((x) => wb_rsplit1(x[0], "/") !== "T-1002"),
    `vector: triple patterns and similar() filter and order in one query ${pyrepr(got)} ${pyrepr(rr.error)}`);
  [got, rr] = await rows("SELECT ?t ?s WHERE { ?t a ce:Ticket . FILTER(?t != t:T-1001) BIND(quadra:similar(?t, t:T-1001) AS ?s) } ORDER BY DESC(?s)");
  check(eq(got.map((x) => wb_rsplit1(x[0], "/")), ["T-1002", "T-1003"]), `vector: similar() between two terms ranks the related ticket first ${pyrepr(got)} ${pyrepr(rr.error)}`);
  [got, rr] = await rows('SELECT ?s WHERE { BIND("x" AS ?q) BIND(quadra:similar(t:T-1001, ?q) AS ?s) }');
  check(!truthy(rr.error) && eq(got, [[null]]), `vector: a text without an embedding leaves the score unbound ${pyrepr(got)} ${pyrepr(rr.error)}`);
  const q = SIM_PFX + 'SELECT ?t WHERE { ?t a ce:Ticket ; ce:severity ?v . FILTER(quadra:similar(?t, "rail") > 0.1) }';
  const pr = await run([quadra_bin(), "--db", T.db, "--schema", "dgs_ce", "--config", path.join(ROOT, "examples/two-teams/ce.yaml"), "sql", q], { env: T.env });
  const head = pr.returncode === 0 ? "0 " : "1 ", sql = pr.stdout;
  check(head.startsWith("0 ") && sql.includes("quadra_similar(") && sql.includes("quad") && !sql.trim().replace(/;+$/, "").includes(";"),
    `vector: the translation emits one SQL statement joining quads with quadra_similar() ${head} ${sql.slice(0, 200)}`);
  const before = (await j(await ce.get("/api/embeddings"))).terms ?? 0;
  const ttl = (`@prefix ce: <${CEO}> . @prefix t: <${TK}> . @prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> . @prefix up: <https://example.org/onto/upper#> .\n`
    + 't:T-2001 a ce:Ticket ; rdfs:label "Fan speed stuck at maximum after resume" ; ce:severity ce:Low ; ce:status "open" ;\n'
    + '  up:observedIn <https://example.org/data/firmware/release/1.2.4> ; ce:hasLog <https://example.org/data/ce/log/L-2001> .\n');
  const lr = await ce.post("/api/load?graph=tickets", { content: ttl, headers: { "Content-Type": "text/turtle" } });
  const ld = await j(lr);
  let st = {};
  for (const _ of range(200)) {
    st = await j(await ce.get("/api/embeddings"));
    if ((st.terms ?? 0) > before) {
      break;
    }
    await asleep(0.05);
  }
  const [got2] = await rows('SELECT ?t WHERE { ?t a ce:Ticket } ORDER BY DESC(quadra:similar(?t, "cooling fan runs at full speed")) LIMIT 1');
  check(lr.status_code === 201 && ld.adds === 6 && (st.terms ?? 0) > before && eq(got2.map((x) => wb_rsplit1(x[0], "/")), ["T-2001"]),
    `vector: terms from a bulk load get embedded by the background queue ${lr.status_code} ${pyrepr(ld).slice(0, 200)} ${before} ${pyrepr(st)} ${pyrepr(got2)}`);
  await ce.post("/api/admin/reset", { json: { mark: "seed" } });
  r = await j(await T.A.as_("dev-fw-lead").post("/api/query", { json: { query: "PREFIX quadra: <urn:quadra:> SELECT ?s WHERE { BIND(quadra:similar(<urn:x>, \"rail\") AS ?s) }" } }));
  check(!truthy(r.error) && eq(r.rows, [[null]]), `vector: a term without an embedding leaves the score unbound ${pyrepr(r)}`);
  const d = which("docker") ? JSON.parse((await run(["docker", "compose", "config", "--format", "json"], { cwd: ROOT })).stdout || "{}") : {};
  const sv = d.services ?? {};
  check((sv.postgres?.image ?? "").startsWith("pgvector/pgvector:") && py_in("QUADRA_EMBED_MODEL", sv.ce?.environment ?? {}),
    `vector: compose runs Postgres with pgvector and passes the embedding model ${pyrepr(sv.postgres?.image)}`);
}

async function run_teams(groups, db, port) {
  const T = new Teams(db, port);
  let seeded = false;
  try {
    let t = mono();
    seeded = await T.start();
    console.log(`teams setup ${(mono() - t).toFixed(1)}s${truthy(seeded) ? " (seeded)" : ""}, firmware ${T.fw}, ce ${T.ce}`);
    const first = ["ontology", "catalog", "federate", "teamui", "wb", "teammcp", "deploy", "vector"].filter((g) => py_in(g, groups));
    const fns = { vector: g_vector, ontology: g_ontology, catalog: g_catalog, federate: g_federate, teamui: g_teamui, wb: g_wb, teammcp: g_teammcp, deploy: g_deploy,
      graphs: g_graphs, pin: g_pin };
    for (const g of first) {
      t = mono();
      try {
        await fns[g](T);
      } catch (e) {
        check(false, `group ${g} raised ${errmsg(e)}`);
      }
      console.log(`group ${g} ${(mono() - t).toFixed(1)}s`);
    }
    const last = ["graphs", "pin"].filter((g) => py_in(g, groups));
    if (truthy(last)) {
      t = mono();
      const res = (await Promise.allSettled(last.map((g) => fns[g](T)))).map((x) => (x.status === "fulfilled" ? x.value : x.reason instanceof Error ? x.reason : new Error(String(x.reason))));
      for (const [g, r] of zip(last, res)) {
        if (r instanceof Error) {
          check(false, `group ${g} raised ${errmsg(r)}`);
        }
      }
      console.log(`groups ${last.join(",")} ${(mono() - t).toFixed(1)}s`);
    }
  } finally {
    await T.close();
  }
  return seeded;
}
const COMP = "https://example.org/fw/component/";
const SHP = "https://example.org/fw/shapes/";
const BULK_N = 20000;
const BULK_SHAPES = `@prefix sh: <http://www.w3.org/ns/shacl#> .
@prefix comp: <${COMP}> .
@prefix shapes: <${SHP}> .
@prefix xsd: <http://www.w3.org/2001/XMLSchema#> .
shapes:WidgetShape a sh:NodeShape ; sh:targetClass comp:Widget ;
  sh:property [ sh:path comp:name ; sh:minCount 1 ; sh:maxCount 1 ] ;
  sh:property [ sh:path comp:size ; sh:datatype xsd:integer ] ;
  sh:property [ sh:path comp:part ; sh:class comp:Part ] ;
  sh:property [ sh:path comp:code ; sh:pattern "^W-[0-9]+$" ] .
`;
const RDF_T = "<http://www.w3.org/1999/02/22-rdf-syntax-ns#type>";
const XINT = "http://www.w3.org/2001/XMLSchema#integer";

function bulk_data(d) {
  makedirs(d);
  const p = path.join(d, "widgets.nt");
  const out = [];
  for (const k of range(100)) out.push(`<${COMP}P-${k}> ${RDF_T} <${COMP}Part> .\n`);
  for (const i of range(BULK_N)) {
    const w = `<${COMP}W-${i}>`;
    out.push(`${w} ${RDF_T} <${COMP}Widget> .\n${w} <${COMP}name> "Widget ${i}" .\n${w} <${COMP}size> "${i % 97}"^^<${XINT}> .\n` +
      `${w} <${COMP}code> "W-${i}" .\n${w} <${COMP}part> <${COMP}P-${i % 100}> .\n`);
  }
  write(p, out.join(""));
  const files = {
    "shapes.ttl": BULK_SHAPES,
    "bad.ttl": `@prefix comp: <${COMP}> .
comp:W-bad1 a comp:Widget ; comp:size "big" ; comp:code "X-1" .
comp:W-bad2 a comp:Widget ; comp:name "Two" ; comp:name "Zwei" ; comp:part comp:W-0 .
`,
    "syntax.ttl": `@prefix comp: <${COMP}> .\ncomp:W-x comp:name "open\n`,
    "a.ttl": `@prefix comp: <${COMP}> .\ncomp:K-1 a comp:Part ; comp:name "Part one"@en .\ncomp:K-2 a comp:Part .\ncomp:K-3 a comp:Part ; comp:name "Größe ✓" .\n`,
    "b.ttl": `@prefix comp: <${COMP}> .\ncomp:K-1 a comp:Part ; comp:name "Part one"@en .\ncomp:K-4 a comp:Part .\n`,
  };
  for (const [n, t] of Object.entries(files)) write(path.join(d, n), t);
  return p;
}

function xml_count_results(buf, ns, local) {
  let s = Buffer.isBuffer(buf) ? buf.toString("utf8") : String(buf);
  s = s.replace(/^﻿/, "").replace(/<\?[\s\S]*?\?>/g, "").replace(/<!--[\s\S]*?-->/g, "").replace(/<!\[CDATA\[[\s\S]*?\]\]>/g, "");
  const re = /<(\/?)([A-Za-z_][\w.\-:]*)((?:\s+[A-Za-z_][\w.\-:]*\s*=\s*(?:"[^"]*"|'[^']*'))*)\s*(\/?)>/g;
  const stack = [];
  let pos = 0, roots = 0, n = 0, m;
  const fail = (msg) => {
    const e = new Error(msg);
    e.name = "ParseError";
    throw e;
  };
  while ((m = re.exec(s))) {
    if (s.slice(pos, m.index).includes("<")) fail("not well-formed");
    if (!stack.length && s.slice(pos, m.index).trim()) fail("junk outside root");
    pos = re.lastIndex;
    const [, close, name, attrs, self] = m;
    if (close) {
      if (attrs.trim() || self) fail("bad end tag");
      const top = stack.pop();
      if (!top || top.name !== name) fail("mismatched tag");
      continue;
    }
    if (!stack.length) {
      if (roots) fail("junk after document element");
      roots++;
    }
    const scope = { ...(stack.length ? stack.at(-1).ns : {}) };
    for (const a of attrs.matchAll(/([A-Za-z_][\w.\-:]*)\s*=\s*(?:"([^"]*)"|'([^']*)')/g)) {
      const v = a[2] ?? a[3];
      if (a[1] === "xmlns") scope[""] = v;
      else if (a[1].startsWith("xmlns:")) scope[a[1].slice(6)] = v;
    }
    const i = name.indexOf(":");
    const pre = i < 0 ? "" : name.slice(0, i);
    const loc = i < 0 ? name : name.slice(i + 1);
    if (pre && !(pre in scope)) fail("unbound prefix");
    if ((scope[pre] ?? "") === ns && loc === local) n++;
    if (!self) stack.push({ name, ns: scope });
  }
  if (s.slice(pos).includes("<") || (s.slice(pos).trim() && !stack.length && roots)) fail("not well-formed");
  if (stack.length || !roots) fail("no element found");
  return n;
}

class Bulk {
  constructor(db, port) {
    this.db = db;
    this.port = free_port(port);
    this.base = `http://127.0.0.1:${this.port}`;
    this.dir = path.join(SHOTS, "bulk");
    this.env = { ...process.env, QUADRA_PG_URL: db, QUADRA_SCHEMA: "pilot_bulk", QUADRA_CONFIG: path.join(ROOT, FIXTURE_CONFIG) };
    this.proc = null;
  }

  async cli(...args) {
    return await run(cli_cmd("--schema", "pilot_bulk", ...args), { cwd: ROOT, env: this.env });
  }

  async start() {
    this.nt = bulk_data(this.dir);
    const r = await this.cli("init", "--reset");
    check(r.returncode === 0, `bulk: init scratch schema ${r.stderr.slice(-300)}`);
    this.proc = popen(cli_cmd("--schema", "pilot_bulk", "serve", "--port", String(this.port)), { cwd: ROOT, env: this.env, log: path.join(SHOTS, "server-bulk.log") });
    if (!(await wait_http(this.base + "/api/login/fixtures", this.proc))) throw new Error("bulk server did not start " + read(path.join(SHOTS, "server-bulk.log")).slice(-500));
    this.A = new Api(this.base);
    this.c = this.A.as_("dev-admin");
    const g1 = (await j(await this.c.get("/api/graphs")))?.graphs;
    let gs;
    if (truthy(g1)) gs = g1;
    else {
      const g2 = (await j(await this.c.get("/api/graphs")))?.items;
      gs = truthy(g2) ? g2 : [];
    }
    this.giri = {};
    for (const g of gs) if (g && typeof g === "object" && !Array.isArray(g) && "key" in g && "iri" in g) this.giri[g.key] = g.iri;
  }

  async close() {
    if (truthy(this.A ?? null)) await this.A.close();
    if (this.proc) {
      this.proc.terminate();
      try {
        await this.proc.wait(5);
      } catch (e) {
        if (e.name !== "TimeoutError") throw e;
        this.proc.kill();
      }
    }
  }

  async count(q) {
    const r = await this.c.post("/sparql", { content: q, headers: { "Content-Type": "application/sparql-query", Accept: "application/sparql-results+json" } });
    const b = r.json().results.bindings;
    return truthy(b) ? parseInt(b[0].n.value, 10) : null;
  }
}

function last_json(stdout) {
  return JSON.parse(splitlines(stdout.trim()).at(-1));
}

async function g_bulk(B) {
  const c = B.c;
  let r = await B.cli("load", "--help");
  check(r.returncode === 0 && r.stdout.includes("--replace") && r.stdout.includes("--graph"), "bulk: load --help lists --graph and --replace");
  r = await c.post("/api/load?graph=core/shapes", { content: fs.readFileSync(path.join(B.dir, "shapes.ttl")), headers: { "Content-Type": "text/turtle" } });
  const sh = await j(r);
  check(r.status_code === 201 && truthy(sh?.applied) && (sh.adds ?? 0) >= 14, `bulk: API load of the shapes graph ${r.status_code} ${pyrepr(sh).slice(0, 300)}`);
  let t = mono();
  r = await B.cli("load", B.nt, "--graph", "hw/power");
  const wall = mono() - t;
  const res = r.returncode === 0 && r.stdout.trim() ? last_json(r.stdout) : {};
  let want = BULK_N * 5 + 100;
  const ok = check(truthy(res.applied) && res.statements === want && res.adds === want && res.retires === 0,
    `bulk: CLI load of ${want} quads applies as one version ${r.stdout.slice(-300)} ${r.stderr.slice(-300)}`);
  if (truthy(ok)) {
    const ms = res.ms;
    B.rate = want / (ms.total / 1000);
    console.log(`  bulk load: ${want} quads, engine ${(ms.total / 1000).toFixed(2)}s (parse ${ms.parse}ms, write ${ms.write}ms, shacl ${ms.check}ms) ` +
      `= ${B.rate.toLocaleString("en-US", { maximumFractionDigits: 0 })} quads/s; ix ${ms.index ?? 0}ms; CLI wall ${wall.toFixed(2)}s = ${(want / wall).toLocaleString("en-US", { maximumFractionDigits: 0 })} quads/s`);
  }
  let row, esize, erows;
  await with_db(B.db, { autocommit: true }, async (db) => {
    row = await db.one(`select c.action, jsonb_array_length(c.edits), c.adds, c.edit_hash, m.kind, m.adds, v.adds, encode(ch.edit_hash, 'hex'),
                                   (select count(*) from pilot_bulk.feed f where f.version = v.id), (select count(*) from pilot_bulk.edit e where e.version = v.id),
                                   (select count(*) from pilot_bulk.import_version i where i.version = v.id), c.params->>'source'
                            from pilot_bulk.cs c join pilot_bulk.vmeta m on m.cs = c.id join pilot_bulk.version v on v.id = m.version
                            join pilot_bulk.changeset ch on ch.id = v.id where c.applied_version = %s`, [res.version ?? -1]);
    [esize, erows] = await db.one("select pg_total_relation_size('pilot_bulk.edit'), (select count(*) from pilot_bulk.edit)");
    B.vac = await db.one(`select s.last_vacuum >= c.created, s.last_analyze >= c.created from pg_stat_user_tables s, pilot_bulk.changeset c where s.relid = 'pilot_bulk.quad_head'::regclass and c.id = %s`, [res.version ?? -1]);
  });
  check(eq(B.vac, [true, true]), `bulk: a bulk load vacuums and analyses quad_head after it commits ${pyrepr(B.vac)}`);
  console.log(`  edit log after a ${want}-quad import: ${erows} rows, ${(esize / 1024).toFixed(0)} KB`);
  check(truthy(row) && row[0] === "bulkLoad" && row[1] === 0 && row[2] === want && eq(row[3], res.hash) && row[4] === "load" && row[5] === want
    && row[6] === want && eq(row[7], res.hash) && row[8] === 1 && row[9] === 0 && row[10] === 1 && (truthy(row[11]) ? row[11] : "").endsWith(".nt"),
    `bulk: one history entry with counts, source and the streamed hash, and no per-quad edit rows ${pyrepr(row)}`);
  let v = res.version ?? -1;
  const im = await j(await c.get("/api/imports?kind=quads"));
  let top = (truthy(im?.items) ? im.items : [{}])[0];
  check(top.version === v && top.adds === want && top.retires === 0 && (top.source ?? "").endsWith(".nt") && top.author === "cli"
    && top.rows === `/api/diff?from=${v - 1}&to=${v}`, `bulk: /api/imports lists the import as one entry ${pyrepr(top).slice(0, 300)}`);
  const df = await j(await c.get(`/api/diff?from=${v - 1}&to=${v}&size=3`));
  check((truthy(df?.items) ? df.items : []).length === 3 && truthy(df?.next), `bulk: the import's rows page through /api/diff from the data ${pyrepr(df).slice(0, 300)}`);
  const hi = await j(await c.get(`/api/terms/history?iri=${quote(COMP + "W-19999")}`));
  check(eq((hi.items ?? []).map((x) => x?.version).slice(0, 1), [v]) && (truthy(hi?.items) ? hi.items : [{}])[0]?.adds === 5,
    `bulk: term history shows the import with the term's adds ${pyrepr(hi).slice(0, 300)}`);
  const vs = await j(await c.get("/api/versions?size=1"));
  top = (truthy(vs?.items) ? vs.items : [{}])[0];
  check(top.action === "bulkLoad" && top.adds === want && top.kind === "load", `bulk: versions list shows the load ${pyrepr(top)}`);
  let n = await B.count(`SELECT (COUNT(?w) AS ?n) WHERE { ?w a <${COMP}Widget> }`);
  check(n === BULK_N, `bulk: SPARQL sees every loaded widget ${pyrepr(n)}`);
  const s = await j(await c.get("/api/search?q=W-19999"));
  check((s.items ?? []).some((i) => i?.iri === `${COMP}W-19999`), `bulk: the term index catches up with the load ${pyrepr((s.items ?? []).map((i) => i?.iri).slice(0, 3))}`);
  r = await B.cli("load", B.nt, "--graph", "hw/power");
  const again = r.returncode === 0 && r.stdout.trim() ? last_json(r.stdout) : {};
  check(truthy(again.applied) && again.adds === 0 && eq(again.hash, res.hash), `bulk: reloading the same file adds nothing and hashes the same ${pyrepr(again).slice(0, 200)}`);
  const head = (await j(await c.get("/api/versions/head")))?.version;
  r = await c.post("/api/load?graph=hw/power", { content: fs.readFileSync(path.join(B.dir, "bad.ttl")), headers: { "Content-Type": "text/turtle" } });
  const bad = await j(r);
  const det = (truthy(bad?.checks) ? bad.checks : [{}])[0]?.details;
  const kset = new Map();
  for (const d of truthy(det) ? det : []) {
    const k = [(d.focus_iri ?? "").split("/").at(-1), d.kind];
    kset.set(JSON.stringify(k), k);
  }
  const kinds = sorted(kset.values());
  check(r.status_code === 422 && eq(kinds, [["W-bad1", "datatype"], ["W-bad1", "minCount"], ["W-bad1", "pattern"], ["W-bad2", "class"], ["W-bad2", "maxCount"]]),
    `bulk: SHACL in SQL rejects the load with each violation ${r.status_code} ${pyrepr(kinds)} ${pyrepr(bad).slice(0, 300)}`);
  const head2 = (await j(await c.get("/api/versions/head")))?.version;
  n = await B.count(`SELECT (COUNT(*) AS ?n) WHERE { <${COMP}W-bad2> ?p ?o }`);
  check(eq(head2, head) && n === 0, `bulk: a rejected load rolls back ${pyrepr(head)} ${pyrepr(head2)} ${pyrepr(n)}`);
  r = await c.post("/api/load?graph=hw/power", { content: fs.readFileSync(path.join(B.dir, "syntax.ttl")), headers: { "Content-Type": "text/turtle" } });
  check(r.status_code === 400 && r.text.includes("syntax error"), `bulk: a syntax error rejects the load ${r.status_code} ${r.text.slice(0, 200)}`);
  r = await B.cli("load", path.join(B.dir, "a.ttl"), "--graph", "source/moda-code");
  const a1 = r.stdout.trim() ? last_json(r.stdout) : {};
  r = await B.cli("load", path.join(B.dir, "b.ttl"), "--graph", "source/moda-code", "--replace");
  const b1 = r.stdout.trim() ? last_json(r.stdout) : {};
  check(a1.adds === 5 && b1.adds === 1 && b1.retires === 3, `bulk: --replace retires what the new file leaves out ${pyrepr(a1).slice(0, 120)} ${pyrepr(b1).slice(0, 160)}`);
  let dc = await j(await c.get(`/api/diff/count?from=${(b1.version ?? 0) - 1}&to=${b1.version ?? 0}`));
  check(dc?.adds === 1 && dc?.retires === 3, `bulk: a replace import's adds and retires come from the data ${pyrepr(dc)}`);
  const av = a1.version ?? -1;
  let legacy;
  await with_db(B.db, { autocommit: true }, async (db) => {
    await db.execute("delete from pilot_bulk.import_version where version = %s", [av]);
    await db.execute(`insert into pilot_bulk.edit (changeset, version, op, quad, g, s, p, o)
                      select %(v)s, %(v)s, 1, id, g, s, p, o from pilot_bulk.quad_head where added_in = %(v)s
                      union all select %(v)s, %(v)s, 1, id, g, s, p, o from pilot_bulk.quad_hist where added_in = %(v)s`, { v: av });
    legacy = (await db.one("select count(*) from pilot_bulk.edit where version = %s", [av]))[0];
  });
  r = await B.cli("init");
  let left, iv;
  await with_db(B.db, { autocommit: true }, async (db) => {
    [left, iv] = await db.one("select (select count(*) from pilot_bulk.edit where version = %(v)s), (select count(*) from pilot_bulk.import_version where version = %(v)s)",
      { v: av });
  });
  dc = await j(await c.get(`/api/diff/count?from=${av - 1}&to=${av}`));
  check(legacy === 5 && r.returncode === 0 && left === 0 && iv === 1 && dc?.adds === 5,
    `bulk: startup compacts per-row edit entries of earlier imports into one import entry ${legacy} ${left} ${iv} ${pyrepr(dc)} ${r.stderr.slice(-200)}`);
  const gi = B.giri["source/moda-code"] ?? "";
  const old = await B.count(`SELECT (COUNT(*) AS ?n) WHERE { GRAPH <${gi}> { ?s ?p ?o } }`);
  r = await c.post(`/sparql?version=${pyrepr(a1.version)}`, { content: `SELECT (COUNT(*) AS ?n) WHERE { GRAPH <${gi}> { ?s ?p ?o } }`,
    headers: { "Content-Type": "application/sparql-query", Accept: "application/sparql-results+json" } });
  const was = r.status_code === 200 ? parseInt(r.json().results.bindings[0].n.value, 10) : null;
  check(old === 3 && was === 5, `bulk: retired quads stay queryable as of the earlier version ${pyrepr(old)} ${pyrepr(was)}`);
  const nq = path.join(B.dir, "q.nq");
  write(nq, `<${COMP}K-9> ${RDF_T} <${COMP}Part> <${B.giri["hw/power"] ?? ""}> .\n`);
  r = await B.cli("load", nq);
  const q1 = r.stdout.trim() ? last_json(r.stdout) : {};
  write(nq, `<${COMP}K-8> ${RDF_T} <${COMP}Part> <https://example.org/elsewhere> .\n`);
  r = await B.cli("load", nq);
  const q2 = r.stdout.trim() ? last_json(r.stdout) : {};
  check(q1.adds === 1 && (truthy(q2.error) ? q2.error : "").includes("outside its target graphs"), `bulk: N-Quads keep their graph and only configured graphs take writes ${pyrepr(q1).slice(0, 120)} ${pyrepr(q2)}`);
  r = await B.A.as_("dev-contributor").post("/api/load?graph=hw/power", { content: Buffer.from("<urn:a> <urn:b> <urn:c> ."), headers: { "Content-Type": "application/n-triples" } });
  check(r.status_code === 403, `bulk: only the board bulk-loads ${r.status_code}`);
  const pgi = B.giri["hw/power"] ?? "";
  const up = `INSERT { GRAPH <${pgi}> { ?w <${COMP}tag> "t" } } WHERE { ?w a <${COMP}Widget> } ; ` +
    `INSERT DATA { GRAPH <${pgi}> { <${COMP}Z-zzzzz> a <${COMP}Widget> } }`;
  r = await c.post("/api/validate", { json: { action: "sparqlUpdate", params: { update: up } } });
  v = await j(r);
  const shc = (v.checks ?? []).find((x) => x?.name === "SHACL") ?? {};
  const foc = (shc.details ?? []).map((d) => d?.focus_iri);
  check(shc.state === "failure" && eq(foc, [`${COMP}Z-zzzzz`]), `bulk: change-set SHACL checks every subject past 2,000 ${pyrepr(shc.summary)} ${pyrepr(foc.slice(0, 3))}`);
}

async function g_stream(B) {
  const c = B.c;
  const sel = `SELECT ?w ?name WHERE { ?w a <${COMP}Widget> ; <${COMP}name> ?name }`;
  const hq = { "Content-Type": "application/sparql-query" };
  let r = await c.post("/sparql", { content: sel, headers: { ...hq, Accept: "application/sparql-results+json" } });
  const b = r.status_code === 200 ? r.json().results.bindings : [];
  check(r.headers.get("x-onto-streamed") === "1" && b.length === BULK_N && b[0].w.type === "uri",
    `stream: SPARQL JSON returns all ${BULK_N} rows past the 10,000-row page ${r.status_code} ${b.length} ${r.text.slice(0, 200)}`);
  r = await c.post("/sparql", { content: sel, headers: { ...hq, Accept: "text/csv" } });
  let lines = r.text.split("\r\n");
  check(lines[0] === "w,name" && lines.filter((x) => x).length === BULK_N + 1, `stream: CSV streams every row ${pyrepr(lines.slice(0, 2))} ${lines.length}`);
  r = await c.post("/sparql", { content: sel, headers: { ...hq, Accept: "text/tab-separated-values" } });
  lines = r.text.split("\n");
  check(lines[0] === "?w\t?name" && lines.filter((x) => x).length === BULK_N + 1, `stream: TSV streams every row ${pyrepr(lines.slice(0, 2))}`);
  r = await c.post("/sparql", { content: sel + " LIMIT 5", headers: { ...hq, Accept: "application/sparql-results+xml" } });
  let n;
  try {
    n = xml_count_results(r.content, "http://www.w3.org/2005/sparql-results#", "result");
  } catch (e) {
    if (e.name !== "ParseError") throw e;
    n = -1;
  }
  check(n === 5, `stream: SPARQL XML parses ${n} ${r.text.slice(0, 200)}`);
  r = await c.post("/sparql", { content: `ASK { <${COMP}W-7> a <${COMP}Widget> }`, headers: { ...hq, Accept: "application/sparql-results+json" } });
  check(r.status_code === 200 && r.json()?.boolean === true, `stream: ASK answers true ${r.text.slice(0, 200)}`);
  r = await c.post("/sparql", { content: `ASK { <${COMP}W-x> a <${COMP}Widget> }`, headers: { ...hq, Accept: "text/csv" } });
  check(r.text === "false\n", `stream: ASK as CSV answers false ${r.text.slice(0, 50)}`);
  const one = `CONSTRUCT { ?w ?p ?o } WHERE { VALUES ?w { <${COMP}W-3> <${COMP}W-4> } ?w ?p ?o }`;
  const got = {};
  for (const [acc, fmt] of [["text/turtle", "turtle"], ["application/n-triples", "nt"], ["application/n-quads", "nquads"], ["application/ld+json", "json-ld"]]) {
    r = await c.post("/sparql", { content: one, headers: { ...hq, Accept: acc } });
    try {
      got[fmt] = await rdf_count(r.text, fmt);
    } catch (e) {
      got[fmt] = `${e?.name ?? "Error"}: ${String(e?.message ?? e).slice(0, 80)}`;
    }
  }
  check(Object.values(got).every((v) => v === 10), `stream: CONSTRUCT parses as Turtle, N-Triples, N-Quads and JSON-LD ${pyrepr(got)}`);
  const exp = `CONSTRUCT { ?s ?p ?o } WHERE { GRAPH <${B.giri["hw/power"] ?? ""}> { ?s ?p ?o } }`;
  const base = rss_kb(B.proc.pid);
  const peak = [base];
  const stop = new Event();
  const rss_async = async (pid) => parseInt((await run(["ps", "-o", "rss=", "-p", String(pid)])).stdout.trim() || "0", 10);
  const sample = async () => {
    while (!stop.is_set()) {
      peak[0] = Math.max(peak[0], await rss_async(B.proc.pid));
      await asleep(0.01);
    }
  };
  const st = sample();
  const t = mono();
  n = 0;
  let size = 0;
  const cl = new Http({ base_url: B.base, headers: { Authorization: "Bearer dev-admin", "Accept-Encoding": "identity" }, timeout: 120 });
  try {
    const sr = await cl.stream("POST", "/sparql", { content: exp, headers: { ...hq, Accept: "application/n-triples" } });
    try {
      for await (const chunk of sr.aiter_bytes()) {
        size += chunk.length;
        for (let i = 0; i < chunk.length; i++) if (chunk[i] === 10) n++;
      }
    } finally {
      sr.aclose();
    }
  } finally {
    cl.aclose();
  }
  const dt = mono() - t;
  stop.set();
  await st;
  const want = BULK_N * 5 + 101;
  const grow = (peak[0] - base) / 1024;
  console.log(`  stream export: ${n} triples, ${(size / 1e6).toFixed(1)} MB in ${dt.toFixed(2)}s (${(n / dt).toLocaleString("en-US", { maximumFractionDigits: 0 })} triples/s); server RSS ${(base / 1024).toFixed(0)} MB -> peak ${(peak[0] / 1024).toFixed(0)} MB (+${grow.toFixed(1)} MB)`);
  check(n === want && grow < Math.max(24.0, size / 1e6 / 4), `stream: a ${n}-triple CONSTRUCT export streams with flat server memory (+${grow.toFixed(1)} MB for ${(size / 1e6).toFixed(1)} MB)`);
  r = await c.post("/api/query", { json: { query: sel, size: 100, page: 2 } });
  const u = await j(r);
  check(u?.truncated === true && u?.total === 10000 && (u.rows ?? []).length === 100 && u?.page === 2,
    `stream: the UI query keeps its 10,000-row cap and pages ${pyrepr(u?.total)} ${pyrepr(u?.truncated)} ${(u.rows ?? []).length}`);
  r = await c.post("/sparql", { content: sel, headers: hq });
  check(r.headers.get("x-onto-truncated") === "1" && !r.headers.has("x-onto-streamed"), `stream: clients without a SPARQL Accept keep the capped answer ${pyrepr(Object.fromEntries(r.headers.items()))}`);
}

async function run_bulk(groups, db, port) {
  const B = new Bulk(db, port);
  try {
    let t = mono();
    await B.start();
    console.log(`bulk setup ${(mono() - t).toFixed(1)}s, server ${B.base}`);
    for (const [g, fn] of [["bulk", g_bulk], ["stream", g_stream]]) {
      if (!py_in(g, groups) && !(g === "bulk" && py_in("stream", groups))) continue;
      t = mono();
      try {
        await fn(B);
      } catch (e) {
        check(false, `group ${g} raised ${errmsg(e)}`);
      }
      console.log(`group ${g} ${(mono() - t).toFixed(1)}s`);
    }
  } finally {
    await B.close();
  }
}
const GV_FW = "https://example.org/fw/";
const GV_M = "https://example.org/fw/moda/";
const GV_C = "https://example.org/fw/moda/code/";
const GV_R = "https://example.org/fw/component/";
const GV_S = "https://example.org/fw/moda/source/";
const GV_LBL = "<http://www.w3.org/2000/01/rdf-schema#label>";
const RDFS_SEE = "http://www.w3.org/2000/01/rdf-schema#seeAlso";
const GV_FNS = ["clk_ramp_init", "clk_ramp_step", "clk_set_target", "clk_limit_check", "clk_ramp_core", "clk_ramp_abort", "clk_ramp_done", "rail_ramp_hook",
  "clk_ramp_tick", "clk_ramp_wait", "clk_ramp_cfg", "clk_ramp_dbg"];
const GV_TICKETS = 1206;
const GV_OBS = "SWDEV-0001";
const GV_OB = "https://example.org/fw/moda/observation/SWDEV-0001/";
const GV_LT = "https://example.org/fw/moda/ticket/LT-4952";
const GV_LT_T = "'Assertion Failed' popup observed intermittently during first launch for Module A power-up sequence: The Long Title Edition";
const GV_LT_C = ("The memory allocation related issue observed in Module A on the first launch, though the board recovers by ignoring the popup. " +
  "The repro rate is 2/5 for each fresh image download. The issue is not observed from the second boot once the shader cache is warm. " +
  "Observed on mobile platforms (verified with board rev B, rev C and rev D). Not observed on desktop platforms with discrete graphics.");
const GV_LT_SMALL = [["observedTicket", "in", 4], ["used", "out", 2], ["placedTicket", "in", 2], ["linkFrom", "out", 1], ["reportingTicket", "in", 1], ["commentOn", "in", 1]];
const GV_LT_BIG = ["relatedTo", "blocks", "duplicates", "mentions", "attachedLog", "testedOn", "assignedTeam", "linkedChange"];
const GV_LT_WORDS = ["Observation Application", "Program", "Regression", "Event", "Handoff", "Build", "Sighting", "Review"];

function gv_data(d) {
  makedirs(d);
  const p2 = (n) => String(n).padStart(2, "0");
  const fw = (x) => `<${GV_FW}${x}>`;
  const m = (x) => `<${GV_M}${x}>`;
  const c = (x) => `<${GV_C}${x}>`;
  const r = (x) => `<${GV_R}${x}>`;
  const sp = (x) => `<${GV_S}${x}>`;
  const lit = (x) => '"' + String(x) + '"';
  const out = { "feature/moda": [], "source/moda-code": [], "hw/power": [], "source/moda-docs": [] };
  const t = (g, s, p, o) => {
    out[g].push(`${s} ${p} ${o} .`);
  };
  const T = RDF_T;
  t("feature/moda", m("module-a"), T, fw("Module"));
  t("feature/moda", m("module-a"), GV_LBL, lit("Module A"));
  const fa = m("feature-a");
  t("feature/moda", fa, T, fw("Feature"));
  t("feature/moda", fa, GV_LBL, lit("Feature A"));
  t("feature/moda", fa, "<http://www.w3.org/2000/01/rdf-schema#comment>", lit("Clock ramp"));
  t("feature/moda", fa, fw("partOf"), m("module-a"));
  t("feature/moda", fa, fw("owner"), lit("Power team"));
  for (let i = 0; i < 30; i++) {
    const f = m(`feature-${p2(i)}`);
    t("feature/moda", f, T, fw("Feature"));
    t("feature/moda", f, GV_LBL, lit(`Feature ${p2(i)}`));
    t("feature/moda", f, fw("partOf"), m("module-a"));
    for (let k = 0; k < 6; k++) {
      const fn = c(`fn_${p2(i)}_${k}`);
      t("source/moda-code", fn, T, fw("Function"));
      t("source/moda-code", fn, GV_LBL, lit(`fn_${p2(i)}_${k}`));
      t("feature/moda", f, fw("implementedBy"), fn);
      t("source/moda-code", fn, fw("calls"), c(`fn_${p2((i + 1) % 30)}_${(k + 1) % 6}`));
    }
  }
  GV_FNS.forEach((n, i) => {
    const fn = c(n);
    t("source/moda-code", fn, T, fw("Function"));
    t("source/moda-code", fn, GV_LBL, lit(n));
    t("source/moda-code", fn, fw("file"), lit("src/power/rail_ctrl.c"));
    t("source/moda-code", fn, fw("line"), lit(100 + i * 28));
    t("source/moda-code", fn, fw("owner"), lit("Power team"));
    t("feature/moda", fa, fw("implementedBy"), fn);
    for (let k = 0; k < i % 4; k++) t("source/moda-code", fn, fw("calls"), c(GV_FNS[(i + k + 1) % GV_FNS.length]));
  });
  const step = c("clk_ramp_step");
  const regs = ["RAMP_CTRL", "RAMP_STEP", "CLK_STATUS", "CLK_DIV", "CLK_SRC", "PLL_LOCK", "VOLT_TGT", "RAIL_EN", "RAMP_LIM"];
  regs.forEach((n, i) => {
    const rg = r(n);
    t("hw/power", rg, T, fw("Register"));
    t("hw/power", rg, GV_LBL, lit(n));
    t("hw/power", rg, fw("address"), lit(`0x${(0x1A0 + i * 4).toString(16).toUpperCase()}`));
    t("hw/power", rg, fw("width"), lit(32));
    t("source/moda-code", i < 3 ? step : c(GV_FNS[i % GV_FNS.length]), fw("writes"), rg);
  });
  for (const n of regs.slice(3, 9)) t("source/moda-code", step, fw("reads"), r(n));
  for (let k = 0; k < 14; k++) t("source/moda-code", step, fw("calls"), c(`fn_${p2(k)}_${k % 6}`));
  for (let k = 0; k < 9; k++) t("source/moda-code", c(`fn_${p2(k + 10)}_${k % 6}`), fw("calls"), step);
  for (const n of ["4.2", "4.3", "7.1"]) {
    const s_ = sp("spec-" + n.replace(/\./g, "-"));
    t("source/moda-docs", s_, T, fw("SpecSection"));
    t("source/moda-docs", s_, GV_LBL, lit("Spec " + n));
    t("feature/moda", fa, "<http://www.w3.org/ns/prov#wasDerivedFrom>", s_);
  }
  for (let k = 0; k < 41; k++) {
    const dd = sp(`doc-${p2(k)}`);
    t("source/moda-docs", dd, T, fw("Document"));
    t("source/moda-docs", dd, GV_LBL, lit(`Doc ${p2(k)}`));
    t("feature/moda", fa, "<http://www.w3.org/2000/01/rdf-schema#seeAlso>", dd);
  }
  for (let k = 0; k < GV_TICKETS; k++) {
    const tk = m(`ticket/T-${1000 + k}`);
    t("feature/moda", tk, T, fw("Ticket"));
    t("feature/moda", tk, GV_LBL, lit(`T-${1000 + k}`));
    t("feature/moda", tk, fw("affects"), fa);
    t("feature/moda", tk, fw("affects"), m(`feature-${p2(k % 30)}`));
    if (k < 38) t("feature/moda", tk, fw("affects"), step);
  }
  const ot = m("ticket/" + GV_OBS);
  t("feature/moda", ot, T, fw("Ticket"));
  t("feature/moda", ot, GV_LBL, lit(GV_OBS));
  for (const [kd, kl] of [["hang", "Hang"], ["timeout", "Timeout"]]) {
    t("feature/moda", fw("kind/" + kd), T, fw("ObservationKind"));
    t("feature/moda", fw("kind/" + kd), GV_LBL, lit(kl));
  }
  for (let k = 0; k < 4; k++) {
    const ob = `<${GV_OB}${21231 + k}>`;
    t("feature/moda", ob, T, fw("Observation"));
    t("feature/moda", ob, fw("observedTicket"), ot);
    t("feature/moda", ob, fw("observationKind"), fw("kind/" + ["hang", "timeout"][k % 2]));
    t("feature/moda", ob, fw("observedValue"), lit(`${(3.2 + k / 10).toFixed(1)} ms`));
  }
  const lt = `<${GV_LT}>`;
  t("feature/moda", lt, T, fw("Ticket"));
  t("feature/moda", lt, GV_LBL, lit(GV_LT_T));
  t("feature/moda", lt, "<http://www.w3.org/2000/01/rdf-schema#comment>", lit(GV_LT_C));
  t("feature/moda", lt, fw("status"), lit("Open"));
  let kk = 0;
  for (const [p_, d_, cnt] of [...GV_LT_SMALL, ...GV_LT_BIG.map((b) => [b, "out", 30])]) {
    for (let i = 0; i < cnt; i++) {
      kk += 1;
      const x = m(`long/${p_}-${p2(i)}`);
      const word = GV_LT_WORDS[kk % GV_LT_WORDS.length];
      t("feature/moda", x, T, fw(split(word)[0]));
      t("feature/moda", x, GV_LBL, lit(`${word}: 2026-05-${p2(1 + kk % 28)}T03:42:${p2(kk % 60)}Z-LT-4952-${p_}-${p2(i)} first launch regression after resume on board rev ${String.fromCharCode(66 + kk % 3)}`));
      t("feature/moda", d_ === "out" ? lt : x, fw(p_), d_ === "out" ? x : lt);
    }
  }
  const files = {};
  for (const [g, lines] of Object.entries(out)) {
    const fp = path.join(d, g.replace(/\//g, "-") + ".nt");
    write(fp, lines.join("\n") + "\n");
    files[g] = fp;
  }
  return files;
}

const GV_GROUPS = ["gview", "gvnav", "gvtype", "gvsi", "split"];
const GV_SIZES = [[1440, 900], [1024, 768], [390, 844]];
const GV_F = GV_M + "feature-a";
const GV_STEP = GV_C + "clk_ramp_step";
const GV_HOOD = { "in https://example.org/fw/affects": GV_TICKETS, "out http://www.w3.org/2000/01/rdf-schema#seeAlso": 41,
  "out https://example.org/fw/implementedBy": GV_FNS.length, "out http://www.w3.org/ns/prov#wasDerivedFrom": 3, "out https://example.org/fw/partOf": 1 };
const GV_IDLE = "() => window.__gv && !document.querySelector('#gvbody.loading, #gvbusy.on, #gvpanel[data-pend], .gv-res[data-pend], .gv-uses[data-pend], #gvleg[data-pend], #gvtp[data-pend], [data-gvp]') && ![...document.querySelectorAll('#gvcnt')].some((e) => e.textContent.includes('…'))";

const GV_BOX_JS = `(k) => { const b = document.querySelector(\`[data-gk="\${k}"] .gv-ib, .gv-ib[data-gk="\${k}"]\`); const l = b.querySelector('.gv-ibl'), r = l.querySelector('.gv-ibr'), br = b.getBoundingClientRect(); const n = b.querySelector('.gv-ibh .n'), t = b.querySelector('.gv-ibh .t'); const lh = n ? parseFloat(getComputedStyle(n).lineHeight) || 18 : 0; const out = [...b.querySelectorAll('.gv-ibh *, .gv-ibft *, .gv-ibr .nm')].filter((e) => { const x = e.getBoundingClientRect(); return x.width > 0 && (x.right > br.right + 1 || x.left < br.left - 1); }).map((e) => e.className).slice(0, 4); return { rows: l.querySelectorAll('.gv-ibr').length, vis: r ? Math.round(l.clientHeight / r.offsetHeight * 10) / 10 : 0, scroll: l.scrollHeight > l.clientHeight + 1, foot: b.querySelector('.gv-ibft .mono').textContent, prev: b.querySelector("[data-gpg='-1']").disabled, next: b.querySelector("[data-gpg='1']").disabled, oneline: !n || n.getBoundingClientRect().height <= lh * 1.5, tfit: !t || t.scrollWidth <= t.clientWidth, out }; }`;
const n_ = (x) => x.toLocaleString("en-US");

function GV_K(d, p) {
  return `${d} ${p}`;
}

class GView {
  constructor(db, port) {
    this.db = db;
    this.port = free_port(port);
    this.eport = free_port(this.port + 1);
    this.base = `http://127.0.0.1:${this.port}`;
    this.ebase = `http://127.0.0.1:${this.eport}`;
    this.dir = path.join(SHOTS, "gview");
    this.env = { ...process.env, QUADRA_PG_URL: db, QUADRA_CONFIG: path.join(ROOT, FIXTURE_CONFIG) };
    this.procs = [];
  }

  async cli(schema, ...args) {
    return await run(cli_cmd("--schema", schema, ...args), { cwd: ROOT, env: this.env });
  }

  async start() {
    const files = gv_data(this.dir);
    const rs = await Promise.all([this.cli("pilot_gview", "init", "--reset"), this.cli("pilot_gview0", "init", "--reset")]);
    check(rs.every((r) => r.returncode === 0), `gview: init scratch schemas ${pyrepr(rs.map((r) => r.stderr.slice(-200)))}`);
    for (const [g, fp] of Object.entries(files)) {
      const r = await this.cli("pilot_gview", "load", fp, "--graph", g);
      const res = r.returncode === 0 && r.stdout.trim() ? JSON.parse(splitlines(r.stdout.trim()).at(-1)) : {};
      check(res?.applied, `gview: load ${g} ${r.stdout.slice(-200)} ${r.stderr.slice(-200)}`);
    }
    for (const [schema, name] of [["pilot_gview", "gview"], ["pilot_gview0", "gview0"]]) {
      const log = path.join(SHOTS, `server-${name}.log`);
      let port = name === "gview" ? this.port : this.eport;
      let p = null;
      let ok = false;
      for (let _ = 0; _ < 5; _++) {
        p = popen(cli_cmd("--schema", schema, "serve", "--port", String(port)), { cwd: ROOT, env: this.env, log });
        if (await wait_http(`http://127.0.0.1:${port}/api/login/fixtures`, p, undefined, log)) {
          ok = true;
          break;
        }
        if (p.poll() === null) p.kill();
        port = free_port(port + 2);
      }
      if (!ok) throw new Error(`${name} server did not start ` + read(log).slice(-500));
      this.procs.push(p);
      if (name === "gview") {
        this.port = port;
        this.base = `http://127.0.0.1:${port}`;
      } else {
        this.eport = port;
        this.ebase = `http://127.0.0.1:${port}`;
      }
    }
    this.A = new Api(this.base);
    this.c = this.A.as_("dev-admin");
    this.E = new Api(this.ebase);
  }

  async close() {
    for (const a of [this.A ?? null, this.E ?? null]) {
      if (a) await a.close();
    }
    for (const p of this.procs) {
      p.terminate();
      try {
        await p.wait(5);
      } catch (e) {
        if (e.name !== "TimeoutError") throw e;
        p.kill();
      }
    }
  }

  async count(text) {
    const r = await j(await this.c.post("/api/query", { json: { query: text, size: 1 } }));
    return truthy(r?.rows) ? parseInt(r.rows[0][0].value, 10) : null;
  }

  async hood(u, ex) {
    const f = ex.map((e) => `?x != <${e}>`).join(" && ");
    const q = `SELECT ?p ?d (COUNT(DISTINCT ?x) AS ?n) WHERE { { <${u}> ?p ?x FILTER(isIRI(?x) && ?p != ${RDF_T}) BIND("out" AS ?d) } UNION { ?x ?p <${u}> BIND("in" AS ?d) } FILTER(${f}) } GROUP BY ?p ?d`;
    const r = await j(await this.c.post("/api/query", { json: { query: q, size: 300 } }));
    const o = {};
    for (const row of r.rows ?? []) o[`${row[1].value} ${row[0].iri}`] = parseInt(row[2].value, 10);
    return o;
  }
}

async function gv_ctx(browser, base, w, h, theme) {
  const ctx = await browser.newContext({ viewport: { width: w, height: h } });
  ctx.setDefaultTimeout(8000);
  await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  await ctx.addInitScript(`if (!sessionStorage.getItem('pilot-init')) { sessionStorage.setItem('pilot-init', '1'); localStorage.clear(); localStorage.setItem('quadra.theme', '${theme}'); }`);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  return [ctx, pg, errs];
}

async function gv_wait(pg, after) {
  await wait_ready(pg, "gv", after);
  await pg.waitForFunction(GV_IDLE);
}

async function gv_open(pg, base, p) {
  const s = await seq(pg);
  await pg.goto(base + p);
  await gv_wait(pg, s === 0 ? 0 : -1);
}

async function gv_do(pg, fn, view = "gv") {
  const s = await seq(pg);
  await fn();
  if (view === "gv") await gv_wait(pg, s);
  else await wait_ready(pg, view, s);
}

async function gv_st(pg) {
  return await pg.evaluate("window.__gv");
}

const GV_COL = (iri) => "/graph?" + urlencode({ iri, mode: "i", lay: "col" });
const GV_BOXU = (iri) => "/graph?" + urlencode({ iri, mode: "i", lay: "box" });
const GV_LAY_JS = "() => [...document.querySelectorAll('.gv-lay [data-lay]')].filter((e) => e.checkVisibility()).map((e) => [e.dataset.lay, e.classList.contains('on')])";

async function gv_select(pg, iri) {
  await gv_do(pg, () => pg.click(`.gv-cg[data-key='${GV_K("out", GV_FW + "implementedBy")}']`));
  await gv_do(pg, () => pg.click(`.gv-ci[data-pick='${iri}']`));
}

const GV_FIT_JS = "() => { const r = document.documentElement; const over = [...document.querySelectorAll('.gv *')].filter((e) => { const b = e.getBoundingClientRect(); return b.width > 0 && (b.right > innerWidth + 1 || b.left < -1) && !e.closest('.gv-cols, .gv-path, .gv-stage, .gv-res, .gv-legc'); }).map((e) => typeof e.className === 'string' ? e.className : e.tagName).slice(0, 5); return { sw: r.scrollWidth, w: innerWidth, over }; }";

async function g_gv_cols(browser, G, theme, w, h, step_edges) {
  const [ctx, pg, errs] = await gv_ctx(browser, G.base, w, h, theme);
  const tag = `gview columns ${theme} ${w}`;
  try {
    await gv_open(pg, G.base, GV_COL(GV_F));
    let st = await gv_st(pg);
    const tabs = await pg.$$eval(".gv-modes [data-mode]", "els => els.map((e) => [e.dataset.mode, e.classList.contains('on')])");
    const lay = await pg.evaluate(GV_LAY_JS);
    check(st.mode === "i" && st.lay === "col" && st.focus === GV_F && eq(tabs, [["s", false], ["i", true]]) && eq(lay, [["box", false], ["col", true]]), `${tag}: opens Instance mode in the Columns layout on the focus node ${pyrepr([st.mode, st.lay, st.focus, tabs, lay])}`);
    check((await pg.getAttribute("html", "data-theme")) === theme, `${tag}: theme ${theme}`);
    let fit = await pg.evaluate(GV_FIT_JS);
    check(fit.sw <= fit.w && !truthy(fit.over), `${tag}: nothing overflows the viewport ${pyrepr(fit)}`);
    const got = await pg.evaluate("Object.fromEntries([...document.querySelectorAll('.gv-col.gv-nd .gv-cg')].map((b) => [b.dataset.key, +b.querySelector('.n').textContent.replace(/,/g, '')]))");
    check(eq(got, GV_HOOD), `${tag}: the root column counts each predicate group ${pyrepr(got)}`);
    await gv_select(pg, GV_STEP);
    st = await gv_st(pg);
    const title = w >= 820 ? await pg.innerText("#gvpanel .gv-dt") : await pg.innerText(".gv-nhead .gv-dt");
    check(st.sel === GV_STEP && title === "clk_ramp_step", `${tag}: selecting a node opens its panel ${st.sel} ${pyrepr(title)}`);
    if (w >= 820) {
      const tot = await pg.innerText("#gvpanel .gv-edges .gv-sh .mono");
      check(tot === step_edges.toLocaleString("en-US"), `${tag}: the panel counts the node's edges ${tot} want ${step_edges}`);
    }
    const acts = await pg.$$eval("#gvpanel .gv-acts .gv-btn, .gv-cbar .gv-btn", "els => els.filter((e) => e.offsetParent).map((e) => e.textContent)");
    check(eq(acts.slice(-4), ["Focus", "Expand", "Query", "Open term"]), `${tag}: Focus, Expand, Query and Open term in the panel ${pyrepr(acts)}`);
    fit = await pg.evaluate(GV_FIT_JS);
    check(fit.sw <= fit.w && !truthy(fit.over), `${tag}: nothing overflows with the panel open ${pyrepr(fit)}`);
    await pg.screenshot({ path: path.join(SHOTS, "gv", `col-${w}-${theme}.png`) });
    if (w === 1440) {
      const res = await pg.evaluate(WB_CONTRAST_JS);
      check(res.n > 0 && !truthy(res.fails), `${tag}: text meets WCAG AA ${pyrepr(res.fails.slice(0, 4))}`);
    }
    check(!truthy(errs), `${tag}: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    await ctx.close();
  }
}

async function g_gv_labels(browser, G, theme, w, h) {
  const [ctx, pg, errs] = await gv_ctx(browser, G.base, w, h, theme);
  const ot = GV_M + "ticket/" + GV_OBS, ob = GV_OB + "21231";
  const want = ["Hang: 3.2 ms", "Observation", "21231"];
  const tag = `gview labels ${theme} ${w}`;
  const row_js = "(e) => [e.querySelector('.nm').textContent, (e.querySelector('.gv-ty') || {}).textContent, (e.querySelector('.gv-ln') || {}).textContent]";
  try {
    await gv_open(pg, G.base, GV_COL(ot));
    const e = await pg.evaluate("(q) => fetch('/api/graph/nb?' + q).then((r) => r.json())", urlencode({ iri: ot, p: GV_FW + "observedTicket", dir: "in", size: 10 }));
    const labs = sorted(e.rows.map((r) => e.terms[r.x].label));
    check(eq(labs, ["Observation · Hang: 3.2 ms", "Observation · Hang: 3.4 ms", "Observation · Timeout: 3.3 ms", "Observation · Timeout: 3.5 ms"]),
      `${tag}: unlabeled nodes get class plus kind and value labels from the server ${pyrepr(labs)}`);
    await gv_do(pg, () => pg.click(`.gv-col.gv-nd .gv-cg[data-key='in ${GV_FW}observedTicket']`));
    const rows = await pg.$$eval(".gv-col.gv-lst .gv-ci", `els => els.map(${row_js})`);
    check(rows.length === 4 && rows.every((r) => r[1] === "Observation" && truthy(r[2]) && /^\d+$/.test(r[2]) && r[0].includes(":")), `${tag}: Columns rows show kind and value, a type tag and the local name ${pyrepr(rows)}`);
    await gv_do(pg, () => pg.click(`.gv-col.gv-lst .gv-ci[data-pick='${ob}']`));
    const hd = await pg.$$eval(".gv-col.gv-nd .gv-ct", "els => els.map((e) => [e.querySelector('.t').textContent, (e.querySelector('.gv-ty') || {}).textContent])");
    check(py_in(["Hang: 3.2 ms", "Observation"], hd), `${tag}: the node column header shows the label and type tag ${pyrepr(hd)}`);
    const sel = w >= 820 ? "#gvpanel .gv-dt" : ".gv-nhead .gv-dt";
    if (await pg.locator(sel).count()) {
      const dt = await pg.innerText(sel);
      check(dt === "Hang: 3.2 ms", `${tag}: the detail header names the node by kind and value ${pyrepr(dt)}`);
    }
    const chips = await pg.$$eval(".gv-path .gv-pn", `els => els.map(${row_js})`);
    await pg.screenshot({ path: path.join(SHOTS, "gv", `labels-${w}-${theme}.png`) });
    check(py_in([...want], chips.map((c) => [...c])), `${tag}: the path chip shows label, local name and type tag ${pyrepr(chips)}`);
    await gv_open(pg, G.base, GV_BOXU(ot));
    await gv_do(pg, () => pg.fill(".gv-search input", "timeout 3.5"));
    const res = await pg.$$eval(".gv-res [data-pick]", `els => els.map(${row_js})`);
    check(eq(res.slice(0, 1), [["Timeout: 3.5 ms", "Observation", "21234"]]), `${tag}: search results show the derived label with type tag and local name ${pyrepr(res.slice(0, 2))}`);
    const fit = await pg.evaluate(GV_FIT_JS);
    check(fit.sw <= fit.w + 1 && !truthy(fit.over), `${tag}: labels and tags fit the width ${pyrepr(fit)}`);
    check(!truthy(errs), `${tag}: no page errors ${pyrepr(errs.slice(0, 2))}`);
  } finally {
    await ctx.close();
  }
}

async function g_gv_busy(browser, G, theme, w, h) {
  const [ctx, pg, errs] = await gv_ctx(browser, G.base, w, h, theme);
  const tag = `gview busy ${theme} ${w}`;
  const held = [], arm = { pat: null }, got = new Event(), failed = [];
  const fut = () => {
    const f = { done: false };
    f.p = new Promise((r) => (f.r = r));
    f.set_result = (v) => {
      f.done = true;
      f.r(v);
    };
    return f;
  };
  const gate = async (route) => {
    if (arm.pat && route.request().url().includes(arm.pat)) {
      const f = fut();
      held.push([route.request().url(), f]);
      got.set();
      await f.p;
    }
    try {
      await route.continue();
    } catch {}
  };
  await pg.route("**/api/**", gate);
  pg.on("requestfailed", (r) => failed.push(r.url()));
  const BUSY = "() => { const b = document.querySelector('#gvbusy'); if (!b) return null; const c = getComputedStyle(b); return b.classList.contains('on') && c.visibility === 'visible' && c.position === 'absolute' && +c.opacity > 0; }";
  const BOX = "() => { const e = document.querySelector('#gvbody'); const r = e.getBoundingClientRect(); const v = e.querySelector('#gvstage canvas, #gvstage svg, #gvstage .gv-ifc, .gv-cols'); return [Math.round(r.x), Math.round(r.y), Math.round(r.width), Math.round(r.height), e.firstElementChild ? e.firstElementChild.className : '', !!v]; }";
  const release = (match = null) => {
    for (const ent of [...held]) {
      const [u, f] = ent;
      if ((match === null || u.includes(match)) && !f.done) {
        f.set_result(null);
        held.splice(held.indexOf(ent), 1);
      }
    }
  };
  const hold = async (what, act, pat = "/api/graph/") => {
    await pg.evaluate("() => QuadraGraphView.state.cache.clear()");
    const b0 = await pg.evaluate(BOX);
    got.clear();
    arm.pat = pat;
    const s = await seq(pg);
    await act();
    await wait_for(got.wait(), 8);
    const on = await pg.evaluate(BUSY), b1 = await pg.evaluate(BOX);
    check(truthy(on) && eq(b1, b0) && truthy(b1[5]), `${tag}: ${what} shows the loading overlay over the current view, layout unchanged ${pyrepr(on)} ${pyrepr(b0)} ${pyrepr(b1)}`);
    arm.pat = null;
    release();
    await gv_wait(pg, s);
    check((await pg.evaluate(BUSY)) === false, `${tag}: ${what} clears the loading overlay`);
  };
  const pick = async (text, iri) => {
    await pg.fill(".gv-search input", text);
    await pg.waitForFunction("(u) => { const r = document.querySelector('.gv-res'); return r && r.dataset.pend === undefined && (r.querySelector('[data-pick]') || {}).dataset?.pick === u; }", iri);
    await pg.press(".gv-search input", "Enter");
  };
  try {
    await gv_open(pg, G.base, GV_COL(GV_F));
    check((await pg.evaluate(BUSY)) === false, `${tag}: idle view shows no loading overlay`);
    await hold("opening a neighbor list", () => pg.click(`.gv-col.gv-nd .gv-cg[data-key='in ${GV_FW}affects']`));
    await hold("neighbor paging", () => pg.click(".gv-col.gv-lst [data-cpg][data-to='1']"));
    await hold("path chip", () => pg.click(".gv-path .gv-pn.root"));
    await gv_do(pg, () => pg.click(".gv-lay [data-lay=box]"));
    await hold("search", () => pg.fill(".gv-search input", "Feature 0"), "/api/search");
    const a = GV_M + "feature-03", b = GV_M + "feature-04";
    await hold("focus from search", () => pick("Feature 03", a));
    await pg.evaluate("() => QuadraGraphView.state.cache.clear()");
    got.clear();
    arm.pat = "/api/graph/";
    await pick("Feature 05", GV_M + "feature-05");
    await wait_for(got.wait(), 8);
    const s = await seq(pg);
    await pick("Feature 04", b);
    release(quote(b, ""));
    arm.pat = null;
    await pg.waitForFunction("(u) => window.__gv && window.__gv.focus === u && !document.querySelector('#gvbody.loading')", b);
    release();
    await gv_wait(pg, s);
    const st = await gv_st(pg);
    const nm = await pg.evaluate("(u) => (QuadraGraphView.state.names || {})[u]", b);
    check(st.focus === b && st.si?.focus === b && nm === "Feature 04" && (await pg.evaluate(BUSY)) === false, `${tag}: a stale response never overwrites the newer focus ${st.focus} ${st.si?.focus} ${nm}`);
    check(failed.some((u) => u.includes("feature-05")), `${tag}: the superseded request is aborted ${pyrepr(failed.map((u) => u.slice(-60)).slice(0, 3))}`);
    await hold("switch to Columns", () => pg.click(".gv-lay [data-lay=col]"));
    check(!truthy(errs), `${tag}: no page errors ${pyrepr(errs.slice(0, 2))}`);
  } finally {
    release();
    await ctx.close();
  }
}

async function g_gv_flow(browser, G) {
  const [ctx, pg, errs] = await gv_ctx(browser, G.base, 1440, 900, "dark");
  const T = (x) => GV_K("out", GV_FW + x);
  const q = () => parse_qs(new URL(pg.url()).search.slice(1));
  try {
    await gv_open(pg, G.base, "/graph");
    let st = await gv_st(pg);
    check(st.focus === GV_FW + "Ticket" && st.mode === "s", `gview flow: with no focus the view opens Schema on the largest class ${st.focus} ${st.mode}`);
    const gr = await j(await G.c.get("/api/graphs"));
    const gn = sum((gr.items ?? []).map((x) => x.graphs ?? 1));
    const stats = await pg.innerText("#gvstats");
    check(stats.endsWith(` · ${gn.toLocaleString("en-US")} graphs`), `gview flow: header counts named graphs, not modules ${pyrepr(stats)} ${gn}`);
    const modes = await pg.$$eval(".gv-modes [data-mode]", "els => els.map((e) => e.textContent)");
    check(eq(modes, ["Schema", "Instance"]), `gview flow: the mode bar holds Schema and Instance ${pyrepr(modes)}`);
    await gv_do(pg, () => pg.fill(".gv-search input", "clk_ramp_st"));
    const first = await pg.getAttribute(".gv-res [data-pick] >> nth=0", "data-pick");
    check(first === GV_STEP, `gview flow: node search lists matches ${first}`);
    await gv_do(pg, () => pg.press(".gv-search input", "Enter"));
    st = await gv_st(pg);
    check(st.focus === GV_STEP && pg.url().includes(quote(GV_STEP, "")), `gview flow: Enter focuses the first match ${st.focus} ${pg.url()}`);
    await gv_do(pg, () => pg.fill(".gv-search input", "zzqx"));
    check((await pg.innerText(".gv-res")).includes("0 matches"), "gview flow: a search with no hits shows 0 matches");
    await gv_open(pg, G.base, GV_COL(GV_F));
    await gv_do(pg, () => pg.click(`#gvleg [data-tcls='${GV_FW}Function']`));
    st = await gv_st(pg);
    check(st.cls[GV_FW + "Function"] === false, `gview flow: a legend chip turns a class off ${pyrepr(st.cls)}`);
    await pg.reload();
    await gv_wait(pg, 0);
    const s2 = await gv_st(pg);
    check(s2.mode === "i" && s2.lay === "col" && eq(s2.cls, st.cls) && s2.focus === GV_F, `gview flow: layout and filters persist across reload ${s2.mode} ${s2.lay} ${pyrepr(s2.cls)}`);
    await gv_do(pg, () => pg.click(`#gvleg [data-tcls='${GV_FW}Function']`));
    await gv_do(pg, () => pg.click(`.gv-col.gv-nd .gv-cg[data-key='${GV_K("in", GV_FW + "affects")}']`));
    st = await gv_st(pg);
    check(st.cols.at(-1).key === GV_K("in", GV_FW + "affects"), `gview flow: the 1,206 ticket group opens the paged list ${pyrepr(st.cols)}`);
    const rng = await pg.innerText(".gv-col.gv-lst .gv-colf .mono");
    const size = parseInt(split(rng.split("–")[1])[0].replace(/,/g, ""), 10);
    check(rng === `1–${size} of 1,206` && size >= 8 && (await pg.locator(".gv-col.gv-lst .gv-ci").count()) === size, `gview flow: the list pages 1,206 neighbors ${pyrepr(rng)}`);
    await gv_do(pg, () => pg.click(".gv-col.gv-lst [data-cpg] >> nth=1"));
    const rng2 = await pg.innerText(".gv-col.gv-lst .gv-colf .mono");
    check(rng2.startsWith(`${(size + 1).toLocaleString("en-US")}–`), `gview flow: next page ${pyrepr(rng2)}`);
    await gv_do(pg, () => pg.fill(".gv-col.gv-lst [data-cfilter]", "t-11"));
    const rng3 = await pg.innerText(".gv-col.gv-lst .gv-colf .mono");
    check(rng3.endsWith("of 100"), `gview flow: the column filter counts matches ${pyrepr(rng3)}`);
    await gv_do(pg, () => pg.click(".gv-col.gv-lst .gv-ci >> nth=0"));
    st = await gv_st(pg);
    const pth = await pg.$$eval(".gv-path .gv-pn .nm", "els => els.map((e) => e.textContent)");
    check(st.cols.length === 3 && pth.length === 2 && pth[0] === "Feature A" && pth[1].startsWith("T-11"), `gview flow: picking a neighbor extends the path ${pyrepr(pth)}`);
    await gv_do(pg, () => pg.click("#gvsparql"), "wb");
    let tab = await pg.innerText("#wbtabs .wb-tab.on .nm");
    const src = await pg.inputValue("#wbsrc");
    check(tab.startsWith("Path from") && src.includes(`<${GV_FW}affects>`) && src.includes("?n1"), `gview flow: As SPARQL opens the path query in the workbench ${pyrepr(tab)}`);
    await gv_open(pg, G.base, GV_COL(GV_F));
    await gv_select(pg, GV_STEP);
    await gv_do(pg, () => pg.click("#gvpanel [data-act=expand]"));
    st = await gv_st(pg);
    const ex = st.cols.at(-1);
    check(ex.iri === GV_STEP && truthy(ex.key) && (await pg.locator(".gv-col.gv-lst").count()) === 2, `gview flow: Expand opens a link list for the selected node ${pyrepr(st.cols)}`);
    await gv_do(pg, () => pg.click(`#gvpanel [data-ek='${T("writes")}']`));
    st = await gv_st(pg);
    check(st.cols.at(-1).iri === GV_STEP && st.cols.at(-1).key === T("writes") && (await pg.locator(`#gvpanel .gv-er.on[data-ek='${T("writes")}']`).count()) === 1, `gview flow: an edge row opens that predicate's list ${pyrepr(st.cols.at(-1))}`);
    await gv_do(pg, () => pg.click("#gvpanel [data-act=query]"), "wb");
    tab = await pg.innerText("#wbtabs .wb-tab.on .nm");
    await pg.waitForSelector("#wbgraph:not(.hidden)");
    check(tab === "Node code:clk_ramp_step", `gview flow: Query opens the node in a workbench tab ${pyrepr(tab)}`);
    check((await pg.locator(".qr-rail a[data-rail=graph]").count()) === 1, "gview flow: the rail links to Graph");
    await gv_do(pg, () => pg.click("#wbgraph"));
    st = await gv_st(pg);
    check(st.focus === GV_STEP && pg.url().includes("/graph"), `gview flow: the Node tab's Graph view link focuses the node ${st.focus}`);
    await gv_open(pg, G.base, "/graph?" + urlencode({ iri: GV_F, mode: "c" }));
    st = await gv_st(pg);
    check(st.mode === "i" && st.lay === "col" && eq(q().mode, ["i"]) && eq(q().lay, ["col"]) && (await pg.locator(".gv-col.gv-nd").count()) > 0, `gview flow: an old Columns link opens Instance mode in Columns ${pg.url()}`);
    await gv_do(pg, () => pg.click(".gv-lay [data-lay=box]"));
    await gv_open(pg, G.base, "/graph?" + urlencode({ iri: GV_F, mode: "b" }));
    st = await gv_st(pg);
    check(st.mode === "i" && st.lay === "box" && eq(q().mode, ["i"]) && st.si?.focus === GV_F, `gview flow: an old Rings link opens Instance mode ${pg.url()}`);
    await pg.evaluate("() => { const s = JSON.parse(localStorage.getItem('quadra.gv')); s.mode = 'c'; delete s.lay; localStorage.setItem('quadra.gv', JSON.stringify(s)); }");
    await gv_open(pg, G.base, "/graph?" + urlencode({ iri: GV_STEP }));
    st = await gv_st(pg);
    check(st.mode === "i" && st.lay === "col" && st.focus === GV_STEP, `gview flow: a saved Columns view comes back as Instance in Columns ${st.mode} ${st.lay}`);
    check(!truthy(errs), `gview flow: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    await ctx.close();
  }
}

async function g_gv_narrow(browser, G) {
  const [ctx, pg, errs] = await gv_ctx(browser, G.base, 390, 844, "dark");
  try {
    await gv_open(pg, G.base, GV_COL(GV_F));
    const links = await pg.$$eval(".qr-tabs .qr-l", "els => els.map((e) => e.textContent)");
    check(eq(links, ["Workbench", "Graph", "Terms", "Review", "More"]) && (await pg.locator(".qr-tabs [data-rail=graph].on").count()) === 1, `gview narrow: the tab bar links the views ${pyrepr(links)}`);
    let lay = await pg.evaluate(GV_LAY_JS);
    check(eq(lay, [["box", false], ["col", true]]) && (await pg.locator(".gv-strip .gv-lay").isVisible()), `gview narrow: the layout switch sits in the Columns strip ${pyrepr(lay)}`);
    await gv_do(pg, () => pg.click(`.gv-cg[data-key='${GV_K("out", GV_FW + "implementedBy")}']`));
    await gv_do(pg, () => pg.click(`.gv-ci[data-pick='${GV_STEP}']`));
    await pg.screenshot({ path: path.join(SHOTS, "gv", "narrow-col-pick.png") });
    await gv_do(pg, () => pg.click(".gv-path [data-back]"));
    let st = await gv_st(pg);
    check(st.cols.length === 2 && (await pg.locator(".gv-col.gv-lst").count()) === 1, `gview narrow: Back returns to the list column ${pyrepr(st.cols)}`);
    let fit = await pg.evaluate(GV_FIT_JS);
    check(fit.sw <= fit.w && !truthy(fit.over), `gview narrow: Columns fits the phone ${pyrepr(fit)}`);
    await gv_do(pg, () => pg.click(".gv-lay [data-lay=box]"));
    st = await gv_st(pg);
    lay = await pg.evaluate(GV_LAY_JS);
    check(st.lay === "box" && st.si?.focus === GV_F && eq(lay, [["box", true], ["col", false]]) && (await pg.locator(".gv-ntop .gv-lay").isVisible()), `gview narrow: the switch moves to Boxes and stays in reach ${st.lay} ${pyrepr(lay)}`);
    fit = await pg.evaluate(GV_FIT_JS);
    check(fit.sw <= fit.w && !truthy(fit.over), `gview narrow: Boxes fits the phone ${pyrepr(fit)}`);
    check(!truthy(errs), `gview narrow: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    await ctx.close();
  }
}

const GV_LASTCOL_JS = "(sel) => { const c = [...document.querySelectorAll(sel)].pop(); return c ? Object.fromEntries([...c.querySelectorAll('.gv-cg')].map((b) => [b.dataset.key, +b.querySelector('.n').textContent.replace(/,/g, '')])) : null; }";
const GV_PICKS_JS = "() => { const c = [...document.querySelectorAll('.gv-col.gv-lst')].pop(); return c ? { picks: [...c.querySelectorAll('[data-pick]')].map((b) => b.dataset.pick), head: +c.querySelector('.gv-hopl span:last-child').textContent.replace(/,/g, ''), foot: c.querySelector('.gv-colf .mono').textContent } : null; }";

async function g_gv_cycle(browser, G, theme, w, h) {
  const [ctx, pg, errs] = await gv_ctx(browser, G.base, w, h, theme);
  const tag = `gview cycle ${theme} ${w}`;
  const K = (d, p) => GV_K(d, GV_FW + p);
  const T0 = GV_M + "ticket/T-1000";
  const F0 = GV_M + "feature-00";
  const ALT = GV_C + GV_FNS[0];
  const lastnd = () => pg.evaluate(GV_LASTCOL_JS, ".gv-col.gv-nd");
  const path_ok = async (want_len) => {
    const st = await gv_st(pg);
    const nodes = st.cols.filter((c) => !truthy(c.key)).map((c) => c.iri);
    const names = await pg.$$eval(".gv-path .gv-pn .nm", "els => els.map((e) => e.textContent)");
    check(nodes.length === want_len && new Set(nodes).size === nodes.length && new Set(names).size === names.length, `${tag}: the path holds each node once ${pyrepr(nodes)} ${pyrepr(names)}`);
    return st;
  };
  try {
    await gv_open(pg, G.base, GV_COL(GV_F));
    await gv_do(pg, () => pg.click(`.gv-cg[data-key='${K("out", "implementedBy")}']`));
    await gv_do(pg, () => pg.click(`.gv-ci[data-pick='${GV_STEP}']`));
    let got = await lastnd(), want = await G.hood(GV_STEP, [GV_F, GV_STEP]);
    check(!py_in(K("in", "implementedBy"), got) && eq(got, want), `${tag}: the hop-2 column hides the predicate back to the focus and counts the rest ${pyrepr(got)} want ${pyrepr(want)}`);
    await gv_do(pg, () => pg.click(`.gv-col.gv-nd[data-ci='2'] .gv-cg[data-key='${K("in", "affects")}']`));
    let L = await pg.evaluate(GV_PICKS_JS);
    check(!py_in(GV_F, L.picks) && !py_in(GV_STEP, L.picks) && L.head === want[K("in", "affects")] && L.foot.endsWith(`of ${want[K("in", "affects")].toLocaleString("en-US")}`), `${tag}: the list leaves out path nodes and its counts match ${L.head} ${pyrepr(L.foot)}`);
    await gv_do(pg, () => pg.click(`.gv-col.gv-lst .gv-ci[data-pick='${T0}']`));
    got = await lastnd();
    want = await G.hood(T0, [GV_F, GV_STEP, T0]);
    check(eq(got, want) && want[K("out", "affects")] === 1, `${tag}: the hop-3 column counts only nodes off the path ${pyrepr(got)} want ${pyrepr(want)}`);
    await gv_do(pg, () => pg.click(`.gv-col.gv-nd[data-ci='4'] .gv-cg[data-key='${K("out", "affects")}']`));
    L = await pg.evaluate(GV_PICKS_JS);
    check(eq(L.picks, [F0]) && L.head === 1, `${tag}: the hop-3 list offers no path node ${pyrepr(L)}`);
    await gv_do(pg, () => pg.click(`.gv-col.gv-lst .gv-ci[data-pick='${F0}']`));
    await path_ok(4);
    await pg.screenshot({ path: path.join(SHOTS, "gv", `cpath-${w}-${theme}.png`) });
    if (w === 1440 && theme === "dark") {
      await gv_do(pg, () => pg.click("#gvsparql"), "wb");
      const src = await pg.inputValue("#wbsrc");
      const r = await j(await G.c.post("/api/query", { json: { query: src, size: 100 } }));
      const rows = truthy(r?.rows) ? r.rows : [];
      const dup = rows.filter((x) => new Set(x.map((c) => c.iri)).size !== x.length);
      check(src.includes("FILTER(") && truthy(rows) && !truthy(dup), `gview cycle: the path query returns only paths without repeats ${rows.length} rows, ${dup.length} with repeats`);
      await pg.evaluate(`() => { const s = JSON.parse(localStorage.getItem('quadra.gv')); s.cols = s.cols.concat([{ iri: '${F0}', key: 'in ${GV_FW}affects', page: 0 }, { iri: '${T0}' }]); localStorage.setItem('quadra.gv', JSON.stringify(s)); }`);
      await gv_open(pg, G.base, GV_COL(GV_F));
      await path_ok(4);
    }
    if (w >= 820) await gv_do(pg, () => pg.click(`.gv-col.gv-lst[data-ci='1'] .gv-ci[data-pick='${ALT}']`));
    else {
      for (let _ = 0; _ < 5; _++) await gv_do(pg, () => pg.click(".gv-path [data-back]"));
      await gv_do(pg, () => pg.click(`.gv-col.gv-lst .gv-ci[data-pick='${ALT}']`));
    }
    const st = await path_ok(2);
    got = await lastnd();
    want = await G.hood(ALT, [GV_F, ALT]);
    check(st.cols.length === 3 && eq(got, want), `${tag}: changing an earlier pick drops later columns and recounts ${st.cols.length} ${pyrepr(got)} want ${pyrepr(want)}`);
    check(!truthy(errs), `${tag}: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    await ctx.close();
  }
}

async function g_gv_empty(browser, G, w, h) {
  const [ctx, pg, errs] = await gv_ctx(browser, G.ebase, w, h, "dark");
  const tag = `gview empty ${w}`;
  try {
    for (const l of ["col", "box"]) {
      if (l === "col") await gv_open(pg, G.ebase, "/graph?mode=i&lay=col");
      else await gv_do(pg, () => pg.click(`.gv-lay [data-lay=${l}]`));
      const st = await gv_st(pg);
      check(st.focus === null && st.mode === "i" && st.lay === l, `${tag} ${l}: an empty database opens with no focus ${pyrepr(st.focus)} ${st.mode} ${st.lay}`);
      const fit = await pg.evaluate(GV_FIT_JS);
      check(fit.sw <= fit.w && !truthy(fit.over), `${tag} ${l}: nothing overflows ${pyrepr(fit)}`);
      if (await pg.locator(".gv-search input").count()) {
        await gv_do(pg, () => pg.fill(".gv-search input", "clk"));
        check((await pg.innerText(".gv-res")).includes("0 matches"), `${tag} ${l}: search finds 0 matches`);
        await pg.fill(".gv-search input", "");
      }
      await pg.screenshot({ path: path.join(SHOTS, "gv", `empty-${l}-${w}.png`) });
    }
    check(!truthy(errs), `${tag}: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    await ctx.close();
  }
}

const GV_BREAKS_JS = String.raw`(sel) => { const out = []; for (const el of document.querySelectorAll(sel)) { if (!el.offsetParent) continue; const w = document.createTreeWalker(el, NodeFilter.SHOW_TEXT); const ch = []; let n; while ((n = w.nextNode())) for (let i = 0; i < n.data.length; i++) { const r = document.createRange(); r.setStart(n, i); r.setEnd(n, i + 1); const b = r.getClientRects()[0]; if (b && b.width) ch.push([n.data[i], b.top]); else if (/\s/.test(n.data[i]) && ch.length) ch.push([n.data[i], ch[ch.length - 1][1]]); } for (let i = 1; i < ch.length; i++) if (ch[i][1] > ch[i - 1][1] + 4 && !/[\s\-_/:.#·,;]/.test(ch[i - 1][0]) && !/[\s\-_/:.#·,;]/.test(ch[i][0])) out.push(el.className + ' ' + ch.slice(Math.max(0, i - 10), i).map((c) => c[0]).join('') + '|' + ch.slice(i, i + 10).map((c) => c[0]).join('')); } return out; }`;
const GV_PROSE_JS = String.raw`() => { const p = document.querySelector('#gvpanel .kv.long .gv-pv'); if (!p) return null; const k = p.closest('.gv-kv'), cs = getComputedStyle(p), ks = getComputedStyle(k); const ty = document.querySelector('#gvpanel .gv-tyn'); return { label: p.previousElementSibling.textContent, font: cs.fontFamily, size: parseFloat(cs.fontSize), w: p.getBoundingClientRect().width, avail: k.getBoundingClientRect().width - parseFloat(ks.paddingLeft) - parseFloat(ks.paddingRight), tyRects: ty ? ty.getClientRects().length : 0, tyH: ty ? ty.getBoundingClientRect().height : 0, ty: ty ? ty.textContent : '' }; }`;
const GV_PILLS_JS = String.raw`() => [...document.querySelectorAll('.gv-path .gv-pn .nm')].map((e) => ({ t: e.textContent, ti: e.getAttribute('title') || '', over: e.scrollWidth > e.clientWidth + 1 }))`;

async function g_gv_long(browser, G, theme, w, h) {
  const [ctx, pg, errs] = await gv_ctx(browser, G.base, w, h, theme);
  const tag = `gview long ${theme} ${w}`;
  const wide = w >= 820;
  try {
    await gv_open(pg, G.base, GV_COL(GV_LT));
    const dsel = wide ? "#gvpanel .gv-dt" : ".gv-nhead .gv-dt";
    const dt = await pg.innerText(dsel);
    check(split(dt).join(" ") === GV_LT_T, `${tag}: the detail names the focus in full ${pyrepr(dt)}`);
    let br = await pg.evaluate(GV_BREAKS_JS, wide ? "#gvpanel .gv-dt, #gvpanel .gv-di, #gvpanel .gv-dg, #gvpanel .gv-dh, #gvpanel .gv-er .nm" : ".gv-nhead .gv-dt, .gv-nhead .gv-di, .gv-nhead .gv-dh");
    check(!truthy(br), `${tag}: detail title, IRI and type never break mid-word ${pyrepr(br.slice(0, 4))}`);
    if (wide) {
      const pr = await pg.evaluate(GV_PROSE_JS);
      check(truthy(pr) && pr.label === "comment" && !pr.font.toLowerCase().includes("mono") && pr.size >= 13 && pr.w >= pr.avail - 2, `${tag}: the comment spans the panel width in the text font ${pyrepr(pr)}`);
      check(truthy(pr) && pr.tyRects === 1 && pr.tyH <= 20 && pr.ty === "Ticket", `${tag}: the type label sits on one line ${pyrepr(pr)}`);
    }
    await pg.screenshot({ path: path.join(SHOTS, "gv", `long-panel-${w}-${theme}.png`) });
    await gv_do(pg, () => pg.click(`.gv-cg[data-key='${GV_K("in", GV_FW + "observedTicket")}']`));
    const first = await pg.getAttribute(".gv-col.gv-lst .gv-ci", "data-pick");
    await gv_do(pg, () => pg.click(`.gv-col.gv-lst .gv-ci[data-pick='${first}']`));
    br = await pg.evaluate(GV_BREAKS_JS, ".gv-ci .nm, .gv-ct .t, .gv-cg .nm, .gv-nhead .gv-dt, #gvpanel .gv-dt, #gvpanel .gv-di");
    check(!truthy(br), `${tag}: Columns names wrap at word boundaries ${pyrepr(br.slice(0, 4))}`);
    const pills = await pg.evaluate(GV_PILLS_JS);
    check(truthy(pills) && pills.every((p) => !p.over && (p.t === (p.ti || p.t) || (p.t.endsWith("…") && p.ti.startsWith(p.t.slice(0, -1))))), `${tag}: path chips shorten at word boundaries with the full name on hover ${pyrepr(pills)}`);
    await pg.screenshot({ path: path.join(SHOTS, "gv", `columns-long-${w}-${theme}.png`) });
    check(!truthy(errs), `${tag}: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    await ctx.close();
  }
}

async function g_gview(G) {
  const d = path.join(SHOTS, "gv");
  rmtree(d);
  makedirs(d);
  const e = await j(await G.E.as_("dev-admin").get("/api/graphs"));
  check(sum((e.items ?? []).map((x) => x.triples ?? 0)) === 0, "gview: the empty server holds 0 triples");
  const stepc = await G.count(`SELECT (COUNT(*) AS ?n) WHERE { { <${GV_STEP}> ?p ?x FILTER(isIRI(?x) && ?p != ${RDF_T}) } UNION { ?x ?p <${GV_STEP}> } FILTER(?x != <${GV_F}>) }`);
  const browser = await launch();
  try {
    const jobs = [];
    for (const th of ["dark", "light"]) for (const [w, h] of GV_SIZES) jobs.push(g_gv_cols(browser, G, th, w, h, stepc));
    for (const th of ["dark", "light"]) for (const [w, h] of [[1440, 900], [390, 844]]) jobs.push(g_gv_cycle(browser, G, th, w, h));
    for (const [th, [w, h]] of [["dark", [1440, 900]], ["light", [390, 844]]]) jobs.push(g_gv_labels(browser, G, th, w, h));
    for (const [th, [w, h]] of [["dark", [1440, 900]], ["light", [390, 844]]]) jobs.push(g_gv_busy(browser, G, th, w, h));
    for (const th of ["dark", "light"]) for (const [w, h] of [[1440, 900], [390, 844]]) jobs.push(g_gv_long(browser, G, th, w, h));
    jobs.push(g_gv_flow(browser, G), g_gv_narrow(browser, G));
    for (const [w, h] of [[1440, 900], [390, 844]]) jobs.push(g_gv_empty(browser, G, w, h));
    const res = await Promise.allSettled(jobs);
    for (const r of res) {
      if (r.status === "rejected") check(false, `gview raised ${errmsg(r.reason)}`);
    }
    const ctx = await browser.newContext({ viewport: { width: 800, height: 600 } });
    const pg = await ctx.newPage();
    for (const [w, h] of GV_SIZES) {
      const [a, b] = ["dark", "light"].map((th) => path.join(d, `col-${w}-${th}.png`));
      if (!(fs.existsSync(a) && fs.existsSync(b))) continue;
      const src = [a, b].map((x) => fs.readFileSync(x).toString("base64"));
      await pg.setViewportSize({ width: w * 2 + 24, height: h });
      await pg.setContent(`<body style='margin:0;display:flex;gap:24px;background:#777'>${src.map((s) => `<img src="data:image/png;base64,${s}" width=${w} height=${h}>`).join("")}</body>`);
      await pg.screenshot({ path: path.join(d, `pair-col-${w}.png`) });
    }
    await ctx.close();
  } finally {
    await browser.close();
  }
}

const GVV_ROWS_JS = "() => [...document.querySelectorAll('.wb-menu.vis [data-vk]')].map((b) => [b.querySelector('.gv-vo').textContent || (b.querySelector('.gv-vo i') ? '' : '?'), b.querySelector('.t').textContent, b.classList.contains('on')])";
const GVV_LIST_JS = "() => { const l = document.querySelector('.wb-menu.vis .wb-ml'), r = [...l.querySelectorAll('[data-vk]')]; const mo = document.querySelector('.wb-menu.vis [data-more]'); return { n: r.length, foot: document.querySelector('.gv-vft span').textContent, scroll: l.scrollHeight > l.clientHeight + 4, more: !mo.hidden, first: r[0] && r[0].querySelector('.gv-vo').textContent, last: r.length ? r[r.length - 1].querySelector('.t').textContent : '' }; }";
const GVV_SEED_JS = "(us) => { const L = JSON.parse(sessionStorage.getItem('quadra.gvlog')); const old = Array.from({ length: 300 }, (_, i) => ({ k: 'seed' + i, seg: 9000, iri: us[i % 3], mode: 'b', hops: 2, v: null, n: 'Visited ' + String(i).padStart(4, '0') })); L.log = old.concat(L.log); sessionStorage.setItem('quadra.gvlog', JSON.stringify(L)); }";
const GVN_JS = "(a) => (" + GV_IDLE + ")() && Object.entries(a).every(([k, v]) => window.__gv[k] === v)";

async function g_gvnav(G) {
  const R = GV_R + "RAMP_CTRL";
  const qs = (u) => parse_qs(new URL(u).search.slice(1));
  const browser = await launch();
  const [ctx, pg, errs] = await gv_ctx(browser, G.base, 1440, 900, "light");
  try {
    const to = async (fn, tag, want) => {
      await fn();
      try {
        await pg.waitForFunction(GVN_JS, want, { timeout: 8000 });
      } catch (e) {
        const st = await gv_st(pg);
        check(false, `gvnav: ${tag} want ${pyrepr(want)} got ${pyrepr(Object.fromEntries(Object.keys(want).map((k) => [k, st?.[k] ?? null])))} ${pg.url()}`);
        throw e;
      }
      const q = qs(pg.url());
      check([["iri", want.focus], ["mode", want.mode], ["lay", want.lay]].filter(([, v]) => v != null).every(([k, v]) => eq(q[k], [String(v)])), `gvnav: ${tag} URL carries the state ${pg.url()}`);
    };
    const tap = async (u) => {
      await pg.fill(".gv-search input", u.split("/").pop());
      await pg.waitForSelector(`.gv-res:not([data-pend]) [data-pick='${u}']`);
      await pg.click(`.gv-res [data-pick='${u}']`);
    };
    const back = () => pg.evaluate("history.back()");
    const fwd = () => pg.evaluate("history.forward()");
    await gv_open(pg, G.base, GV_BOXU(GV_F));
    await to(() => tap(GV_STEP), "search pick focuses", { focus: GV_STEP, mode: "i", lay: "box" });
    const sp = await pg.evaluate("() => (document.querySelector('#gvpanel .gv-shd .t') || {}).textContent");
    check(sp === "clk_ramp_step", `gvnav: the new focus fills the panel ${pyrepr(sp)}`);
    await to(() => tap(R), "second pick focuses", { focus: R, mode: "i", lay: "box" });
    await to(() => tap(GV_STEP), "pick circles back", { focus: GV_STEP, mode: "i", lay: "box" });
    await to(back, "Back from the circle", { focus: R, mode: "i", lay: "box" });
    await to(() => pg.click(".gv-lay [data-lay=col]"), "layout", { focus: R, mode: "i", lay: "col" });
    await to(() => pg.click(".gv-modes [data-mode=s]"), "mode", { mode: "s" });
    await to(back, "Back 1 restores the mode", { focus: R, mode: "i", lay: "col" });
    await to(back, "Back 2 restores the layout", { focus: R, mode: "i", lay: "box" });
    await to(back, "Back 3 undoes the focus pick", { focus: GV_STEP, mode: "i", lay: "box" });
    await to(fwd, "Forward redoes the focus pick", { focus: R, mode: "i", lay: "box" });
    await to(() => pg.keyboard.press("Alt+ArrowLeft"), "Alt+Left goes back", { focus: GV_STEP, mode: "i" });
    await to(() => pg.keyboard.press("Alt+ArrowRight"), "Alt+Right goes forward", { focus: R, mode: "i" });
    await pg.reload();
    await gv_wait(pg, 0);
    await to(async () => {}, "reload keeps the focus", { focus: R, mode: "i", lay: "box" });
    await to(back, "Back after reload", { focus: GV_STEP, mode: "i", lay: "box" });
    await to(() => tap(R), "pick after reload focuses", { focus: R, mode: "i" });
    await to(() => tap(GV_F), "pick focuses the feature", { focus: GV_F });
    await to(back, "Back from the feature", { focus: R, mode: "i" });
    const at0 = await pg.innerText("#gvat");
    await pg.click("#gvds");
    await pg.waitForSelector(".wb-menu.ver [data-ver]:not([data-ver=''])");
    const v = await pg.getAttribute(".wb-menu.ver [data-ver]:not([data-ver='']):not(.on) >> nth=-1", "data-ver");
    await to(() => pg.click(`.wb-menu.ver [data-ver='${v}']`), "version pick", { focus: R });
    await pg.waitForFunction("(v) => document.querySelector('#gvat').textContent === '@ v' + v", v);
    check(eq(qs(pg.url()).v, [v]), `gvnav: the version is in the URL ${pg.url()}`);
    await back();
    await pg.waitForFunction("(t) => document.querySelector('#gvat').textContent === t", at0);
    await pg.waitForFunction(GV_IDLE);
    check(!("v" in qs(pg.url())) && (await gv_st(pg)).focus === R, `gvnav: Back restores the version ${pg.url()}`);
    const rows = () => pg.evaluate(GVV_ROWS_JS);
    await pg.click(".gv-vis");
    await pg.waitForSelector(".wb-menu.vis [data-vk]");
    const vr = await rows();
    check(eq(vr.map((r) => r[0]), ["+1", "", "-1", "-2"]) && eq(vr.map((r) => r[2]), [false, true, false, false]), `gvnav: Visited lists the trail newest first with offsets ${pyrepr(vr)}`);
    check((await pg.getAttribute(".gv-vis", "aria-expanded")) === "true", "gvnav: Visited button shows open");
    await to(() => pg.click(".wb-menu.vis [data-vk] >> nth=3"), "Visited jumps back two", { focus: GV_F, mode: "i" });
    check((await pg.locator(".wb-menu.vis").count()) === 0, "gvnav: Visited closes after a pick");
    check((await pg.isDisabled(".gv-nb[data-nav='-1']")) && !(await pg.isDisabled(".gv-nb[data-nav='1']")), "gvnav: Back disabled at the start of the trail");
    await to(() => pg.click(".gv-nb[data-nav='1']"), "Forward button", { focus: GV_STEP, mode: "i" });
    await to(() => pg.click(".gv-nb[data-nav='-1']"), "Back button", { focus: GV_F, mode: "i" });
    await pg.evaluate(GVV_SEED_JS, [GV_F, GV_STEP, R]);
    await pg.click(".gv-vis");
    await pg.waitForSelector(".wb-menu.vis [data-vk]");
    let vl = await pg.evaluate(GVV_LIST_JS);
    check(vl.n === 50 && vl.foot === "1–50 of 304" && vl.scroll && vl.more, `gvnav: a long trail pages 50 at a time and scrolls ${pyrepr(vl)}`);
    check(vl.first === "+3" && vl.last.startsWith("Visited 02"), `gvnav: newest entries first ${pyrepr(vl)}`);
    await pg.click(".wb-menu.vis [data-more]");
    vl = await pg.evaluate(GVV_LIST_JS);
    check(vl.n === 100 && vl.foot === "1–100 of 304", `gvnav: More adds a page ${pyrepr(vl)}`);
    await pg.fill(".wb-menu.vis input", "visited 01");
    vl = await pg.evaluate(GVV_LIST_JS);
    check(vl.foot === "1–50 of 100" && vl.last.startsWith("Visited 01"), `gvnav: Filter narrows the trail ${pyrepr(vl)}`);
    const om = await pg.$$eval(".wb-menu.vis [data-vk] .wb-ms", "els => els.map((e) => e.textContent)");
    check(om.length > 0 && om.every((m) => m === "Instance"), `gvnav: old Rings entries list as Instance ${pyrepr(om.slice(0, 3))}`);
    await to(() => pg.click(".wb-menu.vis [data-vk] >> nth=0"), "Visited reopens an old Rings entry in Instance mode", { focus: GV_STEP, mode: "i", lay: "box" });
    await to(back, "Back after an older trail entry", { focus: GV_F, mode: "i" });
    await pg.setViewportSize({ width: 390, height: 844 });
    await pg.waitForFunction("() => innerWidth === 390 && document.querySelector('.gv-ntop .gv-nrow .gv-vis')");
    await pg.waitForFunction(GV_IDLE);
    await pg.click(".gv-vis");
    await pg.waitForSelector(".wb-menu.vis [data-vk]");
    const fit = await pg.evaluate("() => { const b = document.querySelector('.wb-menu.vis').getBoundingClientRect(); return [b.left >= 0 && b.right <= innerWidth && b.bottom <= innerHeight, document.documentElement.scrollWidth <= innerWidth]; }");
    check(fit.every((x) => truthy(x)), `gvnav: Visited fits at 390px ${pyrepr(fit)}`);
    await pg.keyboard.press("Escape");
    for (const l of ["col", "box"]) {
      await to(() => pg.click(`.gv-lay [data-lay=${l}]`), `layout ${l} at 390px`, { mode: "i", lay: l });
      check((await pg.isVisible(".gv-vis")) && (await pg.isVisible(".gv-nb[data-nav='-1']")), `gvnav: history controls in layout ${l} at 390px`);
    }
    await pg.setViewportSize({ width: 1440, height: 900 });
    await pg.waitForFunction("() => innerWidth === 1440");
    await to(() => pg.click(".gv-lay [data-lay=col]"), "layout col at 1440px", { mode: "i", lay: "col" });
    check(await pg.isVisible(".gv-vis"), "gvnav: history controls in Columns at 1440px");
    await pg.evaluate("(u) => { QuadraGraphView.state.S.sel = u; document.activeElement.blur(); }", GV_STEP);
    await to(() => pg.keyboard.press("Enter"), "Enter focuses the selected node", { focus: GV_STEP, mode: "i", lay: "col" });
    check(!errs.length, `gvnav: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    await ctx.close();
    await browser.close();
  }
}

const GVT_LEG_JS = "() => { const l = document.querySelector('#gvleg'); if (!l) return null; const cs = [...l.querySelectorAll('.gv-lc')]; const m = l.querySelector('.gv-legm'); return { chips: cs.map((c) => [c.dataset.tcls, c.getAttribute('aria-pressed') === 'true', +c.querySelector('.n').textContent.replace(/,/g, ''), !c.hidden]), more: m && !m.hidden ? +m.textContent.replace(/[^0-9]/g, '') : 0, all: (l.querySelector('[data-tall]') || {}).textContent || '', btn: l.querySelector('.gv-lega').textContent.trim(), fits: l.querySelector('.gv-legc').scrollWidth <= l.querySelector('.gv-legc').clientWidth + 1 || innerWidth < 820, rect: l.getBoundingClientRect().toJSON() }; }";
const GVT_TP_JS = "() => { const t = document.querySelector('#gvtp'); if (!t) return null; return { rows: [...t.querySelectorAll('.gv-tr')].map((r) => [r.dataset.tcls, r.getAttribute('aria-pressed') === 'true', +r.querySelector('.n').textContent.replace(/,/g, '')]), sum: t.querySelector('[data-tsum]').textContent, foot: t.querySelector('[data-tft]').textContent, next: !t.querySelector('[data-tpg=\"1\"]').disabled, prev: !t.querySelector('[data-tpg=\"-1\"]').disabled, rect: t.getBoundingClientRect().toJSON(), vw: innerWidth, vh: innerHeight }; }";
const GVT_HIT_JS = "(sels) => { const l = document.querySelector('#gvleg').getBoundingClientRect(); return sels.map((s) => { const e = document.querySelector(s); if (!e) return false; const b = e.getBoundingClientRect(); return b.width > 0 && !(b.right <= l.left || l.right <= b.left || b.bottom <= l.top || l.bottom <= b.top); }); }";

async function g_gvtype(G) {
  const d = path.join(SHOTS, "gvtype");
  rmtree(d);
  makedirs(d);
  const FN = GV_FW + "Function";
  let full = [];
  let off = 0;
  let r;
  while (true) {
    r = await j(await G.c.get("/api/graph/classes", { params: { size: 4, off } }));
    full = full.concat(r.rows ?? []);
    off += 4;
    if (off >= (r.total ?? 0) || !truthy(r.rows)) break;
  }
  const allc = r.all ?? -1;
  check(full.length === allc && allc === r.total && allc >= 10, `gvtype: classes API pages through every class ${full.length} ${allc}`);
  const ns = full.map((x) => x.n);
  check(eq(ns, sorted(ns, undefined, true)), `gvtype: classes API sorts by count ${pyrepr(ns)}`);
  const want = {};
  for (const c of full.map((x) => x.c.iri)) want[c] = await G.count(`SELECT (COUNT(DISTINCT ?s) AS ?n) WHERE { ?s a <${c}> }`);
  const got = Object.fromEntries(full.map((x) => [x.c.iri, x.n]));
  check(eq(got, want), `gvtype: classes API counts match SPARQL ${pyrepr(Object.keys(got).filter((k) => got[k] !== want[k]).map((k) => [k, got[k], want[k] ?? null]).slice(0, 4))}`);
  r = await j(await G.c.get("/api/graph/classes", { params: { sort: "name", size: 500 } }));
  const nm = r.rows.map((x) => (truthy(x.c.label) ? x.c.label : x.c.qname.split(":").at(-1)).toLowerCase());
  check(eq(nm, sorted(nm)), `gvtype: classes API sorts by name ${pyrepr(nm)}`);
  r = await j(await G.c.get("/api/graph/classes", { params: { text: "FUNC" } }));
  check(eq(r.rows.map((x) => x.c.iri), [FN]) && r.total === 1 && r.all === allc, `gvtype: classes API filters by text ${pyrepr(r)}`);
  r = await j(await G.c.get("/api/graph/nb", { params: { iri: GV_F, p: GV_FW + "implementedBy", dir: "out", cls_inv: 1, cls_on: GV_FW + "Module", size: 50 } }));
  check(r.total === 0, `gvtype: nb with cls_inv keeps only the listed classes ${r.total ?? "None"}`);
  r = await j(await G.c.get("/api/graph/nb", { params: { iri: GV_F, p: GV_FW + "implementedBy", dir: "out", cls_inv: 1, cls_on: FN, size: 50 } }));
  check(r.total === GV_FNS.length, `gvtype: nb with cls_inv shows a listed class ${r.total ?? "None"}`);
  const node = await j(await G.c.get("/api/graph/node", { params: { iri: GV_F } }));
  const view = Object.fromEntries(node.classes.map((x) => [x.c.iri, x.n]));
  const nview = Object.keys(view).length;

  const browser = await launch();
  const [ctx, pg, errs] = await gv_ctx(browser, G.base, 1440, 900, "dark");
  try {
    const leg = () => pg.evaluate(GVT_LEG_JS);
    const tp = () => pg.evaluate(GVT_TP_JS);
    const picks = () => pg.evaluate(GV_PICKS_JS);
    await gv_open(pg, G.base, GV_COL(GV_F));
    let L = await leg();
    check(eq(Object.fromEntries(L.chips.map((c) => [c[0], c[2]])), view) && L.chips.every((c) => truthy(c[1])), `gvtype: legend lists the types in view with counts ${pyrepr(L.chips)} ${pyrepr(view)}`);
    check(L.all === allc.toLocaleString("en-US") && truthy(L.fits), `gvtype: All types shows the class total ${L.all}`);
    await gv_do(pg, () => pg.click(`.gv-col [data-key='out ${GV_FW}implementedBy']`));
    const pk0 = await picks();
    check(truthy(pk0) && pk0.picks.length > 0 && pk0.head === GV_FNS.length && pk0.picks.every((u) => u.startsWith(GV_C)), `gvtype: functions listed before the filter ${pyrepr(pk0 && [pk0.head, pk0.picks.length])}`);
    await gv_do(pg, () => pg.click(`#gvleg [data-tcls='${FN}']`));
    let st = await gv_st(pg);
    L = await leg();
    let pk = await picks();
    check(truthy(pk) && eq(pk.picks, []) && pk.head === 0 && st.cls?.[FN] === false, `gvtype: a legend chip hides its type from the open list ${pyrepr(pk)}`);
    check(L.chips.filter((c) => c[0] === FN)[0][1] === false && (await pg.locator(`#gvleg .gv-lc.off[data-tcls='${FN}']`).count()) === 1, "gvtype: the hidden chip stays in the legend, off");
    check(await pg.isVisible("#gvleg"), "gvtype: Columns shows the legend");
    const ft = await pg.evaluate("() => { const l = document.querySelector('#gvleg').getBoundingClientRect(); return [...document.querySelectorAll('.gv-colf')].every((f) => f.getBoundingClientRect().bottom <= l.top); }");
    check(ft, "gvtype: Columns pagers sit above the legend");
    await gv_do(pg, () => pg.click("#gvleg .gv-lega"));
    let T = await tp();
    const n0 = Math.min(14, allc);
    check(truthy(T) && T.rows.length === n0 && T.foot === `1–${n0} of ${allc}` && T.next === allc > 14 && !T.prev, `gvtype: All types opens a paged list ${pyrepr(T && [T.rows.length, T.foot, T.next])}`);
    check(T.rect.left >= 0 && T.rect.right <= T.vw && T.rect.top >= 0 && T.rect.bottom <= L.rect.top, `gvtype: the panel opens above the legend inside the window ${pyrepr(T.rect)}`);
    const tpm = Object.fromEntries(T.rows.map((x) => [x[0], x[1]]));
    check(eq(T.rows.map((x) => x[2]), ns.slice(0, n0)) && (FN in tpm ? tpm[FN] : false) === false, `gvtype: panel rows follow the count order and show Function off ${pyrepr(T.rows.slice(0, 4))}`);
    const vis_on = Object.keys(view).filter((k) => k !== FN).length;
    check(T.sum === `${vis_on} of ${nview} in view shown · ${allc - nview} not in view`, `gvtype: panel summary counts ${T.sum}`);
    if (allc > 14) {
      await gv_do(pg, () => pg.click("#gvtp [data-tpg='1']"));
      T = await tp();
      check(T.foot === `15–${Math.min(28, allc)} of ${allc}` && T.prev, `gvtype: Next pages the list ${T.foot}`);
    }
    await gv_do(pg, () => pg.click("#gvtp [data-ts=name]"));
    T = await tp();
    const nmt = T.rows.map((x) => x[0]);
    const r0 = await j(await G.c.get("/api/graph/classes", { params: { sort: "name", size: 14 } }));
    check(truthy(r0) ? eq(nmt, r0.rows.map((x) => x.c.iri).slice(0, nmt.length)) : false, `gvtype: A–Z sorts the panel by name ${pyrepr(nmt.slice(0, 4))}`);
    await gv_do(pg, () => pg.fill("#gvtp [data-tfilter]", "func"));
    T = await tp();
    check(eq(T.rows.map((x) => x[0]), [FN]) && T.foot === "1–1 of 1", `gvtype: the filter narrows the panel ${pyrepr(T.rows)} ${T.foot}`);
    await gv_do(pg, () => pg.click(`#gvtp [data-tcls='${FN}']`));
    st = await gv_st(pg);
    T = await tp();
    pk = await picks();
    check(pk.picks.length === pk0.picks.length && !(FN in st.cls) && truthy(T) && truthy(T.rows[0][1]), `gvtype: a panel row turns the type back on and the panel stays open ${pyrepr(T && T.rows)}`);
    await gv_do(pg, () => pg.click("#gvtp [data-tall-off]"));
    st = await gv_st(pg);
    L = await leg();
    pk = await picks();
    check(st.clsAll === false && eq(pk.picks, []) && !L.chips.some((c) => truthy(c[1])), `gvtype: Hide all empties the open list ${pyrepr(pk)}`);
    await gv_do(pg, () => pg.click(`#gvtp [data-tcls='${FN}']`));
    L = await leg();
    pk = await picks();
    const on = L.chips.filter((c) => truthy(c[1])).map((c) => c[0]);
    check(pk.picks.length === pk0.picks.length && eq(on, [FN]), `gvtype: after Hide all a single type comes back alone ${pyrepr(on)}`);
    await pg.reload();
    await gv_wait(pg, 0);
    st = await gv_st(pg);
    pk = await picks();
    check(st.clsAll === false && pk.picks.length === pk0.picks.length, "gvtype: the filter survives a reload");
    await gv_do(pg, () => pg.click("#gvleg .gv-lega"));
    await gv_do(pg, () => pg.click("#gvtp [data-tall-on]"));
    st = await gv_st(pg);
    L = await leg();
    check(st.clsAll === true && eq(st.cls, {}) && L.chips.every((c) => truthy(c[1])), `gvtype: Show all restores every type ${pyrepr(st.cls)}`);
    await pg.screenshot({ path: path.join(d, "columns-panel-1440.png") });
    await gv_do(pg, () => pg.keyboard.press("Escape"));
    check((await pg.locator("#gvtp").count()) === 0, "gvtype: Escape closes the panel");
    const s860 = await seq(pg);
    await pg.setViewportSize({ width: 860, height: 768 });
    await gv_wait(pg, s860);
    await pg.waitForFunction("() => { const c = document.querySelector('#gvleg .gv-legc'); return c && c.scrollWidth <= c.clientWidth + 1; }");
    L = await leg();
    const shown = L.chips.filter((c) => truthy(c[3])).length;
    check(truthy(L.fits) && shown + L.more === nview && L.more > 0, `gvtype: a narrow legend folds the rest into +N ${shown} + ${L.more} of ${nview}`);
    await gv_do(pg, () => pg.click("#gvleg .gv-legm"));
    T = await tp();
    check(truthy(T) && T.rect.left >= 0 && T.rect.right <= T.vw, `gvtype: +N opens the panel inside the window ${pyrepr(T && T.rect)}`);
    await pg.screenshot({ path: path.join(d, "columns-860.png") });
    await gv_do(pg, () => pg.click("#gvtp [data-tclose]"));
    const s390 = await seq(pg);
    await pg.setViewportSize({ width: 390, height: 844 });
    await gv_wait(pg, s390);
    L = await leg();
    check(truthy(L) && L.btn === `Types ${nview}/${nview}` && L.rect.left >= 0 && L.rect.right <= 390 && L.rect.bottom <= 844, `gvtype: phone legend in Columns ${pyrepr(L && [L.btn, L.rect])}`);
    const fit = await pg.evaluate(GV_FIT_JS);
    check(fit.sw <= fit.w && !fit.over.length, `gvtype: phone Columns has no overflow ${pyrepr(fit)}`);
    await gv_do(pg, () => pg.click("#gvleg .gv-lega"));
    T = await tp();
    check(truthy(T) && T.rect.left === 0 && Math.abs(T.rect.right - 390) < 1 && T.rows.length === Math.min(10, allc), `gvtype: phone panel is a full-width sheet ${pyrepr(T && [T.rect, T.rows.length])}`);
    await pg.screenshot({ path: path.join(d, "phone-sheet.png") });
    await gv_do(pg, () => pg.click("#gvtp [data-tclose]"));
    check((await pg.locator("#gvtp").count()) === 0, "gvtype: phone sheet closes");
    check(!errs.length, `gvtype: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    await ctx.close();
    await browser.close();
  }
}

const GSI_T = GV_FW + "Ticket";
const GSI_A = GV_FW + "affects";

async function gsi_api(G) {
  const c = G.c;
  const nt = await G.count(`SELECT (COUNT(DISTINCT ?s) AS ?n) WHERE { ?s a <${GSI_T}> }`);
  let r = await j(await c.get("/api/graph/schema", { params: { iri: GSI_T } }));
  check(r.n === nt && r.cls?.iri === GSI_T, `gvsi: schema counts the class's instances ${r.n} want ${nt}`);
  const q = `SELECT DISTINCT ?p ?c WHERE { ?s a <${GSI_T}> ; ?p ?o . ?o a ?c FILTER(?p != ${RDF_T}) }`;
  const want = new Set(((await j(await c.post("/api/query", { json: { query: q, size: 2000 } }))).rows ?? []).map((x) => x[0].iri + " " + x[1].iri));
  const got = new Set((r.out ?? []).map((x) => x.p.iri + " " + x.c.iri));
  check(eq(got, want), `gvsi: schema lists every out link by predicate and target class ${got.size} want ${want.size} ${pyrepr([...want].filter((x) => !got.has(x)).slice(0, 3))}`);
  check((r.in ?? []).every((x) => x.c && x.p) && (r.out ?? []).every((x) => x.cn > 0), "gvsi: schema relation rows carry the class instance counts");
  const cl = await j(await c.get("/api/graph/classes", { params: { size: 1 } }));
  check(r.classes === cl.all, `gvsi: schema counts all classes ${r.classes} ${cl.all}`);
  r = await j(await c.get("/api/graph/insts", { params: { iri: GSI_T, size: 50 } }));
  const deg = r.rows.map((x) => x.out + x.in);
  check(r.total === nt && r.all === nt && r.rows.length === 50 && eq(deg, sorted(deg, undefined, true)), `gvsi: insts pages 50 of ${nt} sorted by links ${r.total} ${r.rows.length}`);
  const x0 = r.rows[0].x.iri;
  const io = await G.count(`SELECT (COUNT(*) AS ?n) WHERE { <${x0}> ?p ?o FILTER(isIRI(?o) && ?p != ${RDF_T}) }`);
  const ii = await G.count(`SELECT (COUNT(*) AS ?n) WHERE { ?s ?p <${x0}> }`);
  check(r.rows[0].out === io && r.rows[0].in === ii, `gvsi: insts out and in match SPARQL ${r.rows[0].out}/${r.rows[0].in} want ${io}/${ii}`);
  const r2 = await j(await c.get("/api/graph/insts", { params: { iri: GSI_T, size: 50, off: 50 } }));
  check(r2.rows.length === 50 && !r2.rows.some((x) => r.rows.some((y) => y.x.iri === x.x.iri)), "gvsi: the second page holds the next 50 instances");
  const ti = await G.count(`SELECT (COUNT(DISTINCT ?s) AS ?n) WHERE { ?s a <${GSI_T}> OPTIONAL { ?s <http://www.w3.org/2000/01/rdf-schema#label> ?l } FILTER(CONTAINS(LCASE(STR(?s)), "t-11") || CONTAINS(LCASE(COALESCE(?l, "")), "t-11")) }`);
  r = await j(await c.get("/api/graph/insts", { params: { iri: GSI_T, size: 50, text: "T-11" } }));
  check(r.total === ti && ti > 0 && r.total < nt, `gvsi: insts filters by ID or title on the server ${r.total} want ${ti}`);
  r = await j(await c.get("/api/graph/insts", { params: { iri: GSI_T, size: 5, sort: "id" } }));
  const ids = r.rows.map((x) => x.x.iri);
  check(eq(ids, sorted(ids)), `gvsi: insts sorts by ID ${pyrepr(ids)}`);
  const fs_ = await j(await c.get("/api/graph/facet", { params: { iri: GSI_T } }));
  check((fs_.rows ?? []).some((x) => x.p.iri === GSI_A) && fs_.rows.every((x) => x.nv >= 2 && x.n > 1), `gvsi: facets list low-cardinality predicates ${pyrepr((fs_.rows ?? []).map((x) => [x.p.qname, x.nv]))}`);
  const fv = await j(await c.get("/api/graph/facet", { params: { iri: GSI_T, p: GSI_A, size: 5 } }));
  const v0 = fv.rows[0];
  const vn = await G.count(`SELECT (COUNT(DISTINCT ?s) AS ?n) WHERE { ?s a <${GSI_T}> ; <${GSI_A}> <${v0.o.iri}> }`);
  check(fv.total >= 2 && v0.n === vn, `gvsi: facet values count instances per value ${v0.n} want ${vn}`);
  r = await j(await c.get("/api/graph/insts", { params: { iri: GSI_T, size: 50, f: [GSI_A + " " + v0.k] } }));
  check(r.total === vn, `gvsi: a facet filter narrows the instances ${r.total} want ${vn}`);
  const ft = await j(await c.get("/api/graph/facet", { params: { iri: GSI_T, p: GSI_A, text: "feature 0", size: 50 } }));
  check(ft.total > 0 && ft.total < fv.total && ft.rows.every((x) => termNameP(x.o).toLowerCase().includes("feature 0")), `gvsi: facet values filter by text ${ft.total} of ${fv.total}`);
  return { nt, vn };
}

function termNameP(t) { return t.kind === "iri" ? t.label || t.iri : String(t.value); }

async function gsi_schema(browser, G, theme, w, h, want) {
  const [ctx, pg, errs] = await gv_ctx(browser, G.base, w, h, theme);
  const tag = `gvsi schema ${theme} ${w}`;
  const nw = w < 820;
  const si = async () => (await gv_st(pg)).si || {};
  try {
    await gv_open(pg, G.base, "/graph");
    let st = await gv_st(pg);
    check(st.mode === "s" && st.focus === GSI_T && (await pg.locator(".gv-modes [data-mode=s].on").count()) === 1, `${tag}: Graph opens in Schema on the largest class ${st.mode} ${st.focus}`);
    const nodes = await pg.$$eval(".gv-sx .gv-sn", "els => els.map((e) => e.dataset.cls)");
    check(nodes.includes(GSI_T) && nodes.includes(GV_FW + "Feature") && nodes.length >= 5, `${tag}: the class graph draws the class and its linked classes ${nodes.length}`);
    if (!nw) {
      const cnt = await pg.innerText("#gvcnt");
      check(/^\d+ of \d+ classes$/.test(cnt), `${tag}: the header counts drawn classes ${pyrepr(cnt)}`);
    }
    const tabs = await pg.$$eval(".gv-stabs [data-stab]", "els => els.map((e) => [e.dataset.stab, e.classList.contains('on'), e.textContent])");
    check(eq(tabs.map((t) => t[0]), ["details", "inst"]) && tabs[1][1] && tabs[1][2].includes(want.nt.toLocaleString("en-US")), `${tag}: Details and Instances tabs, Instances open with the count ${pyrepr(tabs)}`);
    let s = await si();
    check(s.rows?.length === 50 && s.total === want.nt, `${tag}: the Instances tab shows 50 of ${want.nt} ${s.rows?.length} ${s.total}`);
    const ft = await pg.innerText("#gvift");
    check(ft.includes(`1–50 of ${want.nt.toLocaleString("en-US")}`), `${tag}: the footer pages the instances ${pyrepr(ft)}`);
    await gv_do(pg, () => pg.click("#gvift [data-ipg='1']"));
    s = await si();
    check(s.page === 1 && (await pg.innerText("#gvift")).includes("51–100"), `${tag}: Next pages on the server ${s.page}`);
    await gv_do(pg, () => pg.fill("[data-ifilter]", "T-11"));
    s = await si();
    check(s.total > 0 && s.total < want.nt && s.page === 0, `${tag}: the filter narrows the instance list ${s.total}`);
    await gv_do(pg, () => pg.fill("[data-ifilter]", ""));
    if (nw) {
      await pg.click("#gvichips [data-fp='']");
      await gv_do(pg, () => pg.click(`.gv-fm [data-fpp='${GSI_A}']`));
    } else {
      await gv_do(pg, () => pg.click(`#gvichips [data-fp='${GSI_A}']`));
    }
    const vals = await pg.$$eval(".gv-fm [data-fv]", "els => els.length");
    check(vals > 0, `${tag}: a facet chip lists values ${vals}`);
    await gv_do(pg, () => pg.click(".gv-fm [data-fv='0']"));
    s = await si();
    const chip = await pg.$$eval("#gvichips .gv-fch.on", "els => els.map((e) => e.textContent)");
    check(s.total === want.vn && s.f.length === 1 && chip.length === 1, `${tag}: picking a value filters and shows an active chip ${s.total} want ${want.vn} ${pyrepr(chip)}`);
    await gv_do(pg, () => pg.click("#gvichips [data-fx='0']"));
    s = await si();
    check(s.total === want.nt && !s.f.length, `${tag}: removing the chip clears the filter ${s.total}`);
    if (nw) {
      await pg.click("#gvichips [data-fp='']");
      await gv_do(pg, () => pg.click(`.gv-fm [data-fpp='${GSI_A}']`));
    } else {
      await gv_do(pg, () => pg.click(`#gvichips [data-fp='${GSI_A}']`));
    }
    await gv_do(pg, () => pg.click(".gv-fm [data-fv='0']"));
    await gv_do(pg, () => pg.fill("[data-ifilter]", "T-1"));
    if (!nw) await gv_do(pg, () => pg.click("#gvift [data-isort]"));
    await gv_do(pg, () => pg.click("#gvift [data-ipg='1']"));
    const L0 = await si();
    const row = L0.rows[30];
    const top0 = await pg.$eval(`[data-irow='${row}']`, "e => { e.scrollIntoView({ block: 'center' }); return document.querySelector('#gvitab').scrollTop; }");
    const lsnap = async () => ({ page: (await si()).page, sort: (await si()).sort, f: (await si()).f, text: (await si()).text, rows: (await si()).rows, top: await pg.$eval("#gvitab", "e => e.scrollTop"), on: await pg.$$eval("#gvitab .gv-ir.on", "els => els.map((e) => e.dataset.irow)"), inp: await pg.inputValue("[data-ifilter]"), chips: await pg.$$eval("#gvichips .gv-fch.on", "els => els.map((e) => e.textContent)"), foot: await pg.innerText("#gvift") });
    check(L0.page === 1 && L0.f.length === 1 && L0.text === "T-1" && L0.sort === (nw ? "deg" : "id") && top0 > 0, `${tag}: the list is filtered, sorted, paged and scrolled before opening a row ${pyrepr([L0.page, L0.f, L0.text, L0.sort, top0])}`);
    const fit0 = await pg.evaluate(GV_FIT_JS);
    check(fit0.sw <= fit0.w && !truthy(fit0.over), `${tag}: nothing overflows ${pyrepr(fit0)}`);
    await pg.screenshot({ path: path.join(SHOTS, "gvsi", `schema-${w}-${theme}.png`) });
    if (w === 1440) {
      const res = await pg.evaluate(WB_CONTRAST_JS);
      check(res.n > 0 && !truthy(res.fails), `${tag}: text meets WCAG AA ${pyrepr(res.fails.slice(0, 4))}`);
    }
    const before = { ...(await lsnap()), on: [row] };
    await gv_do(pg, () => pg.click(`[data-irow='${row}'] .id`));
    s = await si();
    const DET_JS = "() => { const p = document.querySelector('#gvpanel').getBoundingClientRect(), d = document.querySelector('.gv-ids'), r = d.getBoundingClientRect(), h = document.querySelector('.gv-idh'); return { id: d.querySelector('.gv-idhd .t').textContent, iri: d.querySelector('.gv-idhd .q').textContent, kinds: [...d.querySelectorAll('.gv-idc')].map((e) => e.dataset.cls), btns: [...h.querySelectorAll('button')].map((e) => e.textContent.trim()), props: d.querySelectorAll('.gv-kvr').length, list: !!document.querySelector('#gvitab'), inside: r.top >= p.top - 1 && r.bottom <= p.bottom + 1 && r.left >= p.left - 1 && r.right <= p.right + 1, scroll: d.scrollHeight > d.clientHeight + 1, oy: getComputedStyle(d).overflowY }; }";
    let D = await pg.evaluate(DET_JS);
    const node = await j(await G.c.get("/api/graph/node", { params: { iri: row } }));
    const want0 = Object.fromEntries(node.groups.map((g) => [g.dir + " " + g.p.iri, g.n]));
    check(eq(s.det, [row]) && !D.list && D.iri === row && D.id === row.split("/").pop() && D.kinds.includes(GSI_T) && eq(D.btns, ["Back", "Focus"]) && D.inside && D.oy === "auto", `${tag}: a row opens its detail in the pane with Back and Focus ${pyrepr([s.det, D])}`);
    check(eq(Object.fromEntries(s.dgroups.map((g) => [g.key, g.n])), want0), `${tag}: the detail lists the links grouped by predicate ${pyrepr(s.dgroups.map((g) => [g.key, g.n]))}`);
    const AFO = "out " + GSI_A, AFI = "in " + GSI_A;
    check(s.dgroups.find((g) => g.key === AFO)?.rows.includes(GV_F), `${tag}: the open group lists its linked items ${pyrepr(s.dgroups.find((g) => g.key === AFO))}`);
    await gv_do(pg, () => pg.click(`.gv-ids [data-dk='${AFO}'] [data-dgo='${GV_F}']`));
    s = await si();
    D = await pg.evaluate(DET_JS);
    check(eq(s.det, [row, GV_F]) && D.iri === GV_F && eq(Object.fromEntries(s.dgroups.map((g) => [g.key, g.n])), GV_HOOD), `${tag}: a linked item opens its own detail in the pane ${pyrepr([s.det, s.dgroups.map((g) => [g.key, g.n])])}`);
    let ga = s.dgroups.find((g) => g.key === AFI);
    const ft0 = await pg.innerText(`.gv-ids [data-dk='${AFI}'] .gv-dgft`);
    check(ga.open && ga.rows.length === 20 && ga.total === GV_TICKETS && ft0.includes(`1–20 of ${n_(GV_TICKETS)}`) && D.scroll && D.inside, `${tag}: a group of ${n_(GV_TICKETS)} links shows a page of 20 and the detail scrolls inside the pane ${pyrepr([ga.rows.length, ga.total, ft0, D.scroll])}`);
    await gv_do(pg, () => pg.$eval(`.gv-ids [data-dk='${AFI}'] [data-dpg='1']`, "e => e.click()"));
    s = await si();
    const ga1 = s.dgroups.find((g) => g.key === AFI);
    check(ga1.page === 1 && ga1.rows.length === 20 && !ga1.rows.some((x) => ga.rows.includes(x)) && (await pg.innerText(`.gv-ids [data-dk='${AFI}'] .gv-dgft`)).includes("21–40"), `${tag}: the group pager moves to the next 20 links ${pyrepr(ga1.rows.slice(0, 2))}`);
    await pg.fill(`.gv-ids [data-dtx='${AFI}']`, "T-1100");
    await pg.waitForFunction(`() => ((window.__gv.si.dgroups || []).find((g) => g.key === '${AFI}') || {}).total === 1`);
    await gv_wait(pg, -1);
    s = await si();
    check(eq(s.dgroups.find((g) => g.key === AFI).rows, [GV_M + "ticket/T-1100"]), `${tag}: the group filter searches on the server ${pyrepr(s.dgroups.find((g) => g.key === AFI).rows)}`);
    await gv_do(pg, () => pg.fill(`.gv-ids [data-dtx='${AFI}']`, ""));
    await pg.$eval(".gv-ids", "e => { e.scrollTop = 0; }");
    const fit1 = await pg.evaluate(GV_FIT_JS);
    check(fit1.sw <= fit1.w && !truthy(fit1.over), `${tag}: the detail does not overflow ${pyrepr(fit1)}`);
    await pg.screenshot({ path: path.join(SHOTS, "gvsi", `detail-${w}-${theme}.png`) });
    if (w === 1440) {
      const res = await pg.evaluate(WB_CONTRAST_JS);
      check(res.n > 0 && !truthy(res.fails), `${tag}: the detail meets WCAG AA ${pyrepr(res.fails.slice(0, 4))}`);
    }
    await gv_do(pg, () => pg.click(".gv-idh [data-iback]"));
    s = await si();
    D = await pg.evaluate(DET_JS);
    check(eq(s.det, [row]) && D.iri === row, `${tag}: Back walks to the previous detail ${pyrepr(s.det)}`);
    await gv_do(pg, () => pg.click(".gv-idh [data-iback]"));
    const after = await lsnap();
    check(eq(after, before), `${tag}: Back returns to the list as it was ${pyrepr([before, after].map((x) => [x.page, x.sort, x.f, x.text, x.top, x.on, x.inp, x.chips, x.rows.length]))}`);
    await gv_do(pg, () => pg.click(`[data-irow='${row}'] .id`));
    await gv_do(pg, () => pg.click(".gv-idh [data-ifocus]"));
    st = await gv_st(pg);
    check(st.mode === "i" && st.focus === row && pg.url().includes("mode=i"), `${tag}: Focus in the detail opens Instance mode on the item ${st.mode} ${st.focus}`);
    await pg.goBack();
    await gv_wait(pg, -1);
    st = await gv_st(pg);
    check(st.mode === "s" && st.focus === GSI_T, `${tag}: Back returns to the schema ${st.mode} ${st.focus}`);
    check((await pg.locator(".gv-search input").count()) === 1 && (await pg.getAttribute(".gv-search input", "placeholder")) === "Find class or instance", `${tag}: one search box finds classes or instances`);
    await gv_do(pg, () => pg.fill(".gv-search input", "clk_ramp_st"));
    await gv_do(pg, () => pg.click(`.gv-res [data-pick='${GV_STEP}']`));
    st = await gv_st(pg);
    check(st.mode === "i" && st.focus === GV_STEP, `${tag}: picking an instance from search opens Instance mode ${st.mode} ${st.focus}`);
    const fc = GV_FW + "Feature";
    await pg.route("**/api/search?*", (route) => route.fulfill({ json: { total: 1, page: 1, size: 5, items: [{ iri: fc, qname: "fw:Feature", label: "Feature", types: [], has_instances: true }] } }));
    await gv_do(pg, () => pg.fill(".gv-search input", "Feature"));
    await pg.unroute("**/api/search?*");
    await gv_do(pg, () => pg.click(`.gv-res [data-pick='${fc}']`));
    st = await gv_st(pg);
    check(st.mode === "s" && st.focus === fc, `${tag}: picking a class from search opens Schema mode ${st.mode} ${st.focus}`);
    await pg.goBack();
    await gv_wait(pg, -1);
    await pg.goBack();
    await gv_wait(pg, -1);
    await gv_do(pg, () => pg.click("[data-stab='details']"));
    const det = await pg.$$eval("#gvsbody .gv-rr[data-cls]", "els => els.map((e) => e.dataset.cls)");
    check(det.includes(GV_FW + "Feature"), `${tag}: Details lists linked classes ${det.length}`);
    await gv_do(pg, () => pg.click(`.gv-sx .gv-sn[data-cls='${GV_FW}Feature']`));
    st = await gv_st(pg);
    check(st.mode === "s" && st.focus === GV_FW + "Feature", `${tag}: one click on a class node focuses it ${st.focus}`);
    check(!truthy(errs), `${tag}: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    await ctx.close();
  }
}

async function gsi_inst(browser, G, theme, w, h) {
  const [ctx, pg, errs] = await gv_ctx(browser, G.base, w, h, theme);
  const tag = `gvsi instance ${theme} ${w}`;
  const nw = w < 820, per = 50, nsa = GV_HOOD["out http://www.w3.org/2000/01/rdf-schema#seeAlso"];
  const SA = "out http://www.w3.org/2000/01/rdf-schema#seeAlso", AF = "in https://example.org/fw/affects";
  const box = (k) => `[data-gk='${k}']`;
  const ig = async () => ((await gv_st(pg)).si || {}).groups || [];
  try {
    await gv_open(pg, G.base, "/graph?" + urlencode({ iri: GV_F }));
    let st = await gv_st(pg);
    check(st.mode === "i" && st.focus === GV_F, `${tag}: an instance link opens Instance mode ${st.mode}`);
    let gs = await ig();
    const byk = Object.fromEntries(gs.map((g) => [g.key, g]));
    check(eq(Object.fromEntries(gs.map((g) => [g.key, g.n])), GV_HOOD), `${tag}: link groups follow the predicates with counts ${pyrepr(gs.map((g) => [g.key, g.n]))}`);
    check(byk[SA]?.st === "open" && byk[SA].rows.length === nsa && byk[AF]?.st === "closed" && byk["out https://example.org/fw/partOf"]?.st === "flat", `${tag}: the first big out group opens with all ${nsa} rows on one page, in groups stay collapsed, single links draw as nodes ${pyrepr(gs.map((g) => [g.key, g.st, g.rows.length]))}`);
    let bx = await pg.evaluate(GV_BOX_JS, SA);
    check(bx.rows === nsa && bx.foot === `1–${nsa} of ${nsa}` && bx.next && bx.prev, `${tag}: a group under ${per} shows every row with the pager off ${pyrepr(bx)}`);
    check(bx.scroll && bx.vis >= (nw ? 6 : 7) && bx.vis <= (nw ? 8 : 9), `${tag}: the box scrolls about ${nw ? 7 : 8} rows at a time ${pyrepr(bx)}`);
    await gv_do(pg, () => nw ? pg.click(`.gv-iar[data-gtog='${AF}']`) : pg.click(`#gvpanel .gv-rr[data-gk='${AF}']`));
    gs = await ig();
    const af0 = gs.find((g) => g.key === AF);
    bx = await pg.evaluate(GV_BOX_JS, AF);
    check(af0.st === "open" && af0.rows.length === per && bx.rows === per && bx.foot === `1–50 of ${n_(GV_TICKETS)}` && bx.prev && !bx.next && bx.scroll, `${tag}: a large group loads a page of ${per} rows that scrolls inside the box ${pyrepr(bx)}`);
    check(bx.oneline && !bx.out.length && (nw || bx.tfit), `${tag}: the box header keeps the count on one line and fits ${pyrepr(bx)}`);
    if (!nw) {
      const pz0 = await pg.evaluate("() => JSON.stringify(QuadraGraphView.state.pz.P)");
      const lb = await pg.$eval(`${box(AF)} .gv-ibl`, "e => { const b = e.getBoundingClientRect(); return [b.left + b.width / 2, b.top + b.height / 2]; }");
      await pg.mouse.move(lb[0], lb[1]);
      await pg.mouse.wheel(0, 200);
      await pg.waitForFunction(`() => document.querySelector("[data-gk='${AF}'] .gv-ibl").scrollTop > 0`);
      const pz1 = await pg.evaluate("() => JSON.stringify(QuadraGraphView.state.pz.P)");
      check(pz0 === pz1, `${tag}: the wheel scrolls the box list and leaves the graph still ${pz0} ${pz1}`);
    }
    await pg.screenshot({ path: path.join(SHOTS, "gvsi", `box-${w}-${theme}.png`), clip: await pg.$eval(`${box(AF)}`, "e => { const b = e.closest('.gv-ia') || e; if (e.closest('.gv-ia')) b.scrollIntoView({ block: 'center' }); const r = b.getBoundingClientRect(); return { x: Math.max(0, r.left - 8), y: Math.max(0, r.top - 8), width: Math.min(innerWidth, r.width + 16), height: Math.min(innerHeight - Math.max(0, r.top - 8), r.height + 16) }; }") });
    await gv_do(pg, () => pg.$eval(`${box(AF)} [data-gpg='1']`, "e => e.click()"));
    gs = await ig();
    const af = gs.find((g) => g.key === AF);
    bx = await pg.evaluate(GV_BOX_JS, AF);
    check(af.page === 1 && af.rows.length === per && !af.rows.some((x) => af0.rows.includes(x)) && bx.foot === `51–100 of ${n_(GV_TICKETS)}`, `${tag}: the pager moves to the next ${per} rows ${pyrepr(bx)}`);
    await pg.fill(`${box(SA)} [data-gtx]`, "doc 4");
    await pg.waitForFunction(`() => (window.__gv.si.groups.find((g) => g.key === '${SA}') || {}).rows.length === 1`);
    await gv_wait(pg, -1);
    gs = await ig();
    check(eq(gs.find((g) => g.key === SA).rows, [GV_M + "source/doc-40"]), `${tag}: the box filter searches on the server ${pyrepr(gs.find((g) => g.key === SA).rows)}`);
    await gv_do(pg, () => pg.fill(`${box(SA)} [data-gtx]`, ""));
    if (!nw) {
      await gv_do(pg, () => pg.click(`#gvpanel .gv-rr[data-gk='${SA}']`));
      await gv_do(pg, () => pg.click(`${box(SA)} [data-gtog]`));
      gs = await ig();
      check(gs.find((g) => g.key === SA).st === "closed", `${tag}: ^ collapses the box`);
      await gv_do(pg, () => pg.click(`.gv-sx [data-gtog='${SA}']`));
      const pnl = await pg.$$eval("#gvpanel .gv-rr[data-gk]", "els => els.map((e) => e.dataset.gk)");
      check(pnl.length === Object.keys(GV_HOOD).length, `${tag}: the panel lists every group ${pnl.length}`);
    }
    const fit = await pg.evaluate(GV_FIT_JS);
    check(fit.sw <= fit.w && !truthy(fit.over), `${tag}: nothing overflows ${pyrepr(fit)}`);
    await pg.screenshot({ path: path.join(SHOTS, "gvsi", `instance-${w}-${theme}.png`) });
    if (w === 1440) {
      const res = await pg.evaluate(WB_CONTRAST_JS);
      check(res.n > 0 && !truthy(res.fails), `${tag}: text meets WCAG AA ${pyrepr(res.fails.slice(0, 4))}`);
    }
    const first = (await ig()).find((g) => g.key === SA).rows[0];
    await gv_do(pg, () => pg.click(`${box(SA)} [data-go2='${first}']`));
    st = await gv_st(pg);
    check(st.mode === "i" && st.focus === first, `${tag}: clicking a row takes the next hop ${st.focus}`);
    await pg.goBack();
    await gv_wait(pg, -1);
    check((await gv_st(pg)).focus === GV_F, `${tag}: Back returns to the previous instance`);
    const ly = await pg.evaluate(GV_LAY_JS);
    check(eq(ly, [["box", true], ["col", false]]), `${tag}: Instance mode offers the Boxes and Columns layouts ${pyrepr(ly)}`);
    await gv_do(pg, () => pg.click(".gv-lay [data-lay=col]"));
    st = await gv_st(pg);
    const roots = await pg.$$eval(".gv-col.gv-nd .gv-cg", "els => Object.fromEntries(els.map((b) => [b.dataset.key, +b.querySelector('.n').textContent.replace(/,/g, '')]))");
    check(st.mode === "i" && st.lay === "col" && st.focus === GV_F && pg.url().includes("lay=col") && (await pg.locator(".gv-modes [data-mode=i].on").count()) === 1 && eq(roots, GV_HOOD), `${tag}: Columns draws the instance's links by predicate ${st.mode} ${st.lay} ${pyrepr(roots)}`);
    const fitc = await pg.evaluate(GV_FIT_JS);
    check(fitc.sw <= fitc.w && !truthy(fitc.over), `${tag}: Columns fits ${pyrepr(fitc)}`);
    await pg.screenshot({ path: path.join(SHOTS, "gvsi", `columns-${w}-${theme}.png`) });
    await gv_do(pg, () => pg.click(".gv-lay [data-lay=box]"));
    st = await gv_st(pg);
    check(st.lay === "box" && st.si?.focus === GV_F && (await pg.locator(nw ? ".gv-ial" : ".gv-sx").count()) === 1, `${tag}: Boxes brings the instance boxes back ${st.lay}`);
    await gv_do(pg, () => pg.click(nw ? ".gv-ifk[data-scls]" : ".gv-sx .gv-sn[data-scls]"));
    st = await gv_st(pg);
    check(st.mode === "s" && st.focus === GV_FW + "Feature", `${tag}: the type node jumps to the class in Schema ${st.mode} ${st.focus}`);
    await pg.click(".gv-vis");
    const vis = await pg.$$eval(".wb-menu.vis .wb-ms", "els => els.map((e) => e.textContent)");
    check(vis.includes("Schema") && vis.includes("Instance"), `${tag}: Visited lists Schema and Instance stops ${pyrepr(vis.slice(0, 4))}`);
    check(!truthy(errs), `${tag}: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    await ctx.close();
  }
}

async function g_gvsi(G) {
  const d = path.join(SHOTS, "gvsi");
  rmtree(d);
  makedirs(d);
  const want = await gsi_api(G);
  const browser = await launch();
  try {
    const jobs = [];
    for (const [th, [w, h]] of [["dark", [1440, 900]], ["light", [1440, 900]], ["dark", [1024, 768]], ["dark", [390, 844]], ["light", [390, 844]]]) jobs.push(gsi_schema(browser, G, th, w, h, want), gsi_inst(browser, G, th, w, h));
    const res = await Promise.allSettled(jobs);
    for (const r of res) if (r.status === "rejected") check(false, `gvsi raised ${errmsg(r.reason)}`);
  } finally {
    await browser.close();
  }
}

const SP_W = "(s) => { const e = document.querySelector(s); return e && e.checkVisibility() ? Math.round(e.getBoundingClientRect().width) : 0; }";

async function sp_drag(pg, sel, dx, dy = 0) {
  const b = await pg.locator(sel).first().boundingBox();
  const x = b.x + b.width / 2, y = b.y + Math.min(b.height / 2, 200);
  await pg.mouse.move(x, y);
  await pg.mouse.down();
  await pg.mouse.move(x + dx / 2, y + dy / 2);
  await pg.mouse.move(x + dx, y + dy);
  await pg.mouse.up();
}

async function sp_pane(pg, G, tag, url, view, key, pane, side) {
  const go = async () => { const s = await seq(pg); await pg.goto(G.base + url); await wait_ready(pg, view, s === 0 ? 0 : -1); };
  await go();
  const h = `.sp-h[data-sp=${key}]`;
  const lim = await pg.$eval(h, "e => [+e.dataset.min, +e.dataset.max]");
  const w = () => pg.evaluate(SP_W, pane);
  const w0 = await w();
  const dir = side === "r" ? -1 : 1;
  await sp_drag(pg, h, dir * 80);
  const w1 = await w();
  check(Math.abs(w1 - (w0 + 80)) <= 2, `${tag}: dragging the handle widens ${pane} ${w0} -> ${w1}`);
  await pg.focus(h);
  await pg.keyboard.press(side === "r" ? "ArrowLeft" : "ArrowRight");
  const w2 = await w();
  check(w2 === w1 + 16, `${tag}: arrow key widens ${pane} by 16px ${w1} -> ${w2}`);
  await go();
  const w3 = await w();
  check(w3 === w2, `${tag}: ${pane} width persists across reload ${w2} -> ${w3}`);
  await sp_drag(pg, h, dir * 3000);
  const w4 = await w();
  const rest = await pg.$eval(h, "e => { const o = e.dataset.side === 'r' ? e.previousElementSibling : e.nextElementSibling; return o ? Math.round(o.getBoundingClientRect().width) : 9999; }");
  check(w4 <= lim[1] && w4 > w3 && rest >= 319, `${tag}: ${pane} stops at its maximum ${w4} max ${lim[1]} rest ${rest}`);
  await sp_drag(pg, h, -dir * 3000);
  const w5 = await w();
  check(w5 === lim[0], `${tag}: ${pane} stops at its minimum ${w5} min ${lim[0]}`);
  const hb = await pg.locator(h).boundingBox();
  await pg.mouse.dblclick(hb.x + hb.width / 2, hb.y + Math.min(hb.height / 2, 200));
  const w6 = await w();
  check(Math.abs(w6 - w0) <= 1, `${tag}: double-click resets ${pane} ${w0} -> ${w6}`);
}

async function sp_desk(browser, G) {
  const [ctx, pg, errs] = await gv_ctx(browser, G.base, 1440, 900, "dark");
  const tag = "split 1440";
  try {
    await gv_open(pg, G.base, "/graph");
    const pw = () => pg.evaluate(SP_W, "#gvpanel");
    const p0 = await pw();
    check(p0 === 520 && (await pg.locator(".gv-si > .gv-rzp").isVisible()), `${tag}: the Schema detail pane has a resize handle ${p0}`);
    await sp_drag(pg, ".gv-si > .gv-rzp", -200);
    const p1 = await pw();
    check(Math.abs(p1 - (p0 + 200)) <= 2, `${tag}: dragging the Schema pane edge widens the pane ${p0} -> ${p1}`);
    await pg.focus(".gv-si > .gv-rzp");
    await pg.keyboard.press("ArrowLeft");
    const p2 = await pw();
    check(p2 === p1 + 24, `${tag}: arrow keys resize the Schema pane ${p1} -> ${p2}`);
    await gv_open(pg, G.base, "/graph");
    const p3 = await pw();
    check(p3 === p2, `${tag}: the Schema pane width persists across reload ${p2} -> ${p3}`);
    await gv_do(pg, () => pg.click("[data-stab='details']"));
    const props = await pg.$$eval("#gvsbody .gv-rr .p", "els => els.map((e) => [e.title === e.textContent, getComputedStyle(e).textOverflow, e.scrollWidth <= e.clientWidth + 1])");
    check(props.length > 0 && props.every((x) => x[0] && x[1] === "ellipsis"), `${tag}: property names carry the full name as a title and end in an ellipsis ${pyrepr(props.slice(0, 3))}`);
    await pg.screenshot({ path: path.join(SHOTS, "split", "graph-1440.png") });
    await sp_drag(pg, ".gv-si > .gv-rzp", -3000);
    const p4 = await pw();
    check(p4 === 864, `${tag}: the Schema pane stops at 60% of the window ${p4}`);
    await sp_drag(pg, ".gv-si > .gv-rzp", 3000);
    const p5 = await pw();
    check(p5 === 280, `${tag}: the Schema pane stops at its minimum ${p5}`);
    await pg.dblclick(".gv-si > .gv-rzp");
    check((await pw()) === 520, `${tag}: double-click resets the Schema pane`);
    await sp_drag(pg, ".gv-si > .gv-rzp", -100);
    await gv_open(pg, G.base, "/graph?" + urlencode({ iri: GV_F }));
    const iw = await pw();
    check((await gv_st(pg)).mode === "i" && iw === 300 && (await pg.locator(".gv-si > .gv-rzp").isVisible()), `${tag}: the Instance pane keeps its own width and handle ${iw}`);
    await gv_do(pg, () => pg.click(".gv-lay [data-lay=col]"));
    const cw0 = await pw();
    await sp_drag(pg, ".gv-cbody > .gv-rzp", -120);
    const cw1 = await pw();
    check((await gv_st(pg)).lay === "col" && Math.abs(cw1 - (cw0 + 120)) <= 2, `${tag}: the Columns panel resizes ${cw0} -> ${cw1}`);
    await gv_do(pg, () => pg.click(".gv-lay [data-lay=box]"));
    check((await pw()) === iw, `${tag}: Boxes keeps its own pane width after Columns resizes`);
    await sp_pane(pg, G, `${tag} nav`, "/changesets", "changesets", "nav", ".qr-sect", "l");
    await sp_pane(pg, G, `${tag} terms filters`, "/search", "search", "facets", ".facets", "l");
    await sp_pane(pg, G, `${tag} terms preview`, "/search", "search", "preview", ".preview", "r");
    await pg.screenshot({ path: path.join(SHOTS, "split", "search-1440.png") });
    const term = await pg.$eval(".row .iri.full", "e => e.textContent.split(' ')[0]");
    await sp_pane(pg, G, `${tag} term`, "/term?" + urlencode({ iri: term }), "term", "rail", ".rail", "r");
    await sp_pane(pg, G, `${tag} change sets`, "/changesets", "changesets", "csl", ".csl", "l");
    await sp_pane(pg, G, `${tag} query`, "/query", "query", "saved", ".saved", "l");
    await sp_pane(pg, G, `${tag} versions`, "/versions", "versions", "vlist", ".vlist", "l");
    await sp_pane(pg, G, `${tag} rules`, "/rules", "rules", "rdet", "#rdet", "r");
    check(!truthy(errs), `${tag}: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    await ctx.close();
  }
}

async function sp_phone(browser, G) {
  const [ctx, pg, errs] = await gv_ctx(browser, G.base, 390, 844, "dark");
  const tag = "split 390";
  try {
    await gv_open(pg, G.base, "/graph");
    const sh = () => pg.evaluate("() => Math.round(document.querySelector('.gv-ssh').getBoundingClientRect().height)");
    const h0 = await sh();
    await sp_drag(pg, ".gv-ssh [data-shandle]", 0, 120);
    const h1 = await sh();
    check(Math.abs(h1 - (h0 - 120)) <= 2 && (await pg.locator(".gv-ssh.min").count()) === 0, `${tag}: dragging the sheet handle down shortens the sheet ${h0} -> ${h1}`);
    await pg.focus(".gv-ssh [data-shandle]");
    await pg.keyboard.press("ArrowUp");
    const h2 = await sh();
    check(h2 === h1 + 16, `${tag}: arrow keys resize the sheet ${h1} -> ${h2}`);
    await gv_open(pg, G.base, "/graph");
    const h3 = await sh();
    check(h3 === h2, `${tag}: the sheet height persists across reload ${h2} -> ${h3}`);
    await pg.screenshot({ path: path.join(SHOTS, "split", "graph-390-sheet.png") });
    await sp_drag(pg, ".gv-ssh [data-shandle]", 0, -2000);
    const top = await pg.evaluate("() => { const s = document.querySelector('.gv-ssh').getBoundingClientRect(), p = document.querySelector('.gv-si').getBoundingClientRect(); return Math.round(s.top - p.top); }");
    check(top >= 80, `${tag}: the sheet stops below the top of the graph ${top}`);
    await gv_do(pg, () => pg.click(".gv-ssh [data-shandle]"));
    check((await pg.locator(".gv-ssh.min").count()) === 1, `${tag}: tapping the handle still collapses the sheet`);
    await pg.screenshot({ path: path.join(SHOTS, "split", "graph-390.png") });
    const vis = await pg.evaluate("() => [...document.querySelectorAll('.sp-h, .gv-rz')].filter((e) => e.checkVisibility()).length");
    check(vis === 0, `${tag}: no column handles on a phone ${vis}`);
    const fit = await pg.evaluate(GV_FIT_JS);
    check(fit.sw <= fit.w && !truthy(fit.over), `${tag}: nothing overflows ${pyrepr(fit)}`);
    check(!truthy(errs), `${tag}: no page errors ${pyrepr(errs.slice(0, 3))}`);
  } finally {
    await ctx.close();
  }
}

async function g_split(G) {
  const d = path.join(SHOTS, "split");
  rmtree(d);
  makedirs(d);
  const browser = await launch();
  try {
    const res = await Promise.allSettled([sp_desk(browser, G), sp_phone(browser, G)]);
    for (const r of res) if (r.status === "rejected") check(false, `split raised ${errmsg(r.reason)}`);
  } finally {
    await browser.close();
  }
}

async function run_gview(groups, db, port) {
  const G = new GView(db, port);
  try {
    let t = mono();
    await G.start();
    console.log(`gview setup ${(mono() - t).toFixed(1)}s, server ${G.base}, empty ${G.ebase}`);
    for (const g of groups) {
      t = mono();
      await { gview: g_gview, gvnav: g_gvnav, gvtype: g_gvtype, gvsi: g_gvsi, split: g_split }[g](G);
      console.log(`group ${g} ${(mono() - t).toFixed(1)}s`);
    }
  } finally {
    await G.close();
  }
}
const CNT_GROUPS = ["counts"];
const CNT_W3 = "http://www.w3.org/";
const CNT_OWL = "http://www.w3.org/2002/07/owl#";
const CNT_RDFS = "http://www.w3.org/2000/01/rdf-schema#";
const CNT_KINDS = ["classes", "individuals", "properties", "predicates"];

function cnt_sparql(kind, ns, q, unused) {
  const f = [ns ? `FILTER(STRSTARTS(STR(?x), ${JSON.stringify(ns)}))` : "", q ? `FILTER(CONTAINS(LCASE(STR(?x)), ${JSON.stringify(q)}))` : ""].join(" ");
  const notW3 = (v) => `FILTER(!STRSTARTS(STR(${v}), "${CNT_W3}"))`;
  if (unused) {
    const decl = { classes: `{ ?x a <${CNT_OWL}Class> } UNION { ?x a <${CNT_RDFS}Class> }`, properties: `{ ?x a <${CNT_OWL}DatatypeProperty> }`, predicates: `{ ?x a <${CNT_OWL}ObjectProperty> }` }[kind];
    if (!decl) return null;
    const core = `{ SELECT DISTINCT ?x WHERE { ${decl} ${f} } } ${kind === "classes" ? "FILTER NOT EXISTS { ?s a ?x }" : "FILTER NOT EXISTS { ?s ?x ?o }"}`;
    return { list: `SELECT ?x (0 AS ?n) WHERE { ${core} } ORDER BY ?x`, count: `SELECT (COUNT(?x) AS ?n) WHERE { ${core} }` };
  }
  if (kind === "classes") {
    const ids = `SELECT DISTINCT ?x WHERE { { ?x a <${CNT_OWL}Class> } UNION { ?x a <${CNT_RDFS}Class> } UNION { ?i a ?x ${notW3("?x")} } ${f} }`;
    return { list: `SELECT ?x (COUNT(?s) AS ?n) WHERE { { ${ids} } OPTIONAL { ?s a ?x } } GROUP BY ?x ORDER BY DESC(?n) ?x`, count: `SELECT (COUNT(?x) AS ?n) WHERE { ${ids} }` };
  }
  if (kind === "individuals") {
    const ids = `SELECT DISTINCT ?x WHERE { ?x a ?c ${notW3("?c")} FILTER(isIRI(?x)) ${f} }`;
    return { list: `SELECT ?x (COUNT(?o) AS ?n) WHERE { { ${ids} } ?x ?p ?o } GROUP BY ?x ORDER BY DESC(?n) ?x`, count: `SELECT (COUNT(?x) AS ?n) WHERE { ${ids} }` };
  }
  const test = (kind === "properties" ? "isLiteral(?o)" : "isIRI(?o)") + ` && !STRSTARTS(STR(?x), "${CNT_W3}")`;
  return { list: `SELECT ?x (COUNT(*) AS ?n) WHERE { ?s ?x ?o FILTER(${test}) ${f} } GROUP BY ?x ORDER BY DESC(?n) ?x`, count: `SELECT (COUNT(DISTINCT ?x) AS ?n) WHERE { ?s ?x ?o FILTER(${test}) ${f} }` };
}

class Counts {
  constructor(db, port) {
    this.db = db;
    this.port = free_port(port);
    this.base = `http://127.0.0.1:${this.port}`;
    this.schema = "pilot_counts";
    this.log = path.join(SHOTS, "server-counts.log");
    this.env = { ...process.env, QUADRA_PG_URL: db, QUADRA_CONFIG: path.join(ROOT, FIXTURE_CONFIG) };
    this.proc = null;
  }

  async start() {
    const r = await run(cli_cmd("--schema", this.schema, "--config", FIXTURE_CONFIG, "init", "--reset", "--example", "pilot/fixture"), { cwd: ROOT, env: this.env });
    check(r.returncode === 0, `counts: seed ${this.schema} ${r.stderr.slice(-300)}`);
    await with_db(this.db, {}, async (c) => {
      await c.execute(`update ${this.schema}.cnt_state set ready = false`);
      await c.execute(`truncate ${this.schema}.cnt_s, ${this.schema}.cnt_gc, ${this.schema}.cnt_all, ${this.schema}.cnt_dup, ${this.schema}.cnt_tot`);
    });
    this.proc = popen(cli_cmd("--schema", this.schema, "serve", "--port", String(this.port)), { cwd: ROOT, env: this.env, log: this.log });
    if (!(await wait_http(this.base + "/api/login/fixtures", this.proc, undefined, this.log))) throw new Error("counts server did not start " + read(this.log).slice(-500));
    this.A = new Api(this.base);
  }

  async close() {
    if (this.A) await this.A.close();
    if (this.proc) {
      this.proc.terminate();
      try {
        await this.proc.wait(5);
      } catch {
        this.proc.kill();
      }
    }
  }

  async post(c, p, body) {
    for (let i = 0; ; i++) {
      const r = await c.post(p, { json: body });
      if (r.status_code !== 503 || i > 20) return await j(r);
      await asleep(0.1 * (i + 1));
    }
  }

  async compare(tag, tok, hdr, via) {
    const c = this.A.as_(tok, hdr);
    const cell = (r) => [r[0].iri ?? r[0].nt ?? r[0].value, r[1] ? parseInt(r[1].value, 10) : 0];
    let bad = [], seen = null;
    for (const [ns, q, unused] of [["", "", false], ["https://example.org/lifecycle/", "", false], ["", "reg", false], ["", "", true], ["", "zzzz", false]]) {
      for (const [sec, page, size] of [["", 1, 5], ["individuals", 1, 50], ["individuals", 3, 50], ["classes", 1, 50], ["predicates", 1, 50], ["properties", 2, 5]]) {
        const got = await this.post(c, "/api/query/catalog", { ns, q, unused, section: sec, off: (page - 1) * size, size });
        seen = got.via;
        for (const k of CNT_KINDS) {
          const qs = cnt_sparql(k, ns, q, unused);
          const n = qs ? parseInt((await this.post(c, "/api/query", { query: qs.count, size: 1 })).rows[0][0].value, 10) : 0;
          if (got.counts?.[k] !== n) bad.push(`count ${k} ${ns}${q}${unused ? " unused" : ""} ${got.counts?.[k]} != ${n}`);
          if ((sec === "" || sec === k) && qs && n) {
            const want = ((await this.post(c, "/api/query", { query: qs.list, page: sec ? page : 1, size })).rows ?? []).map(cell);
            const have = (got.rows?.[k] ?? []).map(cell);
            if (!eq(want, have)) bad.push(`list ${k} ${ns}${q}${unused ? " unused" : ""} p${page} ${pyrepr(have.slice(0, 3))} != ${pyrepr(want.slice(0, 3))}`);
          }
        }
      }
    }
    check(!bad.length && seen === via, `counts ${tag}: catalog counts and pages match SPARQL (via ${seen}) ${pyrepr(bad.slice(0, 4))}`);
  }

  async rebuilt_same() {
    return await with_db(this.db, {}, async (c) => {
      const s = this.schema;
      const sx = (t) => `select s.k, s.x, (select array_agg(l.key order by l.key) from ${t}cnt_cs c cross join unnest(c.cs) u(id) join ${t}cnt_cls l on l.id = u.id where c.id = s.cs) as ck, s.n from ${t}cnt_s s where s.n <> 0`;
      const gx = (t) => `select g.g, l.key, g.n from ${t}cnt_gc g join ${t}cnt_cls l on l.id = g.c where g.n <> 0`;
      await c.execute(`create temp table a1 as select k, x, n from ${s}.cnt_all where n <> 0`);
      await c.execute(`create temp table g1 as ${sx(s + ".")}`);
      await c.execute(`create temp table c1 as ${gx(s + ".")}`);
      await c.execute(`create temp table d1 as select * from ${s}.cnt_dup`);
      await c.execute(`create temp table t1 as select * from ${s}.cnt_tot where n <> 0`);
      await c.execute(`set local search_path = ${s}, public`);
      await c.execute("select cnt_build()");
      const r = await c.one(`select (select count(*) from (select * from a1 except select k, x, n from cnt_all where n <> 0 union all select k, x, n from cnt_all where n <> 0 except select * from a1) z),
        (select count(*) from (select * from g1 except ${sx("")} union all ${sx("")} except select * from g1) z) + (select count(*) from (select * from c1 except ${gx("")} union all ${gx("")} except select * from c1) z),
        (select count(*) from (select * from d1 except select * from cnt_dup union all select * from cnt_dup except select * from d1) z), (select count(*) from a1), (select count(*) from d1),
        (select count(*) from (select * from t1 except select * from cnt_tot where n <> 0 union all select * from cnt_tot where n <> 0 except select * from t1) z)`);
      await c.rollback();
      return r.map((v) => parseInt(v, 10));
    });
  }
}

async function g_counts(K) {
  const adm = K.A.as_("dev-admin");
  let r = null;
  for (let i = 0; i < 200; i++) {
    r = await K.post(adm, "/api/query/catalog", {});
    if (r.ready) break;
    await asleep(0.05);
  }
  check(r?.ready === true && read(K.log).includes("count tables built"), `counts: server builds the count tables at startup ${pyrepr(r).slice(0, 200)}`);
  await with_db(K.db, {}, async (c) => {
    await c.execute(`update ${K.schema}.graph_meta set keys = '{pilotcnt,pilotall}' where key in ('hw/regdb', 'feature/moda')`);
    await c.execute(`update ${K.schema}.graph_meta set keys = '{pilotall}' where key not in ('hw/regdb', 'feature/moda', 'hw/power', 'interface', 'core')`);
  });
  await K.compare("admin", "dev-admin", {}, "all");
  await K.compare("contributor", "dev-contributor", {}, "minus");
  await K.compare("hidden graphs", "dev-admin", { "X-Quadra-Hide": "pilotcnt" }, "cut");
  await K.compare("most graphs hidden", "dev-contributor", { "X-Quadra-Hide": "pilotall" }, "sum");

  const core = await with_db(K.db, {}, async (c) => (await c.one(`select iri from ${K.schema}.graph_meta where key = 'core'`))[0]);
  const tr = await K.post(adm, "/api/query", { query: `SELECT ?s ?p ?o WHERE { GRAPH <${core}> { ?s ?p ?o FILTER(isIRI(?s) && (isIRI(?o) || datatype(?o) = <http://www.w3.org/2001/XMLSchema#string>)) } } ORDER BY ?s ?p ?o LIMIT 80`, size: 80 });
  const nt = (tr.rows ?? []).map((row) => row.map((x) => x.nt).join(" ") + " .");
  const load = async (lines) => adm.post("/api/load?graph=interface&replace=1", { content: Buffer.from(lines.join("\n") + "\n"), headers: { "Content-Type": "application/n-triples" } });
  let ld = await load(nt);
  const ndup = await with_db(K.db, {}, async (c) => parseInt((await c.one(`select count(*) from ${K.schema}.cnt_dup`))[0], 10));
  check(ld.status_code < 300 && nt.length >= 40 && ndup === nt.length, `counts: a graph repeating ${nt.length} core triples records them as shared (${ld.status_code} ${ndup})`);
  await K.compare("shared triples", "dev-admin", {}, "all");
  await K.compare("shared triples, contributor", "dev-contributor", {}, "minus");
  await K.compare("shared triples, most graphs hidden", "dev-admin", { "X-Quadra-Hide": "pilotall" }, "sum");
  ld = await load(nt.slice(0, 25));
  let same = await K.rebuilt_same();
  check(ld.status_code < 300 && same[0] === 0 && same[1] === 0 && same[2] === 0 && same[3] > 0 && same[4] === 25 && same[5] === 0, `counts: kept up at load and retire equals a full rebuild ${pyrepr(same)}`);
  await K.compare("after retire", "dev-admin", { "X-Quadra-Hide": "pilotcnt" }, "cut");
  ld = await load(["<https://example.org/fw/pilotcnt/a> <https://example.org/fw/pilotcnt/p> <https://example.org/fw/pilotcnt/b> ."]);
  same = await K.rebuilt_same();
  check(same[0] === 0 && same[1] === 0 && same[2] === 0 && same[4] === 0 && same[5] === 0, `counts: emptying the graph drops the shared triples ${ld.status_code} ${pyrepr(same)}`);
  const mk = await with_db(K.db, {}, async (c) => (await c.one(`select marking from ${K.schema}.graph_meta where key = 'core'`))[0]);
  const remark = async (m) => with_db(K.db, {}, async (c) => c.execute(`update ${K.schema}.graph_meta set marking = %s where key = 'core'`, [m]));
  await remark(mk === "restricted" ? "" : "restricted");
  const moved = await K.rebuilt_same();
  await remark(mk);
  const back = await K.rebuilt_same();
  check([moved, back].every((r) => r[0] === 0 && r[1] === 0 && r[2] === 0 && r[5] === 0), `counts: a graph changing marking moves its counts to the new marking class ${pyrepr([moved, back])}`);

  const browser = await launch();
  try {
    const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 } });
    ctx.setDefaultTimeout(8000);
    await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: K.base }]);
    const pg = await ctx.newPage();
    const errs = [], qs = [];
    pg.on("pageerror", (e) => errs.push(e.message));
    pg.on("request", (q) => { const u = new URL(q.url()).pathname; if (u.startsWith("/api/query")) qs.push([u, q.postData() || ""]); });
    await pg.goto(K.base + "/");
    await wait_ready(pg, "wb", 0);
    await pg.waitForFunction("() => document.querySelector('#wbcat')?.dataset.src && !document.querySelector('#wbcat.loading')");
    const api = await K.post(adm, "/api/query/catalog", { size: 5 });
    const sec = await pg.$$eval("#wbcat .wb-sec", "els => Object.fromEntries(els.map(e => [e.dataset.sec, +e.querySelector('[data-count]').textContent.replace(/,/g, '')]))");
    const peek = await pg.$$eval("#wbcat [data-sec=classes] .wb-item", "els => els.map(e => e.dataset.item)");
    check((await pg.getAttribute("#wbcat", "data-src")) === "counts" && eq(sec, api.counts) && eq(peek, api.rows.classes.map((x) => x[0].iri)),
      `counts: Workbench home reads the count tables ${pyrepr(sec)} ${pyrepr(api.counts)}`);
    const catq = qs.filter(([u, b]) => u === "/api/query/catalog" || (u === "/api/query" && /COUNT\(\?x\) AS \?n|GROUP BY \?x ORDER BY DESC\(\?n\) \?x/.test(b)));
    check(eq(catq.map((x) => x[0]), ["/api/query/catalog"]) && api.ms < 500, `counts: Workbench home sends one catalog request and no catalog SPARQL (${pyrepr(qs.map((x) => x[0]))}, ${api.ms}ms)`);
    await pg.click("#wbds");
    await pg.waitForSelector(".wb-menu [data-ver='2']");
    let s = await pseq(pg, "catalog");
    await pg.click(".wb-menu [data-ver='2']");
    await wait_p(pg, "catalog", s);
    check((await pg.getAttribute("#wbcat", "data-src")) === "sparql" && qs.some(([u, b]) => u === "/api/query" && b.includes("COUNT(?x) AS ?n")), "counts: an older version reads the catalog through SPARQL");
    await pg.click("#wbds");
    s = await pseq(pg, "catalog");
    await pg.click(".wb-menu [data-ver='']");
    await wait_p(pg, "catalog", s);
    check((await pg.getAttribute("#wbcat", "data-src")) === "counts" && !errs.length, `counts: Latest returns to the count tables ${pyrepr(errs.slice(0, 2))}`);
    await pg.screenshot({ path: path.join(SHOTS, "counts-home.png") });
    await ctx.close();
  } finally {
    await browser.close();
  }
}

async function run_counts(db, port) {
  const K = new Counts(db, port);
  try {
    const t = mono();
    await K.start();
    console.log(`counts setup ${(mono() - t).toFixed(1)}s, server ${K.base}`);
    const t2 = mono();
    await g_counts(K);
    console.log(`group counts ${(mono() - t2).toFixed(1)}s`);
  } finally {
    await K.close();
  }
}
const GS_N = parseInt(process.env.PILOT_GVS_TICKETS || "30000", 10);
const GS_T = GV_M + "ticket/";
const GS_HUB = GV_FW + "Ticket";
const GS_STATUS = GV_M + "status/";
const GS_FA = GV_M + "feature-a";
const GS_RC = GV_FW + "rootCause";

function gvs_data(d, n) {
  makedirs(d);
  const z = (x, w) => String(x).padStart(w, "0");
  const fw = (x) => `<${GV_FW}${x}>`;
  const m = (x) => `<${GV_M}${x}>`;
  const c = (x) => `<${GV_C}${x}>`;
  const lit = (x) => '"' + String(x) + '"';
  const T = RDF_T;
  const nf = 4000;
  let base = [`${m("module-a")} ${T} ${fw("Module")} .`, `${m("module-a")} ${GV_LBL} ${lit("Module A")} .`];
  const rd = "http://www.w3.org/2000/01/rdf-schema#";
  base.push(`<${GS_RC}> ${T} <http://www.w3.org/2002/07/owl#DatatypeProperty> .`, `<${GS_RC}> ${GV_LBL} ${lit("root cause text")} .`,
    `<${GS_RC}> <${rd}domain> ${fw("Ticket")} .`, `<${GS_RC}> <${rd}range> <http://www.w3.org/2001/XMLSchema#string> .`);
  for (let i = 0; i < 200; i++) {
    const f = i ? m(`feature-${z(i, 3)}`) : `<${GS_FA}>`;
    base.push(`${f} ${T} ${fw("Feature")} .`, `${f} ${GV_LBL} ${lit(`Feature ${z(i, 3)}`)} .`, `${f} ${fw("partOf")} ${m("module-a")} .`);
    for (let k = 0; k < 20; k++) base.push(`${f} ${fw("implementedBy")} ${c(`f${z((i * 20 + k) % nf, 4)}`)} .`);
  }
  ["New", "Triage", "Assigned", "In Progress", "Resolved", "Closed"].forEach((s, k) => {
    base.push(`<${GS_STATUS}s${k}> ${T} ${fw("Status")} .`, `<${GS_STATUS}s${k}> ${GV_LBL} ${lit(s)} .`);
  });
  for (let k = 0; k < 300; k++) {
    base.push(`${m(`person/p${z(k, 3)}`)} ${T} ${fw("Person")} .`, `${m(`person/p${z(k, 3)}`)} ${GV_LBL} ${lit(`Person ${z(k, 3)}`)} .`);
  }
  for (let k = 0; k < 50; k++) {
    base.push(`${m(`comp/c${z(k, 2)}`)} ${T} ${fw("Component")} .`, `${m(`comp/c${z(k, 2)}`)} ${GV_LBL} ${lit(`Component ${z(k, 2)}`)} .`);
  }
  const code = [];
  for (let k = 0; k < nf; k++) {
    const fn = c(`f${z(k, 4)}`);
    code.push(`${fn} ${T} ${fw("Function")} .`, `${fn} ${GV_LBL} ${lit(`fn_${z(k, 4)}`)} .`);
    for (let j = 0; j < 3; j++) code.push(`${fn} ${fw("calls")} ${c(`f${z((k * 7 + j * 13 + 1) % nf, 4)}`)} .`);
  }

  const tickets = (v) => {
    const out = [];
    for (let k = 0; k < n + 400 * v; k++) {
      const tk = `<${GS_T}T-${z(k, 5)}>`;
      const st = (k + (k % 10 < v * 2 ? v : 0)) % 6;
      out.push(`${tk} ${T} ${fw("Ticket")} .`, `${tk} ${GV_LBL} ${lit(`T-${z(k, 5)}`)} .`, `${tk} ${fw("title")} ${lit(`Ticket ${k} power rail issue`)} .`,
        `${tk} ${fw("status")} <${GS_STATUS}s${st}> .`, `${tk} ${fw("owner")} ${m(`person/p${z((k * 7 + v * (k % 5 === 0 ? 1 : 0)) % 300, 3)}`)} .`,
        `${tk} ${fw("component")} ${m(`comp/c${z(k % 50, 2)}`)} .`, `${tk} ${fw("affects")} ${m(`feature-${z(1 + (k % 199), 3)}`)} .`,
        `${tk} <${GS_RC}> ${lit(`Root cause ${k}: VDDCR droop after S3 resume; firmware retried the voltage step three times before the watchdog reset the rail controller and logged fault ${k % 97}.`)} .`);
      if (k % 10 === 0) out.push(`${tk} ${fw("affects")} <${GS_FA}> .`);
      if (k % 3 === 0 && k >= 10) out.push(`${tk} ${fw("parent")} <${GS_T}T-${z(Math.floor(k / 10), 5)}> .`);
    }
    return out;
  };
  const files = { code: path.join(d, "code.nt") };
  write(files.code, code.join("\n") + "\n");
  for (let v = 0; v < 3; v++) {
    files[v] = path.join(d, `moda-v${v}.nt`);
    write(files[v], [...base, ...tickets(v)].join("\n") + "\n");
  }
  return files;
}

const GVS_GROUPS = ["gvscale", "gvvals", "gvterm", "gvdeg"];
const GVS_TYPE = "http://www.w3.org/1999/02/22-rdf-syntax-ns#type";
const GVS_FIRST_S = parseFloat(process.env.PILOT_GVS_FIRST_S || "3.0");
const GVS_STEP_S = parseFloat(process.env.PILOT_GVS_STEP_S || "2.0");
const GVS_REQ_MS = parseFloat(process.env.PILOT_GVS_REQ_MS || "1500");

class GvScale {
  constructor(db, port) {
    this.db = db;
    this.port = free_port(port);
    this.base = `http://127.0.0.1:${this.port}`;
    this.dir = path.join(SHOTS, "gvs");
    this.env = { ...process.env, QUADRA_PG_URL: db, QUADRA_CONFIG: path.join(ROOT, FIXTURE_CONFIG), QUADRA_SLOW_MS: "500" };
    this.proc = null;
    this.reqs = [];
  }

  async cli(...args) {
    return await run(cli_cmd("--schema", "pilot_gvs", ...args), { cwd: ROOT, env: this.env });
  }

  async start() {
    const stamp = sha256(gvs_data.toString() + String(GS_N), 16);
    let seeded = false;
    if ((await meta_get(this.db, "pilot_gvs", "pilot_seed")) !== stamp) {
      const files = gvs_data(this.dir, GS_N);
      let r = await this.cli("init", "--reset");
      check(r.returncode === 0, `gvscale: init ${r.stderr.slice(-300)}`);
      for (const [f, g] of [[files.code, "source/moda-code"], ...range(3).map((v) => [files[v], "feature/moda"])]) {
        r = await this.cli("load", f, "--graph", g, "--replace");
        check(r.returncode === 0 && r.stdout.includes('"applied": true'), `gvscale: load ${path.basename(f)} ${r.stdout.slice(-200)} ${r.stderr.slice(-300)}`);
      }
      await meta_set(this.db, "pilot_gvs", "pilot_seed", stamp);
      seeded = true;
    }
    this.proc = popen(cli_cmd("--schema", "pilot_gvs", "serve", "--port", String(this.port)), { cwd: ROOT, env: this.env, log: path.join(SHOTS, "server-gvs.log") });
    if (!(await wait_http(this.base + "/api/login/fixtures", this.proc))) {
      throw new Error("gvscale server did not start " + read(path.join(SHOTS, "server-gvs.log")).slice(-500));
    }
    return seeded;
  }

  async close() {
    if (this.proc) {
      this.proc.terminate();
      try {
        await this.proc.wait(5);
      } catch {
        this.proc.kill();
      }
    }
  }
}

async function gvs_page(browser, G, ver = null, w = 1440, h = 900) {
  const ctx = await browser.newContext({ viewport: { width: w, height: h } });
  ctx.setDefaultTimeout(30000);
  await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: G.base }]);
  const wb = truthy(ver) ? '{"ver": ' + JSON.stringify(ver) + "}" : "{}";
  await ctx.addInitScript(`if (!sessionStorage.getItem('pilot-init')) { sessionStorage.setItem('pilot-init', '1'); localStorage.clear(); localStorage.setItem('quadra.wb', '${wb}'); }`);
  const pg = await ctx.newPage();
  const errs = [], live = new Map();
  pg.on("pageerror", (e) => errs.push(e.message));

  const on_req = (r) => {
    if (r.url().includes("/api/")) live.set(r, mono());
  };

  const on_done = (r) => {
    if (live.has(r)) {
      const t0 = live.get(r);
      live.delete(r);
      G.reqs.push([r.url().split("/api/")[1].split("?")[0], (mono() - t0) * 1000]);
    }
  };
  pg.on("request", on_req);
  pg.on("requestfinished", on_done);
  pg.on("requestfailed", on_done);
  return [ctx, pg, errs];
}

async function gvs_timed(pg, fn, fresh = false) {
  const s = fresh ? -1 : await seq(pg);
  const t = mono();
  await fn();
  await wait_ready(pg, "gv", s);
  await pg.waitForFunction(GV_IDLE, undefined, { timeout: 30000 });
  return mono() - t;
}

async function gvs_go(pg, G, path) {
  return await gvs_timed(pg, () => pg.goto(G.base + path), true);
}

async function g_gvscale(G) {
  const T = (k) => `${GS_T}T-${String(k).padStart(5, "0")}`;
  const hub = GS_HUB, st1 = GS_STATUS + "s1", person = GV_M + "person/p001", tk = T(30);
  const cl = new Http({ base_url: G.base, headers: { Authorization: "Bearer dev-admin" }, timeout: 60 });
  let want;
  try {
    want = await j(await cl.post("/api/query", { json: {
      query: `SELECT (COUNT(DISTINCT ?x) AS ?n) WHERE { ?x ${RDF_T} <${hub}> }`, size: 1 } }));
  } finally {
    cl.aclose();
  }
  const want_hub = parseInt(want.rows[0][0].value, 10);
  const times = {};
  const browser = await launch();

  const first = async () => {
    const [ctx, pg, errs] = await gvs_page(browser, G);
    try {
      times["first load, no focus"] = await gvs_go(pg, G, "/graph");
      let st = await gv_st(pg);
      check(st.mode === "s" && truthy(st.focus) && truthy(st.si?.rows), `gvscale: first load opens Schema on a class with its instances ${pyrepr(st.focus)}`);
      for (const [name, u] of [["open class hub", hub], ["open status hub", st1], ["open person", person], ["open ticket", tk]]) {
        times[name] = await gvs_go(pg, G, "/graph?" + urlencode({ iri: u, mode: "i", lay: "col" }));
        if (u === hub) {
          const g = await pg.$$eval(".gv-col.gv-nd .gv-cg", "els => Object.fromEntries(els.map((b) => [b.dataset.key, +b.querySelector('.n').textContent.replace(/,/g, '')]))");
          check(eq(g["in " + GVS_TYPE], want_hub), `gvscale: the class hub counts ${want_hub.toLocaleString("en-US")} instances ${pyrepr(g)}`);
        }
      }
      times["boxes ticket"] = await gvs_go(pg, G, "/graph?" + urlencode({ iri: tk, mode: "i", lay: "box" }));
      const nb = await pg.getAttribute(".gv-sx [data-go2] >> nth=0", "data-go2");
      if (nb) {
        times["focus change by click"] = await gvs_timed(pg, () => pg.click(`.gv-sx [data-go2='${nb}'] >> nth=0`));
        st = await gv_st(pg);
        check(st.focus === nb, `gvscale: clicking a linked item moves the focus ${pyrepr(st.focus)} ${nb}`);
      }
      check(!errs.length, `gvscale: no page errors ${pyrepr(errs.slice(0, 3))}`);
    } finally {
      await ctx.close();
    }
  };

  const cols = async () => {
    const [ctx, pg, errs] = await gvs_page(browser, G);
    try {
      times["columns class hub"] = await gvs_go(pg, G, "/graph?" + urlencode({ iri: hub, mode: "i", lay: "col" }));
      times["columns open 30k-member group"] = await gvs_timed(pg, () => pg.click(`.gv-cg[data-key='in ${GVS_TYPE}']`));
      let foot = await pg.innerText(".gv-col.gv-lst .gv-colf .mono");
      check(foot.endsWith(`of ${want_hub.toLocaleString("en-US")}`), `gvscale: the member list pages all ${want_hub.toLocaleString("en-US")} ${pyrepr(foot)}`);
      times["columns next page"] = await gvs_timed(pg, () => pg.click(".gv-col.gv-lst [data-cpg][data-to='1']"));
      times["columns filter"] = await gvs_timed(pg, () => pg.fill(".gv-col.gv-lst [data-cfilter]", "t-0299"));
      foot = await pg.innerText(".gv-col.gv-lst .gv-colf .mono");
      check(foot.endsWith("of 10"), `gvscale: the member filter narrows to 10 ${pyrepr(foot)}`);
      check(!errs.length, `gvscale: columns no page errors ${pyrepr(errs.slice(0, 3))}`);
    } finally {
      await ctx.close();
    }
  };

  const asof = async () => {
    const [ctx, pg, errs] = await gvs_page(browser, G, 2);
    try {
      times["as of v2, feature hub"] = await gvs_go(pg, G, "/graph?" + urlencode({ iri: GS_FA, mode: "i", lay: "col" }));
      times["as of v2, status hub"] = await gvs_go(pg, G, "/graph?" + urlencode({ iri: st1, mode: "i", lay: "col" }));
      const gs = await pg.$$eval(".gv-col.gv-nd .gv-cg", "els => els.map((b) => b.dataset.key)");
      check(truthy(gs), `gvscale: as-of view draws groups ${pyrepr(gs.slice(0, 2))}`);
      check(!errs.length, `gvscale: as-of no page errors ${pyrepr(errs.slice(0, 3))}`);
    } finally {
      await ctx.close();
    }
  };

  const res = await Promise.allSettled([first(), cols(), asof()]);
  for (const r of res) {
    if (r.status === "rejected") check(false, `gvscale raised ${errmsg(r.reason)}`);
  }
  await browser.close();
  for (const [k, v] of Object.entries(times)) {
    console.log(`  gvscale: ${k} ${(v * 1000).toFixed(0)} ms`);
    check(v <= (k.startsWith("first") ? GVS_FIRST_S : GVS_STEP_S), `gvscale: ${k} under ${(k.startsWith("first") ? GVS_FIRST_S : GVS_STEP_S).toFixed(1)}s (${v.toFixed(2)}s)`);
  }
  const by = {};
  for (const [path, ms] of G.reqs) (by[path] ||= []).push(ms);
  for (const [path, v] of sorted(Object.entries(by))) {
    v.sort((a, b) => a - b);
    console.log(`  gvscale: ${path} x${v.length} median ${v[Math.floor(v.length / 2)].toFixed(0)} ms, max ${v.at(-1).toFixed(0)} ms`);
  }
  const slow = G.reqs.filter(([p, ms]) => ms > GVS_REQ_MS).map(([p, ms]) => [p, Math.round(ms)]);
  check(!slow.length, `gvscale: every API request under ${GVS_REQ_MS.toFixed(0)} ms ${pyrepr(slow.slice(0, 5))}`);
}

async function gvv_drag(pg, sel, dx) {
  const b = await pg.locator(sel).first().boundingBox();
  const x = b.x + b.width / 2, y = b.y + Math.min(b.height / 2, 200);
  await pg.mouse.move(x, y);
  await pg.mouse.down();
  await pg.mouse.move(x + dx / 2, y);
  await pg.mouse.move(x + dx, y);
  await pg.mouse.up();
}

async function gvv_w(pg, sel) {
  return await pg.$eval(sel, "e => Math.round(e.getBoundingClientRect().width)");
}

async function g_gvvals(G) {
  const times = {};
  let want;
  const cl = new Http({ base_url: G.base, headers: { Authorization: "Bearer dev-admin" }, timeout: 60 });
  try {
    want = parseInt((await j(await cl.post("/api/query", { json: { query: `SELECT (COUNT(*) AS ?n) WHERE { ?s <${GS_RC}> ?o }`, size: 1 } }))).rows[0][0].value, 10);
    let t = mono();
    const r = await j(await cl.get("/api/graph/uses", { params: { iri: GS_RC, size: 25 } }));
    times["api values first page"] = mono() - t;
    check(r.n === want && !truthy(r.capped) && r.rows.length === 25, `gvvals: values count every subject/value pair ${pyrepr(r.n)} ${want} ${r.rows.length}`);
    check(r.rows.every((x) => x.s.kind === "iri" && truthy(x.s.label) && x.o.kind === "literal" && x.o.value.startsWith("Root cause ")),
      `gvvals: rows pair a labelled subject with its literal ${pyrepr(r.rows.slice(0, 1))}`);
    t = mono();
    const d = await j(await cl.get("/api/graph/uses", { params: { iri: GS_RC, size: 25, off: want - 5 } }));
    times["api values last page"] = mono() - t;
    check(d.rows.length === 5 && d.n === want, `gvvals: the last page holds the remainder ${d.rows.length}`);
    let f = await j(await cl.get("/api/graph/uses", { params: { iri: GS_RC, text: "Cause 299:" } }));
    check(f.n === 1 && f.rows[0].o.value.startsWith("Root cause 299:"), `gvvals: filter matches value text ${pyrepr(f.n)}`);
    f = await j(await cl.get("/api/graph/uses", { params: { iri: GS_RC, text: "t-00299" } }));
    check(f.n === 1 && f.rows[0].s.label === "T-00299", `gvvals: filter matches subject label ${pyrepr(f.n)}`);
    const o = await j(await cl.get("/api/graph/uses", { params: { iri: GS_RC, version: 2 } }));
    check(o.n === GS_N, `gvvals: as-of version counts that version's values ${pyrepr(o.n)} ${GS_N}`);
    const h = await cl.get("/api/graph/uses", { params: { iri: GS_RC, size: 5 }, headers: { "X-Quadra-Asof": "2099-01-01T00:00:00Z" } });
    check(h.status_code === 200 && (await j(h)).n === want, `gvvals: values honour X-Quadra-Asof ${h.status_code} ${h.text.slice(0, 200)}`);
    const a = await j(await cl.get("/api/graph/node", { params: { iri: GS_RC } }));
    const b = await j(await cl.get("/api/graph/node", { params: { iri: GS_HUB } }));
    check(a.uses === true && b.uses === false, `gvvals: node marks predicates in use ${pyrepr(a?.uses)} ${pyrepr(b?.uses)}`);
  } finally {
    cl.aclose();
  }
  const q = (k) => "/graph?" + urlencode(k);
  const browser = await launch();

  const cols = async () => {
    const [ctx, pg, errs] = await gvs_page(browser, G);
    try {
      await gvs_go(pg, G, q({ iri: GS_HUB, mode: "i", lay: "col" }));
      await gvs_timed(pg, () => pg.click(".gv-cg[data-key='in http://www.w3.org/2000/01/rdf-schema#domain']"));
      times["columns: property click shows values"] = await gvs_timed(pg, () => pg.click(`.gv-col.gv-lst [data-pick='${GS_RC}']`));
      let un = await pg.innerText("#gvpanel .gv-uses [data-un]");
      check(un === want.toLocaleString("en-US"), `gvvals: one click on the property shows its value count ${pyrepr(un)}`);
      const rows = await pg.locator("#gvpanel .gv-uv").count();
      check(rows === 25, `gvvals: the panel lists a page of values ${rows}`);
      const wrap = await pg.$eval("#gvpanel .gv-uo", "e => [e.scrollWidth <= e.clientWidth + 1, e.getBoundingClientRect().height]");
      check(truthy(wrap[0]) && wrap[1] > 20, `gvvals: long values wrap in full ${pyrepr(wrap)}`);
      await pg.screenshot({ path: path.join(SHOTS, "gvvals-cols-1440.png") });
      times["values next page"] = await gvs_timed(pg, () => pg.click("#gvpanel [data-upg='1']"));
      const ft = await pg.innerText("#gvpanel [data-uf] .mono");
      check(ft === `26–50 of ${want.toLocaleString("en-US")}`, `gvvals: paging moves the range ${pyrepr(ft)}`);
      times["values filter"] = await gvs_timed(pg, () => pg.fill("#gvpanel [data-ufilter]", "cause 299:"));
      un = await pg.innerText("#gvpanel .gv-uses [data-un]");
      const v = await pg.innerText("#gvpanel .gv-uo");
      check(un === "1" && v.startsWith("Root cause 299:"), `gvvals: the filter narrows the values ${pyrepr(un)} ${pyrepr(v.slice(0, 30))}`);
      const cw0 = await gvv_w(pg, ".gv-col[data-ci='0']");
      const pw0 = await gvv_w(pg, "#gvpanel");
      await gvv_drag(pg, ".gv-cbody > .gv-rzp", -200);
      const pw1 = await gvv_w(pg, "#gvpanel");
      check(Math.abs(pw1 - (pw0 + 200)) <= 2, `gvvals: dragging the panel edge widens the panel ${pw0} -> ${pw1}`);
      await gvv_drag(pg, ".gv-col[data-ci='0'] .gv-rzc", 150);
      const cw1 = await gvv_w(pg, ".gv-col[data-ci='0']");
      check(Math.abs(cw1 - (cw0 + 150)) <= 2, `gvvals: dragging a column edge widens the column ${cw0} -> ${cw1}`);
      await pg.focus(".gv-col[data-ci='0'] .gv-rzc");
      await pg.keyboard.press("ArrowRight");
      const cw2 = await gvv_w(pg, ".gv-col[data-ci='0']");
      check(cw2 === cw1 + 24, `gvvals: arrow keys resize a column ${cw1} -> ${cw2}`);
      await gvs_go(pg, G, q({ iri: GS_HUB, mode: "i", lay: "col" }));
      await gvs_timed(pg, () => pg.click(".gv-cg[data-key='in http://www.w3.org/2000/01/rdf-schema#domain']"));
      const cw3 = await gvv_w(pg, ".gv-col[data-ci='0']"), pw3 = await gvv_w(pg, "#gvpanel");
      check(cw3 === cw2 && pw3 === pw1, `gvvals: widths persist across reloads ${cw3}/${cw2} ${pw3}/${pw1}`);
      const nm = await pg.$eval(`.gv-col.gv-lst [data-pick='${GS_RC}'] .nm`, "e => [e.scrollWidth <= e.clientWidth + 1, getComputedStyle(e).textOverflow]");
      check(truthy(nm[0]) && nm[1] !== "ellipsis", `gvvals: column names show in full ${pyrepr(nm)}`);
      await gvv_drag(pg, ".gv-col[data-ci='0'] .gv-rzc", -1000);
      const cw4 = await gvv_w(pg, ".gv-col[data-ci='0']");
      check(cw4 === 160, `gvvals: columns stop at the minimum width ${cw4}`);
      await gvs_timed(pg, () => pg.click(`.gv-col.gv-lst [data-pick='${GS_RC}']`));
      const s0 = await pg.getAttribute("#gvpanel .gv-us[data-upick]", "data-upick");
      await gvs_timed(pg, () => pg.click("#gvpanel .gv-us[data-upick]"));
      const st = await gv_st(pg);
      check(st.focus === s0, `gvvals: a value's subject opens in the graph ${pyrepr(st.focus)} ${pyrepr(s0)}`);
      check(!errs.length, `gvvals: columns no page errors ${pyrepr(errs.slice(0, 3))}`);
    } finally {
      await ctx.close();
    }
  };

  const modes = async () => {
    const [ctx, pg, errs] = await gvs_page(browser, G);
    try {
      times["columns: property focus shows values"] = await gvs_go(pg, G, q({ iri: GS_RC, mode: "i", lay: "col" }));
      const un = await pg.innerText("#gvpanel .gv-uses [data-un]");
      check(un === want.toLocaleString("en-US"), `gvvals: Columns shows the focused property's values ${pyrepr(un)}`);
      await gvv_drag(pg, "[data-rz='p']", -100);
      const w = await gvv_w(pg, "#gvpanel");
      check(w >= 420, `gvvals: Columns panel resizes ${w}`);
      await pg.screenshot({ path: path.join(SHOTS, "gvvals-focus-1440.png") });
      check(!errs.length, `gvvals: modes no page errors ${pyrepr(errs.slice(0, 3))}`);
    } finally {
      await ctx.close();
    }
  };

  const phone = async () => {
    const [ctx, pg, errs] = await gvs_page(browser, G, null, 390, 844);
    try {
      await gvs_go(pg, G, q({ iri: GS_RC, mode: "i", lay: "col" }));
      const vis = await pg.locator(".gv-uses").first().isVisible();
      const rows = await pg.locator(".gv-uses .gv-uv").count();
      const sw = await pg.evaluate("document.documentElement.scrollWidth");
      check(vis && rows === 25 && sw <= 390, `gvvals: phone Columns shows values without overflow ${vis} ${rows} ${sw}`);
      await pg.screenshot({ path: path.join(SHOTS, "gvvals-col-390.png") });
      check(!errs.length, `gvvals: phone no page errors ${pyrepr(errs.slice(0, 3))}`);
    } finally {
      await ctx.close();
    }
  };

  const res = await Promise.allSettled([cols(), modes(), phone()]);
  for (const r of res) {
    if (r.status === "rejected") check(false, `gvvals raised ${errmsg(r.reason)}`);
  }
  await browser.close();
  for (const [k, v] of Object.entries(times)) {
    console.log(`  gvvals: ${k} ${(v * 1000).toFixed(0)} ms`);
    check(v <= GVS_STEP_S, `gvvals: ${k} under ${GVS_STEP_S.toFixed(1)}s (${v.toFixed(2)}s)`);
  }
}

async function g_gvdeg(G) {
  const cl = new Http({ base_url: G.base, headers: { Authorization: "Bearer dev-admin" }, timeout: 60 });
  try {
    const sq = async (q, ver) => (await j(await cl.post("/api/query", { json: { query: q, size: 1000, ...(ver ? { version: ver } : {}) } }))).rows ?? [];
    const hood = async (u, ex = [], ver = null) => {
      const f = ex.length ? ex.map((e) => `?x != <${e}>`).join(" && ") : "true";
      const o = {};
      for (const row of await sq(`SELECT ?p ?d (COUNT(DISTINCT ?x) AS ?n) WHERE { { <${u}> ?p ?x FILTER(isIRI(?x) && ?p != <${GVS_TYPE}>) BIND("out" AS ?d) } UNION { ?x ?p <${u}> BIND("in" AS ?d) } FILTER(${f}) } GROUP BY ?p ?d`, ver))
        o[`${row[1].value} ${row[0].iri}`] = parseInt(row[2].value, 10);
      return o;
    };
    const hop = async (u) => parseInt((await sq(`SELECT (COUNT(DISTINCT ?x) AS ?n) WHERE { { <${u}> ?p ?x FILTER(isIRI(?x) && ?p != <${GVS_TYPE}>) } UNION { ?x ?p <${u}> } }`))[0][0].value, 10);
    const node = async (u, ex = [], ver = null) => {
      const t = mono();
      const r = await j(await cl.get("/api/graph/node", { params: { iri: u, ...(ex.length ? { ex } : {}), ...(ver ? { version: ver } : {}) } }));
      return [r, (mono() - t) * 1000];
    };
    const groups = (r) => Object.fromEntries((r.groups ?? []).map((g) => [`${g.dir} ${g.p.iri}`, g.n]));
    let ready = false;
    for (let i = 0; i < 400 && !ready; i++) {
      ready = (await j(await cl.post("/api/query/catalog", { json: {} }))).ready === true;
      if (!ready) await asleep(0.05);
    }
    const n_tk = parseInt((await sq(`SELECT (COUNT(?t) AS ?n) WHERE { ?t a <${GS_HUB}> }`))[0][0].value, 10);
    let [r, ms] = await node(GS_HUB);
    const tk = r.classes?.find((c) => c.c.iri === GS_HUB), hub = await hood(GS_HUB), hh = await hop(GS_HUB);
    check(ready && r.sampled === true && eq(groups(r), hub) && r.capped === Object.keys(hub).length > 1 && r.hop1 >= Math.max(...Object.values(hub)) && r.hop1 <= hh && Math.abs((tk?.n ?? 0) - n_tk) <= n_tk * 0.05,
      `gvdeg: the ${n_tk}-instance class reads exact group counts from the count tables ${pyrepr(groups(r))} hop1=${r.hop1}/${hh} class ${tk?.n} (${ms.toFixed(0)}ms)`);
    const ex = [`${GS_T}T-00001`];
    const times = [];
    for (const e of [ex, [`${GS_T}T-00002`], [`${GS_T}T-00003`]]) {
      [r, ms] = await node(GS_HUB, e);
      times.push(ms);
      if (e === ex) check(eq(groups(r), await hood(GS_HUB, ex)), `gvdeg: Columns exclusions subtract from the cached counts ${pyrepr(groups(r))}`);
    }
    check(Math.max(...times) < 150, `gvdeg: Columns re-requests with ex= reuse the cached node (${times.map((x) => x.toFixed(0)).join(", ")} ms)`);
    [r, ms] = await node(GS_FA);
    const fa = await hood(GS_FA);
    check(r.sampled === true && eq(groups(r), fa) && r.capped === Object.keys(fa).length > 1 && r.hop1 <= (await hop(GS_FA)) && r.hop1 >= Math.max(...Object.values(fa)),
      `gvdeg: a hub with several predicates gets exact groups and a lower-bound hop count ${pyrepr(groups(r))} hop1=${r.hop1} capped=${r.capped}`);
    [r, ms] = await node(GS_FA, [`${GS_T}T-00000`]);
    check(eq(groups(r), await hood(GS_FA, [`${GS_T}T-00000`])), `gvdeg: hub exclusions match SPARQL ${pyrepr(groups(r))}`);
    [r, ms] = await node(GS_HUB, [], 2);
    check(r.sampled === false && eq(groups(r), await hood(GS_HUB, [], 2)), `gvdeg: an older version counts edges directly ${pyrepr(groups(r))} (${ms.toFixed(0)}ms)`);
  } finally {
    cl.aclose();
  }
}

async function g_gvterm(G) {
  const tk = `${GS_T}T-00030`;
  const qs = (u) => parse_qs(new URL(u).search);
  const tq = (u, k = {}) => "/term?" + urlencode({ iri: u, ...k });

  const to_graph = async (pg, mode = null) => {
    const s = await seq(pg);
    await pg.click(`#tgraph [data-gm]${mode ? `[data-gm=${mode}]` : ""}`);
    await wait_ready(pg, "gv", s);
    await pg.waitForFunction(GV_IDLE, undefined, { timeout: 30000 });
  };

  const to_term = async (pg) => {
    const s = await seq(pg);
    await pg.locator("[data-term]:visible").first().click({ timeout: 8000 });
    await wait_ready(pg, "term", s);
  };

  const browser = await launch();

  const kinds = async () => {
    const [ctx, pg, errs] = await gvs_page(browser, G);
    try {
      for (const [kind, u, m] of [["class", GS_HUB, "col"], ["property", GS_RC, "box"], ["instance", tk, "col"]]) {
        await nav(pg, G.base, tq(u), "term");
        await to_graph(pg);
        const st = await gv_st(pg);
        const q = qs(pg.url());
        check(new URL(pg.url()).pathname === "/graph" && eq(q.iri, [u]) && st.focus === u, `gvterm: ${kind} term page Graph opens the graph at the term ${pg.url()} ${pyrepr(st.focus)}`);
        await pg.reload();
        await wait_ready(pg, "gv", -1);
        await pg.waitForFunction(GV_IDLE, undefined, { timeout: 30000 });
        check((await gv_st(pg)).focus === u, `gvterm: ${kind} graph link survives reload`);
        await gvs_go(pg, G, "/graph?" + urlencode({ iri: u, mode: "i", lay: m, sel: "1" }));
        await to_term(pg);
        check(new URL(pg.url()).pathname === "/term" && eq(qs(pg.url()).iri, [u]) && (await pg.locator(".th h1").count()) === 1, `gvterm: ${kind} graph Open term opens its term page in ${m} ${pg.url()}`);
      }
      await gvs_go(pg, G, "/graph?" + urlencode({ focus: GS_RC }));
      check((await gv_st(pg)).focus === GS_RC, "gvterm: focus param opens the graph at the term");
      check(!errs.length, `gvterm: kinds no page errors ${pyrepr(errs.slice(0, 3))}`);
    } finally {
      await ctx.close();
    }
  };

  const version = async () => {
    const [ctx, pg, errs] = await gvs_page(browser, G);
    try {
      await nav(pg, G.base, tq(GS_RC, { v: "2" }), "term");
      await to_graph(pg);
      let at = await pg.innerText("#gvat");
      check(eq(qs(pg.url()).v, ["2"]) && at === "@ v2", `gvterm: Graph keeps the term page version ${pg.url()} ${pyrepr(at)}`);
      await to_term(pg);
      check(eq(qs(pg.url()).v, ["2"]) && eq(qs(pg.url()).iri, [GS_RC]), `gvterm: Open term keeps the graph version ${pg.url()}`);
      await nav(pg, G.base, tq(GS_RC), "term");
      await to_graph(pg);
      at = await pg.innerText("#gvat");
      check(!py_in("v", qs(pg.url())) && at !== "@ v2", `gvterm: latest term page opens the latest graph ${pg.url()} ${pyrepr(at)}`);
      await pg.setViewportSize({ width: 390, height: 844 });
      await gvs_go(pg, G, "/graph?" + urlencode({ iri: GS_HUB, mode: "i", lay: "col" }));
      await to_term(pg);
      check(eq(qs(pg.url()).iri, [GS_HUB]), `gvterm: phone Open term opens the term page ${pg.url()}`);
      check(!errs.length, `gvterm: version no page errors ${pyrepr(errs.slice(0, 3))}`);
    } finally {
      await ctx.close();
    }
  };

  const modes = async () => {
    const [ctx, pg, errs] = await gvs_page(browser, G);
    try {
      const gm = async () => await pg.$$eval("#tgraph [data-gm]", (els) => els.map((e) => e.dataset.gm + " " + new URL(e.href).searchParams.get("iri")));
      for (const [kind, u, want] of [["class", GS_HUB, ["s " + GS_HUB]], ["property", GS_RC, ["i " + GS_RC]], ["instance", tk, ["i " + tk, "s " + GS_HUB]]]) {
        await nav(pg, G.base, tq(u), "term");
        const got = await gm();
        check(eq(got, want), `gvterm: ${kind} term page offers graph modes ${pyrepr(got)}`);
        for (const x of want) {
          const [m, at] = x.split(" ");
          await nav(pg, G.base, tq(u), "term");
          await to_graph(pg, m);
          const st = await gv_st(pg);
          const q = qs(pg.url());
          const tabs = m === "s" ? await pg.$$eval(".gv-stabs [data-stab]", (els) => els.map((e) => e.dataset.stab)) : [];
          check(eq(q.mode, [m]) && eq(q.iri, [at]) && st.mode === m && st.focus === at && (m !== "s" || eq(tabs, ["details", "inst"])),
            `gvterm: ${kind} ${m === "s" ? "Schema" : "Instance"} opens mode ${m} at ${at} ${pg.url()} ${pyrepr(st.mode)} ${pyrepr(tabs)}`);
          await pg.reload();
          await wait_ready(pg, "gv", -1);
          await pg.waitForFunction(GV_IDLE, undefined, { timeout: 30000 });
          const st2 = await gv_st(pg);
          check(st2.mode === m && st2.focus === at, `gvterm: ${kind} mode ${m} deep link survives reload ${pyrepr([st2.mode, st2.focus])}`);
        }
      }
      await nav(pg, G.base, "/search?" + urlencode({ q: "T-00030", sel: tk }), "search");
      await pg.waitForSelector("#pvgraph [data-gm]");
      const pv = await pg.$$eval("#pvgraph [data-gm]", (els) => els.map((e) => e.dataset.gm));
      check(eq(pv, ["i", "s"]), `gvterm: Terms preview offers the same graph modes ${pyrepr(pv)}`);
      await pg.screenshot({ path: path.join(SHOTS, "gvterm-preview.png") });
      await nav(pg, G.base, tq(tk), "term");
      await pg.screenshot({ path: path.join(SHOTS, "gvterm-term.png") });
      await pg.setViewportSize({ width: 390, height: 844 });
      await nav(pg, G.base, tq(tk), "term");
      const fit = await pg.evaluate("(() => { const b = document.querySelector('#tgraph').getBoundingClientRect(); return b.right <= innerWidth && document.scrollingElement.scrollWidth <= innerWidth; })()");
      check(fit, "gvterm: phone term page graph modes fit the width");
      await pg.screenshot({ path: path.join(SHOTS, "gvterm-term-390.png") });
      check(!errs.length, `gvterm: modes no page errors ${pyrepr(errs.slice(0, 3))}`);
    } finally {
      await ctx.close();
    }
  };

  const res = await Promise.allSettled([kinds(), version(), modes()]);
  for (const r of res) {
    if (r.status === "rejected") check(false, `gvterm raised ${errmsg(r.reason)}`);
  }
  await browser.close();
}

async function run_gvscale(groups, db, port) {
  const G = new GvScale(db, port);
  try {
    let t = mono();
    const seeded = await G.start();
    console.log(`gvscale setup ${(mono() - t).toFixed(1)}s${seeded ? " (seeded)" : ""}, server ${G.base}`);
    for (const g of groups) {
      t = mono();
      await { gvscale: g_gvscale, gvvals: g_gvvals, gvterm: g_gvterm, gvdeg: g_gvdeg }[g](G);
      console.log(`group ${g} ${(mono() - t).toFixed(1)}s`);
    }
    return seeded;
  } finally {
    await G.close();
  }
}
const TS_N = parseInt(process.env.PILOT_TS_TICKETS || "30000", 10);
const TS_T = "https://example.org/fw/moda/tk/";
const TS_J = "https://example.org/fw/moda/jira#";
const TS_REQ_MS = parseFloat(process.env.PILOT_TS_REQ_MS || "500");
const TS_PAGE_S = parseFloat(process.env.PILOT_TS_PAGE_S || "2.0");

function py_str_vec(x) {
  if (x == null) return "None";
  if (x === true) return "True";
  if (x === false) return "False";
  return String(x);
}

function ts_data(d, n) {
  makedirs(d);
  const lit = (x) => '"' + String(x).replace(/\\/g, "\\\\").replace(/"/g, '\\"').replace(/\n/g, "\\n") + '"';
  const j = (x) => `<${TS_J}${x}>`;
  const T = RDF_T;
  const z = (x, w) => String(x).padStart(w, "0");
  const people = range(200).map((k) => `<${TS_T}person/p${z(k, 3)}>`);
  const base = people.map((p, k) => `${p} ${GV_LBL} ${lit(`Person ${z(k, 3)}`)} .`);

  function tickets(v) {
    const out = [...base];
    for (let k = 0; k < n; k++) {
      const tk = `<${TS_T}TK-${z(k, 5)}>`;
      const rev = k % 3 === 0 ? v : 0;
      const desc = `h2. Summary\nRail ${k} hangs after resume (rev ${rev}).\n\nh3. Steps\n# Suspend\n# Resume\n* see [log|https://example.org/log/${k}]\n`
        + "{code}\nwhile (!ready) {}\n{code}\n" + range(8).map((i) => `Note ${i}: rail held high for ${i * 10} ms`).join("\n");
      out.push(`${tk} ${T} <https://example.org/lifecycle/JiraIssue> .`, `${tk} ${GV_LBL} ${lit(`TK-${z(k, 5)} rail issue ${k}`)} .`,
        `${tk} <https://example.org/lifecycle/description> ${lit(desc)} .`, `${tk} ${j("status")} ${lit(["Open", "In Progress", "Closed"][(k + rev) % 3])} .`,
        `${tk} ${j("assignee")} ${people[k % 200]} .`);
      const nc = k % 50 === 0 ? 20 : 3 + (k % 4);
      for (let c = 0; c < nc; c++) {
        const cm = `<${TS_T}TK-${z(k, 5)}/c${z(c, 2)}>`;
        out.push(`${tk} ${j("hasComment")} ${cm} .`, `${cm} ${T} ${j("Comment")} .`, `${cm} ${j("body")} ${lit(`Comment ${c} on ${k}: checked rail.\nSecond line`)} .`,
          `${cm} ${j("author")} ${people[(k + c) % 200]} .`, `${cm} ${j("created")} ${lit(`2026-01-${z(1 + (c % 28), 2)}T${z(c % 24, 2)}:00:00Z`)} .`);
      }
    }
    return out;
  }
  const files = {};
  for (const v of range(3)) {
    files[v] = path.join(d, `tickets-v${v}.nt`);
    write(files[v], tickets(v).join("\n") + "\n");
  }
  return files;
}

const TS_SQL = `
insert into cs (title, action, author, base_version, status, subjects, graphs, edits, required, created, updated, applied_version)
select 'Jira sync ' || i, 'sparqlUpdate', 'dev-jira', 1, case when i %% 500 = 0 then 'proposed' else 'applied' end,
       array['https://example.org/fw/moda/tk/TK-' || lpad(((i * 7) %% %(n)s)::text, 5, '0'), 'https://example.org/fw/moda/tk/TK-' || lpad(((i * 13) %% %(n)s)::text, 5, '0')],
       '{feature/moda}', '[]', case when i %% 500 = 0 then '[{"group": "moda-fw-owners", "quorum": 1}]'::jsonb else '[]'::jsonb end,
       now() - make_interval(secs => i), now() - make_interval(secs => i), null
from generate_series(1, %(ncs)s) i;
insert into cs (title, action, author, base_version, status, subjects, graphs, edits, created, updated, applied_version)
select 'Jira import ' || i, 'importRdf', 'dev-jira', 1, 'applied', (select array_agg(lex) from term where kind = 1 and starts_with(lex, 'https://example.org/fw/moda/tk/')),
       '{feature/moda}', (select jsonb_agg(jsonb_build_array(1, 'g', 's' || k, 'p', 'o' || k)) from generate_series(1, 20000) k), now() - make_interval(days => i), now() - make_interval(days => i), 1
from generate_series(1, 6) i;
insert into cs (title, action, author, base_version, status, subjects, graphs, edits, adds, required, created, updated)
select 'Jira import pending', 'importRdf', 'dev-jira', 3, 'approved', (select array_agg(lex) from term where kind = 1 and starts_with(lex, 'https://example.org/fw/moda/tk/')),
       '{feature/moda}', (select jsonb_agg(jsonb_build_array(1, '<https://example.org/fw/graph/feature/moda>', '<https://example.org/fw/moda/tk/TK-' || lpad((k %% %(n)s)::text, 5, '0') || '>',
       '<https://example.org/lifecycle/description>', '"Rail ' || k || ' hangs after resume. ' || repeat(md5(k::text), 12) || '"')) from generate_series(1, 300000) k),
       300000, '[{"group": "moda-fw-owners", "quorum": 1}]', now(), now();
insert into comment (target, person, body, at)
select 'https://example.org/fw/moda/tk/TK-' || lpad((i %% %(n)s)::text, 5, '0'), 'dev-admin', 'Discussion ' || i, now() - make_interval(secs => i)
from generate_series(1, %(ncm)s) i;
analyze
`;

class TermScale {
  constructor(db, port) {
    this.db = db;
    this.port = free_port(port);
    this.base = `http://127.0.0.1:${this.port}`;
    this.dir = path.join(SHOTS, "ts");
    this.env = { ...process.env, QUADRA_PG_URL: db, QUADRA_CONFIG: path.join(ROOT, FIXTURE_CONFIG), QUADRA_SLOW_MS: "200" };
    this.proc = null;
  }

  async cli(...args) {
    return await run(cli_cmd("--schema", "pilot_ts", ...args), { cwd: ROOT, env: this.env });
  }

  async start() {
    const stamp = sha256(ts_data.toString() + TS_SQL + String(TS_N), 16);
    let seeded = false;
    const have = async () => {
      try {
        return await with_db(this.db, { autocommit: true }, async (c) => {
          const r = await c.one("select val from pilot_ts.meta where key = 'ts_stamp'");
          return truthy(r) ? r[0] : r;
        });
      } catch {
        return null;
      }
    };
    if ((await have()) !== stamp) {
      const files = ts_data(this.dir, TS_N);
      let r = await this.cli("init", "--reset");
      check(r.returncode === 0, `terms scale: init ${r.stderr.slice(-300)}`);
      for (const v of range(3)) {
        r = await this.cli("load", files[v], "--graph", "feature/moda", "--replace");
        check(r.returncode === 0 && r.stdout.includes('"applied": true'), `terms scale: load v${v} ${r.stdout.slice(-200)} ${r.stderr.slice(-300)}`);
      }
      const extra = async () => {
        await with_db(this.db, { autocommit: true }, async (c) => {
          await c.execute("set search_path = pilot_ts, public");
          for (const stmt of TS_SQL.split(";")) {
            if (stmt.trim()) await c.execute(stmt, { n: TS_N, ncs: 60000, ncm: 60000 });
          }
          await c.execute("insert into meta values ('ts_stamp', %s) on conflict (key) do update set val = excluded.val", [stamp]);
        });
      };
      await extra();
      seeded = true;
    }
    this.proc = popen(cli_cmd("--schema", "pilot_ts", "serve", "--port", String(this.port)), { cwd: ROOT, env: this.env, log: path.join(SHOTS, "server-ts.log") });
    if (!(await wait_http(this.base + "/api/login/fixtures", this.proc, 2400, path.join(SHOTS, "server-ts.log")))) {
      throw new Error("terms scale server did not start " + read(path.join(SHOTS, "server-ts.log")).slice(-500));
    }
    return seeded;
  }

  async close() {
    if (this.proc) {
      this.proc.terminate();
      try {
        await this.proc.wait(5);
      } catch {
        this.proc.kill();
      }
    }
  }
}

async function terms_scale(browser, db, port) {
  const S = new TermScale(db, port);
  try {
    const t0 = mono();
    const seeded = await S.start();
    MODE.ts_seeded = seeded;
    console.log(`  terms scale: setup ${(mono() - t0).toFixed(1)}s${seeded ? " (seeded)" : ""}, server ${S.base}`);
    const c = new Http({ base_url: S.base, headers: { Authorization: "Bearer dev-admin" }, timeout: 60 });
    try {
      const sess = await j(await c.get("/api/session"));
      const k = truthy(sess?.counts) ? sess.counts : {};
      check(k.changesets === 10000 && k.changesets_capped === true && k.needs_me_capped === false, `terms scale: session counts are capped ${pyrepr(k)}`);
    } finally {
      c.aclose();
    }
    const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 } });
    ctx.setDefaultTimeout(30000);
    await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: S.base }]);
    const pg = await ctx.newPage();
    const errs = [], live = new Map(), reqs = [];
    pg.on("pageerror", (e) => errs.push(e.message));
    pg.on("request", (r) => {
      if (r.url().includes("/api/")) live.set(r, mono());
    });
    const done = (r) => {
      if (live.has(r)) {
        const u = r.url();
        const t1 = live.get(r);
        live.delete(r);
        reqs.push([u.split("/api/")[1].split("?")[0] + (u.includes("tab=") ? "?" + u.split("tab=")[1].split("&")[0] : ""), (mono() - t1) * 1000]);
      }
    };
    pg.on("requestfinished", done);
    pg.on("requestfailed", done);
    const T = TS_T + "TK-00050";
    const t = mono();
    await pg.goto(S.base + "/term?tab=facts&iri=" + quote(T, ""));
    await wait_ready(pg, "term", -1);
    const page_s = mono() - t;
    console.log(`  terms scale: term page ${(page_s * 1000).toFixed(0)} ms`);
    check(page_s <= TS_PAGE_S, `terms scale: term page under ${TS_PAGE_S.toFixed(1)}s (${page_s.toFixed(2)}s)`);
    check((await pg.locator("table[data-list=facts] tbody tr").count()) >= 2 && (await pg.locator(".cs-card").count()) === 1, "terms scale: facts and open change set card shown");
    check((await pg.locator(".tsec[data-sec=comments] .tcm").count()) === 20 && (await pg.locator(".tsec[data-sec=text] .titem").count()) === 1, "terms scale: text and 20 comments shown");
    for (const tab of ["links", "history", "changesets", "comments", "facts"]) {
      const s = await seq(pg);
      await pg.click(`.tabs [data-tab=${tab}]`);
      await wait_ready(pg, "term", s);
    }
    for (const [p_, ms] of sorted(reqs, (x) => -x[1]).slice(0, 6)) console.log(`  terms scale: ${p_} ${ms.toFixed(0)} ms`);
    const slow = reqs.filter(([p_, ms]) => ms > TS_REQ_MS).map(([p_, ms]) => [p_, Math.round(ms)]);
    check(truthy(reqs) && !truthy(slow), `terms scale: every term page request under ${TS_REQ_MS.toFixed(0)} ms ${pyrepr(slow.slice(0, 6))}`);
    const log = read(path.join(SHOTS, "server-ts.log"));
    const bad = splitlines(log).filter((l) => l.includes("slow sql") && l.includes("from cs")).map((l) => l.slice(0, 160));
    check(!truthy(bad), `terms scale: no slow change set reads ${pyrepr(bad.slice(0, 2))}`);
    check(!truthy(errs), `terms scale: no page errors ${pyrepr(errs.slice(0, 2))}`);
    await ctx.close();
  } finally {
    await S.close();
  }
}

const VEC = "https://example.org/vec/";
const VOCAB = ["power", "rail", "suspend", "fan", "noise", "thermal", "boot", "hang", "display", "flicker", "audio", "crackle", "usb", "drop", "memory", "leak"];
const TOPICS = [["power", "rail"], ["fan", "noise"], ["thermal", "boot"], ["display", "flicker"], ["audio", "crackle"], ["usb", "drop"], ["memory", "leak"], ["boot", "hang"]];
const EXT_MODEL = "pilot-circle-16";
const QV = "PREFIX quadra: <urn:quadra:>\n";

function word_vec(text) {
  const v = new Array(16).fill(0.0);
  for (const m of text.toLowerCase().matchAll(/[a-z]+/g)) {
    const w = m[0];
    if (VOCAB.includes(w)) v[VOCAB.indexOf(w)] += 1.0;
  }
  v[Number(BigInt("0x" + md5(text)) % 16n)] += 0.05;
  const n = sum(v.map((x) => x * x)) ** 0.5;
  return v.map((x) => x / n);
}

function circle_vec(i, n = 400) {
  const a = (2 * Math.PI * i) / n;
  return [Math.cos(a), Math.sin(a), ...new Array(14).fill(0.0)];
}

async function start_embedder(port) {
  const srv = http.createServer((req, res) => {
    srv.hits++;
    const chunks = [];
    req.on("data", (c) => chunks.push(c));
    req.on("end", () => {
      const b = JSON.parse(Buffer.concat(chunks).toString("utf8"));
      const inp = Array.isArray(b.input) ? b.input : [b.input];
      if (inp.length > 1) srv.docs += inp.length;
      const out = Buffer.from(JSON.stringify({ data: inp.map((t, i) => ({ index: i, embedding: word_vec(t) })), model: b.model ?? null }));
      const send = () => {
        res.writeHead(200, { "Content-Type": "application/json", "Content-Length": String(out.length) });
        res.end(out);
      };
      if (inp.length > 1 && srv.slow) setTimeout(send, srv.slow);
      else send();
    });
  });
  srv.hits = 0;
  srv.docs = 0;
  srv.slow = 0;
  srv.shutdown = () => {
    srv.close();
    srv.closeAllConnections?.();
  };
  await new Promise((r) => srv.listen(port, "127.0.0.1", r));
  return srv;
}

function vec_data(d) {
  makedirs(d);
  const z2 = (x) => String(x).padStart(2, "0");
  let lines = ["@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .", `@prefix t: <${VEC}ticket/> .`];
  for (const i of range(300)) {
    const [w1, w2] = TOPICS[i % 8];
    const extra = VOCAB[(i * 7) % 16];
    lines.push(`t:T-${i} a t:Ticket ; rdfs:label "Ticket ${i} ${w1} ${w2} ${extra}" ; t:opened "2026-${z2(1 + (i % 12))}-01" .`);
  }
  const files = { "tickets.ttl": lines.join("\n") + "\n" };
  lines = ["@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .", `@prefix sc: <${VEC}sealed/> .`];
  for (const i of range(80)) lines.push(`sc:S-${i} a sc:Sealed ; rdfs:label "power rail suspend" .`);
  files["sealed.ttl"] = lines.join("\n") + "\n";
  lines = ["@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .", `@prefix ch: <${VEC}chunk/> .`];
  for (const i of range(400)) lines.push(`ch:C-${i} a ch:Chunk ; rdfs:label "Chunk ${i}" .`);
  files["chunks.ttl"] = lines.join("\n") + "\n";
  let rows = range(400).map((i) => ({ node: `${VEC}chunk/C-${i}`, hash: `h${i}`, vector: circle_vec(i) }));
  rows = rows.concat(range(5).map((i) => ({ node: `${VEC}loose/L-${i}`, hash: `l${i}`, vector: circle_vec(i) })));
  files["circle.jsonl"] = rows.map((r) => JSON.stringify(r) + "\n").join("");
  for (const [n, t] of Object.entries(files)) write(path.join(d, n), t);
}

class Vec {
  constructor(db, port) {
    this.db = db;
    this.port = free_port(port);
    this.eport = free_port(this.port + 1);
    this.base = `http://127.0.0.1:${this.port}`;
    this.dir = path.join(SHOTS, "vec");
    this.env = { ...process.env, QUADRA_PG_URL: db, QUADRA_SCHEMA: "pilot_vec", QUADRA_CONFIG: path.join(ROOT, "pilot/fixture/vectors.yaml"),
      PILOT_EMBED_URL: `http://127.0.0.1:${this.eport}/v1` };
    this.proc = this.emb = null;
  }

  async cli(...args) {
    return await run(cli_cmd("--schema", "pilot_vec", ...args), { cwd: ROOT, env: this.env });
  }

  async start() {
    vec_data(this.dir);
    this.emb = await start_embedder(this.eport);
    let r = await this.cli("init", "--reset");
    check(r.returncode === 0, `vec: init scratch schema ${r.stderr.slice(-300)}`);
    this.proc = popen(cli_cmd("--schema", "pilot_vec", "serve", "--port", String(this.port)), { cwd: ROOT, env: this.env, log: path.join(SHOTS, "server-vec.log") });
    if (!(await wait_http(this.base + "/api/login/fixtures", this.proc))) {
      throw new Error("vec server did not start " + read(path.join(SHOTS, "server-vec.log")).slice(-500));
    }
    this.A = new Api(this.base);
    this.lead = this.A.as_("dev-vec-lead");
    this.reader = this.A.as_("dev-vec-reader");
    for (const [g, f] of [["tickets", "tickets.ttl"], ["sealed", "sealed.ttl"], ["chunks", "chunks.ttl"]]) {
      const data = fs.readFileSync(path.join(this.dir, f));
      r = await this.lead.post(`/api/load?graph=${g}`, { content: data, headers: { "Content-Type": "text/turtle" } });
      check(r.status_code === 201, `vec: load ${f} ${r.status_code} ${r.text.slice(0, 200)}`);
    }
    r = await this.lead.post("/api/admin/embed");
    const e = await j(r);
    check(r.status_code === 200 && (e.terms ?? 0) >= 780 && !truthy(e.error), `vec: index embeddings ${r.status_code} ${pyrepr(e).slice(0, 200)}`);
  }

  async close() {
    if (this.A) await this.A.close();
    if (this.proc) {
      this.proc.terminate();
      try {
        await this.proc.wait(5);
      } catch {
        this.proc.kill();
      }
    }
    if (this.emb) this.emb.shutdown();
  }

  async sel(c, q, stream = false) {
    const hq = { "Content-Type": "application/sparql-query", Accept: stream ? "application/sparql-results+json" : "application/json" };
    if (stream) {
      const r = await c.post("/sparql", { content: QV + q, headers: hq });
      return r.status_code === 200 ? r.json().results.bindings.map((b) => Object.fromEntries(Object.entries(b).map(([k, v]) => [k, v.value]))) : { error: r.text.slice(0, 300) };
    }
    const r = await c.post("/api/query", { json: { query: QV + q, size: 1000 } });
    const b = await j(r);
    if (r.status_code !== 200) return { error: pyrepr(b).slice(0, 300) };
    const isd = (x) => x !== null && typeof x === "object" && !Array.isArray(x);
    return b.rows.map((row) => Object.fromEntries(zip(b.vars, row).map(([v, x]) => [v, isd(x) ? ("value" in x ? x.value : (x.iri ?? null)) : x])));
  }

  async explain(c, q) {
    const r = await c.post("/api/query/explain", { json: { query: QV + q } });
    return await j(r);
  }

  async db1(sql, args = []) {
    return await with_db(this.db, { autocommit: true }, (d) => d.one(sql, args));
  }
}

function tail(x) {
  return py_str_vec(x).split("/").at(-1);
}

async function g_hnsw(V) {
  const q = 'SELECT ?t ?s WHERE { ?t quadra:knn ("power rail suspend" 10) . BIND(quadra:similar(?t, "power rail suspend") AS ?s) } ORDER BY DESC(?s)';
  let rows = await V.sel(V.reader, q, true);
  const ok = Array.isArray(rows);
  const ids = ok ? rows.map((r) => tail(r.t)) : [];
  check(ok && ids.length === 10 && ids.every((i) => i.startsWith("T-")) && ids.every((i) => parseInt(i.slice(2), 10) % 8 === 0),
    `hnsw: knn returns the 10 nearest power-rail tickets the reader may see past 80 nearer sealed nodes ${pyrepr(ids)} ${!ok ? pyrepr(rows) : ""}`);
  const sc = ok ? rows.map((r) => parseFloat(r.s)) : [];
  check(eq(sc, sorted(sc, undefined, true)) && truthy(sc) && 0.5 < sc[0] && sc[0] <= 1.0001, `hnsw: similar() scores the candidates in order ${pyrepr(sc.slice(0, 4))}`);
  let ex = await V.explain(V.reader, q);
  let plan = (ex.plan ?? []).join("\n");
  check(plan.includes("Index Scan using node_vec_hnsw_") && plan.includes("Order By"), `hnsw: the plan ranks through the HNSW index ${plan.slice(0, 600)} ${pyrepr(ex).slice(0, 300)}`);
  rows = await V.sel(V.lead, q, true);
  const lid = Array.isArray(rows) ? rows.map((r) => tail(r.t)) : rows;
  check(Array.isArray(lid) && lid.length === 10 && lid.every((i) => i.startsWith("S-")), `hnsw: the lead, who may read sealed nodes, gets them first ${pyrepr(lid)}`);
  const qx = 'SELECT ?t ?s WHERE { ?t quadra:knn ("power rail suspend" 10 "exact") . BIND(quadra:similar(?t, "power rail suspend") AS ?s) } ORDER BY DESC(?s)';
  ex = await V.explain(V.reader, qx);
  plan = (ex.plan ?? []).join("\n");
  check(!plan.includes("node_vec_hnsw_") && plan.includes("Sort"), `hnsw: "exact" sorts by true distance without the index ${pyrepr(splitlines(plan).filter((x) => x.includes("hnsw") || x.includes("Sort") || x.includes("One-Time")))}`);
  const rx = await V.sel(V.reader, qx);
  const xs = Array.isArray(rx) ? rx.map((r) => parseFloat(r.s)) : [];
  const xid = Array.isArray(rx) ? rx.map((r) => tail(r.t)) : rx;
  check(xs.length === 10 && sc.length === 10 && zip(sorted(sc, undefined, true), xs).every(([a, b]) => Math.abs(a - b) <= 0.02),
    `hnsw: index search returns near-exact results on the small set ${pyrepr(xid)} ${pyrepr(xs)} ${pyrepr(ids)} ${pyrepr(sc)}`);
  rows = await V.sel(V.reader, `SELECT ?t WHERE { ?t quadra:knn (<${VEC}ticket/T-3> 3) }`);
  const nid = Array.isArray(rows) ? rows.map((r) => tail(r.t)) : rows;
  check(Array.isArray(nid) && nid.length === 3 && nid.includes("T-3"), `hnsw: knn from a node finds the node and its neighbours ${pyrepr(nid)}`);
  const qv = (await V.db1("select v.vec::text from pilot_vec.node_vec v join pilot_vec.term t on t.id = v.term where t.lex = %s and v.model = 'pilot-words-16'", [`${VEC}ticket/T-3`]))[0];
  const vq = (x) => `SELECT ?t ?s WHERE { ?t quadra:knn (${x} 3) BIND(quadra:similar(?t, ${x}) AS ?s) } ORDER BY DESC(?s)`;
  const byv = await V.sel(V.reader, vq(JSON.stringify(qv)));
  const byn = await V.sel(V.reader, vq(`<${VEC}ticket/T-3>`));
  check(Array.isArray(byv) && byv.length === 3 && eq(byv.map((r) => r.t), Array.isArray(byn) ? byn.map((r) => r.t) : byn)
    && zip(byv, byn).every(([a, b]) => Math.abs(parseFloat(a.s) - parseFloat(b.s)) < 1e-6), `hnsw: knn and similar() take a query vector and match the node it came from ${pyrepr(byv)} ${pyrepr(byn)}`);
  const bad = await V.reader.post("/api/query", { json: { query: QV + 'SELECT ?t WHERE { ?t quadra:knn ("[0.5, 0.25, 1]" 3) }' } });
  const nan = await V.reader.post("/api/query", { json: { query: QV + 'SELECT ?t WHERE { ?t quadra:knn ("[0.5, \\"x\\"]" 3) }' } });
  check(bad.status_code === 400 && bad.text.includes("query vector has 3 numbers; model pilot-words-16 takes 16") && nan.status_code === 400 && nan.text.includes("JSON array of numbers"),
    `hnsw: a query vector of the wrong size or with non-numbers is a query error ${bad.status_code} ${bad.text.slice(0, 200)} ${nan.status_code} ${nan.text.slice(0, 200)}`);
  const base = 'SELECT ?t ?d WHERE { ?t quadra:knn ("fan noise" 5) . ?t <https://example.org/vec/ticket/opened> ?d %s }';
  const allr = await V.sel(V.reader, base.replace("%s", () => ""));
  rows = await V.sel(V.reader, base.replace("%s", () => 'FILTER(?d >= "2026-06-01")'));
  const want = Array.isArray(allr) ? sorted(allr.filter((r) => r.d >= "2026-06-01").map((r) => tail(r.t))) : allr;
  const fid = Array.isArray(rows) ? sorted(rows.map((r) => tail(r.t))) : rows;
  check(Array.isArray(allr) && allr.length === 5 && allr.every((r) => parseInt(tail(r.t).slice(2), 10) % 8 === 1) && eq(fid, want),
    `hnsw: knn candidates join later patterns and filters ${pyrepr(fid)} ${pyrepr(want)}`);
  const r = await V.reader.post("/api/query", { json: { query: QV + 'SELECT ?t WHERE { ?t quadra:knn ("x" "bogus") }' } });
  check(r.status_code === 400 && r.text.includes("vector search options"), `hnsw: a bad option is a query error ${r.status_code} ${r.text.slice(0, 200)}`);
}

async function g_readonly(V) {
  let r = await V.lead.get("/api/admin/engines");
  const w = await j(r);
  const rd = truthy(w.reader) ? w.reader : {}, st = truthy(w.stream) ? w.stream : {};
  check(r.status_code === 200 && w.role === "pilot_vec_reader" && rd.user === "pilot_vec_reader" && truthy(rd.read_only) && truthy(rd.engine_read_only)
    && st.user === "pilot_vec_reader" && truthy(st.read_only) && truthy(st.ro) && (truthy(w.writer) ? w.writer : {}).user !== "pilot_vec_reader",
  `readonly: query engines and the stream pool run as the read-only role in read-only transactions ${pyrepr(w)}`);
  r = await V.reader.get("/api/admin/engines");
  check(r.status_code === 403, `readonly: engine identities are board-only ${r.status_code}`);
  const before = await V.db1("select (select count(*) from pilot_vec.term), (select count(*) from pilot_vec.node_vec), to_regclass('pilot_vec.text_vec') is null");
  const agg = 'SELECT ?w (COUNT(?t) AS ?n) (CONCAT("topic-", ?w) AS ?k) WHERE { ?t a <https://example.org/vec/ticket/Ticket> ; <http://www.w3.org/2000/01/rdf-schema#label> ?l BIND(REPLACE(?l, "^Ticket [0-9]+ ([a-z]+).*$", "$1") AS ?w) } GROUP BY ?w ORDER BY ?w';
  const a1 = await V.sel(V.reader, agg);
  const a2 = await V.sel(V.reader, agg, true);
  const ok = Array.isArray(a1) && Array.isArray(a2);
  check(ok && a1.length === 8 && sum(a1.map((x) => parseInt(x.n, 10))) === 300 && eq(a1.map((x) => x.k), a2.map((x) => x.k)) && a1[0].k.startsWith("topic-"),
    `readonly: computed values (COUNT, CONCAT, BIND) answer through the paged and streamed paths ${pyrepr(a1).slice(0, 200)} ${pyrepr(a2).slice(0, 200)}`);
  r = await V.reader.post("/sparql", { content: 'SELECT ?x WHERE { BIND("zz-not-yet-a-term" AS ?x) }', headers: { "Content-Type": "application/sparql-query", Accept: "text/csv" } });
  check(r.status_code === 200 && r.text.includes("zz-not-yet-a-term"), `readonly: a streamed constant that is not a stored term decodes on the stream connection ${r.status_code} ${r.text.slice(0, 200)}`);
  await V.sel(V.reader, 'SELECT ?t ?s WHERE { ?t quadra:knn ("usb drop memory" 5) BIND(quadra:similar(?t, "a brand new text") AS ?s) }');
  const after = await V.db1("select (select count(*) from pilot_vec.term), (select count(*) from pilot_vec.node_vec), to_regclass('pilot_vec.text_vec') is null");
  check(eq(before, after) && truthy(after[2]), `readonly: queries with computed values and text similarity write nothing ${pyrepr(before)} ${pyrepr(after)}`);
  const errs = [];
  for (const sql of ["insert into pilot_vec.cs (title) values ('x')", "delete from pilot_vec.node_vec", "create table pilot_vec.zz (a int)", "insert into pilot_vec.term (id, kind, lex, h) values (-5, 1, 'x', 'x')"]) {
    try {
      await with_db(V.db, { options: "-c role=pilot_vec_reader", autocommit: true }, (d) => d.execute(sql));
      errs.push("allowed");
    } catch (e) {
      errs.push(e.code === "42501" ? "InsufficientPrivilege" : e.code || e.name);
    }
  }
  check(errs.every((e) => e === "InsufficientPrivilege"), `readonly: the reader role cannot write the dataset ${pyrepr(errs)}`);
  r = await V.reader.post("/api/query", { json: { query: "SELECT (COUNT(*) AS ?n) WHERE { ?s ?p ?o }" } });
  check(r.status_code === 200, `readonly: MCP and UI queries (/api/query) answer on the read-only engines ${r.status_code} ${r.text.slice(0, 200)}`);
}

async function g_extvec(V) {
  const hold = await pg_connect(V.db, {});
  await hold.execute("set transaction isolation level repeatable read");
  await hold.execute("select txid_current()");
  try {
    await g_extvec1(V);
  } finally {
    await hold.rollback();
    await hold.close();
  }
}

async function g_extvec1(V) {
  const L = V.A.as_("dev-vec-loader");
  const body = fs.readFileSync(path.join(V.dir, "circle.jsonl"));
  const hd = { "Content-Type": "application/x-ndjson" };
  let r = await L.post(`/api/vectors?model=${EXT_MODEL}`, { content: body, headers: hd });
  const a = await j(r);
  check(r.status_code === 201 && a.received === 405 && a.inserted === 405 && a.rejected === 0, `extvec: 405 vectors load for any node ${r.status_code} ${pyrepr(a).slice(0, 300)}`);
  r = await L.post(`/api/vectors?model=${EXT_MODEL}`, { content: body, headers: hd });
  const b = await j(r);
  check(b.unchanged === 405 && b.inserted === 0 && b.updated === 0, `extvec: reloading the same hashes changes nothing ${pyrepr(b).slice(0, 200)}`);
  let rows = range(10).map((i) => ({ node: `${VEC}chunk/C-${i}`, hash: `h${i}-v2`, vector: circle_vec(i) }));
  rows = rows.concat([{ node: `${VEC}chunk/C-x`, hash: "x", vector: [1, 2] }, { node: `${VEC}chunk/C-y`, vector: circle_vec(1) }, { node: "not an iri", hash: "z", vector: circle_vec(1) }]);
  r = await L.post(`/api/vectors?model=${EXT_MODEL}`, { content: rows.map((x) => JSON.stringify(x) + "\n").join("") + "{broken\n", headers: hd });
  const c = await j(r);
  check(r.status_code === 207 && c.updated === 10 && c.rejected === 4 && (c.errors ?? []).length === 4, `extvec: changed hashes update and bad rows are reported ${r.status_code} ${pyrepr(c).slice(0, 400)}`);
  const im = await j(await V.reader.get("/api/imports?kind=vectors"));
  const it = new Map((im.items ?? []).map((x) => [x.id, x]));
  const ia = it.has(a.import) ? it.get(a.import) : {}, ib = it.has(b.import) ? it.get(b.import) : {}, ic = it.has(c.import) ? it.get(c.import) : {};
  check(im.total === 3 && ia.inserted === 405 && ia.author === "chunk-loader" && ib.unchanged === 405 && ic.updated === 10
    && ic.rejected === 4 && ia.model === EXT_MODEL, `extvec: each vector load is one import entry with its counts ${pyrepr(im).slice(0, 400)}`);
  let p1 = await j(await V.reader.get(`/api/imports/rows?id=${py_str_vec(a.import)}&size=300`));
  let p2 = await j(await V.reader.get(`/api/imports/rows?id=${py_str_vec(a.import)}&size=300&after=${py_str_vec(p1.next)}`));
  const p3 = await j(await V.reader.get(`/api/imports/rows?id=${py_str_vec(c.import)}`));
  check((p1.items ?? []).length + (p2.items ?? []).length === 395 && p2.next == null && (p3.items ?? []).length === 10
    && (p3.items ?? []).every((x) => (x.hash ?? "").endsWith("-v2")), `extvec: an import's rows list from node_vec, rows later rewritten belong to the newer import ${(p1.items ?? []).length} ${(p2.items ?? []).length} ${(p3.items ?? []).length}`);
  const q = `SELECT ?c ?s WHERE { ?c quadra:knn (<${VEC}chunk/C-100> 3 "model=${EXT_MODEL}") BIND(quadra:similar(?c, <${VEC}chunk/C-100>, "model=${EXT_MODEL}") AS ?s) } ORDER BY DESC(?s)`;
  let got = await V.sel(V.reader, q);
  let ids = Array.isArray(got) ? got.map((x) => tail(x.c)) : got;
  check(Array.isArray(ids) && eq(ids.slice(0, 1), ["C-100"]) && eq(new Set(ids), new Set(["C-99", "C-100", "C-101"])), `extvec: knn over loaded vectors finds the neighbours of a node ${pyrepr(ids)}`);
  const ex = await V.explain(V.reader, q);
  check((ex.plan ?? []).some((x) => x.includes("node_vec_hnsw_")), `extvec: the loaded model has its own HNSW index ${pyrepr(ex.plan)} ${pyrepr(ex.sql)}`);
  got = await V.sel(V.lead, `SELECT ?c WHERE { ?c quadra:knn (<${VEC}loose/L-2> 400 "model=${EXT_MODEL}") }`);
  ids = Array.isArray(got) ? got.map((x) => tail(x.c)) : got;
  check(Array.isArray(ids) && ids.length === 400 && !ids.some((i) => i.startsWith("L-")), `extvec: vectors of nodes outside any readable graph never come back ${Array.isArray(ids) ? ids.length : pyrepr(ids)}`);
  write(path.join(V.dir, "own.jsonl"), JSON.stringify({ node: `${VEC}ticket/T-5`, hash: "own", vector: circle_vec(0) }) + "\n");
  r = await V.cli("vectors", "load", path.join(V.dir, "own.jsonl"), "--model", "pilot-words-16");
  const o = r.stdout.trim() ? JSON.parse(splitlines(r.stdout.trim()).at(-1)) : {};
  check(r.returncode === 0 && (o.inserted ?? 0) + (o.updated ?? 0) === 1, `extvec: CLI vectors load ${r.returncode} ${r.stdout.slice(-200)} ${r.stderr.slice(-200)}`);
  await V.lead.post("/api/admin/embed");
  const n_ext = (await V.db1("select count(*) from pilot_vec.node_vec where model = %s", [EXT_MODEL]))[0];
  const own = await V.db1("select v.h, v.src from pilot_vec.node_vec v join pilot_vec.term t on t.id = v.term where t.lex = %s and v.model = 'pilot-words-16'", [`${VEC}ticket/T-5`]);
  check(n_ext === 405 && eq(own, ["own", 1]), `extvec: index embedding keeps loaded vectors of other models and of its own model ${n_ext} ${pyrepr(own)}`);
  const m = await j(await V.reader.get("/api/vectors"));
  const mm = Object.fromEntries((m.models ?? []).map((x) => [x.model, x]));
  check((mm[EXT_MODEL] ?? {}).loaded === 405 && m.default === "pilot-words-16" && m.dim === 16, `extvec: models list counts ${pyrepr(m).slice(0, 300)}`);
  p1 = await j(await V.reader.get(`/api/vectors?model=${EXT_MODEL}&size=300`));
  p2 = await j(await V.reader.get(`/api/vectors?model=${EXT_MODEL}&size=300&after=${quote(truthy(p1.next) ? p1.next : "")}`));
  const hs = Object.fromEntries((p1.items ?? []).concat(p2.items ?? []).map((x) => [x.node, x.hash]));
  check(Object.keys(hs).length === 405 && hs[`${VEC}chunk/C-3`] === "h3-v2" && p2.next == null, `extvec: node hashes page so clients load only what changed ${Object.keys(hs).length}`);
  r = await V.reader.post(`/api/vectors?model=${EXT_MODEL}`, { content: body, headers: hd });
  check(r.status_code === 403, `extvec: only the board or the vectors permission loads ${r.status_code}`);
  r = await L.request("DELETE", `/api/vectors?model=${EXT_MODEL}`, { json: { nodes: [`${VEC}loose/L-0`] } });
  let d = await j(r);
  check(d.deleted === 1, `extvec: delete by node ${pyrepr(d)}`);
  r = await L.request("DELETE", `/api/vectors?model=${EXT_MODEL}`, { json: {} });
  d = await j(r);
  check(d.deleted === 404, `extvec: delete a model's loaded vectors ${pyrepr(d)}`);
  const left = await model_index(V, EXT_MODEL);
  check(eq(left, [0, 0]), `extvec: deleting a model's last vectors drops its HNSW index and model entry ${pyrepr(left)}`);
}

async function model_index(V, model) {
  return await V.db1("select (select count(*) from pg_indexes where schemaname = 'pilot_vec' and tablename = 'node_vec' and indexdef like '%hnsw%' and indexdef like %s)::int, (select count(*) from pilot_vec.vec_model where model = %s)::int",
    [`%'${model}'%`, model]);
}

async function g_halfvec(V) {
  const q = 'SELECT ?t ?s WHERE { ?t quadra:knn ("power rail suspend" 10) . BIND(quadra:similar(?t, "power rail suspend") AS ?s) } ORDER BY DESC(?s)';
  const st = async (tb = "node_vec") => await V.db1(`select format_type(atttypid, atttypmod), (select string_agg(indexdef, ' | ') from pg_indexes where schemaname = 'pilot_vec' and tablename = '${tb}' and indexdef like '%hnsw%') from pg_attribute where attrelid = 'pilot_vec.${tb}'::regclass and attname = 'vec'`);
  let [ty, ixs] = await st();
  check(ty.endsWith("halfvec(16)") && ixs.includes("halfvec_cosine_ops") && !ixs.includes("vector_cosine_ops"), `halfvec: vectors and their HNSW indexes are stored as halfvec ${ty} ${ixs}`);
  const ld = await V.lead.post("/api/load?graph=docs", { content: ch_doc("H-1", "Half one", [CH_FILL, "Thermal memory spike at noon.", CH_FILL]), headers: { "Content-Type": "text/turtle" } });
  check(ld.status_code === 201, `halfvec: load chunked doc ${ld.status_code} ${ld.text.slice(0, 200)}`);
  await j(await V.lead.post("/api/admin/embed?chunks=1"));
  const cq = `SELECT ?t ?s ?p WHERE { ?t quadra:knn ("thermal memory" 20) . FILTER(STRSTARTS(STR(?t), "${VEC}doc/")) BIND(quadra:similar(?t, "thermal memory") AS ?s) BIND(quadra:snippet(?t, "thermal memory") AS ?p) } ORDER BY DESC(?s)`;
  let [cty, cixs] = await st("chunk_vec");
  const cbefore = await V.sel(V.reader, cq);
  check(cty.endsWith("halfvec(16)") && (cixs ?? "").includes("halfvec_cosine_ops") && !cixs.includes("vector_cosine_ops") && Array.isArray(cbefore) && tail(cbefore[0]?.t ?? "") === "H-1" && (cbefore[0].p ?? "").includes("Thermal memory spike"),
    `halfvec: chunk vectors and their HNSW indexes are stored as halfvec and knn finds the passage ${cty} ${cixs} ${pyrepr(cbefore).slice(0, 300)}`);
  const before = await V.sel(V.reader, q);
  await with_db(V.db, { autocommit: true }, async (d) => {
    for (const [ix] of await d.all("select indexname from pg_indexes where schemaname = 'pilot_vec' and tablename = 'chunk_vec' and indexdef like '%hnsw%'")) await d.execute(`drop index pilot_vec.${ix}`);
    await d.execute("alter table pilot_vec.chunk_vec alter column vec type public.vector(16) using vec::public.vector(16)");
    await d.execute("create index chunk_vec_hnsw_legacy on pilot_vec.chunk_vec using hnsw (vec public.vector_cosine_ops) where model = 'pilot-words-16'");
    for (const [ix] of await d.all("select indexname from pg_indexes where schemaname = 'pilot_vec' and tablename = 'node_vec' and indexdef like '%hnsw%'")) await d.execute(`drop index pilot_vec.${ix}`);
    await d.execute("alter table pilot_vec.node_vec alter column vec type public.vector(16) using vec::public.vector(16)");
    await d.execute("create index node_vec_hnsw_legacy on pilot_vec.node_vec using hnsw (vec public.vector_cosine_ops) where model = 'pilot-words-16'");
    await d.execute("create index node_vec_hnsw_gone on pilot_vec.node_vec using hnsw (vec public.vector_cosine_ops) where model = 'pilot-gone-16'");
    await d.execute("insert into pilot_vec.vec_model (model, dim, idx) values ('pilot-gone-16', 16, 'node_vec_hnsw_gone')");
  });
  const t = mono();
  const r = await V.cli("vectors", "models");
  const mig = mono() - t;
  [ty, ixs] = await st();
  const gone = await model_index(V, "pilot-gone-16");
  check(r.returncode === 0 && ty.endsWith("halfvec(16)") && ixs.includes("halfvec_cosine_ops") && !ixs.includes("vector_cosine_ops") && !ixs.includes("legacy"),
    `halfvec: a restart migrates float vectors and their indexes to halfvec (${mig.toFixed(1)}s) ${r.stderr.slice(-200)} ${ty} ${ixs}`);
  [cty, cixs] = await st("chunk_vec");
  const cafter = await V.sel(V.reader, cq);
  check(cty.endsWith("halfvec(16)") && (cixs ?? "").includes("halfvec_cosine_ops") && !cixs.includes("vector_cosine_ops") && !cixs.includes("legacy") && eq(cafter, cbefore),
    `halfvec: a restart migrates float chunk vectors and their indexes to halfvec, and chunk knn, similar() and snippet() answer the same ${cty} ${cixs} ${pyrepr(cafter).slice(0, 300)}`);
  check(eq(gone, [0, 0]), `halfvec: a restart drops the HNSW index and entry of a model with no vectors ${pyrepr(gone)}`);
  const after = await V.sel(V.reader, q);
  const ex = await V.explain(V.reader, q);
  const sc = (x) => (Array.isArray(x) ? x.map((r) => r.s) : x);
  check(Array.isArray(before) && before.length === 10 && eq(sc(after), sc(before)) && (ex.plan ?? []).some((x) => x.includes("Index Scan using node_vec_hnsw_")),
    `halfvec: knn and similar() answer the same through the rebuilt index ${pyrepr(after).slice(0, 300)} ${pyrepr(before).slice(0, 300)}`);
  const big = await V.reader.post("/api/query", { json: { query: QV + `SELECT ?t WHERE { ?t quadra:knn ("[70000${", 0".repeat(15)}]" 3) }` } });
  check(big.status_code === 400 && big.text.includes("within -65504 and 65504"), `halfvec: a query vector beyond the halfvec range is a query error ${big.status_code} ${big.text.slice(0, 200)}`);
}

const NOVEC_MODEL = "pilot-sealed-16";

async function g_novec(V) {
  const L = V.A.as_("dev-vec-loader");
  const hd = { "Content-Type": "application/x-ndjson" };
  const load = async (rows) => await j(await L.post(`/api/vectors?model=${NOVEC_MODEL}`, { content: rows.map((x) => JSON.stringify(x) + "\n").join(""), headers: hd }));
  const a = await load(range(80).map((i) => ({ node: `${VEC}sealed/S-${i}`, hash: `s${i}`, vector: circle_vec(i * 5) })));
  check(a.inserted === 80, `novec: 80 vectors load for sealed nodes only ${pyrepr(a).slice(0, 200)}`);
  const want = `no readable graphs have vectors for model ${NOVEC_MODEL}`;
  const qs = {
    "knn text": `SELECT ?t WHERE { ?t quadra:knn ("power rail suspend" 10 "model=${NOVEC_MODEL}") }`,
    "knn node": `SELECT ?t WHERE { ?t quadra:knn (<${VEC}sealed/S-3> 10 "model=${NOVEC_MODEL}") }`,
    "similar()": `SELECT ?t ?s WHERE { ?t a <${VEC}ticket/Ticket> BIND(quadra:similar(?t, "power rail", "model=${NOVEC_MODEL}") AS ?s) } ORDER BY DESC(?s) LIMIT 5`,
  };
  const hq = { "Content-Type": "application/sparql-query", Accept: "application/sparql-results+json" };
  const routes = {
    "/api/query": (c, q) => c.post("/api/query", { json: { query: QV + q, size: 100 } }),
    "/api/query page": (c, q) => c.post("/api/query", { json: { query: QV + q, page: 1, size: 100 } }),
    "/sparql": (c, q) => c.post("/sparql", { content: QV + q, headers: hq }),
    "/api/query/explain": (c, q) => c.post("/api/query/explain", { json: { query: QV + q } }),
  };
  const bad = [], ms = [];
  const h0 = V.emb.hits;
  for (const [qn, q] of Object.entries(qs)) {
    for (const [rn, call] of Object.entries(routes)) {
      const t = mono();
      const r = await call(V.reader, q);
      ms.push((mono() - t) * 1000);
      if (r.status_code !== 403 || !r.text.includes(want)) bad.push([qn, rn, r.status_code, r.text.slice(0, 160)]);
    }
  }
  console.log(`  novec: reader without ${NOVEC_MODEL} vectors gets 403 in ${Math.min(...ms).toFixed(1)}-${Math.max(...ms).toFixed(1)} ms over ${ms.length} calls`);
  check(!bad.length, `novec: knn, node knn and similar() answer 403 "${want}" on /api/query, paged, /sparql and explain ${pyrepr(bad).slice(0, 600)}`);
  check(V.emb.hits === h0, `novec: the refused queries never call the embedder ${h0} -> ${V.emb.hits}`);
  check(Math.max(...ms) < 500, `novec: refusals answer fast ${pyrepr(ms.map((x) => Math.round(x)))}`);
  let got = await V.sel(V.lead, `SELECT ?t WHERE { ?t quadra:knn (<${VEC}sealed/S-3> 9 "model=${NOVEC_MODEL}") }`);
  let ids = Array.isArray(got) ? got.map((x) => tail(x.t)) : got;
  const ex = await V.sel(V.lead, `SELECT ?t WHERE { ?t quadra:knn (<${VEC}sealed/S-3> 9 "exact" "model=${NOVEC_MODEL}") }`);
  const exid = Array.isArray(ex) ? ex.map((x) => tail(x.t)) : ex;
  check(Array.isArray(ids) && ids.length === 9 && ids[0] === "S-3" && eq(new Set(ids), new Set(exid)), `novec: the lead who reads the sealed graph still gets the 9 nearest sealed nodes ${pyrepr(ids)} ${pyrepr(exid)}`);
  got = await V.sel(V.reader, 'SELECT ?t WHERE { ?t quadra:knn ("power rail suspend" 10) }');
  ids = Array.isArray(got) ? got.map((x) => tail(x.t)) : got;
  check(Array.isArray(ids) && ids.length === 10 && ids.every((i) => i.startsWith("T-")), `novec: the same reader still searches the default model ${pyrepr(ids)}`);
  const b = await load([{ node: `${VEC}ticket/T-8`, hash: "t8", vector: circle_vec(15) }]);
  got = await V.sel(V.reader, qs["knn node"]);
  ids = Array.isArray(got) ? got.map((x) => tail(x.t)) : got;
  check(b.inserted === 1 && eq(ids, ["T-8"]), `novec: a vector on a node the reader can read opens the model to the reader ${pyrepr(ids)}`);
  const nn = `${VEC}ticket/T-new-novec`;
  await j(await L.request("DELETE", `/api/vectors?model=${NOVEC_MODEL}`, { json: { nodes: [`${VEC}ticket/T-8`] } }));
  let r = await V.reader.post("/api/query", { json: { query: QV + qs["knn node"] } });
  check(r.status_code === 403, `novec: without that node the reader is refused again ${r.status_code}`);
  await load([{ node: nn, hash: "new", vector: circle_vec(16) }]);
  r = await V.reader.post("/api/query", { json: { query: QV + qs["knn node"] } });
  check(r.status_code === 403, `novec: a vector on a node in no graph keeps the reader refused ${r.status_code}`);
  r = await V.lead.post("/api/load?graph=tickets", { content: `<${nn}> <http://www.w3.org/2000/01/rdf-schema#label> "novec ticket" .\n`, headers: { "Content-Type": "text/turtle" } });
  got = await V.sel(V.reader, qs["knn node"]);
  ids = Array.isArray(got) ? got.map((x) => tail(x.t)) : got;
  check(r.status_code === 201 && eq(ids, ["T-new-novec"]), `novec: loading that node into a readable graph opens the model to the reader ${r.status_code} ${pyrepr(ids)}`);
  const d = await j(await L.request("DELETE", `/api/vectors?model=${NOVEC_MODEL}`, { json: {} }));
  const left = await model_index(V, NOVEC_MODEL);
  check(d.deleted === 81 && eq(left, [0, 0]), `novec: drop the model's vectors and its HNSW index ${pyrepr(d)} ${pyrepr(left)}`);
}

const KBT = VEC + "kbt/";
const KBC = VEC + "kbchunk/";
const KBG = VEC + "kb/";
const RDFS_L = "http://www.w3.org/2000/01/rdf-schema#label";
const RDFS_C = "http://www.w3.org/2000/01/rdf-schema#comment";

async function g_cuts(V) {
  const L = V.lead;
  const T = "<http://www.w3.org/1999/02/22-rdf-syntax-ns#type>";
  let rows = [`<${KBT}OLD-1> ${T} <${KBT}Ticket> <${KBG}OLD-1> .`, `<${KBT}OLD-1> <${KBT}opened> "2018-01-05" <${KBG}OLD-1> .`,
    `<${KBT}NEW-1> <${KBT}opened> "2018-02-01" <${KBG}OLD-1> .`, `<${KBT}OLD-1> <${KBT}relates> <${KBT}NEW-1> <${KBG}OLD-1> .`,
    `<${KBT}OLD-1> <${RDFS_L}> "Fan rattles at idle" <${KBG}OLD-1/s1> .`, `<${KBT}OLD-1> <${RDFS_C}> "first description of the rattle" <${KBG}OLD-1/s1> .`,
    `<${KBT}OLD-1> <${RDFS_L}> "Fan rattles at idle zebra fix" <${KBG}OLD-1/s2> .`, `<${KBT}OLD-1> <${RDFS_C}> "second description zebra" <${KBG}OLD-1/s2> .`,
    `<${KBT}NEW-1> ${T} <${KBT}Ticket> <${KBG}NEW-1> .`, `<${KBT}NEW-1> <${RDFS_L}> "Voltage droop quokka" <${KBG}NEW-1> .`,
    `<${KBT}NEW-1> <${RDFS_C}> "secret quokka text from 2026" <${KBG}NEW-1> .`];
  rows = rows.concat(range(400).map((i) => `<${KBC}K-${i}> <${RDFS_L}> "Cut chunk ${i}" <${KBG}${i % 20 === 0 ? "OLD-1" : "NEW-1"}> .`));
  const nq = path.join(V.dir, "cuts.nq");
  write(nq, rows.join("\n") + "\n");
  let r = await V.cli("load", nq);
  check(r.returncode === 0, `cuts: load dated ticket graphs ${r.stdout.slice(-200)} ${r.stderr.slice(-300)}`);
  r = await L.post("/api/graphs/validity", { json: { graphs: [
    { graph: KBG + "OLD-1", valid_from: "2018-01-01", keys: ["OLD-1"] },
    { graph: KBG + "OLD-1/s1", valid_from: "2018-01-01", valid_to: "2025-01-01", keys: ["OLD-1"] },
    { graph: KBG + "OLD-1/s2", valid_from: "2025-01-01", keys: ["OLD-1"] },
    { graph: KBG + "NEW-1", valid_from: "2026-03-01", keys: ["NEW-1"] }] } });
  check(r.status_code === 200, `cuts: validity for the ticket graphs ${r.status_code} ${r.text.slice(0, 200)}`);
  const R = V.reader;
  const C19 = V.A.as_("dev-vec-reader", { "X-Quadra-Asof": "2019-06-01" });
  const HN = V.A.as_("dev-vec-reader", { "X-Quadra-Hide": "NEW-1" });

  const s = async (c, q, kw = {}) => {
    const rr = await c.get("/api/search", { params: { q, ...kw } });
    return await j(rr);
  };

  let got = {};
  for (const _ of range(200)) {
    got = await s(R, "rattles");
    if ((got.items ?? []).some((x) => x.label === "Fan rattles at idle zebra fix")) break;
    await asleep(0.02);
  }
  let it = Object.fromEntries((got.items ?? []).map((x) => [tail(x.iri), x]));
  check((it["OLD-1"] ?? {}).label === "Fan rattles at idle zebra fix" && it["OLD-1"].definition === "second description zebra",
    `cuts: without as-of, search shows the current summary version ${pyrepr(it["OLD-1"])}`);
  const q0 = await s(R, "quokka");
  check((q0.items ?? []).some((x) => tail(x.iri) === "NEW-1"), `cuts: without as-of, the 2026 ticket is searchable ${pyrepr(q0).slice(0, 200)}`);
  const q1 = await s(C19, "quokka");
  const z1 = await s(C19, "zebra");
  const r1 = await s(C19, "rattles");
  it = Object.fromEntries((r1.items ?? []).map((x) => [tail(x.iri), x]));
  check(q1.total === 0 && z1.total === 0, `cuts: at 2019 the 2026 ticket and later summary text do not match ${pyrepr(q1).slice(0, 200)} ${pyrepr(z1).slice(0, 200)}`);
  check((it["OLD-1"] ?? {}).label === "Fan rattles at idle" && it["OLD-1"].definition === "first description of the rattle",
    `cuts: at 2019 search shows the summary version valid then ${pyrepr(it["OLD-1"])}`);
  const fa = Object.fromEntries((((await s(R, "", { type: KBT + "Ticket" })).facets ?? {}).type ?? []).map((x) => [x.value, x.n]));
  const fb = Object.fromEntries((((await s(C19, "", { type: KBT + "Ticket" })).facets ?? {}).type ?? []).map((x) => [x.value, x.n]));
  check(fa[KBT + "Ticket"] === 2 && fb[KBT + "Ticket"] === 1, `cuts: type facet counts apply the cut ${pyrepr(fa)} ${pyrepr(fb)}`);
  let hq = await s(HN, "quokka");
  check(hq.total === 0, `cuts: a hidden ticket drops out of search ${pyrepr(hq).slice(0, 200)}`);
  const st = [];
  for (const u of ["/api/terms", "/api/terms/preview"]) st.push((await C19.get(u, { params: { iri: KBT + "NEW-1" } })).status_code);
  const fn = await j(await C19.get("/api/terms/facts", { params: { iri: KBT + "NEW-1" } }));
  const fh = await j(await HN.get("/api/terms/facts", { params: { iri: KBT + "NEW-1" } }));
  const f0 = await j(await R.get("/api/terms/facts", { params: { iri: KBT + "NEW-1" } }));
  check(eq(st, [404, 404]) && eq(fn.items, []) && eq(fh.items, []) && (f0.items ?? []).length >= 3,
    `cuts: a ticket created after the cut has no term page and no facts, even facts filed in an older graph ${pyrepr(st)} ${pyrepr(fn).slice(0, 200)} ${pyrepr(fh).slice(0, 200)} ${(f0.items ?? []).length}`);
  const fo = await j(await C19.get("/api/terms/facts", { params: { iri: KBT + "OLD-1" } }));
  const vals = (fo.items ?? []).map((x) => {
    const xv = truthy(x.value) ? x.value : {};
    return py_str_vec("value" in xv ? xv.value : ("iri" in xv ? xv.iri : ""));
  });
  check(vals.includes("first description of the rattle") && !vals.some((v) => v.includes("zebra")), `cuts: facts at 2019 hold only quads from graphs valid then ${pyrepr(vals)}`);
  const tp = await j(await C19.get("/api/terms", { params: { iri: KBT + "OLD-1" } }));
  const links = ((tp.facts ?? {}).items ?? []).filter((x) => (x.value ?? {}).iri === KBT + "NEW-1").map((x) => (x.value ?? {}).label ?? null);
  check(tp.label === "Fan rattles at idle" && truthy(links) && links.every((lb) => lb == null),
    `cuts: the term page at 2019 shows the old summary and no label for the later ticket it links to ${py_str_vec(tp.label)} ${pyrepr(links)}`);
  const sm0 = await j(await R.get("/api/similar", { params: { text: "Voltage droop quokka" } }));
  const sm1 = await j(await C19.get("/api/similar", { params: { text: "Voltage droop quokka" } }));
  check(sm0.some((x) => tail(x.iri) === "NEW-1") && !sm1.some((x) => tail(x.iri) === "NEW-1"), `cuts: /api/similar applies the cut ${pyrepr(sm0).slice(0, 150)} ${pyrepr(sm1).slice(0, 150)}`);
  const bad = [];
  for (const u of ["/api/terms/history", "/api/changesets", "/api/diff"]) bad.push((await C19.get(u, { params: { iri: KBT + "OLD-1" } })).status_code);
  check(eq(bad, [400, 400, 400]), `cuts: routes that cannot apply a cut refuse a request carrying one ${pyrepr(bad)}`);
  const ms = await mcp_tool(V.base, "dev-vec-reader", "quadra_search", { q: "quokka" }, "--asof", "2019-06-01");
  const mf = await mcp_tool(V.base, "dev-vec-reader", "quadra_facts", { iri: KBT + "NEW-1" }, "--asof", "2019-06-01");
  check(ms.total === 0 && eq(mf.items, []), `cuts: MCP tools (quadra_search, quadra_facts) apply the client's as-of ${pyrepr(ms).slice(0, 150)} ${pyrepr(mf).slice(0, 150)}`);
  const RP = V.A.as_("dev-vec-replay", { "X-Quadra-Asof": "2019-06-01" });
  const RP0 = V.A.as_("dev-vec-replay");
  hq = { "Content-Type": "application/sparql-query", Accept: "application/sparql-results+json" };
  const sq = `SELECT ?l WHERE { ?s <${RDFS_L}> ?l FILTER(STRSTARTS(STR(?s), "${KBT}")) }`;
  const a = await RP.get("/api/search", { params: { q: "quokka" } });
  const b = await RP0.post("/sparql", { content: sq, headers: hq });
  const c = await RP.post("/sparql", { content: sq, headers: hq });
  const ls = c.status_code === 200 ? sorted(c.json().results.bindings.map((x) => x.l.value)) : c.text.slice(0, 200);
  check(a.status_code === 403 && b.status_code === 400 && eq(ls, ["Fan rattles at idle"]),
    `cuts: a replay token allowed only /sparql gets 403 elsewhere, 400 without as-of, and filtered rows with it ${a.status_code} ${b.status_code} ${pyrepr(ls)}`);
  const LD = V.A.as_("dev-vec-loader");
  const body = range(400).map((i) => JSON.stringify({ node: `${KBC}K-${i}`, hash: `k${i}`, vector: circle_vec(i) }) + "\n").join("");
  r = await LD.post("/api/vectors?model=cut-16", { content: body, headers: { "Content-Type": "application/x-ndjson" } });
  check(r.status_code === 201, `cuts: load chunk vectors ${r.status_code} ${r.text.slice(0, 200)}`);
  const kq = (x0, x1) => `SELECT ?c WHERE { ?c quadra:knn (<${x0}K-1> ${x1} "model=cut-16") }`;
  const a15 = await V.sel(C19, kq(KBC, 15));
  const a30 = await V.sel(C19, kq(KBC, 30));
  const n15 = await V.sel(R, kq(KBC, 15));
  const ia = Array.isArray(a15) ? a15.map((x) => parseInt(tail(x.c).slice(2), 10)) : a15;
  const ib = Array.isArray(a30) ? a30.map((x) => parseInt(tail(x.c).slice(2), 10)) : a30;
  check(Array.isArray(ia) && ia.length === 15 && ia.every((i) => i % 20 === 0) && Array.isArray(ib) && ib.length === 20 && ib.every((i) => i % 20 === 0),
    `cuts: knn at a sparse cut returns the full k from the 20 visible chunks ${pyrepr(ia)} ${pyrepr(ib)}`);
  check(Array.isArray(n15) && n15.length === 15 && n15.some((x) => parseInt(tail(x.c).slice(2), 10) % 20 !== 0), `cuts: knn without as-of ranks all chunks ${!Array.isArray(n15) ? pyrepr(n15) : n15.length}`);
  const ex = await j(await C19.post("/api/query/explain", { json: { query: QV + kq(KBC, 15), analyze: true } }));
  const pl = ex.plan ?? [];
  const hn = pl.map((x, i) => [x, i]).filter(([x]) => x.includes("node_vec_hnsw_")).map(([, i]) => i);
  check(truthy(hn) && hn.every((i) => pl[i].includes("never executed")), `cuts: at a sparse cut knn skips the HNSW scan and ranks the visible rows exactly ${pyrepr(hn.map((i) => pl[i]))} ${pyrepr(ex).slice(0, 200)}`);
  const m0 = await j(await R.get("/api/vectors", { params: { model: "cut-16", size: 500 } }));
  check((m0.items ?? []).length === 400 && !(m0.items ?? []).some((x) => truthy(x.stale)), `cuts: freshly loaded vectors are not stale ${pyrepr(m0).slice(0, 200)}`);
  write(nq, `<${KBC}K-0> <${RDFS_C}> "changed chunk text" <${KBG}OLD-1> .\n`);
  await V.cli("load", nq);
  let stl = [];
  for (const _ of range(200)) {
    const m1 = await j(await R.get("/api/vectors", { params: { model: "cut-16", size: 500 } }));
    stl = (m1.items ?? []).filter((x) => truthy(x.stale)).map((x) => tail(x.node));
    if (truthy(stl)) break;
    await asleep(0.02);
  }
  const mm = Object.fromEntries(((await j(await R.get("/api/vectors"))).models ?? []).map((x) => [x.model, x]));
  check(eq(stl, ["K-0"]) && (mm["cut-16"] ?? {}).stale === 1, `cuts: vectors whose node text changed since load are listed stale ${pyrepr(stl)} ${pyrepr(mm["cut-16"])}`);
  await LD.request("DELETE", "/api/vectors?model=cut-16", { json: {} });
}
const CS = "https://example.org/kb/";
const [CSK, CSG, CSS, CSP] = [CS + "ticket/", CS + "g/", CS + "schema/", CS + "person/"];
const CS_N = parseInt(process.env.PILOT_CS_TICKETS || "17000", 10);
const CS_REQ_MS = parseFloat(process.env.PILOT_CS_REQ_MS || "1000");
const CS_DB = process.env.PILOT_CS_DB || "quadra_cutscale";
const CS_T0 = new Date(Date.UTC(2016, 0, 1));
const CS_SPAN = (Date.UTC(2026, 5, 30) - CS_T0.getTime()) / 1000;
const CS_WORDS = ["rail", "droop", "resume", "hang", "fan", "clock", "gate", "reset", "thermal", "throttle", "voltage", "spike", "boot", "loop", "fuse",
  "sensor", "drift", "link", "train", "retry", "timeout", "deadlock", "power", "state", "wake", "sleep", "firmware", "mailbox", "doorbell", "fault",
  "watchdog", "stall", "lane", "margin", "jitter", "current", "limit", "ramp", "telemetry", "counter", "overflow", "parity", "ecc", "scrub", "flush"];

function cs_key(k) {
  return `RAIL-${k + 1}`;
}

function cs_created(k) {
  return new Date(CS_T0.getTime() + (k * CS_SPAN / CS_N) * 1000);
}

function cs_shape(k) {
  const nv = 1 + k % 3;
  const nc = k % 100 === 0 ? 25 : k % 7;
  const later = k % 50 === 0 && k + Math.floor(CS_N / 3) < CS_N ? k + Math.floor(CS_N / 3) : null;
  return [nv, nc, later];
}

function cs_versions(k) {
  const c = cs_created(k), nv = cs_shape(k)[0];
  const day = 86400000;
  return range(nv).map((v) => [new Date(c.getTime() + 40 * v * day), v + 1 < nv ? new Date(c.getTime() + 40 * (v + 1) * day) : null]);
}

function cs_label(k, v) {
  const r = k * 7919 + v * 104729;
  return `${cs_key(k)} ${CS_WORDS[r % 45]} ${CS_WORDS[Math.floor(r / 45) % 45]} ${CS_WORDS[Math.floor(r / 2025) % 45]} rev${v + 1}`;
}

function cs_data(path_) {
  let st = 7 >>> 0;
  const u32 = () => {
    st = (st + 0x6d2b79f5) >>> 0;
    let t = st;
    t = Math.imul(t ^ (t >>> 15), t | 1);
    t ^= t + Math.imul(t ^ (t >>> 7), t | 61);
    return (t ^ (t >>> 14)) >>> 0;
  };
  const getrandbits = (n) => (n >= 32 ? u32() : u32() >>> (32 - n));
  const hex = (x, w) => x.toString(16).padStart(w, "0");
  const lit = (x) => '"' + String(x).replace(/\\/g, "\\\\").replace(/"/g, '\\"').replace(/\n/g, "\\n") + '"';
  const iso = (t) => t.toISOString().slice(0, 19) + "Z";
  const p3 = (n) => String(n).padStart(3, "0");
  const day = 86400000;
  const T = RDF_T, L = GV_LBL;
  const pg = `<${CS}graph/people>`;
  const validity = [];
  const fd = fs.openSync(path_, "w");
  let buf = [];
  let blen = 0;
  const w = (s) => {
    buf.push(s);
    blen += s.length;
    if (blen > 1 << 22) {
      fs.writeSync(fd, buf.join(""));
      buf = [];
      blen = 0;
    }
  };
  try {
    for (const p of range(300)) w(`<${CSP}p${p3(p)}> ${L} ${lit(`Person ${p3(p)}`)} ${pg} .\n`);
    for (const k of range(CS_N)) {
      const key = cs_key(k), tk = `<${CSK}${cs_key(k)}>`, c = cs_created(k);
      const [nv, nc, later] = cs_shape(k);
      const g = `${CSG}${key}`;
      const out = [`${tk} ${T} <${CSS}Ticket>`, `${tk} <${CSS}key> ${lit(key)}`, `${tk} <${CSS}status> ${lit(["Open", "In Progress", "Closed", "Resolved"][k % 4])}`,
        `${tk} <${CSS}priority> ${lit(["P1", "P2", "P3"][k % 3])}`, `${tk} <${CSS}assignee> <${CSP}p${p3(k % 300)}>`, `${tk} <${CSS}created> ${lit(iso(c))}`,
        `${tk} <${CSS}component> ${lit("Module " + "ABCDEFGH"[k % 8])}`];
      if (k > 10) out.push(`${tk} <${CSS}relates> <${CSK}${cs_key(k - 1 - k % 10)}>`);
      if (later !== null) out.push(`${tk} <${CSS}relates> <${CSK}${cs_key(later)}>`, `<${CSK}${cs_key(later)}> <${CSS}mentioned> ${lit(iso(c).slice(0, 10))}`);
      for (const q of out) w(`${q} <${g}> .\n`);
      validity.push({ graph: g, valid_from: iso(c), keys: [key] });
      cs_versions(k).forEach(([vf, vt], v) => {
        const gv = `${g}/s${v + 1}`;
        const logs = range(30).map(() => `[${iso(vf)}] smu: msg 0x${hex(getrandbits(32), 8)} arg 0x${hex(getrandbits(32), 8)} resp 0x${hex(getrandbits(16), 4)}`).join("\n");
        const desc = `h2. Summary\n${cs_label(k, v)}.\n\nh3. Steps\n# Suspend the board\n# Resume after ${10 + k % 50} s\n# Read the rail state\n\n`
          + `h3. Expected\nRail returns within ${k % 9 + 1} ms.\n\nh3. Log\n{noformat}\n${logs}\n{noformat}\n`;
        w(`${tk} ${L} ${lit(cs_label(k, v))} <${gv}> .\n${tk} <${CSS}description> ${lit(desc)} <${gv}> .\n`);
        validity.push({ graph: gv, valid_from: iso(vf), ...(vt ? { valid_to: iso(vt) } : {}), keys: [key] });
      });
      for (const i of range(nc)) {
        const gc = `${g}/c${i + 1}`, cm = `<${CSK}${key}/c${i + 1}>`, at = new Date(c.getTime() + 5 * (i + 1) * day);
        const body = `Comment ${i + 1} on ${key}: checked the ${CS_WORDS[(k + i) % 45]} path again.\n` + range(70).map((jj) => CS_WORDS[(k * 3 + i * 5 + jj) % 45]).join(" ");
        for (const q of [`${tk} <${CSS}hasComment> ${cm}`, `${cm} ${T} <${CSS}Comment>`, `${cm} <${CSS}body> ${lit(body)}`, `${cm} <${CSS}author> <${CSP}p${p3((k + i) % 300)}>`,
          `${cm} <${CSS}created> ${lit(iso(at))}`]) w(`${q} <${gc}> .\n`);
        validity.push({ graph: gc, valid_from: iso(at), keys: [key] });
      }
    }
    if (buf.length) fs.writeSync(fd, buf.join(""));
  } finally {
    fs.closeSync(fd);
  }
  return validity;
}

async function g_cutscale(db) {
  const median = (a) => {
    const s = [...a].sort((x, y) => x - y);
    const n = s.length;
    return n % 2 ? s[(n - 1) / 2] : (s[n / 2 - 1] + s[n / 2]) / 2;
  };
  const u = new URL(db);
  const sdb = db.slice(0, db.lastIndexOf("/")) + "/" + CS_DB;
  const keep = process.env.PILOT_CS_KEEP === "1";
  const d = path.join(SHOTS, "cutscale");
  makedirs(d);
  const cfg = path.join(ROOT, "pilot/fixture/cutscale.yaml");
  const env = { ...process.env, QUADRA_PG_URL: sdb, QUADRA_CONFIG: cfg, QUADRA_SLOW_MS: "500" };
  const cli = (...a) => run(cli_cmd("--schema", "kb", ...a), { cwd: ROOT, env });
  const stamp = `${CS_N}:` + sha256(cs_data.toString(), 12);

  const have = async () => {
    try {
      return await with_db(sdb, { autocommit: true }, async (c) => {
        const r = await c.one("select val from kb.meta where key = 'cs_stamp'");
        return truthy(r) ? r[0] : r;
      });
    } catch {
      return null;
    }
  };
  if ((await run(["psql", sdb, "-Atc", "select 1"])).returncode !== 0) {
    await run(["createdb", "-h", u.hostname, "-p", String(u.port), "-U", u.username || "onto", CS_DB], { check: true });
  }
  const seeded = (await have()) !== stamp;
  MODE.cs_seeded = seeded;
  let validity = null;
  let t;
  let r;
  if (seeded) {
    t = mono();
    const nq = path.join(d, "kb.nq");
    validity = cs_data(nq);
    console.log(`  cutscale: generated ${CS_N} tickets, ${validity.length} dated graphs, ${(fs.statSync(nq).size / 1e6).toFixed(0)} MB in ${(mono() - t).toFixed(1)}s`);
    r = await cli("init", "--reset");
    check(r.returncode === 0, `cutscale: init ${r.stderr.slice(-300)}`);
    t = mono();
    r = await cli("load", nq);
    check(r.returncode === 0, `cutscale: load ${r.stdout.slice(-200)} ${r.stderr.slice(-300)}`);
    console.log(`  cutscale: load ${(mono() - t).toFixed(1)}s`);
  }
  const port = free_port(7790);
  const log = path.join(SHOTS, "server-cutscale.log");
  t = mono();
  const proc = popen(cli_cmd("--schema", "kb", "serve", "--port", String(port)), { cwd: ROOT, env, log });
  const base = `http://127.0.0.1:${port}`;
  const A = new Api(base);
  try {
    if (!(await wait_http(base + "/api/login/fixtures", proc, 24000, log))) {
      throw new Error("cutscale server did not start " + read(log).slice(-500));
    }
    const up_s = mono() - t;
    const [LD, R, K] = [A.as_("dev-kb-lead"), A.as_("dev-kb-reader"), A.as_("dev-kb-agent")];
    let st = {};
    for (const _ of range(1200)) {
      st = await j(await R.get("/api/index/status", { params: { while: "rebuilding", timeout: "25" } }));
      if (py_in(st?.state, ["ready", "failed"]) || !py_in("state", st)) break;
    }
    console.log(`  cutscale: server listening ${up_s.toFixed(1)}s, index ${pyrepr(st?.state)} ${(mono() - t).toFixed(1)}s after start (${pyrepr(st?.terms)} terms)`);
    if (seeded) {
      t = mono();
      for (const i of range(0, validity.length, 5000)) {
        r = await LD.post("/api/graphs/validity", { json: { graphs: validity.slice(i, i + 5000) }, timeout: 600 });
        check(r.status_code === 200, `cutscale: validity batch ${i} ${r.status_code} ${r.text.slice(0, 200)}`);
      }
      console.log(`  cutscale: validity for ${validity.length} graphs ${(mono() - t).toFixed(1)}s`);
      for (const _ of range(1200)) {
        st = await j(await R.get("/api/index/status", { params: { while: "rebuilding", timeout: "25" } }));
        if (st?.state !== "rebuilding") break;
      }
      await with_db(sdb, { autocommit: true }, async (c) => {
        await c.execute("analyze");
        await c.execute("insert into kb.meta values ('cs_stamp', %s) on conflict (key) do update set val = excluded.val", [stamp]);
      });
    }
    const [size, nq_, ng, nix] = await with_db(sdb, { autocommit: true }, async (c) => [
      (await c.one("select pg_database_size(current_database())"))[0],
      (await c.one("select count(*) from kb.quad_head"))[0],
      (await c.one("select count(*) from kb.graph_meta"))[0],
      (await c.one("select count(*) from kb.ix"))[0],
    ]);
    console.log(`  cutscale: DB ${(size / 1e9).toFixed(2)} GB, ${nq_} quads, ${ng} graphs, ${nix} index rows`);

    const last_before = (cut, cond) => {
      let m = null;
      for (const k of range(CS_N)) if (cs_created(k) <= cut && cond(k) && (m === null || k > m)) m = k;
      if (m === null) throw new Error("max() arg is an empty sequence");
      return m;
    };
    const c18 = new Date(Date.UTC(2018, 5, 1));
    const vis18 = range(CS_N).filter((k) => cs_created(k) <= c18).length;
    const X = Math.max(12, Math.floor(CS_N / 85));
    const Y = last_before(c18, (k) => cs_shape(k)[0] === 3 && cs_versions(k)[1][0] <= c18 && c18 < cs_versions(k)[1][1]);
    const O = range(CS_N).find((k) => cs_shape(k)[2] !== null && cs_created(cs_shape(k)[2]) > c18 && cs_created(k) <= c18);
    if (O === undefined) throw new Error("StopIteration");
    const LT = cs_shape(O)[2];
    const iri = (k) => CSK + cs_key(k);
    const hide200 = range(0, 4000, 20).map((k) => cs_key(k)).join(",");
    const scen = [["no cut", R], ["cut 2018", A.as_("dev-kb-agent", { "X-Quadra-Asof": "2018-06-01" })],
      ["cut 2022", A.as_("dev-kb-agent", { "X-Quadra-Asof": "2022-01-01" })], ["cut 2025", A.as_("dev-kb-agent", { "X-Quadra-Asof": "2025-06-01" })],
      ["hide 1", A.as_("dev-kb-reader", { "X-Quadra-Hide": cs_key(X) })], ["hide 200", A.as_("dev-kb-reader", { "X-Quadra-Hide": hide200 })],
      ["cut 2022 + hide 200", A.as_("dev-kb-agent", { "X-Quadra-Asof": "2022-01-01", "X-Quadra-Hide": hide200 })]];
    const probes = [["terms list", "/api/search", { size: "50" }], ["terms list p20", "/api/search", { size: "50", page: "20" }],
      ["search droop", "/api/search", { q: "droop", size: "50" }], ["search key", "/api/search", { q: cs_key(X + 7), size: "20" }],
      ["type facet", "/api/search", { type: CSS + "Ticket", size: "50" }],
      ["term page", "/api/terms", { iri: iri(X + 1) }], ["facts", "/api/terms/facts", { iri: iri(X + 1) }],
      ["facts in", "/api/terms/facts", { iri: iri(X + 1), direction: "in" }], ["preview", "/api/terms/preview", { iri: iri(X + 1) }],
      ["comments", "/api/terms/thread", { iri: iri(X) }],
      ["facts count", "/api/terms/count", { iri: iri(X + 1), tab: "facts" }]];
    const rk = (n, p) => JSON.stringify([n, p]);
    const res = new Map();
    for (const [name, c] of scen) {
      for (const [pn, path_, params] of probes) {
        const ms = [];
        let rr = null;
        for (const _ of range(5)) {
          const t1 = mono();
          rr = await c.get(path_, { params, timeout: 120 });
          ms.push((mono() - t1) * 1000);
        }
        res.set(rk(name, pn), [median(ms), Math.max(...ms), rr.status_code]);
        check(rr.status_code === 200, `cutscale: ${name} ${pn} ${rr.status_code} ${rr.text.slice(0, 160)}`);
      }
    }
    let mcp;
    try {
      mcp = await cs_mcp(base, [["no cut", "dev-kb-reader", {}], ["cut 2018", "dev-kb-agent", { QUADRA_ASOF: "2018-06-01" }],
        ["cut 2022 + hide 200", "dev-kb-agent", { QUADRA_ASOF: "2022-01-01", QUADRA_HIDE: hide200 }]], iri(X + 1));
    } catch (e) {
      mcp = new Map();
      const leaves = (x) => (x instanceof AggregateError ? x.errors.flatMap((z) => leaves(z)) : [x]);
      check(false, `cutscale: mcp session ${pyrepr(leaves(e).map((x) => `${x && x.name ? x.name : "Error"}: ${String(x && x.message !== undefined ? x.message : x).slice(0, 300)}`))}`);
    }
    for (const [k, ms] of mcp) res.set(k, ms);
    console.log("  cutscale: median ms (max) per request");
    const pns = [...probes.map((p) => p[0]), "mcp quadra_search", "mcp quadra_get", "mcp quadra_facts"];
    console.log("  cutscale: " + ["probe".padEnd(15), ...scen.map((n) => n[0].padEnd(14))].join(" | "));
    for (const pn of pns) {
      const cells = scen.map(([n]) => (res.has(rk(n, pn)) ? `${res.get(rk(n, pn))[0].toFixed(0).padStart(7)} (${res.get(rk(n, pn))[1].toFixed(0).padStart(5)})` : "-".padEnd(14)));
      console.log("  cutscale: " + [pn.padEnd(15), ...cells].join(" | "));
    }
    const slow = [];
    for (const [k, v] of res) {
      const [n, p] = JSON.parse(k);
      if (v[0] > CS_REQ_MS) slow.push([n, p, Math.round(v[0])]);
    }
    check(!truthy(slow), `cutscale: every median request under ${CS_REQ_MS.toFixed(0)} ms ${pyrepr(slow.slice(0, 8))}`);
    const C18 = scen[1][1];
    const tf = await j(await C18.get("/api/search", { params: { type: CSS + "Ticket", size: "1" } }));
    const t0 = await j(await R.get("/api/search", { params: { type: CSS + "Ticket", size: "1" } }));
    const cap0 = truthy(t0?.cap) ? t0.cap : 10000;
    check(eq(tf?.total, vis18) && !truthy(tf?.total_capped) && eq(t0?.total, Math.min(CS_N, cap0)) && eq(t0?.total_capped, CS_N > cap0),
      `cutscale: ticket totals at 2018 ${pyrepr(tf?.total)} want ${vis18}, no cut ${pyrepr(t0?.total)} capped ${pyrepr(t0?.total_capped)} want ${Math.min(CS_N, cap0)}`);
    let seen = [];
    for (const q of ["droop", "rail", "rev3", ""]) {
      for (const pgn of [1, 2, 3]) {
        const b = await j(await C18.get("/api/search", { params: { q, size: "100", page: String(pgn) } }));
        seen = seen.concat((b?.items ?? []).filter((x) => x.iri.startsWith(CSK)));
      }
    }
    const late = seen.filter((x) => !x.iri.slice(CSK.length).includes("/c") && cs_created(parseInt(x.iri.slice(CSK.length + 5), 10) - 1) > c18).map((x) => x.iri);
    check(truthy(seen) && !truthy(late), `cutscale: search at 2018 lists only tickets created by then (${seen.length} seen) ${pyrepr(late.slice(0, 4))}`);
    const yl = {};
    for (const x of (await j(await C18.get("/api/search", { params: { q: cs_key(Y), size: "20" } })))?.items ?? []) yl[x.iri] = x.label;
    const tp = await j(await C18.get("/api/terms", { params: { iri: iri(Y) } }));
    check(yl[iri(Y)] === cs_label(Y, 1) && tp?.label === cs_label(Y, 1), `cutscale: at 2018 ${cs_key(Y)} shows the summary valid then ${pyrepr(yl[iri(Y)])} ${pyrepr(tp?.label)} want ${cs_label(Y, 1)}`);
    const y0 = await j(await R.get("/api/terms", { params: { iri: iri(Y) } }));
    check(y0?.label === cs_label(Y, 2), `cutscale: without a cut ${cs_key(Y)} shows the current summary ${pyrepr(y0?.label)}`);
    const st_ = [];
    for (const p of ["/api/terms", "/api/terms/preview"]) st_.push((await C18.get(p, { params: { iri: iri(LT) } })).status_code);
    const fl = await j(await C18.get("/api/terms/facts", { params: { iri: iri(LT) } }));
    const f0 = await j(await R.get("/api/terms/facts", { params: { iri: iri(LT) } }));
    const to = await j(await C18.get("/api/terms", { params: { iri: iri(O) } }));
    const links = ((to?.facts ?? {}).items ?? []).filter((x) => (x.value ?? {}).iri === iri(LT)).map((x) => (x.value ?? {}).label);
    check(eq(st_, [404, 404]) && eq(fl?.items, []) && truthy(f0?.items), `cutscale: ${cs_key(LT)} (created after the cut, mentioned in ${cs_key(O)}'s graph) has no term page or facts at 2018 ${pyrepr(st_)} ${pyrepr(fl).slice(0, 150)}`);
    check(truthy(links) && links.every((lb) => lb == null), `cutscale: ${cs_key(O)} at 2018 links to ${cs_key(LT)} without its label ${pyrepr(links)}`);
    const H = scen[4][1];
    const hs = await j(await H.get("/api/search", { params: { q: cs_key(X) } }));
    const hf = await j(await H.get("/api/terms/facts", { params: { iri: iri(X) } }));
    const hc = await j(await H.get("/api/terms/thread", { params: { iri: iri(X) } }));
    check(!(hs?.items ?? []).some((x) => x.iri === iri(X)) && eq(hf?.items, []) && eq(hc?.total, 0) && (await H.get("/api/terms", { params: { iri: iri(X) } })).status_code === 404,
      `cutscale: a hidden ticket has no search hit, facts, comments or term page ${pyrepr(hs).slice(0, 120)} ${pyrepr(hf).slice(0, 120)} ${pyrepr(hc?.total)}`);
    const cc = await j(await C18.get("/api/terms/thread", { params: { iri: iri(Y) } }));
    const want = range(cs_shape(Y)[1]).filter((i) => new Date(cs_created(Y).getTime() + 5 * (i + 1) * 86400000) <= c18).length;
    check(eq(cc?.total, want), `cutscale: comments at 2018 are those posted by then ${pyrepr(cc?.total)} want ${want}`);
    const a = (await K.get("/api/search", { params: { q: "droop" } })).status_code;
    const b = (await scen[1][1].get("/api/changesets")).status_code;
    check(a === 400 && py_in(b, [400, 403]), `cutscale: the KB agent token needs a cut and keeps to its routes ${a} ${b}`);
  } finally {
    await A.close();
    proc.terminate();
    try {
      await proc.wait(10);
    } catch {
      proc.kill();
    }
    if (!keep) {
      await run(["dropdb", "-h", u.hostname, "-p", String(u.port), "-U", u.username || "onto", "--if-exists", CS_DB]);
      rmtree(d);
    }
  }
}

async function cs_mcp(base, scen, term) {
  const median = (a) => {
    const s = [...a].sort((x, y) => x - y);
    const n = s.length;
    return n % 2 ? s[(n - 1) / 2] : (s[n / 2 - 1] + s[n / 2]) / 2;
  };
  const out = new Map();
  for (const [name, token, extra] of scen) {
    const s = await mcp_session({ command: mcp_cmd()[0], args: mcp_cmd()[1], env: { ...process.env, QUADRA_URL: base, QUADRA_TOKEN: token, ...extra }, cwd: ROOT });
    try {
      await s.initialize();
      for (const [tool, args] of [["quadra_search", { q: "droop", size: 20 }], ["quadra_get", { iri: term }], ["quadra_facts", { iri: term }]]) {
        const ms = [];
        let res = null;
        for (const _ of range(5)) {
          const t = mono();
          res = await s.call_tool(tool, args);
          ms.push((mono() - t) * 1000);
        }
        out.set(JSON.stringify([name, "mcp " + tool]), [median(ms), Math.max(...ms), truthy(res.isError) ? 0 : 200]);
        check(!truthy(res.isError), `cutscale: ${name} mcp ${tool} ${truthy(res.content) ? res.content[0].text.slice(0, 160) : ""}`);
      }
    } finally {
      await s.close();
    }
  }
  return out;
}

async function vb_wb(browser, V, w, h) {
  const tag = `vbusy ${w}`;
  const ctx = await browser.newContext({ viewport: { width: w, height: h } });
  ctx.setDefaultTimeout(8000);
  await ctx.addCookies([{ name: "quadra_token", value: "dev-vec-reader", url: V.base }]);
  await ctx.addInitScript("if (!sessionStorage.getItem('pilot-init')) { sessionStorage.setItem('pilot-init', '1'); localStorage.clear(); }");
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  const cancels = [];
  pg.on("request", (rq) => (rq.url().endsWith("/api/query/cancel") ? cancels.push(rq.postDataJSON()) : null));
  let hold = new Hold();
  await pg.route("**/api/query", (route, req) => (/quadra:/.test(req.postData() || "") ? hold.__call__(route) : route.continue()));
  await pg.clock.install();
  await wb_open(pg, V.base);
  if (w < 1240) await pg.click("#wbswitch [data-to=vector]");
  await pg.waitForFunction("() => document.querySelector('#wbmodel').textContent.length > 0");
  await pg.clock.pauseAt((await pg.evaluate("Date.now()")) + 1000);
  const st = () => pg.evaluate(`() => {
    const r = document.querySelector('#wbvbusy'), b = r.getBoundingClientRect();
    return { row: !r.classList.contains('hidden') && b.width > 0, txt: r.innerText, spin: r.querySelectorAll('.wb-spin').length, box: document.querySelector('#wbvbox').classList.contains('busy'),
      boxspin: getComputedStyle(document.querySelector('#wbvbox > .wb-spin')).display !== 'none', aria: document.querySelector('#wbmatches').getAttribute('aria-busy'),
      dim: document.querySelector('#wbmatches').classList.contains('loading'), right: b.right, over: document.documentElement.scrollWidth - innerWidth, vw: innerWidth };
  }`);
  const search = async (text) => {
    hold = new Hold();
    await pg.fill("#wbvq", text);
    await pg.press("#wbvq", "Enter");
    await wait_for(hold.hit.wait(), 8);
  };

  let s = await pseq(pg, "vector");
  await search("power rail suspend");
  let b = await st();
  check(!b.row && !b.box && b.dim, `${tag}: a held vector search shows no busy row in the first 150 ms ${pyrepr(b)}`);
  await pg.clock.runFor(200);
  b = await st();
  check(b.row && b.txt.includes("Searching") && b.txt.includes("Cancel") && b.spin === 1 && b.box && b.boxspin && b.aria === "true" && b.right <= b.vw && b.over <= 0,
    `${tag}: a pending vector search shows Searching, elapsed time, Cancel and a busy search field ${pyrepr(b)}`);
  const e0 = await elapsed(pg, "#wbvbusy .el");
  await pg.clock.runFor(3000);
  const e1 = await elapsed(pg, "#wbvbusy .el");
  check(e0 < 0.5 && 2.85 <= e1 - e0 && e1 - e0 <= 3.15, `${tag}: vector search elapsed time follows the clock (${e0}→${e1})`);
  await pg.screenshot({ path: path.join(V.dir, `vbusy-wb-${w}.png`) });
  await hold.release();
  await wait_p(pg, "vector", s);
  b = await st();
  const nm = await pg.locator("#wbmatches .wb-match").count();
  check(!b.row && !b.box && !b.dim && b.aria === null && nm > 0, `${tag}: the result clears the busy state ${pyrepr(b)} ${nm}`);

  s = await pseq(pg, "vector");
  await search("fan noise");
  await pg.clock.runFor(200);
  b = await st();
  check(b.row && b.box, `${tag}: the failing search shows busy while pending ${pyrepr(b)}`);
  const rt = hold.routes.shift();
  const body = rt.request().postDataJSON();
  await rt.continue({ postData: JSON.stringify({ ...body, query: QV + 'SELECT ?t WHERE { ?t quadra:knn ("x" "bogus") }' }) });
  await wait_p(pg, "vector", s);
  b = await st();
  const err = (await pg.locator("#wbmatches .wb-err").count()) ? await pg.innerText("#wbmatches .wb-err") : "";
  check(!b.row && !b.box && !b.dim && err.includes("vector search options"), `${tag}: a server error replaces the busy state with its message ${pyrepr(err)} ${pyrepr(b)}`);
  await pg.screenshot({ path: path.join(V.dir, `vbusy-wb-err-${w}.png`) });

  s = await pseq(pg, "vector");
  await search("usb drop memory");
  await pg.clock.runFor(200);
  const run = hold.routes[0].request().postDataJSON().run;
  await pg.click("#wbvbusy [data-vcancel]");
  await wait_p(pg, "vector", s);
  b = await st();
  check(!b.row && !b.box && (await pg.innerText("#wbvcount")) === "Cancelled" && run && cancels.some((c) => c && c.run === run),
    `${tag}: Cancel stops the vector search and tells the server ${pyrepr(b)} ${run} ${pyrepr(cancels)}`);
  await hold.release();

  if (w < 1240) await pg.click("#wbswitch [data-to=query]");
  const qst = () => pg.evaluate("() => ({ ms: document.querySelector('#wbms').textContent, dim: document.querySelector('#wbout').classList.contains('loading'), aria: document.querySelector('#wbout').getAttribute('aria-busy'), running: document.querySelector('#wbrun').classList.contains('running'), err: (document.querySelector('#wbout .wb-err') || {}).textContent || '' })");
  hold = new Hold();
  await pg.fill("#wbsrc", QV + 'SELECT ?t ?s WHERE { ?t quadra:knn ("power rail suspend" 5) BIND(quadra:similar(?t, "power rail suspend") AS ?s) } ORDER BY DESC(?s)');
  s = await pseq(pg, "query");
  await pg.click("#wbrun");
  await wait_for(hold.hit.wait(), 8);
  await pg.clock.runFor(200);
  let qs = await qst();
  const q0 = parseFloat(qs.ms);
  await pg.clock.runFor(2000);
  const q1 = await elapsed(pg, "#wbms");
  check(qs.running && qs.dim && qs.aria === "true" && / s$/.test(qs.ms) && 1.85 <= q1 - q0 && q1 - q0 <= 2.15, `${tag}: a running vector query shows elapsed time in the results header (${q0}→${q1}) ${pyrepr(qs)}`);
  await pg.screenshot({ path: path.join(V.dir, `vbusy-query-${w}.png`) });
  await hold.release();
  await wait_p(pg, "query", s);
  qs = await qst();
  check(!qs.running && !qs.dim && qs.aria === null && / ms$/.test(qs.ms) && (await wb_cells(pg)).length === 5, `${tag}: the query result clears the running state ${pyrepr(qs)}`);
  hold = new Hold();
  s = await pseq(pg, "query");
  await pg.click("#wbrun");
  await wait_for(hold.hit.wait(), 8);
  await pg.clock.runFor(200);
  const qr = hold.routes.shift();
  await qr.continue({ postData: JSON.stringify({ ...qr.request().postDataJSON(), query: QV + 'SELECT ?t WHERE { ?t quadra:knn ("x" "bogus") }' }) });
  await wait_p(pg, "query", s);
  qs = await qst();
  check(!qs.running && !qs.dim && qs.err.includes("vector search options"), `${tag}: a failing vector query shows the server error ${pyrepr(qs)}`);
  check(!truthy(errs), `${tag}: no page errors ` + errs.slice(0, 3).join("; "));
  await ctx.close();
}

async function vb_gv(browser, V) {
  const tag = "vbusy graph";
  const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 } });
  ctx.setDefaultTimeout(8000);
  await ctx.addCookies([{ name: "quadra_token", value: "dev-vec-reader", url: V.base }]);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  let hold = new Hold();
  await pg.route("**/api/search?*", (route) => hold.__call__(route));
  await pg.clock.install();
  await pg.goto(V.base + "/graph?iri=" + quote(VEC + "ticket/T-3"));
  await pg.waitForSelector(".gv-search input");
  await pg.clock.pauseAt((await pg.evaluate("Date.now()")) + 1000);
  const box = ".gv-sbox:visible";
  const st = () => pg.evaluate(`() => { const l = [...document.querySelectorAll('.gv-search')].find((x) => x.offsetParent); return { busy: l.classList.contains('busy'), spin: getComputedStyle(l.querySelector('.gv-spin')).display !== 'none', res: l.parentElement.querySelector('.gv-res').innerText }; }`);
  await pg.fill(`${box} .gv-search input`, "rail");
  await pg.clock.runFor(130);
  await wait_for(hold.hit.wait(), 8);
  let b = await st();
  check(!b.busy, `${tag}: no busy field in the first 150 ms ${pyrepr(b)}`);
  await pg.clock.runFor(200);
  b = await st();
  check(b.busy && b.spin, `${tag}: a pending search shows a busy search field ${pyrepr(b)}`);
  await pg.screenshot({ path: path.join(V.dir, "vbusy-graph.png") });
  await hold.release();
  await pg.waitForFunction(`() => { const l = [...document.querySelectorAll('.gv-search')].find((x) => x.offsetParent); return !l.classList.contains('busy') && l.parentElement.querySelectorAll('.gv-ri').length > 0; }`);
  check(true, `${tag}: the result clears the busy field`);
  hold = new Hold();
  await pg.fill(`${box} .gv-search input`, "fan");
  await pg.clock.runFor(130);
  await wait_for(hold.hit.wait(), 8);
  await pg.clock.runFor(200);
  b = await st();
  check(b.busy, `${tag}: the failing search shows busy while pending ${pyrepr(b)}`);
  await hold.routes.shift().fulfill({ status: 400, contentType: "application/json", body: JSON.stringify({ error: "search index unavailable" }) });
  await pg.waitForFunction(`() => { const l = [...document.querySelectorAll('.gv-search')].find((x) => x.offsetParent); return !l.classList.contains('busy') && l.parentElement.querySelector('.gv-res .wb-err'); }`);
  b = await st();
  check(b.res.includes("search index unavailable"), `${tag}: a server error shows its message ${pyrepr(b)}`);
  check(!truthy(errs), `${tag}: no page errors ` + errs.slice(0, 3).join("; "));
  await ctx.close();
}

async function g_vbusy(V) {
  const browser = await launch();
  try {
    const res = await Promise.allSettled([vb_wb(browser, V, 1440, 900), vb_wb(browser, V, 390, 844), vb_gv(browser, V)]);
    for (const r of res) if (r.status === "rejected") check(false, `vbusy raised ${errmsg(r.reason)}`);
  } finally {
    await browser.close();
  }
}

const CH_FILL = "Lorem ipsum dolor sit amet consectetur adipiscing elit sed eiusmod tempor incididunt ut labore et dolore magna aliqua.";
const CH_COMMENT = "https://example.org/vec/ticket/notes";

function ch_doc(id, label, parts) {
  return `<${VEC}doc/${id}> <http://www.w3.org/2000/01/rdf-schema#label> "${label}" ; a <${VEC}doc/Doc> .\n` + (parts ? `<${VEC}doc/${id}> <${CH_COMMENT}> "${parts.join(" ")}" .\n` : "");
}

async function g_chunks(V) {
  const L = V.lead, R = V.reader;
  const ld = async (g, ttl, replace = false) => {
    const r = await L.post(`/api/load?graph=${g}${replace ? "&replace=1" : ""}`, { content: ttl, headers: { "Content-Type": "text/turtle" } });
    check(r.status_code === 201, `chunks: load ${g} ${r.status_code} ${r.text.slice(0, 200)}`);
  };
  const embed = async () => j(await L.post("/api/admin/embed?chunks=1"));
  const id = (x) => tail(x);
  const triples = async () => {
    const r = await V.sel(L, "SELECT (COUNT(*) AS ?n) WHERE { ?s ?p ?o }");
    return Array.isArray(r) ? parseInt(r[0].n, 10) : -1;
  };
  const docs = async (c, text, k = 400) => {
    const r = await V.sel(c, `SELECT ?t ?s ?p WHERE { ?t quadra:knn (${JSON.stringify(text)} ${k}) . FILTER(STRSTARTS(STR(?t), "${VEC}doc/")) BIND(quadra:similar(?t, ${JSON.stringify(text)}) AS ?s) BIND(quadra:snippet(?t, ${JSON.stringify(text)}) AS ?p) } ORDER BY DESC(?s)`);
    return Array.isArray(r) ? r.map((x) => ({ id: id(x.t), s: parseFloat(x.s), p: x.p ?? null })) : r;
  };
  const usb = "The usb port will drop after a while.";
  await ld("docs", ch_doc("D-1", "Doc one", [CH_FILL, usb, CH_FILL, CH_FILL, usb, CH_FILL]) + ch_doc("D-2", "Doc two") + ch_doc("D-4", "Doc four", [CH_FILL, "Quiet hum near the vents.", CH_FILL]));
  await ld("sealed", `<${VEC}doc/D-2> <${CH_COMMENT}> "${[CH_FILL, "Boot hang seen twice.", CH_FILL].join(" ")}" .\n`);
  await ld("docs3", ch_doc("D-3", "Doc three", [CH_FILL, "Display flicker at night.", CH_FILL]));
  const n0 = await triples();
  let t = mono();
  let e = await embed();
  const ms = (mono() - t) * 1000;
  const c = e.chunks ?? {};
  const rows = await V.db1("select count(*), count(distinct term), max(length(body)), count(*) filter (where src = 0) from pilot_vec.chunk_vec");
  console.log(`  chunks: ${rows[0]} passages for ${rows[1]} terms embedded in ${ms.toFixed(0)} ms`);
  check(!truthy(c.error) && c.size === 120 && c.overlap === 20 && c.whole === 120 && eq(c.properties, [CH_COMMENT]) && rows[0] >= 10 && rows[1] === 4 && rows[2] <= 120 && rows[3] === rows[0],
    `chunks: notes values split into passages of at most 120 characters beside their terms ${pyrepr(c)} ${pyrepr(rows)}`);
  check(n0 === (await triples()), `chunks: no chunk nodes or triples enter the graph ${n0}`);
  let d = await docs(R, "usb drop");
  const d1 = Array.isArray(d) ? d.filter((x) => x.id === "D-1") : [];
  check(Array.isArray(d) && d[0]?.id === "D-1" && d1.length === 1 && d1[0].s > 0.95 && (d1[0].p ?? "").includes("usb port will drop") && d1[0].p.length <= 120,
    `chunks: knn returns the term once, scored by its best passage, with the passage as snippet ${pyrepr(d).slice(0, 400)}`);
  const sa = await V.sel(R, `SELECT ?s ?p WHERE { BIND(quadra:similar(<${VEC}doc/D-1>, "usb drop") AS ?s) BIND(quadra:snippet(<${VEC}doc/D-1>, "usb drop") AS ?p) }`);
  check(Array.isArray(sa) && d1.length === 1 && Math.abs(parseFloat(sa[0].s) - d1[0].s) < 1e-6 && sa[0].p === d1[0].p,
    `chunks: similar() and snippet() without knn agree with the knn hit ${pyrepr(sa)} ${pyrepr(d1)}`);
  const ex = await V.explain(R, 'SELECT ?t WHERE { ?t quadra:knn ("usb drop" 5) }');
  check(!truthy(ex.error) && (ex.sql ?? "").includes("chunk_vec"), `chunks: knn searches passages in the same statement ${pyrepr(ex).slice(0, 300)}`);
  d = await docs(R, "boot hang");
  const dl = await docs(L, "boot hang");
  const r2 = Array.isArray(d) ? d.find((x) => x.id === "D-2") : null, l2 = Array.isArray(dl) ? dl.find((x) => x.id === "D-2") : null;
  check(Array.isArray(d) && !(r2?.p ?? "").includes("Boot") && (l2?.p ?? "").includes("Boot hang seen twice") && l2.s > 0.95,
    `chunks: passages follow the graph of their text: the sealed passage reaches the lead only ${pyrepr(r2)} ${pyrepr(l2)}`);
  const sb = await V.sel(R, `SELECT ?s ?p WHERE { BIND(quadra:similar(<${VEC}doc/D-2>, "boot hang") AS ?s) BIND(quadra:snippet(<${VEC}doc/D-2>, "boot hang") AS ?p) }`);
  check(Array.isArray(sb) && !(sb[0]?.p ?? "").includes("Boot") && !(parseFloat(sb[0]?.s) > 0.95), `chunks: similar() and snippet() skip passages the reader cannot read ${pyrepr(sb)}`);
  await ld("docs3", ch_doc("D-3", "Doc three", [CH_FILL, "Audio crackle at night.", CH_FILL]), true);
  e = await embed();
  d = await docs(R, "audio crackle");
  const dd = await docs(R, "display flicker");
  const a3 = Array.isArray(d) ? d.find((x) => x.id === "D-3") : null, f3 = Array.isArray(dd) ? dd.find((x) => x.id === "D-3") : null;
  const left = await V.db1("select count(*) from pilot_vec.chunk_vec where body like '%flicker%'");
  check((a3?.p ?? "").includes("Audio crackle") && !(f3?.p ?? "").includes("flicker") && left[0] === 0, `chunks: a changed text rebuilds its passages ${pyrepr(a3)} ${pyrepr(f3)} ${left}`);
  const hum = "Quiet hum near the vents.";
  const body = [{ node: `${VEC}doc/D-4`, property: CH_COMMENT, text: hum, vector: word_vec("fan noise") },
    { node: `${VEC}doc/D-4`, property: CH_COMMENT, text: "not in the text", vector: word_vec("fan noise") }].map((x) => JSON.stringify(x) + "\n").join("");
  let r = await V.A.as_("dev-vec-loader").post("/api/vectors?model=pilot-words-16&chunks=1", { content: body, headers: { "Content-Type": "application/x-ndjson" } });
  const im = await j(r);
  const docs0 = V.emb.docs;
  e = await embed();
  const own = await V.db1(`select count(*), min(src), min(body) from pilot_vec.chunk_vec c join pilot_vec.term t on t.id = c.term where t.lex = '${VEC}doc/D-4'`);
  d = await docs(R, "fan noise");
  const f4 = Array.isArray(d) ? d.find((x) => x.id === "D-4") : null;
  check(r.status_code === 207 && im.inserted === 1 && im.rejected === 1 && im.values === 1 && (im.errors ?? [])[0]?.error?.includes("not part of") && eq(own, [1, 1, hum])
    && f4?.p === hum && f4.s > 0.95 && V.emb.docs === docs0, `chunks: precomputed passage vectors load as they are and replace the term's own passages ${r.status_code} ${pyrepr(im).slice(0, 300)} ${pyrepr(own)} ${pyrepr(f4)}`);
  r = await V.A.as_("dev-vec-loader").request("DELETE", "/api/vectors?model=pilot-words-16", { json: { nodes: [`${VEC}doc/D-4`] } });
  e = await embed();
  const back = await V.db1(`select count(*), max(src) from pilot_vec.chunk_vec c join pilot_vec.term t on t.id = c.term where t.lex = '${VEC}doc/D-4'`);
  check(back[0] >= 1 && back[1] === 0, `chunks: dropping loaded passages hands the text back to Quadra's chunking ${pyrepr(back)}`);
  const long = range(60).map((i) => `Part ${i} of a long note about nothing much.`);
  V.emb.slow = 400;
  await ld("docs5", ch_doc("D-5", "Doc five", long));
  const qms = [];
  let st = {};
  try {
    for (const _ of range(4)) {
      t = mono();
      const q = await V.sel(R, 'SELECT ?t WHERE { ?t quadra:knn ("memory leak" 5) }');
      qms.push((mono() - t) * 1000);
      check(Array.isArray(q) && q.length === 5, `chunks: knn answers while passages embed ${pyrepr(q).slice(0, 200)}`);
    }
    st = (await j(await R.get("/api/embeddings"))).chunks ?? {};
  } finally {
    V.emb.slow = 0;
  }
  console.log(`  chunks: knn during background chunk embedding ${qms.map((x) => x.toFixed(0)).join(", ")} ms`);
  check(Math.max(...qms) < 300, `chunks: queries do not wait on chunk embedding ${pyrepr(qms.map((x) => Math.round(x)))} ${pyrepr(st)}`);
  e = await embed();
  const n5 = await V.db1(`select count(*) from pilot_vec.chunk_vec c join pilot_vec.term t on t.id = c.term where t.lex = '${VEC}doc/D-5'`);
  check(n5[0] >= 20 && (st.chunks ?? 0) < (e.chunks?.chunks ?? 0), `chunks: the background queue embeds the long note ${n5} ${st.chunks} -> ${e.chunks?.chunks}`);
  const browser = await launch();
  try {
    const ctx = await browser.newContext({ viewport: { width: 1440, height: 900 } });
    ctx.setDefaultTimeout(8000);
    await ctx.addCookies([{ name: "quadra_token", value: "dev-vec-reader", url: V.base }]);
    await ctx.addInitScript("if (!sessionStorage.getItem('pilot-init')) { sessionStorage.setItem('pilot-init', '1'); localStorage.clear(); }");
    const pg = await ctx.newPage();
    await wb_open(pg, V.base);
    await pg.waitForFunction("() => document.querySelector('#wbmodel').textContent.length > 0");
    const sq = await pseq(pg, "vector");
    await pg.fill("#wbvq", "usb drop");
    await pg.press("#wbvq", "Enter");
    await wait_p(pg, "vector", sq);
    const m = await pg.evaluate("() => [...document.querySelectorAll('.wb-match')].map((e) => [e.dataset.m, (e.querySelector('.l3') || {}).textContent || ''])");
    const hit = m.filter((x) => x[0] === `${VEC}doc/D-1`);
    check(hit.length === 1 && hit[0][1].includes("usb port will drop") && m[0][0] === `${VEC}doc/D-1`, `chunks: the Workbench vector search shows the term once with its passage ${pyrepr(m.slice(0, 4))}`);
    await pg.screenshot({ path: path.join(V.dir, "chunks-wb.png") });
    await ctx.close();
  } finally {
    await browser.close();
  }
}

const VEC_GROUPS = ["hnsw", "readonly", "extvec", "cuts", "novec", "vbusy", "chunks", "halfvec"];

async function run_vec(groups, db, port) {
  const V = new Vec(db, port);
  try {
    let t = mono();
    await V.start();
    console.log(`vec setup ${(mono() - t).toFixed(1)}s, server ${V.base}`);
    for (const [g, fn] of [["hnsw", g_hnsw], ["readonly", g_readonly], ["extvec", g_extvec], ["cuts", g_cuts], ["novec", g_novec], ["vbusy", g_vbusy], ["chunks", g_chunks], ["halfvec", g_halfvec]]) {
      if (!py_in(g, groups)) continue;
      t = mono();
      try {
        await fn(V);
      } catch (e) {
        check(false, `group ${g} raised ${errmsg(e)}`);
      }
      console.log(`group ${g} ${(mono() - t).toFixed(1)}s`);
    }
  } finally {
    await V.close();
  }
}

const QG = "https://example.org/fw/graph/";
const QL = "http://www.w3.org/2000/01/rdf-schema#label";
const QREL = "https://example.org/fw/component/feeds";
const QDATA = {
  "hw/power": `@prefix comp: <${COMP}> .
@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .
comp:Q-1 rdfs:label "Rail stays on after suspend" ; comp:feeds comp:Q-2 .
comp:Q-2 rdfs:label "Rail sequencing"@en ; comp:feeds <https://example.org/fw/reg/Q-9> .
comp:Q-3 rdfs:label "Fan curve ✓" ; comp:size "42"^^<http://www.w3.org/2001/XMLSchema#integer> ; comp:feeds [ rdfs:label "anon" ] .
`,
  "hw/regdb": `@prefix reg: <https://example.org/fw/reg/> .
@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .
reg:Q-9 rdfs:label "Restricted rail register" ; <https://example.org/fw/component/feeds> reg:Q-10 .
reg:Q-10 rdfs:label "Restricted clock register" .
`,
  "source/moda-code": `@prefix code: <https://example.org/fw/moda/code/> .
@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .
code:Q-5 rdfs:label "Rail driver after fix" .
`,
  "feature/moda": `@prefix moda: <https://example.org/fw/moda/> .
@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .
moda:Q-7 rdfs:label "Rail feature spec" .
`,
};

class Query {
  constructor(db, port, schema = "pilot_query", name = "query", config = null) {
    [this.db, this.schema, this.name] = [db, schema, name];
    this.port = free_port(port);
    this.base = `http://127.0.0.1:${this.port}`;
    this.dir = path.join(SHOTS, name);
    makedirs(this.dir);
    this.config = config ? config(this.dir) : path.join(ROOT, FIXTURE_CONFIG);
    this.env = { ...process.env, QUADRA_PG_URL: db, QUADRA_SCHEMA: schema, QUADRA_CONFIG: this.config };
    this.proc = null;
    this.A = null;
  }

  async cli(...args) {
    return await run(cli_cmd("--schema", this.schema, ...args), { cwd: ROOT, env: this.env });
  }

  async start(data = QDATA, seed = null) {
    let r = await this.cli("init", "--reset");
    check(r.returncode === 0, `${this.name}: init scratch schema ${r.stderr.slice(-300)}`);
    if (seed) await seed(this);
    for (const [k, ttl] of Object.entries(data)) {
      const f = path.join(this.dir, k.replace(/\//g, "-") + ".ttl");
      write(f, ttl);
      r = await this.cli("load", f, "--graph", k);
      check(r.returncode === 0 && r.stdout.includes('"applied": true'), `query: load ${k} ${r.stdout.slice(-200)} ${r.stderr.slice(-200)}`);
    }
    const log = path.join(SHOTS, `server-${this.name}.log`);
    this.proc = popen(cli_cmd("--schema", this.schema, "serve", "--port", String(this.port)), { cwd: ROOT, env: this.env, log });
    if (!(await wait_http(this.base + "/api/login/fixtures", this.proc))) {
      throw new Error(`${this.name} server did not start ` + read(log).slice(-500));
    }
    this.A = new Api(this.base);
  }

  async close() {
    if (this.A) await this.A.close();
    if (this.proc) {
      this.proc.terminate();
      try {
        await this.proc.wait(5);
      } catch {
        this.proc.kill();
      }
    }
  }

  async sel(q, token = "dev-admin", params = null, headers = null, stream = true) {
    const h = { "Content-Type": "application/sparql-query", Accept: stream ? "application/sparql-results+json" : "application/json", ...(headers || {}) };
    const r = await this.A.as_(token).post("/sparql", { content: q, params: params || {}, headers: h });
    if (r.status_code !== 200) return [r.status_code, r.text.slice(0, 300)];
    const b = r.json();
    if (py_in("boolean", b)) return [200, b.boolean];
    if (py_in("results", b)) return [200, sorted(b.results.bindings.map((x) => b.head.vars.map((v) => (x[v] ?? {}).value ?? null)))];
    const rows = "rows" in b ? b.rows : (b.triples ?? []);
    return [200, sorted(rows.map((row) => row.map((x) => (typeof x === "string" && x && x.startsWith("<") ? x.slice(1, -1) : x))))];
  }

  async labels(token = "dev-admin", params = null, headers = null, where = "") {
    const [st, rows] = await this.sel(`SELECT ?s WHERE { ?s <${QL}> ?l ${where} }`, token, params, headers);
    return st === 200 ? sorted(rows.map((r) => r[0].split("/").at(-1))) : [st, rows];
  }

  async sql(q, asof = null, person = "admin") {
    const r = await run(cli_cmd("--schema", this.schema, "sql", "--person", person, ...(asof ? ["--asof", asof] : []), q), { cwd: ROOT, env: this.env });
    return r.returncode === 0 ? r.stdout : `error ${r.stderr.slice(-300)}`;
  }
}

async function g_qvalid(Q) {
  const a = Q.A.as_("dev-admin");
  let r = await Q.A.as_("dev-contributor").post("/api/graphs/validity", { json: { graphs: [{ graph: "hw/power", valid_to: "2026-01-01" }] } });
  check(r.status_code === 403, `qvalid: only the board sets graph validity ${r.status_code}`);
  r = await a.post("/api/graphs/validity", { json: { graphs: [{ graph: "hw/power", valid_from: "2026-06-01", valid_to: "2026-01-01" }] } });
  check(r.status_code === 400 && r.text.includes("before"), `qvalid: valid_from after valid_to is refused ${r.status_code} ${r.text.slice(0, 120)}`);
  r = await a.post("/api/graphs/validity", { json: { graphs: [
    { graph: "hw/power", valid_from: "2026-01-01", valid_to: "2026-06-01T00:00:00Z", keys: ["CASE-1", "CASE-2"] },
    { graph: QG + "source/moda-code", valid_from: "2026-05-01T00:00:00+00:00" },
    { graph: "feature/moda", keys: ["CASE-3"] }] } });
  check(r.status_code === 200 && r.json()?.updated === 3, `qvalid: the board sets validity for three graphs ${r.status_code} ${r.text.slice(0, 200)}`);
  r = await a.get("/api/graphs/validity", { params: [["graph", "hw/power"], ["graph", "source/moda-code"]] });
  const it = {};
  for (const x of (await j(r))?.items ?? []) it[x.graph] = x;
  check(((it["hw/power"] ?? {}).valid_from ?? "").startsWith("2026-01-01") && (it["hw/power"].valid_to ?? "").startsWith("2026-06-01")
    && eq(it["hw/power"].keys, ["CASE-1", "CASE-2"]) && (it["source/moda-code"] ?? {}).valid_to == null,
  `qvalid: validity reads back per graph ${pyrepr(it)}`);
  const allq = await Q.labels();
  check(allq.length === 8 && ["Q-1", "Q-5", "Q-7", "Q-9"].every((x) => allq.join(" ").includes(x)), `qvalid: no asof sees every graph ${pyrepr(allq)}`);
  const march = await Q.labels(undefined, { asof: "2026-03-01" });
  check(py_in("Q-1", march) && !py_in("Q-5", march) && py_in("Q-7", march), `qvalid: asof 2026-03-01 sees the power graph, not the later code graph ${pyrepr(march)}`);
  const july = await Q.labels(undefined, { asof: "2026-07-01T12:00:00Z" });
  check(!py_in("Q-1", july) && py_in("Q-5", july) && py_in("Q-9", july), `qvalid: asof 2026-07-01 drops the expired power graph and sees the code graph ${pyrepr(july)}`);
  const edge = await Q.labels(undefined, { asof: "2026-06-01T00:00:00Z" });
  check(!py_in("Q-1", edge), `qvalid: valid_to is exclusive ${pyrepr(edge)}`);
  const hid = await Q.labels(undefined, { hide: "CASE-2,CASE-3" });
  check(!py_in("Q-1", hid) && !py_in("Q-7", hid) && py_in("Q-5", hid), `qvalid: hide drops graphs carrying a hidden key ${pyrepr(hid)}`);
  const pg = QG + "hw/power";
  let [st, b] = await Q.sel(`ASK { GRAPH <${pg}> { ?s ?p ?o } }`, undefined, { asof: "2026-07-01" });
  const [st2, b2] = await Q.sel(`SELECT ?s FROM NAMED <${pg}> WHERE { GRAPH ?g { ?s ?p ?o } }`, undefined, { asof: "2026-07-01" });
  const [st3, b3] = await Q.sel(`SELECT ?s FROM <${pg}> WHERE { ?s ?p ?o }`, undefined, { hide: "CASE-1" });
  check(b === false && eq(b2, []) && eq(b3, []), `qvalid: GRAPH, FROM NAMED and FROM cannot reach a hidden graph ${pyrepr(b)} ${pyrepr(b2)} ${pyrepr(b3)}`);
  const hd = await Q.labels(undefined, { asof: "2026-07-01" }, { "X-Quadra-Asof": "2026-03-01" });
  check(py_in("Q-1", hd) && !py_in("Q-5", hd), `qvalid: the X-Quadra-Asof header wins over the asof parameter ${pyrepr(hd)}`);
  const hh = await Q.labels(undefined, { hide: "CASE-3" }, { "X-Quadra-Hide": "CASE-1" });
  check(!py_in("Q-1", hh) && !py_in("Q-7", hh), `qvalid: hidden keys from header and parameter add up ${pyrepr(hh)}`);
  [st, b] = await Q.sel(`SELECT ?s WHERE { ?s <${QL}> ?l }`, undefined, { asof: "March" });
  check(st === 400 && pyrepr(b).includes("asof"), `qvalid: a bad asof is refused ${st} ${pyrepr(b).slice(0, 120)}`);
  [st, b] = await Q.sel(`SELECT ?s WHERE { ?s <${QL}> ?l }`, undefined, { asof: "2026-07-01" }, undefined, false);
  check(st === 200 && !b.some((r) => r[0].endsWith("/Q-1")) && b.some((r) => r[0].endsWith("/Q-5")), `qvalid: the capped answer applies asof too ${pyrepr(b)}`);
  const res = await mcp_tool(Q.base, "dev-moda-fw-agent", "quadra_sparql", { query: `SELECT ?s WHERE { ?s <${QL}> ?l }`, size: 100 }, "--asof", "2026-07-01", "--hide", "CASE-3");
  const isdict = (v) => v !== null && typeof v === "object" && !Array.isArray(v);
  const got = sorted((res?.rows ?? []).filter((x) => truthy(x) && isdict(x[0])).map((x) => String("iri" in x[0] ? x[0].iri : ("value" in x[0] ? x[0].value : "")).split("/").at(-1)));
  check(res?.total != null && py_in("Q-5", got) && !py_in("Q-7", got) && !py_in("Q-1", got),
    `qvalid: an MCP client started with --asof/--hide applies them to every query ${pyrepr(got)} ${pyrepr(res).slice(0, 200)}`);
  r = await a.post("/api/query", { json: { query: `SELECT ?s WHERE { ?s <${QL}> ?l }`, size: 100 } });
  check(((await j(r))?.rows ?? []).length === 8, "qvalid: queries without asof are unaffected");
  await a.post("/api/graphs/validity", { json: { graphs: ["hw/power", "source/moda-code", "feature/moda"].map((k) => ({ graph: k })) } });
  check((await Q.labels(undefined, { asof: "2020-01-01" })).length === 8, "qvalid: clearing validity makes graphs visible at any time");
}

async function g_qacl(Q) {
  await Q.labels();
  const [n, mk] = await with_db(Q.db, { autocommit: true }, async (db) => [
    (await db.one("select count(*) from pilot_query.graph_meta"))[0],
    Object.fromEntries(await db.all("select key, marking from pilot_query.graph_meta")),
  ]);
  check(n >= 9 && mk["hw/regdb"] === "restricted" && mk["feature/moda"] === "spec-docs", `qacl: graph_meta mirrors the configured graphs and markings ${n} ${pyrepr(mk)}`);
  const aq = `SELECT ?s WHERE { ?s <${QL}> ?l . OPTIONAL { GRAPH ?g { ?s ?p ?o } } }`;
  const sql = await Q.sql(aq, null, "contributor"), asql = await Q.sql(aq);
  check(sql.includes("sp_acl as not materialized (select id from graph where mc = any(") && sql.includes("in (select id from sp_acl)") && !/\.g in \(\d/.test(sql) && !sql.includes("graph_meta"),
    `qacl: the allowed graphs are one graph-table relation on the marking class the planner probes per pattern, not an id list ${sql.slice(0, 300)}`);
  check(!asql.includes("in (select id from sp_acl)") && !asql.includes("graph_meta") && !asql.startsWith("error"), `qacl: a reader of every marking runs without a graph check ${asql.slice(0, 300)}`);
  const con = await Q.labels("dev-contributor");
  check(py_in("Q-1", con) && !py_in("Q-9", con) && !py_in("Q-10", con) && !py_in("Q-7", con), `qacl: a contributor sees unmarked graphs only ${pyrepr(con)}`);
  const ag = await Q.labels("dev-moda-fw-agent");
  check(py_in("Q-7", ag) && !py_in("Q-9", ag), `qacl: an agent reads the spec-docs graphs of its modules ${pyrepr(ag)}`);
  const rg = QG + "hw/regdb";
  const [, b1] = await Q.sel(`ASK { GRAPH <${rg}> { ?s ?p ?o } }`, "dev-contributor");
  const [, b2] = await Q.sel(`SELECT ?s FROM NAMED <${rg}> WHERE { GRAPH ?g { ?s ?p ?o } }`, "dev-contributor");
  const [, b3] = await Q.sel(`SELECT ?s FROM <${rg}> WHERE { ?s ?p ?o }`, "dev-contributor");
  const [, b4] = await Q.sel(`SELECT ?g WHERE { GRAPH ?g { } }`, "dev-contributor");
  check(b1 === false && eq(b2, []) && eq(b3, []) && !b4.some((r) => (r[0] || "").includes("regdb")) && b4.some((r) => (r[0] || "").includes("power")),
    `qacl: GRAPH, FROM NAMED, FROM and graph listing stay inside the access list ${pyrepr(b1)} ${pyrepr(b2)} ${pyrepr(b3)} ${pyrepr(b4)}`);
  const [, p1] = await Q.sel(`SELECT ?x WHERE { <${COMP}Q-1> <${QREL}>+ ?x }`, "dev-contributor");
  const [, p2] = await Q.sel(`SELECT ?x WHERE { <${COMP}Q-1> <${QREL}>+ ?x }`);
  check(eq(p1.map((r) => r[0].split("/").at(-1)), ["Q-2", "Q-9"]) && p2.length === 3, `qacl: property paths cross into restricted graphs only for readers ${pyrepr(p1)} ${pyrepr(p2)}`);
  const dq = "DESCRIBE <https://example.org/fw/reg/Q-9>";
  const hq = { "Content-Type": "application/sparql-query", Accept: "application/n-triples" };
  const d1 = splitlines((await Q.A.as_("dev-contributor").post("/sparql", { content: dq, headers: hq })).text).filter((x) => x.trim());
  const d2 = splitlines((await Q.A.as_("dev-admin").post("/sparql", { content: dq, headers: hq })).text).filter((x) => x.trim());
  check(eq(d1, []) && d2.length === 2, `qacl: DESCRIBE follows the access list ${pyrepr(d1)} ${pyrepr(d2)}`);
  const [, c1] = await Q.sel(`SELECT (COUNT(*) AS ?n) WHERE { ?s <${QL}> ?l }`, "dev-contributor");
  const [, c2] = await Q.sel(`SELECT (COUNT(*) AS ?n) WHERE { ?s <${QL}> ?l }`, "dev-steward2");
  check(eq(c1, [["5"]]) && eq(c2, [["8"]]), `qacl: counts follow each reader's markings ${pyrepr(c1)} ${pyrepr(c2)}`);
}

async function g_qvis(Q) {
  const a = Q.A.as_("dev-admin");
  const RS = ["Q-7", "Q-9", "Q-10"];
  const clean = (l) => Array.isArray(l) && !RS.some((x) => py_in(x, l));
  let r = await a.post("/api/graphs/validity", { json: { graphs: [{ graph: "hw/regdb", valid_from: "2026-01-01", keys: ["VIS-R"] }, { graph: "hw/power", valid_to: "2026-06-01", keys: ["VIS-P"] }] } });
  check(r.status_code === 200, `qvis: set validity ${r.status_code} ${r.text.slice(0, 200)}`);
  const cuts = [["head", null, null], ["asof", { asof: "2026-03-01" }, null], ["asof again", { asof: "2026-03-01" }, null], ["asof header", null, { "X-Quadra-Asof": "2026-03-02" }],
    ["hide", { hide: "VIS-P" }, null], ["hide and asof", { hide: "VIS-R" }, { "X-Quadra-Asof": "2026-07-01" }], ["asof before restricted", { asof: "2025-06-01" }, null]];
  const bad = [];
  for (const [tag, params, hdr] of cuts) {
    const [c, ad] = await Promise.all([Q.labels("dev-contributor", params, hdr), Q.labels("dev-admin", params, hdr)]);
    const adw = tag === "hide and asof" || tag === "asof before restricted" ? !py_in("Q-9", ad) : py_in("Q-9", ad);
    if (!clean(c) || !adw || !Array.isArray(ad) || (tag === "head" && !py_in("Q-1", c))) bad.push(`${tag} ${pyrepr(c)} ${pyrepr(ad)}`);
  }
  check(!bad.length, `qvis: a reader without the restricted marking gets no restricted rows at head, as-of and hide, while a reader of it does ${pyrepr(bad)}`);
  const n1 = await Q.sel(`SELECT (COUNT(*) AS ?n) WHERE { ?s <${QL}> ?l }`, "dev-contributor", { asof: "2026-03-01" });
  const n2 = await Q.sel(`SELECT (COUNT(*) AS ?n) WHERE { ?s <${QL}> ?l }`, "dev-steward2", { asof: "2026-03-01" });
  check(eq(n1, [200, [["5"]]]) && eq(n2, [200, [["8"]]]), `qvis: counts under a cut follow each reader's markings ${pyrepr(n1)} ${pyrepr(n2)}`);
  const ex = async (tok, hdr) => j(await Q.A.as_(tok, hdr || {}).post("/api/query/explain", { json: { query: `SELECT ?s WHERE { ?s <${QL}> ?l }`, analyze: true } }));
  const plans = await Promise.all([ex("dev-contributor"), ex("dev-contributor", { "X-Quadra-Hide": "VIS-P" }), ex("dev-admin"), ex("dev-admin", { "X-Quadra-Hide": "VIS-P" })]);
  const txt = (e) => JSON.stringify(e?.plan ?? "");
  check(plans.every((e) => e?.plan && !txt(e).includes("graph_meta")) && !plans[2].sql.includes("in (select id from sp_acl)") && plans[1].sql.includes("pg_temp.qv_") && plans[3].sql.includes("pg_temp.qv_")
    && plans[0].sql.includes("mc = any("), `qvis: EXPLAIN shows no graph_meta subplans for any reader or cut ${plans.map((e) => txt(e).slice(0, 160)).join(" | ")}`);
  const mk = await with_db(Q.db, { autocommit: true }, async (db) => {
    const m = (await db.one("select marking from pilot_query.graph_meta where key = 'hw/power'"))[0];
    await db.execute("update pilot_query.graph_meta set marking = 'vis-unknown' where key = 'hw/power'");
    return m;
  });
  await a.post("/api/graphs/validity", { json: { graphs: [{ graph: "feature/moda" }] } });
  const [o1, o2] = await Promise.all([Q.labels("dev-admin"), Q.labels("dev-contributor")]);
  const osql = await ex("dev-admin");
  check(!py_in("Q-1", o1) && py_in("Q-9", o1) && !py_in("Q-1", o2) && clean(o2) && osql.sql.includes("in (select id from sp_acl)"),
    `qvis: a graph with a marking no reader holds is hidden even from a reader of every configured marking ${pyrepr(o1)} ${pyrepr(o2)}`);
  await with_db(Q.db, { autocommit: true }, (db) => db.execute("update pilot_query.graph_meta set marking = %s where key = 'hw/power'", [mk]));
  await a.post("/api/graphs/validity", { json: { graphs: ["hw/power", "hw/regdb", "feature/moda"].map((k) => ({ graph: k })) } });
  const o3 = await Q.labels("dev-admin");
  check(o3.length === 8, `qvis: restoring the marking shows the graph again ${pyrepr(o3)}`);
}

async function g_qfilter(Q) {
  const vol = await with_db(Q.db, { autocommit: true }, (db) => db.one("select provolatile, proparallel from pg_proc where proname = 'sp_vs' limit 1"));
  check(eq(vol, ["s", "s"]), `qfilter: sp_vs is stable and parallel safe ${pyrepr(vol)}`);
  const q = `SELECT ?s WHERE { ?s <${QL}> ?l FILTER(STRSTARTS(STR(?l), "Rail")) }`;
  let sql = await Q.sql(q);
  check(/LEFT JOIN term (tj\w+) ON .*starts_with\(\1\.lex, 'Rail'\)/.test(sql) && !sql.includes("sp_v(") && !sql.includes("sp_vs(") && !sql.includes("sp_f_strstarts"),
    `qfilter: STRSTARTS(STR(?x)) reads the joined term row, no per-row function ${sql.slice(-300)}`);
  sql = await Q.sql(`SELECT ?s WHERE { ?s <${QL}> ?l FILTER(LCASE(?l) != "x") }`);
  check(sql.includes("LEFT JOIN term tj") && !sql.includes("sp_vs(") && !sql.includes("sp_v("), `qfilter: other filters build stored terms from the joined term row ${sql.slice(-200)}`);
  sql = await Q.sql(`SELECT ?s WHERE { ?s <${QL}> ?l BIND(CONCAT(?l, "-zz") AS ?y) FILTER(STRENDS(?y, "-zz")) }`);
  check(sql.includes("sp_f_strends") && !sql.includes("sp_intern(") && !sql.includes("sp_v("), `qfilter: computed values reach the filter unencoded ${sql.slice(-200)}`);

  const both = async (fn, arg, lit, extra = "") => {
    const fast = await Q.labels(undefined, undefined, undefined, `${extra} FILTER(${fn}(${arg}, "${lit}"))`);
    const bound = arg.replaceAll("?l", "?l2");
    const slow = await Q.labels(undefined, undefined, undefined, `${extra} BIND(IF(true, ?l, ?l) AS ?l2) FILTER(${fn}(${bound}, "${lit}"))`);
    return [fast, slow];
  };

  const cases = [[["STRSTARTS", "STR(?l)", "Rail"], ["Q-1", "Q-2", "Q-5", "Q-7"]], [["STRSTARTS", "?l", "Rail"], ["Q-1", "Q-2", "Q-5", "Q-7"]],
    [["CONTAINS", "?l", "register"], ["Q-10", "Q-9"]], [["STRENDS", "?l", "✓"], ["Q-3"]], [["CONTAINS", "STR(?l)", ""], null],
    [["STRENDS", "STR(?l)", "spec"], ["Q-7"]]];
  for (const [[fn, arg, lit], want] of cases) {
    const [fast, slow] = await both(fn, arg, lit);
    check(eq(fast, slow) && (want === null || eq(fast, want)), `qfilter: ${fn}(${arg}, "${lit}") matches the generic path ${pyrepr(fast)} ${pyrepr(slow)} want ${want === null ? "None" : pyrepr(want)}`);
  }
  const SZ = `<${COMP}size>`;
  const nat = [[`FILTER(REGEX(?l, "rail", "i"))`, "sp_f_regex", / ~ sp_re_ok\('rail', 'i'\)/], [`FILTER(CONTAINS(LCASE(?l), "register"))`, "sp_f_lcase", /lex ilike '%register%'/],
    [`FILTER(LCASE(?l) = "fan curve ✓")`, "sp_eq(", /lower\(\w+\.lex\) = 'fan curve ✓'/], [`FILTER(CONTAINS(?l, "register"))`, "sp_f_contains", /lex like '%register%'/],
    [`. ?s ${SZ} ?z FILTER(?z > 40)`, "sp_cmp(", /\.num > '40'::numeric/], [`. ?s ${SZ} ?z FILTER(?z < "2024-01-01T00:00:00Z"^^<http://www.w3.org/2001/XMLSchema#dateTime>)`, "sp_cmp((case", /\.ts < sp_ts_lex\(/]];
  for (const [w, gone, want] of nat) {
    sql = await Q.sql(`SELECT ?s WHERE { ?s <${QL}> ?l ${w} }`);
    check(!sql.includes(gone) && want.test(sql), `qfilter: ${w} compiles to native SQL on the joined term row ${sql.slice(-400)}`);
  }
  const same = async (pre, expr) => {
    const fast = await Q.labels(undefined, undefined, undefined, `${pre} FILTER(${expr})`);
    const slow = await Q.labels(undefined, undefined, undefined, `${pre.replaceAll("?z", "?z0")} BIND(IF(true, ?l, ?l) AS ?l2) BIND(IF(true, ?z0, ?z0) AS ?z2) FILTER(${expr.replaceAll("?l", "?l2").replaceAll("?z", "?z2")})`);
    return [fast, slow];
  };
  const xs = "^^<http://www.w3.org/2001/XMLSchema#";
  const ncases = [["", `REGEX(?l, "rail", "i")`, ["Q-1", "Q-2", "Q-5", "Q-7", "Q-9"]], ["", `REGEX(?l, "^Rail s")`, ["Q-1", "Q-2"]], ["", `REGEX(?l, "(")`, []],
    ["", `REGEX(?l, "rail", "z")`, []], ["", `!REGEX(?l, "(")`, []], ["", `CONTAINS(LCASE(?l), "register")`, ["Q-10", "Q-9"]], ["", `STRSTARTS(UCASE(?l), "RAIL S")`, ["Q-1", "Q-2"]],
    ["", `LCASE(?l) = "rail sequencing"`, []], ["", `LCASE(?l) != "rail sequencing"`, null], ["", `LCASE(?l) = "fan curve ✓"`, ["Q-3"]], ["", `UCASE(?l) = "RAIL FEATURE SPEC"`, ["Q-7"]],
    ["", `?l = "Rail feature spec"`, ["Q-7"]], ["", `?l != "Rail feature spec"`, null], ["", `?l < "S"`, null], ["", `STR(?l) >= "Rail s"`, null], ["", `?l IN ("Rail feature spec", "Fan curve ✓")`, ["Q-3", "Q-7"]],
    [`. ?s ${SZ} ?z`, `?z > 40`, ["Q-3"]], [`. ?s ${SZ} ?z`, `?z = 42.0`, ["Q-3"]], [`. ?s ${SZ} ?z`, `?z = "42"${xs}double>`, ["Q-3"]], [`. ?s ${SZ} ?z`, `?z != "NaN"${xs}double>`, null],
    [`. ?s ${SZ} ?z`, `?z < "abc"`, []], [`. ?s ${SZ} ?z`, `?z != "abc"`, ["Q-3"]], [`. ?s ${SZ} ?z`, `?z < "2024-01-01"${xs}date>`, []], [`. ?s ${SZ} ?z`, `!(?z = "2024-01-01"${xs}date>)`, ["Q-3"]],
    ["", `?l != "2024-01-01T00:00:00Z"${xs}dateTime>`, null], ["", `?l > "2024-01-01T00:00:00"${xs}dateTime>`, []]];
  for (const [pre, expr, want] of ncases) {
    const [f, sl] = await same(pre, expr);
    check(Array.isArray(f) && eq(f, sl) && (want === null || eq(f, want)), `qfilter: ${expr} matches the generic path ${pyrepr(f)} ${pyrepr(sl)} want ${want === null ? "None" : pyrepr(want)}`);
  }
  const fast = await Q.labels(undefined, undefined, undefined, `FILTER(STRSTARTS(?l, "Rail"@en))`);
  check(eq(fast, ["Q-2"]), `qfilter: a language-tagged argument takes the generic path ${pyrepr(fast)}`);
  const [, n1] = await Q.sel(`SELECT ?o WHERE { <${COMP}Q-3> ?p ?o FILTER(!CONTAINS(STR(?o), "zz")) }`);
  const [, n2] = await Q.sel(`SELECT ?o WHERE { <${COMP}Q-3> ?p ?o FILTER(CONTAINS(?o, "4")) }`);
  check(n1.length === 2 && eq(n2, []), `qfilter: blank nodes and typed literals stay errors under NOT and without STR ${pyrepr(n1)} ${pyrepr(n2)}`);
  const [, n3] = await Q.sel(`SELECT ?s WHERE { ?s <${QL}> ?l OPTIONAL { ?s <${COMP}size> ?z } FILTER(!BOUND(?z) || !STRSTARTS(STR(?z), "4")) }`);
  check(n3.length === 7, `qfilter: unbound variables in fast filters behave like the generic path ${n3.length}`);
  const nds = async () => with_db(Q.db, { autocommit: true }, (db) => db.all(`select t.lex, ps.nd, (select count(*) from (select 1 from ${Q.schema}.quad_head q where q.p = ps.p group by q.s, q.o having count(*) > 1) d)
    from ${Q.schema}.pred_stats ps join ${Q.schema}.term t on t.id = ps.p`));
  const f = path.join(Q.dir, "dup.nt");
  write(f, `<${COMP}Q-1> <${COMP}feeds> <${COMP}Q-2> .\n`);
  const ld = await Q.cli("load", f, "--graph", "interface");
  const nd = await nds();
  const by = Object.fromEntries(nd.map((r) => [r[0], parseInt(r[1], 10)]));
  const [, fr] = await Q.sel(`SELECT ?o WHERE { <${COMP}Q-1> <${COMP}feeds> ?o }`);
  check(ld.returncode === 0 && nd.every((r) => r[1] !== null && String(r[1]) === String(r[2])) && by[COMP + "feeds"] === 1 && by["http://www.w3.org/2000/01/rdf-schema#label"] === 0 && fr.length === 1,
    `qfilter: loads record per predicate how many triples sit in more than one graph ${pyrepr(by)} ${fr.length}`);
}

async function run_query(groups, db, port) {
  const Q = new Query(db, port);
  Q.env.QUADRA_VIS_EXCL = "0";
  try {
    let t = mono();
    await Q.start();
    console.log(`query setup ${(mono() - t).toFixed(1)}s, server ${Q.base}`);
    for (const [g, fn] of [["qvalid", g_qvalid], ["qacl", g_qacl], ["qvis", g_qvis], ["qfilter", g_qfilter]]) {
      if (!py_in(g, groups)) continue;
      t = mono();
      try {
        await fn(Q);
      } catch (e) {
        check(false, `group ${g} raised ${errmsg(e)}`);
      }
      console.log(`group ${g} ${(mono() - t).toFixed(1)}s`);
    }
  } finally {
    await Q.close();
  }
}
const QP_G = 20000, QP_NS = 3;
const QP_IDX = [["quad_head_spo", "quad_head_spog", ["s", "p", "o", "g"]], ["quad_head_pos", "quad_head_posg", ["p", "o", "s", "g"]], ["quad_head_osp", "quad_head_ospg", ["o", "s", "p", "g"]]];
const QP_KB = "https://example.org/kb/";
const QP_T0 = new Date(Date.UTC(2024, 0, 1));
const QP_CUT = new Date(QP_T0.getTime() + 5 * Math.trunc(QP_G * 0.84) * 60000).toISOString().replace(".000Z", "+00:00");

function qp_iso(d) {
  return d.toISOString().replace(".000Z", "+00:00");
}

function qp_pydumps(x) {
  if (x === null || x === undefined) return "null";
  if (x === true) return "true";
  if (x === false) return "false";
  if (typeof x === "number") return Number.isFinite(x) ? String(x) : x > 0 ? "Infinity" : x < 0 ? "-Infinity" : "NaN";
  if (typeof x === "string") return JSON.stringify(x).replace(/[\u007f-￿]/g, (ch) => "\\u" + ch.charCodeAt(0).toString(16).padStart(4, "0"));
  if (Array.isArray(x)) return "[" + x.map(qp_pydumps).join(", ") + "]";
  return "{" + Object.entries(x).map(([k, v]) => qp_pydumps(k) + ": " + qp_pydumps(v)).join(", ") + "}";
}

async function qp_seed_sync(db, schema) {
  const rdf = "http://www.w3.org/1999/02/22-rdf-syntax-ns#", rdfs = "http://www.w3.org/2000/01/rdf-schema#";
  return await with_db(db, { autocommit: true }, async (c) => {
    const lib = (await c.one(`select val from ${schema}.meta where key = 'lib'`))[0];
    await c.execute(`set search_path = ${schema}, ${lib}`);
    const fixed = [rdf + "type", rdfs + "label", QP_KB + "Ticket", QP_KB + "status", ...range(8).map((i) => `${QP_KB}status/S${i}`)];
    for (const i of fixed) await c.execute("select sp_intern(row(1, %s, '', '')::rt)", [i]);
    const fid = Object.fromEntries(await c.all("select lex, id from term where kind = 1 and lex = any(%s)", [fixed]));
    const xs = (await c.one("select sp_intern(row(1, 'http://www.w3.org/2001/XMLSchema#string', '', '')::rt)"))[0];
    const a = { b: (await c.one("select coalesce(max(id), 0) + 1 from term"))[0], ng: QP_G + 1, ns: QP_NS, xs };
    a.sb = a.b + a.ng;
    a.lb = a.sb + a.ng * QP_NS;
    await c.execute(`insert into term (id, kind, lex, dt, lang, h) select %(b)s + i - 1, 1, 'urn:x:g/T-' || i, null, '', sp_hash(1, 'urn:x:g/T-' || i, '', '')
                     from generate_series(1, %(ng)s) i`, a);
    await c.execute(`insert into term (id, kind, lex, dt, lang, h)
                     select %(sb)s + (g - 1) * %(ns)s + j, 1, s, null, '', sp_hash(1, s, '', '')
                     from generate_series(1, %(ng)s) g, generate_series(0, %(ns)s - 1) j, lateral (select '` + QP_KB + `T-' || g || '/i' || j as s) x`, a);
    await c.execute(`insert into term (id, kind, lex, dt, lang, h)
                     select %(lb)s + (g - 1) * %(ns)s + j, 3, l, %(xs)s, '', sp_hash(3, l, 'http://www.w3.org/2001/XMLSchema#string', '')
                     from generate_series(1, %(ng)s) g, generate_series(0, %(ns)s - 1) j, lateral (select 'Ticket ' || g || ' item ' || j as l) x`, a);
    await c.execute("select setval('term_seq', (select max(id) from term))");
    a.v = (await c.one("select coalesce(max(id), 0) + 1 from version"))[0];
    await c.execute("insert into version (id, changeset, adds) values (%(v)s, 0, %(ng)s::bigint * %(ns)s * 3)", a);
    await c.execute("insert into graph (id, added_in) select %(b)s + i - 1, %(v)s from generate_series(1, %(ng)s) i", a);
    await c.execute(`insert into graph_meta (gid, iri, key, marking, valid_from, valid_to, keys)
                     select %(b)s + i - 1, 'urn:x:g/T-' || i, 'kb/T-' || i, '', %(t0)s::timestamptz + i * interval '5 minutes',
                            case when i %% 7 = 0 then %(t0)s::timestamptz + (i + 500) * interval '5 minutes' end,
                            case when i = 2 then '{QP-HIDE}'::text[] else '{}' end
                     from generate_series(1, %(ng)s - 1) i`, { ...a, t0: qp_iso(QP_T0) });
    a.q0 = (await c.one("select coalesce(max(id), 0) from quad_head"))[0];
    a.st = fid[QP_KB + "status/S0"];
    const pos = [[fid[rdf + "type"], String(fid[QP_KB + "Ticket"])], [fid[rdfs + "label"], "%(lb)s + (g - 1) * %(ns)s + j"],
      [fid[QP_KB + "status"], "%(st)s + (g + j) %% 8"]];
    for (const [k, [p, o]] of pos.entries()) {
      await c.execute(`insert into quad_head (id, g, s, p, o, added_in)
                          select %(q0)s + ((g - 1) * %(ns)s + j) * 3 + ${k + 1}, %(b)s + g - 1, %(sb)s + (g - 1) * %(ns)s + j, ${p}, ${o}, %(v)s
                          from generate_series(1, %(ng)s) g, generate_series(0, %(ns)s - 1) j`, a);
    }
    await c.execute("select setval('quad_seq', (select max(id) from quad_head))");
    await c.execute("select setval('version_seq', %(v)s)", a);
    await c.execute("delete from pred_stats");
    await c.execute("insert into pred_stats (p, part_group, n, ns, no, nd) select p, 0, count(*), count(distinct s), count(distinct o), 0 from quad_head group by p");
    for (const tb of ["term", "graph", "graph_meta", "quad_head", "quad_hist", "pred_stats", "version"]) await c.execute(`analyze ${tb}`);
    return [(await c.one("select count(*) from graph_meta where starts_with(iri, 'urn:x:g/')"))[0], lib];
  });
}

function* qp_plan_nodes(n) {
  yield n;
  for (const k of n.Plans ?? []) yield* qp_plan_nodes(k);
}

async function qp_migrated(Q, re = /quad indexes migrated (\d+)ms/) {
  const log = path.join(SHOTS, `server-${Q.name}.log`);
  for (let w = 0.02, t = mono(); mono() - t < 30; w = Math.min(w * 2, 1)) {
    const m = read(log).match(re);
    if (m) return parseInt(m[1], 10);
    await asleep(w);
  }
  return null;
}

async function g_qperf(Q) {
  const mig = await qp_migrated(Q);
  await with_db(Q.db, { autocommit: true }, async (db) => {
    const ix = Object.fromEntries(await db.all("select indexname, indexdef from pg_indexes where schemaname = %s and tablename = 'quad_head'", [Q.schema]));
    check(mig !== null && QP_IDX.every(([o, n, cols]) => !(o in ix) && (ix[n] ?? "").endsWith(`(${cols.join(", ")})`)),
      `qperf: a populated store migrates the (s,p,o), (p,o,s), (o,s,p) indexes to covering ones with g at startup (${mig}ms) ${pyrepr(ix)}`);
    const st = await db.all(`select e.stxname, e.stxkind::text, d.stxdmcv is not null and d.stxdndistinct is not null from pg_statistic_ext e join pg_namespace n on n.oid = e.stxnamespace
                             left join pg_statistic_ext_data d on d.stxoid = e.oid where n.nspname = %s order by 1`, [Q.schema]);
    const tg = await db.all(`select attname, attstattarget from pg_attribute where attrelid = '${Q.schema}.quad_head'::regclass and attname in ('p', 'o') order by 1`);
    check(eq(st, [["quad_head_po", "{d,m}", true], ["quad_head_sp", "{d,m}", true]]) && eq(tg, [["o", 1000], ["p", 1000]]),
      `qperf: quad_head carries analysed (p,o) and (s,p) statistics and a raised target on p and o ${pyrepr(st)} ${pyrepr(tg)}`);
  });
  const tg = await qp_migrated(Q, /term trigram index built (\d+)ms/);
  const L0 = "http://www.w3.org/2000/01/rdf-schema#label", m0 = Math.floor(QP_G / 2);
  await with_db(Q.db, { autocommit: true }, async (db) => {
    const ix = await db.all("select indexdef from pg_indexes where schemaname = %s and indexname = 'term_lex_trgm'", [Q.schema]);
    check(tg !== null && ix.length === 1 && /USING gin \(lex (public\.)?gin_trgm_ops\) WHERE \(kind = 3\)/.test(ix[0][0]),
      `qperf: startup builds a trigram index on literal lexical forms after the quad index migration (${tg}ms) ${pyrepr(ix)}`);
    await db.execute(`set search_path = ${Q.schema}, ${Q.lib}`);
    await db.execute("analyze term");
    const fq = {
      contains: [`FILTER(CONTAINS(?l, "Ticket ${m0} item"))`, 3], regex: [`FILTER(REGEX(?l, "ticket ${m0} item [01]$", "i"))`, 2],
      lcase: [`FILTER(LCASE(?l) = "ticket ${m0} item 0")`, 1], lcontains: [`FILTER(CONTAINS(LCASE(?l), "ticket ${m0} item 2"))`, 1],
    };
    for (const [k, [f, nrow]] of Object.entries(fq)) {
      const sql = splitlines((await Q.sql(`SELECT ?s WHERE { ?s <${L0}> ?l ${f} }`)).trim()).at(-1);
      const times = [];
      let ixs = [];
      for (const _ of range(3)) {
        const ex = (await db.one("explain (analyze, format json) " + sql))[0][0];
        times.push(ex["Execution Time"]);
        ixs = [...qp_plan_nodes(ex["Plan"])].filter((x) => x["Index Name"] === "term_lex_trgm").map((x) => x["Node Type"]);
      }
      const best = Math.min(...times);
      const [, fast] = await Q.sel(`SELECT ?s WHERE { ?s <${L0}> ?l ${f} }`);
      const [, slow] = await Q.sel(`SELECT ?s WHERE { ?s <${L0}> ?l BIND(IF(true, ?l, ?l) AS ?l2) ${f.replaceAll("?l", "?l2")} }`);
      check(ixs.length > 0 && best < 50 && fast.length === nrow && eq(fast, slow),
        `qperf: ${k} filter over ${(QP_G * QP_NS).toLocaleString("en-US")} labels reads the trigram index in ${best.toFixed(1)} ms and matches the generic path ${pyrepr(ixs)} ${fast.length} ${slow.length}`);
    }
  });
  const n = Q.seeded;
  check(n === QP_G, `qperf: ${QP_G.toLocaleString("en-US")} prefix graphs carry a validity row, one does not ${n}`);
  const mid = Math.floor(QP_G / 2), last = QP_G + 1;
  const S = `${QP_KB}T-${mid}/i0`;
  const L = "http://www.w3.org/2000/01/rdf-schema#label";
  const qs = {
    lookup: `SELECT ?p ?o WHERE { <${S}> ?p ?o }`,
    bind: `SELECT ?p ?o WHERE { BIND(<${S}> AS ?s) ?s ?p ?o }`,
    bind2: `SELECT ?l ?st WHERE { BIND(<${S}> AS ?s) ?s <${L}> ?l . ?s <${QP_KB}status> ?st }`,
    bindlit: `SELECT ?s WHERE { BIND("Ticket ${mid} item 0" AS ?l) ?s <${L}> ?l }`,
    graph: `SELECT ?g WHERE { GRAPH ?g { <${S}> ?p ?o } }`,
  };
  await with_db(Q.db, { autocommit: true }, async (db) => {
    await db.execute(`set search_path = ${Q.schema}, ${Q.lib}`);
    for (const [k, q] of Object.entries(qs)) {
      let sqll = splitlines((await Q.sql(q, QP_CUT)).trim()).slice(-1);
      if (!sqll.length) sqll = [""];
      const sql = sqll[0];
      if (!(sql.startsWith("select") || sql.startsWith("with"))) {
        check(false, `qperf: ${k} translates ${sql.slice(0, 300)}`);
        continue;
      }
      const plan = (await db.one("explain (format json) " + sql))[0][0]["Plan"];
      const seqs = sorted(new Set([...qp_plan_nodes(plan)].filter((x) => x["Node Type"] === "Seq Scan" || x["Node Type"] === "CTE Scan").map((x) => x["Relation Name"] ?? null).filter((x) => x !== null)));
      check(!seqs.length, `qperf: ${k} at an asof cut reads graphs, validity rows and quads by index, no full scan ${pyrepr(seqs)}`);
      const times = [];
      let qh = [];
      for (const _ of range(3)) {
        const ex = (await db.one("explain (analyze, format json) " + sql))[0][0];
        times.push(ex["Execution Time"]);
        qh = [...qp_plan_nodes(ex["Plan"])].filter((x) => x["Relation Name"] === "quad_head").map((x) => [x["Node Type"], x["Index Name"], x["Heap Fetches"] ?? null]);
      }
      const [pages, vis] = await db.one(`select relpages, relallvisible from pg_class where oid = '${Q.schema}.quad_head'::regclass`);
      check(qh.length && qh.every(([t, , hf]) => t === "Index Only Scan" && (hf === 0 || vis < pages)), `qperf: ${k} reads quad_head by index only, no heap fetches on all-visible pages ${pyrepr(qh)} ${vis}/${pages}`);
      const best = Math.min(...times);
      check(best < 50, `qperf: ${k} runs in ${best.toFixed(1)} ms against ${QP_G.toLocaleString("en-US")} graphs (under 50 ms)`);
    }
    const est = [];
    for (const q of [`SELECT ?s WHERE { ?s <${QP_KB}status> <${QP_KB}status/S3> }`, `SELECT ?s WHERE { ?s a <${QP_KB}Ticket> }`, `SELECT ?o WHERE { <${S}> <${L}> ?o }`]) {
      const ex = (await db.one("explain (analyze, format json) " + splitlines((await Q.sql(q)).trim()).at(-1)))[0][0];
      for (const x of qp_plan_nodes(ex["Plan"])) if (x["Relation Name"] === "quad_head") est.push([x["Plan Rows"], x["Actual Rows"] * x["Actual Loops"]]);
    }
    check(est.length === 3 && est.every(([e, a]) => e <= 2 * Math.max(a, 1) && a <= 2 * Math.max(e, 1)), `qperf: quad_head row estimates sit within 2x of actual rows ${pyrepr(est)}`);
    const bplan = qp_pydumps((await db.one("explain (format json) " + splitlines((await Q.sql(qs.bind)).trim()).at(-1)))[0]);
    check(!bplan.includes("sp_intern") && /"Index Cond": "\(s = '?\d+/.test(bplan), `qperf: a BIND constant becomes the subject key of the triple pattern ${bplan.slice(0, 400)}`);
  });
  const a = { asof: QP_CUT };
  const [st, rows] = await Q.sel(qs.lookup, undefined, a);
  const [st2, rows2] = await Q.sel(qs.bind, undefined, a);
  check(st === 200 && rows.length === 3 && eq(rows, rows2), `qperf: a BIND-bound subject answers like the constant ${st} ${pyrepr(rows)} ${st2} ${pyrepr(rows2)}`);
  const [, r3] = await Q.sel(qs.bind2, undefined, a);
  const [, r4] = await Q.sel(qs.bindlit, undefined, a);
  check(eq(r3, [[`Ticket ${mid} item 0`, `${QP_KB}status/S${mid % 8}`]]) && eq(r4, [[S]]), `qperf: BIND constants join two patterns and bind a literal object ${pyrepr(r3)} ${pyrepr(r4)}`);
  const [, early] = await Q.sel(qs.lookup, undefined, { asof: qp_iso(QP_T0) });
  check(eq(early, []), `qperf: a graph is invisible before its valid_from ${pyrepr(early)}`);
  const gone = `${QP_KB}T-7/i0`;
  const [, g1] = await Q.sel(`SELECT ?o WHERE { <${gone}> <${L}> ?o }`, undefined, a);
  const [, g2] = await Q.sel(`SELECT ?o WHERE { <${gone}> <${L}> ?o }`);
  check(eq(g1, []) && g2.length === 1, `qperf: a graph past its valid_to drops out at the cut and shows without one ${pyrepr(g1)} ${pyrepr(g2)}`);
  const [, h1] = await Q.sel(`SELECT ?o WHERE { BIND(<${QP_KB}T-2/i0> AS ?s) ?s <${L}> ?o }`, undefined, { hide: "QP-HIDE" });
  const [, h2] = await Q.sel(`SELECT ?o WHERE { BIND(<${QP_KB}T-2/i0> AS ?s) ?s <${L}> ?o }`);
  check(eq(h1, []) && h2.length === 1, `qperf: hide keys drop a graph for BIND-bound queries ${pyrepr(h1)} ${pyrepr(h2)}`);
  const [, nm] = await Q.sel(`SELECT ?o WHERE { <${QP_KB}T-${last}/i0> <${L}> ?o }`, undefined, a);
  const [, nmg] = await Q.sel(`SELECT ?g WHERE { GRAPH ?g { <${QP_KB}T-${last}/i0> <${L}> ?o } }`, undefined, a);
  check(eq(nm, [[`Ticket ${last} item 0`]]) && eq(nmg, [[`urn:x:g/T-${last}`]]), `qperf: a prefix graph without a validity row stays visible at any cut ${pyrepr(nm)} ${pyrepr(nmg)}`);
  const [, cnt] = await Q.sel(`SELECT (COUNT(*) AS ?n) WHERE { ?s <${L}> ?l }`, undefined, a);
  const t0 = QP_T0.getTime(), cut = new Date(QP_CUT).getTime();
  let nv = 0;
  for (let i = 1; i <= QP_G; i++) {
    if (t0 + 5 * i * 60000 <= cut && !(i % 7 === 0 && t0 + 5 * (i + 500) * 60000 <= cut)) nv++;
  }
  const want = nv * QP_NS + QP_NS;
  check(eq(cnt, [[String(want)]]), `qperf: a full count at the cut covers exactly the graphs valid then ${pyrepr(cnt)} ${want}`);
  const cq = `CONSTRUCT { <${S}> <${QP_KB}due> "2025-01-31"^^<http://www.w3.org/2001/XMLSchema#date> } WHERE { }`;
  for (const acc of ["*/*", "text/turtle"]) {
    const r = await Q.A.as_("dev-admin").post("/sparql", { content: cq, headers: { "Content-Type": "application/sparql-query", Accept: acc } });
    const stripped = r.text.replace(/<[^>]*>|@prefix[^\n]*|"(?:[^"\\\\]|\\\\.)*"(?!\^)/g, "");
    const used = sorted(new Set([...stripped.matchAll(/(?<![\w<"])([A-Za-z][\w\-.]*):(?!\/\/)/g)].map((m) => m[1])));
    const declared = [...r.text.matchAll(/@prefix ([\w\-.]*):/g)].map((m) => m[1]);
    const short = acc === "*/*";
    check(r.status_code === 200 && (!short || (r.text.includes("xsd:date") && r.text.includes("@prefix xsd: <http://www.w3.org/2001/XMLSchema#>"))) && used.every((x) => declared.includes(x)),
      `qperf: Turtle (${acc}) declares xsd and every prefix it uses ${pyrepr(used)} ${pyrepr(declared)} ${r.text.slice(0, 300)}`);
  }
}

async function g_qjoin(Q) {
  const T = "http://www.w3.org/1999/02/22-rdf-syntax-ns#type", L = "http://www.w3.org/2000/01/rdf-schema#label";
  const S = `${QP_KB}T-777/i1`, ST = (g, j) => `${QP_KB}status/S${(g + j) % 8}`;
  const fwd = `SELECT ?s ?st WHERE { ?s <${L}> "Ticket 777 item 1" . ?s a <${QP_KB}Ticket> . ?s <${QP_KB}status> ?st }`;
  const rev = `SELECT ?s ?st WHERE { ?s a <${QP_KB}Ticket> . ?s <${QP_KB}status> ?st . ?s <${L}> "Ticket 777 item 1" }`;
  const want = [[S, ST(777, 1)]];
  await qp_migrated(Q);
  const probe = async (db, q, tag) => {
    const sql = splitlines((await Q.sql(q)).trim()).at(-1) ?? "";
    const plan = (await db.one("explain (format json) " + sql))[0][0]["Plan"];
    const scans = [...qp_plan_nodes(plan)].filter((x) => x["Relation Name"] === "quad_head").map((x) => `${x["Node Type"]}:${x["Index Name"] ?? ""}`);
    const t = [];
    for (const _ of range(3)) t.push((await db.one("explain (analyze, format json) " + sql))[0][0]["Execution Time"]);
    check(scans.length >= 3 && scans.every((x) => /^Index (Only )?Scan:quad_head_(spog|posg|ospg)$/.test(x)) && Math.min(...t) < 5,
      `qjoin: ${tag} probes quad_head by index for every pattern in ${Math.min(...t).toFixed(2)} ms ${pyrepr(scans)}`);
    return sql;
  };
  await with_db(Q.db, { autocommit: true }, async (db) => {
    await db.execute(`set search_path = ${Q.schema}, ${Q.lib}`);
    await db.execute("set join_collapse_limit = 1");
    const sql = await probe(db, rev, "a star written selective-last");
    check(/from quad_head q\d+ cross join quad_head q\d+ cross join quad_head q\d+ where/.test(sql) && !sql.includes("select distinct x.") && !/select distinct q/.test(sql),
      `qjoin: patterns without duplicate triples join quad_head directly ${sql.slice(-400)}`);
  });
  let [st, a] = await Q.sel(fwd), [, b] = await Q.sel(rev);
  check(st === 200 && eq(a, want) && eq(b, want), `qjoin: both pattern orders answer the same row ${pyrepr(a)} ${pyrepr(b)}`);
  const f = path.join(Q.dir, "dup.nt");
  write(f, `<${S}> <${T}> <${QP_KB}Ticket> .\n<${S}> <${QP_KB}status> <${ST(777, 1)}> .\n`);
  const ld = await Q.cli("load", f, "--graph", "urn:x:g/T-778");
  check(ld.returncode === 0, `qjoin: load a copy of two triples into a second graph ${ld.stdout.slice(-200)} ${ld.stderr.slice(-200)}`);
  await with_db(Q.db, { autocommit: true }, async (db) => {
    await db.execute(`set search_path = ${Q.schema}, ${Q.lib}`);
    await db.execute("set join_collapse_limit = 1");
    const nd = Object.fromEntries(await db.all("select t.lex, ps.nd from pred_stats ps join term t on t.id = ps.p"));
    check(String(nd[T]) === "1" && String(nd[L]) === "0", `qjoin: pred_stats counts the copied triples ${pyrepr(nd)}`);
    const sql = await probe(db, rev, "a star with copied triples");
    check(/lateral \(select distinct x\.s, x\.p, x\.o from quad_head x where (x\.g in \(select id from sp_acl\)|true) and x\.s = q/.test(sql),
      `qjoin: a pattern with copied triples dedupes per probe ${sql.slice(-500)}`);
  });
  [, a] = await Q.sel(fwd);
  [, b] = await Q.sel(rev);
  check(eq(a, want) && eq(b, want), `qjoin: a triple in two graphs answers once ${pyrepr(a)} ${pyrepr(b)}`);
  let n2 = 0;
  for (let g = 1; g <= QP_G + 1; g++) for (let j = 0; j < QP_NS; j++) n2 += (g + j) % 8 === 2 ? 1 : 0;
  const K = QP_KB, cases = [
    ["COUNT over a join", `SELECT (COUNT(*) AS ?n) WHERE { ?s a <${K}Ticket> . ?s <${K}status> <${K}status/S2> }`, [[String(n2)]]],
    ["OPTIONAL group", `SELECT ?s ?t WHERE { ?s <${L}> "Ticket 777 item 1" OPTIONAL { ?s a ?t . ?s <${K}status> ?x } }`, [[S, K + "Ticket"]]],
    ["MINUS group", `SELECT ?s WHERE { VALUES ?l { "Ticket 777 item 0" "Ticket 777 item 1" "Ticket 777 item 2" } ?s <${L}> ?l MINUS { ?s a <${K}Ticket> . ?s <${K}status> <${ST(777, 1)}> } }`,
      [[`${K}T-777/i0`], [`${K}T-777/i2`]]],
    ["subquery with LIMIT", `SELECT ?s ?t WHERE { { SELECT ?s ?t WHERE { ?s <${L}> "Ticket 777 item 1" . ?s a ?t } LIMIT 5 } }`, [[S, K + "Ticket"]]],
    ["GROUP BY", `SELECT ?t (COUNT(?s) AS ?n) WHERE { ?s <${L}> ?l . ?s a ?t . ?s <${K}status> <${ST(777, 1)}> FILTER(STRSTARTS(?l, "Ticket 777 ")) } GROUP BY ?t`, [[K + "Ticket", "1"]]],
    ["two FROM graphs", `SELECT ?t ?x FROM <urn:x:g/T-777> FROM <urn:x:g/T-778> WHERE { <${S}> a ?t . <${S}> <${K}status> ?x }`, [[K + "Ticket", ST(777, 1)]]],
  ];
  for (const [tag, q, w] of cases) {
    const [s2, r] = await Q.sel(q);
    check(s2 === 200 && eq(r, w), `qjoin: ${tag} sees each triple once ${s2} ${pyrepr(r).slice(0, 300)}`);
  }
  const I = (n) => `<${K}T-777/i${n}>`, PS = [T, `${K}status`];
  const vq = `SELECT ?s ?p ?o WHERE { VALUES ?s { ${I(0)} ${I(1)} } VALUES ?p { <${T}> <${K}status> } ?s ?p ?o }`;
  const uq = `SELECT ?s ?p ?o WHERE { ${[0, 1].flatMap((i) => PS.map((p) => `{ ${I(i)} <${p}> ?o BIND(${I(i)} AS ?s) BIND(<${p}> AS ?p) }`)).join(" UNION ")} }`;
  const oq = `SELECT ?s ?p ?o WHERE { VALUES ?s { ${I(0)} ${I(1)} } ?s a <${K}Ticket> OPTIONAL { VALUES ?p { <${K}status> } ?s ?p ?o } }`;
  await with_db(Q.db, { autocommit: true }, async (db) => {
    await db.execute(`set search_path = ${Q.schema}, ${Q.lib}`);
    await db.execute("set join_collapse_limit = 1");
    const sql = splitlines((await Q.sql(vq)).trim()).at(-1) ?? "";
    const plan = (await db.one("explain (format json) " + sql))[0][0]["Plan"];
    const scans = [...qp_plan_nodes(plan)].filter((x) => x["Relation Name"] === "quad_head").map((x) => `${x["Node Type"]}:${x["Index Name"] ?? ""}:${x["Index Cond"] ?? ""}`);
    check(/q\d+\.s in \(\d+, \d+\)/.test(sql) && /q\d+\.p in \(\d+, \d+\)/.test(sql) && scans.length && scans.every((x) => /^Index (Only )?Scan:quad_head_(spog|posg):.*ANY/.test(x)),
      `qjoin: VALUES-bound subject and predicate key the quad_head index scan ${pyrepr(scans)} ${sql.slice(-400)}`);
  });
  const [sv, rv] = await Q.sel(vq), [, ru] = await Q.sel(uq), [so, ro] = await Q.sel(oq);
  check(sv === 200 && rv.length === 4 && eq(rv, ru), `qjoin: VALUES-bound subject and predicate answer like the UNION of constants ${pyrepr(rv)} ${pyrepr(ru)}`);
  check(so === 200 && eq(ro, [[I(0).slice(1, -1), `${K}status`, ST(777, 0)], [I(1).slice(1, -1), `${K}status`, ST(777, 1)]]), `qjoin: VALUES inside OPTIONAL binds only there ${pyrepr(ro)}`);
}

async function run_qperf(groups, db, port) {
  const Q = new Query(db, port, "pilot_qperf", "qperf", srv_config);

  async function seed(Q) {
    [Q.seeded, Q.lib] = await qp_seed_sync(db, Q.schema);
    await with_db(db, { autocommit: true }, async (c) => {
      await c.execute(`set search_path = ${Q.schema}`);
      for (const [o, n, cols] of QP_IDX) await c.execute(`drop index ${n}; create index ${o} on quad_head (${cols.slice(0, 3).join(", ")})`);
      await c.execute("drop statistics quad_head_po; drop statistics quad_head_sp; delete from meta where key = 'app_schema'");
    });
  }
  try {
    let t = mono();
    await Q.start({}, seed);
    console.log(`qperf setup ${(mono() - t).toFixed(1)}s, server ${Q.base}`);
    for (const [g, fn] of [["qperf", g_qperf], ["qjoin", g_qjoin]]) {
      if (!groups.includes(g)) continue;
      t = mono();
      try {
        await fn(Q);
      } catch (e) {
        check(false, `group ${g} raised ${errmsg(e)}`);
      }
      console.log(`group ${g} ${(mono() - t).toFixed(1)}s`);
    }
  } finally {
    await Q.close();
  }
}

const KB_G = "urn:x:g/";
const KB_N = 2000;

function srv_config(d) {
  let t = read(path.join(ROOT, FIXTURE_CONFIG));
  t = t.replace("modules:\n", () => 'modules:\n  kb:\n    label: KB tickets\n    steward: ontology-board\n    default_status: released\n    marking: restricted\n    graph_prefix: "urn:x:g/*"\n');
  const p = path.join(d, "config.yaml");
  write(p, t);
  return p;
}

function local_ontology_files(d, ext_classes) {
  const src = path.join(ROOT, "examples", "two-teams", "ontologies");
  for (const [name, ver] of [["ce", "v1.1.0"], ["upper", "v1.0.0"]]) {
    const od = path.join(d, name);
    makedirs(od);
    for (const n of fs.readdirSync(path.join(src, name, ver))) {
      let t = read(path.join(src, name, ver, n));
      if (n === "ontology.yaml") t = t.replace(/imports:\n(  - .*\n?)+/g, () => "imports:\n  - {local: '..\\upper'}\n");
      write(path.join(od, n), t);
    }
  }
  write(path.join(d, "ext.ttl"), "@prefix ext: <https://example.org/onto/ext#> .\n@prefix owl: <http://www.w3.org/2002/07/owl#> .\n@prefix rdfs: <http://www.w3.org/2000/01/rdf-schema#> .\n"
    + ext_classes.map((c) => `ext:${c} a owl:Class ; rdfs:label "${c}" .\n`).join(""));
  let t = read(path.join(ROOT, "examples", "two-teams", "ce.yaml"));
  t = t.replace(/ontology:\n(  .*\n)+/g, () => `ontology:\n  local: ./ce\n  imports:\n    - {local: '${path.join(d, "ext.ttl")}', name: ext, prefix: ext, namespace: "https://example.org/onto/ext#"}\n`);
  t = t.replace(/catalog:\n(  .*\n)+/g, "");
  t = t.replace(/embeddings:\n(  .*\n)+/g, "");
  const p = path.join(d, "config.yaml");
  write(p, t);
  return p;
}

class Srv {
  constructor(db, port) {
    this.db = db;
    this.dir = path.join(SHOTS, "srv");
    makedirs(this.dir);
    this.port = free_port(port);
    this.lport = free_port(this.port + 1);
    this.base = `http://127.0.0.1:${this.port}`;
    this.lbase = `http://127.0.0.1:${this.lport}`;
    this.cfg = srv_config(this.dir);
    this.ldir = path.join(this.dir, "lonto");
    this.lcfg = local_ontology_files(this.ldir, ["Widget"]);
    this.env = { ...process.env, QUADRA_PG_URL: db };
    delete this.env.QUADRA_ENGINES;
    this.procs = {};
    this.apis = [];
  }

  async cli(schema, cfg, ...args) {
    return await run(cli_cmd("--schema", schema, "--config", cfg, ...args), { cwd: ROOT, env: this.env });
  }

  async serve(name, schema, cfg, port) {
    await this.stop(name);
    const log = path.join(SHOTS, `server-${name}.log`);
    const p = popen(cli_cmd("--schema", schema, "--config", cfg, "serve", "--port", String(port)), { cwd: ROOT, env: this.env, log });
    this.procs[name] = p;
    if (!(await wait_http(`http://127.0.0.1:${port}/api/login/fixtures`, p))) throw new Error(`${name} server did not start ` + read(log).slice(-600));
    const a = new Api(`http://127.0.0.1:${port}`);
    this.apis.push(a);
    return a;
  }

  async stop(name) {
    const p = this.procs[name];
    delete this.procs[name];
    if (p) await p.stop(5);
  }

  async start(groups) {
    const r = await this.cli("pilot_srv", this.cfg, "init", "--reset");
    check(r.returncode === 0, `srv: init scratch schema ${r.stderr.slice(-300)}`);
    this.A = await this.serve("srv", "pilot_srv", this.cfg, this.port);
    this.c = this.A.as_("dev-admin");
  }

  async close() {
    for (const a of this.apis) await a.close();
    for (const n of Object.keys(this.procs)) await this.stop(n);
  }

  async count(c, q) {
    const r = await c.post("/sparql", { content: q, headers: { "Content-Type": "application/sparql-query", Accept: "application/sparql-results+json" } });
    const b = r.status_code === 200 ? r.json().results.bindings : [];
    return truthy(b) ? parseInt(b[0].n.value, 10) : null;
  }
}

async function g_gprefix(S) {
  const c = S.c;
  const nq = path.join(S.dir, "kb.nq");
  let body = "";
  for (const i of range(KB_N)) body += `<urn:x:t/T-${i}> <urn:x:p/title> "Ticket ${i}" <${KB_G}T-${i}> .\n<urn:x:t/T-${i}> <urn:x:p/rank> "${i}" <${KB_G}T-${i}> .\n`;
  body += `<urn:x:t/T-z> <urn:x:p/title> "Dated" <${KB_G}2026/T-z:1> .\n<urn:x:t/T-z> <urn:x:p/rank> "0" <${KB_G}2026/T-z:1> .\n`;
  write(nq, body);
  let r = await S.cli("pilot_srv", S.cfg, "load", nq);
  const res = r.stdout.trim() ? JSON.parse(splitlines(r.stdout.trim()).at(-1)) : {};
  check(truthy(res.applied) && res.adds === 2 * KB_N + 2 && res.graphs === KB_N + 1,
    `gprefix: N-Quads into ${KB_N + 1} new graphs under ${KB_G}* load as one version ${pyrepr(res).slice(0, 300)} ${r.stderr.slice(-300)}`);
  const gj = await j(await c.get("/api/graphs?kind=kb"));
  const gs = truthy(gj.items) ? gj.items : [];
  check(gs.length === 1 && gs[0].key === "kb/*" && gs[0].graphs === KB_N + 1 && gs[0].triples === 2 * KB_N + 2 && gs[0].prefix === KB_G,
    `gprefix: /api/graphs lists the prefix once with its graph and triple counts ${pyrepr(gs).slice(0, 300)}`);
  let n = await S.count(c, "SELECT (COUNT(DISTINCT ?g) AS ?n) WHERE { GRAPH ?g { ?s <urn:x:p/title> ?o } }");
  check(n === KB_N + 1, `gprefix: a running server reads graphs another process registered ${n}`);
  n = await S.count(c, `SELECT (COUNT(*) AS ?n) WHERE { GRAPH <${KB_G}2026/T-z:1> { ?s ?p ?o } }`);
  check(n === 2, `gprefix: graph names after the prefix may hold slashes and colons ${n}`);
  write(nq, '<urn:x:t/T-y> <urn:x:p/title> "Outside" <urn:y:g/T-y> .\n');
  r = await S.cli("pilot_srv", S.cfg, "load", nq);
  const bad = r.stdout.trim() ? JSON.parse(splitlines(r.stdout.trim()).at(-1)) : {};
  check((truthy(bad.error) ? bad.error : "").includes("outside its target graphs") && py_in("urn:y:g/T-y", "error" in bad ? bad.error : ""), `gprefix: graphs outside every declared prefix are refused ${pyrepr(bad)}`);
  const up = `INSERT DATA { GRAPH <${KB_G}new-1> { <urn:x:t/N-1> <urn:x:p/title> "New" } }`;
  const v = await j(await c.post("/api/validate", { json: { action: "sparqlUpdate", params: { update: up } } }));
  const rules = (v.checks ?? []).find((x) => x.name === "Rules") ?? {};
  check(truthy(rules) && !(rules.details ?? []).some((d) => d.rule === "known-graph"),
    `gprefix: change sets may write a new graph under the prefix ${pyrepr(v).slice(0, 300)}`);
  const rl = await j(await c.get("/api/rules?tab=graphs"));
  const keys = (rl.graphs ?? []).map((g) => g.key);
  check(keys.includes("kb/*") && !keys.some((k) => k.startsWith("kb/T-")), `gprefix: the rules view lists the prefix, not each graph ${keys.length} ${pyrepr(keys.filter((k) => k.startsWith("kb")).slice(0, 5))}`);
  let nm = await with_db(S.db, { autocommit: true }, async (db) => (await db.one("select count(*) from pilot_srv.graph_meta where starts_with(iri, %s)", [KB_G]))[0]);
  check(nm === 0, `gprefix: graph_meta holds no row per prefix graph ${nm}`);
  const gq = "SELECT (COUNT(DISTINCT ?g) AS ?n) WHERE { GRAPH ?g { ?s <urn:x:p/title> ?o } }";
  const ex = await j(await c.post("/api/query/explain", { json: { query: gq } }));
  const sql = truthy(ex.sql) ? ex.sql : "";
  check(!sql.includes(KB_G) && sql.length < 4000, `gprefix: the graph access check takes no list of prefix graphs ${sql.length} ${sql.slice(0, 300)}`);
  const co = S.A.as_("dev-contributor");
  const [cn, cm] = [await S.count(co, gq), await with_db(S.db, { autocommit: true }, async (db) => (await db.one("select count(*) filter (where c.marking = 'restricted'), count(*) from pilot_srv.graph g join pilot_srv.term t on t.id = g.id left join pilot_srv.quadra_mclass c on c.id = g.mc where starts_with(t.lex, %s)", [KB_G])).map(Number))];
  check(cn === 0 && cm[0] === KB_N + 1 && cm[1] === KB_N + 1, `gprefix: graphs under a restricted prefix carry its marking class and stay hidden from other readers ${cn} ${pyrepr(cm)}`);
  r = await c.post("/api/graphs/validity", { json: { graphs: [{ graph: "kb/T-1", valid_to: "2026-01-01" }, { graph: `${KB_G}T-2`, keys: ["K-1"] }] } });
  check(r.status_code === 200 && r.json().updated === 2, `gprefix: the board sets validity on graphs under a prefix by key or IRI ${r.status_code} ${r.text.slice(0, 200)}`);
  const it = Object.fromEntries(((await j(await c.get("/api/graphs/validity", { params: [["graph", "kb/T-1"], ["graph", `${KB_G}T-3`]] }))).items ?? []).map((x) => [x.graph, x]));
  const i1 = truthy(it["kb/T-1"]) ? it["kb/T-1"] : {};
  const i3 = truthy(it["kb/T-3"]) ? it["kb/T-3"] : {};
  check(("valid_to" in i1 ? i1.valid_to : "").startsWith("2026-01-01") && ("valid_to" in i3 ? i3.valid_to : 1) === null,
    `gprefix: validity reads back for prefix graphs with and without a row ${pyrepr(it)}`);

  async function kcount(params = {}) {
    const r = await c.post("/sparql", { content: gq, params, headers: { "Content-Type": "application/sparql-query", Accept: "application/sparql-results+json" } });
    const b = r.status_code === 200 ? r.json().results.bindings : [];
    return truthy(b) ? parseInt(b[0].n.value, 10) : null;
  }

  const n1 = await kcount(), n2 = await kcount({ asof: "2026-06-01" }), n3 = await kcount({ hide: "K-1" });
  check(n1 === KB_N + 1 && n2 === KB_N && n3 === KB_N, `gprefix: asof and hide apply to graphs under a prefix ${n1} ${n2} ${n3}`);
  const coh = { "Content-Type": "application/sparql-query", Accept: "application/sparql-results+json" };
  const cc = await Promise.all([{ asof: "2026-06-01" }, { hide: "K-1" }].map(async (params) => (await co.post("/sparql", { content: gq, params, headers: coh })).json().results.bindings[0].n.value));
  const hx = await j(await S.A.as_("dev-admin", { "X-Quadra-Hide": "K-1" }).post("/api/query/explain", { json: { query: gq } }));
  check(eq(cc, ["0", "0"]) && (hx.sql ?? "").includes("id <> all('{") && !(hx.sql ?? "").includes("graph_meta"),
    `gprefix: under a cut that drops a few graphs the check lists the dropped ids and other readers still get no restricted graphs ${pyrepr(cc)} ${(hx.sql ?? "").slice(0, 200)}`);
  nm = await with_db(S.db, { autocommit: true }, async (db) => (await db.one("select count(*) from pilot_srv.graph_meta where starts_with(iri, %s)", [KB_G]))[0]);
  check(nm === 2, `gprefix: graph_meta keeps rows only for prefix graphs with validity ${nm}`);
  S.A = await S.serve("srv", "pilot_srv", S.cfg, S.port);
  S.c = S.A.as_("dev-admin");
  n = await S.count(S.c, "SELECT (COUNT(DISTINCT ?g) AS ?n) WHERE { GRAPH ?g { ?s <urn:x:p/title> ?o } }");
  check(n === KB_N + 1, `gprefix: registered graphs survive a restart ${n}`);
}

async function g_localonto(S) {
  const lc = S.lcfg;
  let r = await S.cli("pilot_lonto", lc, "init", "--reset");
  check(r.returncode === 0, `localonto: init with an ontology from local files ${r.stderr.slice(-400)}`);
  let A = await S.serve("lonto", "pilot_lonto", lc, S.lport);
  let c = A.as_("dev-ce-lead");
  let o = await j(await c.get("/api/ontology"));
  const pins = Object.fromEntries((o.pins ?? []).map((p) => [p.name, p]));
  check(eq(new Set(Object.keys(pins)), new Set(["ce", "upper", "ext"])) && Object.values(pins).every((p) => p.ref === "local" && p.commit.startsWith("sha256:")),
    `localonto: the folder, its local import and a single local file pin by content hash ${pyrepr(Object.entries(pins).map(([k, p]) => [k, p.ref, p.commit.slice(0, 14)]))}`);
  const first = (pins.ext ?? {}).commit;
  const tk = "https://example.org/data/ce/ticket/";

  async function ontology_ok(cl, cls) {
    const up = `INSERT DATA { GRAPH <https://example.org/data/ce/graph/tickets> { <${tk}W-${cls}> a <https://example.org/onto/ext#${cls}> ; <http://www.w3.org/2000/01/rdf-schema#label> "w" } }`;
    const v = await j(await cl.post("/api/validate", { json: { action: "sparqlUpdate", params: { update: up } } }));
    return ((v.checks ?? []).find((x) => x.name === "Ontology") ?? {}).state;
  }

  check((await ontology_ok(c, "Widget")) === "success" && (await ontology_ok(c, "Gadget")) === "failure", "localonto: terms from the local file are defined, others are not");
  const ttl = path.join(S.dir, "w.ttl");
  write(ttl, `<${tk}W-1> a <https://example.org/onto/ext#Widget> ; <http://www.w3.org/2000/01/rdf-schema#label> "w" .\n`);
  r = await S.cli("pilot_lonto", lc, "load", ttl, "--graph", "tickets");
  check(r.returncode === 0, `localonto: load data that uses ext:Widget ${r.stdout.slice(-200)} ${r.stderr.slice(-200)}`);
  await S.stop("lonto");
  local_ontology_files(S.ldir, ["Widget", "Gadget"]);
  A = await S.serve("lonto", "pilot_lonto", lc, S.lport);
  c = A.as_("dev-ce-lead");
  o = await j(await c.get("/api/ontology"));
  const second = Object.fromEntries((o.pins ?? []).map((p) => [p.name, p.commit])).ext;
  check(truthy(second) && second !== first && !truthy(o.blocked) && (await ontology_ok(c, "Gadget")) === "success",
    `localonto: a regenerated file pins on restart without a commit ${first} ${second} ${pyrepr(o.blocked).slice(0, 200)}`);
  await S.stop("lonto");
  local_ontology_files(S.ldir, ["Gadget"]);
  A = await S.serve("lonto", "pilot_lonto", lc, S.lport);
  c = A.as_("dev-ce-lead");
  o = await j(await c.get("/api/ontology"));
  const third = Object.fromEntries((o.pins ?? []).map((p) => [p.name, p.commit])).ext;
  const und = ((truthy(o.blocked) ? o.blocked : {}).undefined ?? []).map((u) => (u.term ?? "").split("#").at(-1));
  check(third === second && eq(new Set(und), new Set(["Widget"])) && (await ontology_ok(c, "Widget")) === "success",
    `localonto: a file that drops a used class is held back and the stored pin stays active ${third === second ? "True" : "False"} ${pyrepr(und)}`);
  await S.stop("lonto");
  r = await S.cli("pilot_lonto", lc, "ontology", "apply", "--accept-breaking");
  const out = r.stdout.trim().startsWith("{") ? JSON.parse(r.stdout) : {};
  check(r.returncode === 0 && out.applied === true, `localonto: apply --accept-breaking moves to the new file ${r.stdout.slice(-200)} ${r.stderr.slice(-200)}`);
}

function win_walk(top) {
  const out = [];
  const go = (dp) => {
    let ents;
    try {
      ents = fs.readdirSync(dp, { withFileTypes: true });
    } catch {
      return;
    }
    const dirs = [], files = [];
    for (const e of ents) {
      const f = path.join(dp, e.name);
      let isdir = e.isDirectory();
      if (e.isSymbolicLink()) {
        try {
          isdir = fs.statSync(f).isDirectory();
        } catch {
          isdir = false;
        }
      }
      (isdir ? dirs : files).push(e.name);
    }
    out.push([dp, files]);
    for (const d of dirs) if (!fs.lstatSync(path.join(dp, d)).isSymbolicLink()) go(path.join(dp, d));
  };
  go(top);
  return out;
}

async function g_win(S) {
  const want = Math.max(4, Math.min(32, os.cpus().length || 4));
  const e = await j(await S.c.get("/api/admin/engines"));
  check(e.workers === Math.max(16, want) && (e.reader ?? {}).read_only === true,
    `win: worker threads default to the CPU count, 4 to 32, at least 16, each with a read-only connection ${pyrepr(e.workers)} want ${Math.max(16, want)}`);
  if (!which("zig")) {
    check(false, "win: zig available to cross-compile the Windows engine");
    return;
  }
  const wb = path.join(ROOT, "build", "win");
  makedirs(path.join(wb, "lib"));
  const names = new Set();
  for (const d of ["vendor/sparql-c", "quadra", "vendor/quadra-shacl"]) {
    for (const [dp, fn] of win_walk(path.join(ROOT, d))) {
      for (const x of fn) {
        if (x.endsWith(".c")) {
          for (const m of read(path.join(dp, x)).matchAll(/\b(PQ[A-Za-z]+|lo_[a-z_]+)\s*\(/g)) names.add(m[1]);
        }
      }
    }
  }
  write(path.join(wb, "pq.def"), "LIBRARY libpq.dll\nEXPORTS\n" + sorted(names).map((n) => n + "\n").join(""));
  let r = await run(["zig", "dlltool", "-d", path.join(wb, "pq.def"), "-l", path.join(wb, "lib", "libpq.a"), "-m", "i386:x86-64"]);
  check(r.returncode === 0, `win: import library for libpq ${r.stderr.slice(-300)}`);
  const exes = [path.join(wb, "bin", "quadra.exe")];
  for (const exe of exes) if (fs.existsSync(exe)) fs.unlinkSync(exe);
  r = await run(["nice", "-n", "15", "make", "-s", "win"], { cwd: ROOT });
  for (const exe of exes) {
    const head = fs.existsSync(exe) ? fs.readFileSync(exe).subarray(0, 2) : Buffer.alloc(0);
    check(r.returncode === 0 && head.toString("latin1") === "MZ", `win: make win cross-compiles and links ${path.basename(exe)} ${r.returncode} ${(truthy(r.stderr) ? r.stderr : r.stdout).slice(-600)}`);
  }
  const qexe = exes.at(-1);
  const img = fs.existsSync(qexe) ? fs.readFileSync(qexe).toString("latin1").toLowerCase() : "";
  check(img.includes("api-ms-win-crt-stdio") && !img.includes("msvcrt.dll"), `win: quadra.exe links the UCRT runtime, not msvcrt (${path.basename(qexe)}, ${img.length} bytes)`);
  const gcc = which("x86_64-w64-mingw32-gcc");
  if (!gcc) {
    check(false, "win: x86_64-w64-mingw32-gcc available to cross-compile with gcc warnings");
    return;
  }
  const gb = path.join(ROOT, "build", "win-gcc");
  const gexe = path.join(gb, "bin", "quadra.exe");
  const h = crypto.createHash("sha256").update(gcc);
  for (const d of ["quadra", "vendor/quadra-shacl", "vendor/sparql-c", "engine"]) {
    for (const [dp, fn] of sorted(win_walk(path.join(ROOT, d)), (w) => w[0])) {
      for (const x of sorted(fn)) {
        if (x.endsWith(".c") || x.endsWith(".h")) h.update(Buffer.concat([Buffer.from(x), fs.readFileSync(path.join(dp, x))]));
      }
    }
  }
  h.update(fs.readFileSync(path.join(ROOT, "Makefile")));
  const stamp = path.join(gb, "clean.stamp"), key = h.digest("hex");
  const fresh = !(fs.existsSync(stamp) && read(stamp) === key && fs.existsSync(gexe));
  if (fresh) {
    rmtree(path.join(gb, "obj", "quadra"));
    if (fs.existsSync(path.join(gb, "obj", "qshacl.o"))) fs.unlinkSync(path.join(gb, "obj", "qshacl.o"));
    if (fs.existsSync(gexe)) fs.unlinkSync(gexe);
    if (fs.existsSync(stamp)) fs.unlinkSync(stamp);
  }
  const pre = gcc.slice(0, -3);
  r = await run(["nice", "-n", "15", "make", "-s", "-j8", "win", `WIN_CC=${gcc}`, `WIN_CXX=${pre}g++`, `WIN_AR=${pre}ar`, `WIN_RANLIB=${pre}ranlib`, `WB=${gb}`, `WIN_PQ=${path.join(wb, "lib")}`], { cwd: ROOT });
  const out = r.stdout + r.stderr;
  const warn = sorted(new Set([...out.matchAll(/-W(?:error=)?([a-z-]+)\]/g)].map((m) => m[1])));
  const head = fs.existsSync(gexe) ? fs.readFileSync(gexe).subarray(0, 2) : Buffer.alloc(0);
  if (r.returncode === 0 && head.toString("latin1") === "MZ" && !warn.length) write(stamp, key);
  check(r.returncode === 0 && head.toString("latin1") === "MZ" && !warn.length, `win: mingw gcc builds quadra.exe with -Wall -Wextra -Werror (clobbered, format, use-after-free) ${r.returncode} ${pyrepr(warn)} ${out.slice(-600)}`);
  const od = path.join(gb, "obj", "quadra");
  const objs = [...(fs.existsSync(od) ? fs.readdirSync(od).filter((x) => x.endsWith(".o")).map((x) => path.join(od, x)) : []), ...["qshacl.o", "assets.o"].map((n) => path.join(gb, "obj", n))];
  const nm = head.length ? run_sync([pre + "nm", "-u", ...objs]).stdout : "";
  check(head.length > 0 && nm.includes("printf") && !/__mingw_\w*printf/.test(nm), "win: quadra's own objects format through the UCRT printf, not mingw's");
}

const SRV_GROUPS = ["gprefix", "localonto", "win"];

async function run_srv(groups, db, port) {
  const S = new Srv(db, port);
  try {
    let t = mono();
    await S.start(groups);
    console.log(`srv setup ${(mono() - t).toFixed(1)}s, server ${S.base}`);
    const fns = { gprefix: g_gprefix, win: g_win };
    for (const g of ["win", "gprefix"].filter((g) => py_in(g, groups))) {
      t = mono();
      try {
        await fns[g](S);
      } catch (e) {
        check(false, `group ${g} raised ${errmsg(e)}`);
      }
      console.log(`group ${g} ${(mono() - t).toFixed(1)}s`);
    }
    if (py_in("localonto", groups)) {
      t = mono();
      try {
        await g_localonto(S);
      } catch (e) {
        check(false, `group localonto raised ${errmsg(e)}`);
      }
      console.log(`group localonto ${(mono() - t).toFixed(1)}s`);
    }
  } finally {
    await S.close();
  }
}
const AUTH_GROUPS = ["auth", "fresh", "users"];
const AUTH_YAML = `instance: {id: authp, name: Auth pilot}
auth: {mode: users, session_idle_minutes: 30, session_max_hours: 24, lock_failures: 5, lock_minutes: 15}
dev: {clock: true}
board: leads
owner_groups:
  leads: {label: Leads}
  eng: {label: Engineers}
roles:
  steward: {kind: human, can: [propose, approve, comment, release]}
  contributor: {kind: human, can: [propose, comment]}
  service: {kind: service, can: [propose, attach, checks]}
  agent: {kind: agent, can: [propose, comment_own]}
people:
  - {id: peer, name: Peer, role: service, token: dev-auth-peer, groups: []}
mcp:
  contributor: {tools: ["*"], deny: [quadra_config, quadra_release, quadra_approve], sparql_update: false}
  steward: {tools: ["*"], deny: [quadra_config], sparql_update: true}
`;
const FRESH_YAML = "instance: {id: fresh, name: Fresh}\n";
const PW = "correct horse battery";

class AuthSrv {
  constructor(db, port) {
    this.db = db;
    this.dir = path.join(SHOTS, "auth");
    makedirs(this.dir);
    this.cfg = path.join(this.dir, "auth.yaml");
    this.fresh = path.join(this.dir, "fresh.yaml");
    for (const [p, t] of [[this.cfg, AUTH_YAML], [this.fresh, FRESH_YAML]]) write(p, t);
    this.env = { ...process.env, QUADRA_PG_URL: db };
    for (const k of ["QUADRA_AUTH", "QUADRA_ADMIN_USER", "QUADRA_ADMIN_PASSWORD", "QUADRA_ENGINES"]) delete this.env[k];
    this.port = port;
    this.procs = {};
  }

  next_port() {
    this.port = free_port(this.port + 1);
    return this.port;
  }

  async cli(schema, cfg, args, env = null, stdin = null) {
    return await run(cli_cmd("--schema", schema, "--config", cfg, ...args), { cwd: ROOT, env: env || this.env, input: stdin });
  }

  async serve(name, schema, cfg, env = null, reset = true) {
    if (reset) {
      const r = await this.cli(schema, cfg, ["init", "--reset"], env);
      check(r.returncode === 0, `${name}: init scratch schema ${r.stderr.slice(-300)}`);
    }
    const port = this.next_port();
    const log = path.join(SHOTS, `server-${name}.log`);
    const p = popen(cli_cmd("--schema", schema, "--config", cfg, "serve", "--port", String(port)), { cwd: ROOT, env: env || this.env, log });
    this.procs[name] = [p, log];
    if (!(await wait_http(`http://127.0.0.1:${port}/api/auth`, p))) throw new Error(`${name} server did not start ` + read(log).slice(-600));
    return `http://127.0.0.1:${port}`;
  }

  async stop(name) {
    const [p] = this.procs[name] ?? [null, null];
    if (p && p.poll() === null) await p.stop(5);
  }

  log(name) {
    return read(this.procs[name][1]);
  }

  async close() {
    for (const [p] of Object.values(this.procs)) await p.stop(5);
  }

  async db1(sql, args = []) {
    return await with_db(this.db, { autocommit: true }, (d) => d.one(sql, args));
  }
}

function has(d, want) {
  return d !== null && typeof d === "object" && !Array.isArray(d) && Object.entries(want).every(([k, v]) => eq(d[k] ?? null, v));
}

const SID = /^[0-9a-f]{32}$/;

function cli_json(r) {
  try {
    return JSON.parse(splitlines(r.stdout.trim()).at(-1));
  } catch {
    return { _out: r.stdout.slice(-300), _err: r.stderr.slice(-300) };
  }
}

function iso_ms(s) {
  let x = s.replace(" ", "T").replace(/(\.\d{3})\d+/, "$1");
  if (/[+-]\d\d$/.test(x)) x += ":00";
  return Date.parse(x);
}

async function g_auth(S) {
  const base = await S.serve("auth", "pilot_auth", S.cfg);
  const sch = "pilot_auth";
  const pub = new Http({ base_url: base, timeout: 60 });
  let adm = new Http({ base_url: base, timeout: 60 });
  const clients = [pub, adm];

  const client = () => {
    const c = new Http({ base_url: base, timeout: 60 });
    clients.push(c);
    return c;
  };

  const login = async (c, u, pw) => {
    const r = await c.post("/api/login", { json: { username: u, password: pw } });
    const b = await j(r);
    if (r.status_code === 200) c.hdrs["X-CSRF-Token"] = b.csrf;
    return [r, b];
  };

  try {
    const info = (await pub.get("/api/auth")).json();
    check(has(info, { mode: "users", source: "config", switchable: false, password: true, fixture_logins: false, setup: true,
      policy: { min_password: 12, lock_failures: 5, lock_minutes: 15, session_idle_minutes: 30, session_max_hours: 24 } })
      && !py_in("users", info) && !py_in("listen", info), `auth: users mode from config, setup open, policy from config ${pyrepr(info)}`);
    let r = await pub.get("/api/session");
    check(r.status_code === 401, `auth: session needs sign-in ${r.status_code}`);
    check((await pub.get("/api/login/fixtures")).status_code === 404, "auth: fixture logins off without the dev flag");
    r = await pub.post("/api/login", { json: { id: "peer" } });
    check(r.status_code === 404, `auth: fixture login refused without the dev flag ${r.status_code}`);
    r = await pub.get("/api/session", { headers: { Authorization: "Bearer dev-auth-peer" } });
    check(r.status_code === 401, `auth: config-file token refused without the dev flag ${r.status_code}`);
    r = await pub.post("/api/setup", { json: { username: "root", password: "short" } });
    check(r.status_code === 400 && r.text.includes("at least 12"), `auth: setup rejects a short password ${r.status_code} ${r.text.slice(0, 200)}`);
    r = await adm.post("/api/setup", { json: { username: "Root", password: PW, name: "Root Admin" } });
    let b = await j(r);
    const ck = r.headers.get("set-cookie", "");
    check(r.status_code === 201 && b.person.id === "root" && truthy(b.person.admin) && py_in("leads", b.person.groups),
      `auth: first-run setup creates the admin and signs in ${r.status_code} ${pyrepr(b).slice(0, 300)}`);
    check(ck.includes("quadra_session=") && ck.includes("HttpOnly") && ck.toLowerCase().includes("samesite=strict") && !ck.includes("Secure"),
      `auth: session cookie HttpOnly SameSite=Strict, no Secure over http: ${ck.slice(0, 200)}`);
    adm.hdrs["X-CSRF-Token"] = b.csrf ?? "";
    r = await pub.post("/api/setup", { json: { username: "evil", password: PW } });
    check(r.status_code === 409, `auth: second setup refused ${r.status_code}`);
    check(!truthy((await pub.get("/api/auth")).json().setup), "auth: setup closed once an admin exists");
    const ai = (await adm.get("/api/auth")).json();
    check(has(ai, { users: 1, admins: 1, sessions: 1 }) && has(ai.listen, { host: "127.0.0.1", port: parseInt(base.slice(base.lastIndexOf(":") + 1), 10), https: false }),
      `auth: admins see account counts and the listen address ${pyrepr(ai)}`);
    r = await adm.post("/api/auth/mode", { json: { mode: "none" } });
    check(r.status_code === 409 && (await j(r)).source === "config", `auth: mode pinned by the config file ${r.status_code} ${r.text.slice(0, 160)}`);
    check((await adm.get("/api/session")).json().source === "config", "auth: session reports the mode source");
    const me = (await adm.get("/api/me")).json();
    check(me.via === "session" && truthy(me.person.admin) && me.csrf === adm.hdrs["X-CSRF-Token"] && truthy(me.session_expires),
      `auth: me reports session, csrf, expiry ${pyrepr(me).slice(0, 300)}`);
    r = await adm.post("/api/tokens", { json: { name: "pilot clock", roles: ["admin"] } });
    const clk = new Http({ base_url: base, timeout: 60, headers: { Authorization: "Bearer " + ((await j(r)).token ?? "") } });
    clients.push(clk);
    check(r.status_code === 201 && truthy((await clk.get("/api/me")).json().person.admin), `auth: admin token carries the admin role ${r.status_code}`);
    const nocsrf = new Http({ base_url: base, timeout: 60, cookies: adm.cookies });
    clients.push(nocsrf);
    r = await nocsrf.post("/api/users", { json: { id: "x1", roles: [] } });
    check(r.status_code === 403 && r.text.includes("CSRF"), `auth: cookie POST without CSRF header refused ${r.status_code} ${r.text.slice(0, 120)}`);
    r = await nocsrf.post("/api/users", { json: { id: "x1", roles: [] }, headers: { "X-CSRF-Token": "0".repeat(64) } });
    check(r.status_code === 403, `auth: cookie POST with a wrong CSRF token refused ${r.status_code}`);
    check((await nocsrf.get("/api/me")).status_code === 200, "auth: cookie GET needs no CSRF header");
    const roles = (await adm.get("/api/roles")).json();
    check(eq(roles.roles.map((x) => x.id), ["steward", "contributor", "service", "agent", "admin"]) && eq(roles.groups.map((g) => g.id), ["leads", "eng"]),
      `auth: role list from config plus admin ${pyrepr(roles).slice(0, 300)}`);
    for (const [body, want, what] of [[{ id: "Bad Id", roles: [] }, 400, "bad id"], [{ id: "u1", roles: ["nope"] }, 400, "unknown role"],
      [{ id: "u1", kind: "service", roles: ["admin"] }, 400, "admin on a service account"],
      [{ id: "u1", roles: ["service"] }, 400, "service role on a human"], [{ id: "u1", groups: ["nope"] }, 400, "unknown group"],
      [{ id: "peer", roles: [] }, 409, "configured identity id"], [{ id: "u1", roles: ["admin"] }, 400, "admin without password"],
      [{ id: "u1", kind: "service", roles: ["service"], password: PW }, 400, "password on a service account"],
      [{ id: "root", password: PW }, 409, "existing id"]]) {
      r = await adm.post("/api/users", { json: body });
      check(r.status_code === want, `auth: create rejects ${what}: ${r.status_code} ${r.text.slice(0, 160)}`);
    }
    r = await adm.post("/api/users", { json: { id: "eng", name: "Eng One", roles: ["contributor"], groups: ["eng"], password: PW } });
    check(r.status_code === 201 && eq((await j(r)).roles, ["contributor"]) && truthy((await j(r)).has_password), `auth: admin creates a user ${r.status_code} ${r.text.slice(0, 200)}`);
    r = await adm.post("/api/users", { json: { id: "multi", roles: ["contributor", "steward"], groups: ["leads"], password: PW } });
    check(r.status_code === 201, `auth: user with two roles ${r.status_code} ${r.text.slice(0, 200)}`);
    r = await adm.post("/api/users", { json: { id: "bot", kind: "service", roles: ["service"] } });
    check(r.status_code === 201 && !truthy((await j(r)).has_password), `auth: service account without password ${r.status_code} ${r.text.slice(0, 200)}`);
    const row = await S.db1(`select password from ${sch}.auth_user where id = 'eng'`);
    check(truthy(row) && row[0].startsWith("$argon2id$v=19$m=19456,t=2,p=1$") && !row[0].includes(PW), `auth: password stored as argon2id ${pyrepr(row).slice(0, 80)}`);
    const lst = (await adm.get("/api/users?q=e&state=active")).json();
    check(lst.total === 1 && eq(lst.items.map((u) => u.id), ["eng"]), `auth: user search filters ${pyrepr(lst).slice(0, 200)}`);
    check((await adm.get("/api/users?kind=service")).json().total === 1, "auth: user list filters by kind");
    const al = (await adm.get("/api/users?size=2")).json();
    check(has(al, { total: 4, page: 1, size: 2, offset: 0 }) && eq(al.items.map((u) => u.id), ["bot", "eng"])
      && eq(al.counts, { all: 4, active: 4, locked: 0, disabled: 0 }) && eq(al.roles, { admin: 1, contributor: 3, service: 1, steward: 2 }),
      `auth: user list pages with counts per state and role ${pyrepr(al).slice(0, 400)}`);
    const o2 = (await adm.get("/api/users?size=2&offset=2")).json();
    check(has(o2, { page: 2, offset: 2 }) && eq(o2.items.map((u) => u.id), ["multi", "root"]), `auth: offset paging ${pyrepr(o2).slice(0, 200)}`);
    check((await adm.get("/api/users?size=500")).json().size === 200, "auth: page size caps at 200");
    check((await adm.get("/api/users?state=gone")).status_code === 400, "auth: unknown state rejected");
    let e1 = client();
    e1.hdrs["User-Agent"] = Buffer.from("pilot-e1 é", "utf8").toString("latin1");
    [r, b] = await login(e1, "eng", PW);
    check(r.status_code === 200 && eq(b.person.roles, ["contributor"]) && eq(b.person.can, ["propose", "comment"]),
      `auth: user signs in with username and password ${r.status_code} ${pyrepr(b).slice(0, 200)}`);
    const s2 = client(), s3 = client();
    s2.hdrs["User-Agent"] = "pilot-s2";
    await login(s2, "eng", PW);
    let ms = (await e1.get("/api/me/sessions")).json();
    const cur = (ms.items ?? []).filter((x) => truthy(x.current));
    const oth = (ms.items ?? []).filter((x) => !truthy(x.current));
    const hashes = new Set([await S.db1(`select string_agg(hash, ',') from ${sch}.auth_session where user_id = 'eng'`)].map((x) => x[0]));
    check(ms.total === 2 && cur.length === 1 && cur[0].user_agent === "pilot-e1 ??" && truthy(oth) && oth[0].user_agent === "pilot-s2"
      && ms.items.every((x) => SID.test(x.id) && !pyrepr([...hashes]).includes(x.id)) && ms.size === 50,
      `auth: own sessions list with public ids, user agent, current ${pyrepr(ms).slice(0, 400)}`);
    r = await e1.delete(`/api/sessions/${truthy(oth) ? oth[0].id : "x"}`);
    check(r.status_code === 200 && (await s2.get("/api/me")).status_code === 401 && (await e1.get("/api/me")).status_code === 200,
      `auth: revoking one session ends only that one ${r.status_code}`);
    check((await e1.delete("/api/sessions/" + "0".repeat(32))).status_code === 404 && (await e1.delete("/api/sessions/nothex")).status_code === 404,
      "auth: unknown session ids 404");
    await login(s3, "eng", PW);
    const us = (await adm.get("/api/users/eng/sessions")).json();
    check(us.total === 2 && !us.items.some((x) => truthy(x.current)), `auth: admin lists a user's sessions ${pyrepr(us).slice(0, 200)}`);
    const lu = (await adm.get("/api/users?q=eng")).json();
    check(eq(lu.items.map((u) => [u.id, u.sessions, u.locked]), [["eng", 2, false]]), `auth: user list carries session counts ${pyrepr(lu).slice(0, 300)}`);
    r = await e1.delete("/api/me/sessions");
    check(r.status_code === 200 && (await j(r)).ended === 1 && (await s3.get("/api/me")).status_code === 401 && (await e1.get("/api/me")).status_code === 200,
      `auth: ending other sessions keeps this one ${r.text.slice(0, 120)}`);
    r = await e1.patch("/api/auth/policy", { json: { lock_failures: 6 } });
    check(r.status_code === 403, `auth: policy needs the admin role ${r.status_code}`);
    for (const [body, field] of [[{ lock_failures: 2 }, "lock_failures"], [{ min_password: 129 }, "min_password"], [{ session_idle_minutes: true }, "session_idle_minutes"],
      [{ session_max_hours: 2161 }, "session_max_hours"], [{ lock_minutes: "5" }, "lock_minutes"], [{ nope: 1 }, "nope"], [{}, "min_password"]]) {
      r = await adm.patch("/api/auth/policy", { json: body });
      check(r.status_code === 400 && py_in(field, (await j(r)).error ?? ""), `auth: policy rejects ${pyrepr(body)}: ${r.status_code} ${r.text.slice(0, 160)}`);
    }
    r = await adm.patch("/api/auth/policy", { json: { lock_failures: 6, lock_minutes: 15 } });
    check(r.status_code === 200 && (await j(r)).policy.lock_failures === 6 && (await pub.get("/api/auth")).json().policy.lock_failures === 6,
      `auth: admin changes the policy ${r.text.slice(0, 200)}`);
    let aud = (await adm.get("/api/audit?action=auth.policy&result=ok")).json();
    check(aud.total === 1 && aud.items[0].detail === "lock_failures: 5 -> 6", `auth: policy change audited with detail ${pyrepr(aud).slice(0, 300)}`);
    r = await adm.patch("/api/auth/policy", { json: { lock_failures: 5 } });
    check(r.status_code === 200 && (await j(r)).policy.lock_failures === 5, "auth: policy change back");
    const lf = async (n) => {
      await S.db1(`update ${sch}.auth_setting set policy = policy || jsonb_build_object('lock_failures', ${n}) where id = 1 returning id`);
      let v = 0;
      for (let i = 0; i < 200 && v !== n; i++) v = (await pub.get("/api/auth")).json().policy.lock_failures;
      return v;
    };
    check((await lf(7)) === 7 && (await lf(5)) === 5, "auth: policy written outside the server shows up");
    const srow = await S.db1(`select hash from ${sch}.auth_session where user_id = 'eng'`);
    const tokv = e1.cookies.get("quadra_session");
    check(truthy(srow) && truthy(tokv) && srow[0] !== tokv && srow[0] === sha256(tokv), "auth: session token stored hashed");
    check((await e1.get("/api/users")).status_code === 403, "auth: user list needs the admin role");
    check((await e1.get("/api/users/root")).status_code === 403 && (await e1.get("/api/users/eng")).status_code === 200, "auth: users read only themselves");
    const m = (await client().post("/api/login", { json: { username: "multi", password: PW } })).json();
    check(eq(new Set(m.person.can), new Set(["propose", "comment", "approve", "release"])) && m.person.role === "contributor", `auth: roles merge ${pyrepr(m).slice(0, 200)}`);
    const mc = client();
    await login(mc, "multi", PW);
    ms = (await mc.get("/api/session")).json();
    check(eq(ms.mcp.tools ?? null, ["*"]) && ms.mcp.sparql_update === true && eq(ms.mcp.deny ?? null, ["quadra_config"]),
      `auth: MCP tools merge across roles ${pyrepr(ms.mcp)}`);
    const eid = (await e1.get("/api/me/sessions")).json().items.map((x) => x.id);
    if (!eid.length) throw new Error("list index out of range");
    check((await mc.delete(`/api/sessions/${eid[0]}`)).status_code === 404 && (await e1.get("/api/me")).status_code === 200,
      "auth: users cannot end other users' sessions");
    check((await mc.get("/api/users/eng/sessions")).status_code === 403, "auth: other users' session list needs admin");
    r = await adm.delete("/api/users/multi/sessions");
    check(r.status_code === 200 && (await j(r)).ended === 2 && (await mc.get("/api/me")).status_code === 401, `auth: admin ends a user's sessions ${r.text.slice(0, 120)}`);
    let au = (await adm.get("/api/audit?action=user.sessions&result=ok")).json();
    check(au.total === 1 && au.items[0].target === "multi" && au.items[0].detail === "sessions ended: 2", `auth: session ending audited ${pyrepr(au).slice(0, 200)}`);
    const bad = client();
    const left = [];
    for (const i of range(5)) {
      [r, b] = await login(bad, "eng", "wrong password!!");
      left.push(b.attempts_left ?? null);
    }
    check(r.status_code === 401 && r.text.includes("wrong username or password") && eq(left, [4, 3, 2, 1, 0]), `auth: wrong password counts down attempts ${r.status_code} ${pyrepr(left)}`);
    [r, b] = await login(bad, "eng", PW);
    const ua = truthy(b.unlocks_at) ? b.unlocks_at : "";
    const t0 = (await clk.get("/api/session")).json().now;
    const mins = ua ? (iso_ms(ua) - iso_ms(t0)) / 1000 / 60 : -1;
    check(r.status_code === 429 && 14 < mins && mins <= 15, `auth: account locks after 5 failures, right password too, unlocks_at in 15 min ${r.status_code} ${ua} ${t0}`);
    [r, b] = await login(bad, "nobody", "whatever password");
    check(r.status_code === 401 && b.attempts_left === 4, `auth: unknown user same answer as wrong password ${r.status_code} ${pyrepr(b)}`);
    const lk = (await adm.get("/api/users?state=locked")).json();
    check(eq(lk.items.map((u) => u.id), ["eng"]) && truthy(lk.items[0].locked) && lk.counts.locked === 1 && lk.total === 1,
      `auth: locked filter and count ${pyrepr(lk).slice(0, 300)}`);
    for (const i of range(5)) [r] = await login(bad, "multi", "wrong password!!");
    [r] = await login(bad, "multi", PW);
    check(r.status_code === 429, `auth: second account locked ${r.status_code}`);
    check((await e1.post("/api/users/multi/unlock")).status_code === 403, "auth: unlock needs admin");
    r = await adm.post("/api/users/multi/unlock");
    check(r.status_code === 200 && (await j(r)).locked === false && (await login(client(), "multi", PW))[0].status_code === 200,
      `auth: admin unlock lets the user sign in ${r.status_code} ${r.text.slice(0, 120)}`);
    check((await adm.get("/api/audit?action=user.unlock&result=ok")).json().total === 1, "auth: unlock audited");
    au = (await adm.get("/api/audit?action=auth.login&result=rejected")).json();
    check(au.total >= 6 && au.items.some((i) => i.target === "eng" && py_in("too many", i.error)), `auth: failed logins audited ${au.total}`);
    await clk.post("/api/admin/clock", { json: { advance_ms: 16 * 60000 } });
    [r] = await login(bad, "eng", PW);
    check(r.status_code === 200, `auth: lock lifts after the lock window ${r.status_code}`);
    const e2 = client();
    await login(e2, "eng", PW);
    r = await e1.post("/api/me/password", { json: { current: "nope", password: "new password 123" } });
    check(r.status_code === 403, `auth: password change checks the current one ${r.status_code}`);
    r = await e1.post("/api/me/password", { json: { current: PW, password: "new password 123" } });
    check(r.status_code === 200, `auth: password change ${r.status_code} ${r.text.slice(0, 200)}`);
    check((await e1.get("/api/me")).status_code === 200 && (await e2.get("/api/me")).status_code === 401 && (await bad.get("/api/me")).status_code === 401,
      "auth: password change keeps this session, signs out the others");
    [r] = await login(client(), "eng", "new password 123");
    check(r.status_code === 200, "auth: new password works");
    r = await e1.post("/api/tokens", { json: { name: "my agent" } });
    const t = await j(r);
    check(r.status_code === 201 && t.token.startsWith("qt_") && eq(t.roles, ["contributor"]) && t.user === "eng", `auth: user issues a token ${pyrepr(t).slice(0, 200)}`);
    const tr = await S.db1(`select hash from ${sch}.auth_token where id = %s`, [t.id ?? null]);
    check(truthy(tr) && tr[0] === sha256(t.token), "auth: API token stored hashed");
    const bt = new Http({ base_url: base, timeout: 60, headers: { Authorization: "Bearer " + t.token } });
    clients.push(bt);
    const bm = (await bt.get("/api/me")).json();
    check(bm.via === "token" && bm.person.id === "eng" && bm.csrf == null, `auth: bearer token signs in ${pyrepr(bm).slice(0, 200)}`);
    r = await bt.post("/api/tokens", { json: { name: "n2" } });
    check(r.status_code === 201, `auth: bearer requests need no CSRF header ${r.status_code}`);
    r = await e1.post("/api/tokens", { json: { name: "esc", roles: ["steward"] } });
    check(r.status_code === 403, `auth: token cannot carry roles the user lacks ${r.status_code}`);
    r = await e1.post("/api/tokens", { json: { name: "x", user: "bot" } });
    check(r.status_code === 403, `auth: tokens for others need admin ${r.status_code}`);
    r = await adm.post("/api/tokens", { json: { name: "ci", user: "bot", expires_days: 1 } });
    const bot = await j(r);
    check(r.status_code === 201 && eq(bot.roles, ["service"]) && truthy(bot.expires), `auth: admin issues a service-account token ${pyrepr(bot).slice(0, 200)}`);
    const bc = new Http({ base_url: base, timeout: 60, headers: { Authorization: "Bearer " + (bot.token ?? "") } });
    clients.push(bc);
    const bs = (await bc.get("/api/session")).json();
    check((bs.person ?? {}).kind === "service", `auth: service token acts as the service account ${pyrepr(bs).slice(0, 200)}`);
    let alive = 0;
    for (const _ of range(73)) {
      await clk.post("/api/admin/clock", { json: { advance_ms: 20 * 60000 } });
      alive += (await e1.get("/api/me")).status_code === 200 ? 1 : 0;
    }
    check(alive === 71, `auth: active session lives to the absolute expiry (${alive} of 73 steps)`);
    check((await bc.get("/api/me")).status_code === 401, "auth: expired token refused");
    r = await bt.delete(`/api/tokens/${t.id}`);
    check(r.status_code === 200 && truthy((await j(r)).revoked), `auth: token revoke ${r.status_code}`);
    check((await bt.get("/api/me")).status_code === 401, "auth: revoked token refused");
    check((await e1.get("/api/me")).status_code === 401, "auth: session ends after the absolute expiry");
    await login(adm, "root", PW);
    const tl = (await adm.get("/api/tokens?user=eng")).json();
    check(tl.total === 2, `auth: admin lists a user's tokens ${pyrepr(tl.total)}`);
    e1 = client();
    await login(e1, "eng", "new password 123");
    await clk.post("/api/admin/clock", { json: { advance_ms: 31 * 60000 } });
    check((await e1.get("/api/me")).status_code === 401, "auth: session ends after the idle timeout");
    await login(adm, "root", PW);
    e1 = client();
    await login(e1, "eng", "new password 123");
    r = await adm.patch("/api/users/eng", { json: { roles: ["contributor", "steward"], groups: ["eng", "leads"], title: "Lead" } });
    const u = await j(r);
    check(r.status_code === 200 && eq(u.roles, ["contributor", "steward"]) && u.title === "Lead", `auth: admin edits roles ${pyrepr(u).slice(0, 200)}`);
    check(py_in("approve", (await e1.get("/api/me")).json().person.can), "auth: role change applies to live sessions");
    aud = (await adm.get("/api/audit?action=user.update")).json();
    check(aud.total === 1 && py_in("roles: contributor -> contributor,steward", aud.items[0].detail ?? "") && aud.items[0].target === "eng",
      `auth: role change audited with detail ${pyrepr(aud).slice(0, 300)}`);
    r = await adm.post("/api/users/eng/password", { json: { password: "admin reset pw 1" } });
    check(r.status_code === 200 && (await e1.get("/api/me")).status_code === 401, "auth: admin password reset signs the user out");
    e1 = client();
    [r] = await login(e1, "eng", "admin reset pw 1");
    r = await adm.patch("/api/users/eng", { json: { disabled: true } });
    check(r.status_code === 200 && (await e1.get("/api/me")).status_code === 401, "auth: disabling a user ends their sessions");
    [r] = await login(client(), "eng", "admin reset pw 1");
    check(r.status_code === 401, "auth: disabled user cannot sign in");
    r = await adm.patch("/api/users/root", { json: { roles: [] } });
    check(r.status_code === 409, `auth: last admin keeps the admin role ${r.status_code}`);
    r = await adm.patch("/api/users/root", { json: { disabled: true } });
    check(r.status_code === 409, `auth: last admin cannot be disabled ${r.status_code}`);
    r = await adm.patch("/api/users/eng", { json: { disabled: "yes" } });
    check(r.status_code === 400, `auth: disabled must be boolean ${r.status_code}`);
    const ca = await S.cli(sch, S.cfg, ["user", "add", "ops", "--role", "steward", "--group", "leads", "--password-stdin"], null, PW + "\n");
    check(ca.returncode === 0 && eq(cli_json(ca).roles ?? null, ["steward"]), `auth: CLI adds a user ${ca.stderr.slice(-200)} ${ca.stdout.slice(-200)}`);
    [r] = await login(client(), "ops", PW);
    check(r.status_code === 200, `auth: CLI-created user signs in ${r.status_code}`);
    const ct = await S.cli(sch, S.cfg, ["user", "token", "bot", "--name", "cli token"]);
    const tk = cli_json(ct).token ?? "";
    check(ct.returncode === 0 && tk.startsWith("qt_") && (await pub.get("/api/me", { headers: { Authorization: "Bearer " + tk } })).status_code === 200,
      `auth: CLI issues a working token ${ct.stderr.slice(-200)}`);
    const cn = await S.cli(sch, S.cfg, ["user", "add", "nopw", "--password-stdin"], null, "");
    check(cn.returncode !== 0 && cn.stderr.includes("password"), `auth: CLI refuses a human user without password ${cn.stderr.slice(-200)}`);
    r = await adm.post("/api/logout");
    check(r.status_code === 200 && (await adm.get("/api/me")).status_code === 401, "auth: logout revokes the session");
    r = await pub.post("/api/login", { json: { username: "ops", password: PW }, headers: { "X-Forwarded-Proto": "https" } });
    check(r.headers.get("set-cookie", "").includes("Secure"), "auth: Secure cookie behind https");
    let ok;
    try {
      await with_db(S.db, { autocommit: true }, async (d) => {
        await d.execute(`set role ${sch}_reader`);
        await d.execute(`select * from ${sch}.auth_user limit 1`);
      });
      ok = false;
    } catch (e) {
      if (e.code !== "42501") throw e;
      ok = true;
    }
    check(ok, "auth: query reader role cannot read auth tables");
  } finally {
    for (const c of clients) await c.aclose();
    await S.stop("auth");
  }
}

async function g_fresh(S, browser) {
  const envu = { ...S.env, QUADRA_AUTH: "users" };
  let nb = await S.serve("fresh-none", "pilot_fresh_none", S.fresh);
  const bad = await run(cli_cmd("--schema", "pilot_fresh_none", "--config", S.fresh, "serve", "--port", String(S.next_port())), { cwd: ROOT,
    env: { ...S.env, QUADRA_AUTH: "bogus" }, timeout: 60 });
  check(bad.returncode !== 0 && bad.stderr.includes("use none or users"), `fresh: bad auth mode stops the server ${bad.returncode} ${bad.stderr.slice(-200)}`);
  let c = new Http({ base_url: nb, timeout: 60 });
  try {
    const info = (await c.get("/api/auth")).json();
    check(has(info, { mode: "none", source: "default", switchable: true, password: false, setup: false, users: 0, admins: 0 })
      && info.policy.min_password === 12, `fresh: no config means auth mode none ${pyrepr(info)}`);
    check(S.log("fresh-none").includes("WARNING auth mode none"), "fresh: none mode logs a startup warning");
    const s = (await c.get("/api/session")).json();
    check(truthy(s.person.admin) && s.auth === "none" && py_in("propose", s.person.can), `fresh: none mode acts as admin ${pyrepr(s).slice(0, 200)}`);
    let r = await c.get("/api/me", { headers: { Authorization: "Bearer qt_garbage" } });
    check(r.status_code === 200 && (await j(r)).via === "none", "fresh: tokens ignored in none mode");
    r = await c.post("/api/auth/mode", { json: { mode: "bogus" } });
    check(r.status_code === 400, `fresh: unknown mode rejected ${r.status_code}`);
    r = await c.post("/api/auth/mode", { json: { mode: "users" } });
    check(r.status_code === 400 && r.text.includes("admin"), `fresh: users mode with no admin needs one ${r.status_code} ${r.text.slice(0, 160)}`);
    r = await c.post("/api/auth/mode", { json: { mode: "users", admin: { username: "boss", password: "short" } } });
    const i2 = (await c.get("/api/auth")).json();
    check(r.status_code === 400 && i2.mode === "none" && i2.users === 0, `fresh: a rejected first admin leaves the mode and users untouched ${r.status_code} ${pyrepr(i2)}`);
    const c2 = new Http({ base_url: nb, timeout: 60 });
    try {
      const rs = await Promise.all(range(3).map((i) => c2.post("/api/auth/mode", { json: { mode: "users", admin: { username: `boss${i}`, password: PW, name: "Boss" } } })));
      const won = rs.filter((x) => x.status_code === 200);
      check(won.length === 1 && eq(sorted(rs.map((x) => x.status_code)), [200, 409, 409]),
        `fresh: concurrent switches create exactly one first admin ${pyrepr(rs.map((x) => x.status_code))}`);
      let b = truthy(won) ? await j(won[0]) : {};
      const ck = truthy(won) ? won[0].headers.get("set-cookie", "") : "";
      check(b.mode === "users" && b.source === "db" && truthy((b.person ?? {}).admin) && truthy(b.csrf) && ck.includes("quadra_session="),
        `fresh: switching to users signs the first admin in ${pyrepr(b).slice(0, 300)}`);
      const boss = (b.person ?? {}).id ?? "";
      const c3 = new Http({ base_url: nb, timeout: 60, cookies: truthy(won) ? won[0].cookies : null, headers: { "X-CSRF-Token": b.csrf ?? "" } });
      check((await c3.get("/api/auth")).json().admins === 1, "fresh: one first admin after concurrent switches");
      try {
        const me = (await c3.get("/api/me")).json();
        check(me.via === "session" && me.person.id === boss, `fresh: first admin session works ${pyrepr(me).slice(0, 200)}`);
        const i3 = (await c.get("/api/auth")).json();
        check(has(i3, { mode: "users", source: "db", switchable: true }) && !py_in("users", i3) && (await c.get("/api/session")).status_code === 401,
          `fresh: users mode applies at once ${pyrepr(i3)}`);
        r = await c3.post("/api/auth/mode", { json: { mode: "users", admin: { username: "again", password: PW } } });
        check(r.status_code === 409, `fresh: a second first admin refused ${r.status_code}`);
        r = await c3.post("/api/auth/mode", { json: { mode: "none" } });
        b = await j(r);
        check(r.status_code === 200 && b.sessions_ended === 1 && r.headers.get("set-cookie", "").includes("quadra_session="),
          `fresh: switching to none ends all sessions and clears the cookie ${r.status_code} ${pyrepr(b).slice(0, 200)}`);
        const au = (await c.get("/api/audit?action=auth.mode&result=ok")).json();
        check(au.total === 2 && eq(new Set(au.items.map((a) => a.detail ?? null)), new Set([`mode: none -> users; first admin: ${boss}`, "mode: users -> none; sessions ended: 1"])),
          `fresh: mode switches audited ${pyrepr(au.items.map((a) => a.detail ?? null))}`);
      } finally {
        c3.aclose();
      }
    } finally {
      c2.aclose();
    }
    r = await c.post("/api/users", { json: { id: "later", roles: ["admin"], password: PW } });
    check(r.status_code === 201, `fresh: none mode can prepare accounts ${r.status_code} ${r.text.slice(0, 200)}`);
    r = await c.post("/api/login", { json: { username: "later", password: PW } });
    check(r.status_code === 400, `fresh: login is off in none mode ${r.status_code}`);
  } finally {
    c.aclose();
  }
  let ctx = await browser.newContext({ viewport: { width: 1280, height: 800 } });
  try {
    const pn = await ctx.newPage();
    await pn.goto(nb + "/audit");
    await wait_ready(pn, "audit", -1);
    check((await pn.locator(".login").count()) === 0 && (await pn.locator("#view").count()) === 1, "fresh: none mode opens the app with no sign-in");
    await pn.screenshot({ path: path.join(SHOTS, "fresh-none.png") });
  } finally {
    await ctx.close();
  }
  c = new Http({ base_url: nb, timeout: 60 });
  try {
    const r = await c.post("/api/auth/mode", { json: { mode: "users" } });
    check(r.status_code === 200 && (await j(r)).mode === "users", `fresh: switching to users with an admin present needs no new admin ${r.text.slice(0, 200)}`);
  } finally {
    c.aclose();
  }
  await S.stop("fresh-none");
  nb = await S.serve("fresh-none", "pilot_fresh_none", S.fresh, undefined, false);
  c = new Http({ base_url: nb, timeout: 60 });
  try {
    const info = (await c.get("/api/auth")).json();
    check(has(info, { mode: "users", source: "db" }), `fresh: the switched mode survives a restart ${pyrepr(info)}`);
    const r = await c.post("/api/login", { json: { username: "later", password: PW } });
    check(r.status_code === 200, `fresh: prepared account signs in after the switch ${r.status_code}`);
  } finally {
    c.aclose();
  }
  await S.stop("fresh-none");
  const ub = await S.serve("fresh-users", "pilot_fresh_users", S.fresh, envu);
  c = new Http({ base_url: ub, timeout: 60 });
  try {
    const info = (await c.get("/api/auth")).json();
    check(has(info, { mode: "users", source: "env", switchable: false, password: true, fixture_logins: false, setup: true }),
      `fresh: users mode with no accounts opens setup ${pyrepr(info)}`);
  } finally {
    c.aclose();
  }
  ctx = await browser.newContext({ viewport: { width: 1280, height: 800 } });
  try {
    const pu = await ctx.newPage();
    const ctx2 = await browser.newContext({ viewport: { width: 390, height: 800 } });
    const pe = await ctx2.newPage();
    await pu.goto(ub + "/audit");
    await wait_ready(pu, "login", -1);
    check((await pu.locator("[data-login=setup]").count()) === 1 && (await pu.locator(".login .who").count()) === 0, "fresh: users mode first run shows admin setup");
    await pu.screenshot({ path: path.join(SHOTS, "fresh-setup.png") });
    await pu.fill("#lu", "first");
    await pu.fill("#ln", "First Admin");
    await pu.fill("#lp", PW);
    await pu.fill("#lp2", PW + "x");
    await pu.click(".login-form button[type=submit]");
    check((await pu.innerText("[data-autherr]")).includes("do not match"), "fresh: setup checks the repeated password");
    await pu.fill("#lp2", PW);
    await pu.click(".login-form button[type=submit]");
    await wait_ready(pu, "audit", -1);
    check((await pu.locator("#view").count()) === 1, "fresh: setup signs the admin in");
    await pu.reload();
    await wait_ready(pu, "audit", -1);
    check((await pu.locator(".login").count()) === 0, "fresh: session survives reload");
    const r = await pu.evaluate("() => fetch('/api/users', {method: 'POST', headers: {'Content-Type': 'application/json', 'X-CSRF-Token': ''}, body: JSON.stringify({id: 'zz', roles: []})}).then(r => r.status)");
    check(r === 403, `fresh: browser POST without CSRF refused ${r}`);
    await pu.evaluate("fetch('/api/logout', {method: 'POST'})");
    await pu.reload();
    await wait_ready(pu, "login", -1);
    check((await pu.locator("[data-login=password] #lu").count()) === 1 && (await pu.locator("[data-login=password] #lp").count()) === 1, "fresh: sign-in page has a password form");
    await pu.fill("#lu", "first");
    await pu.fill("#lp", "wrong password!!");
    let s0 = await seq(pu);
    await pu.click(".login-form button[type=submit]");
    await wait_ready(pu, "login", s0);
    check((await pu.innerText("[data-autherr]")).toLowerCase().includes("wrong username or password"), "fresh: bad sign-in shows the server error");
    await pu.fill("#lp", PW);
    await pu.click(".login-form button[type=submit]");
    await wait_ready(pu, "audit", -1);
    check((await pu.locator("#view").count()) === 1, "fresh: password sign-in opens the app");
    await pu.screenshot({ path: path.join(SHOTS, "fresh-signed-in.png") });
    await pe.route("**/api/auth", (rt) => rt.abort("connectionrefused"));
    await pe.goto(ub + "/audit");
    await wait_ready(pe, "login", -1);
    check((await pe.innerText("[data-autherr]")).includes("Server unreachable") && (await pe.locator("[data-retry]").count()) === 1,
      "fresh: sign-in page shows a failed auth request with Retry");
    await pe.unroute("**/api/auth");
    s0 = await seq(pe);
    await pe.click("[data-retry]");
    await wait_ready(pe, "login", s0);
    check((await pe.locator("[data-login=password] #lu").count()) === 1, "fresh: Retry loads the sign-in form at phone width");
    await pe.screenshot({ path: path.join(SHOTS, "fresh-login-narrow.png") });
    await ctx2.close();
  } finally {
    await ctx.close();
  }
  c = new Http({ base_url: ub, timeout: 60 });
  try {
    let r = await c.post("/api/login", { json: { username: "first", password: PW } });
    c.hdrs["X-CSRF-Token"] = (await j(r)).csrf ?? "";
    r = await c.post("/api/auth/mode", { json: { mode: "none" } });
    check(r.status_code === 409 && (await j(r)).source === "env" && (await c.get("/api/me")).status_code === 200,
      `fresh: QUADRA_AUTH pins the mode ${r.status_code} ${r.text.slice(0, 160)}`);
  } finally {
    c.aclose();
  }
}

const USERS_YAML = `instance: {id: firmware, name: Firmware}
dev: {clock: true}
board: leads
owner_groups:
  leads: {label: Leads}
  eng: {label: Engineers}
roles:
  steward: {kind: human, can: [propose, approve, comment, release]}
  editor: {kind: human, can: [propose, comment]}
  reviewer: {kind: human, can: [comment]}
  viewer: {kind: human, can: []}
  service: {kind: service, can: [propose, attach, checks]}
`;
const USERS_SIZES = [[1440, 900], [1024, 768], [390, 844]];

async function u_ctx(browser, w, h, theme) {
  const ctx = await browser.newContext({ viewport: { width: w, height: h } });
  await ctx.addInitScript(`try { localStorage.setItem('quadra.theme', '${theme}') } catch (e) {}`);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(e.message));
  return [ctx, pg, errs];
}

async function u_go(pg, base, p, view) {
  await pg.goto(base + p);
  await wait_ready(pg, view, -1);
}

async function u_signin(pg, base, user, pw, p, view) {
  await u_go(pg, base, p, "login");
  await pg.fill("#lu", user);
  await pg.fill("#lp", pw);
  await click_wait(pg, ".login-form button[type=submit]", view);
}

function u_shot_user(theme, w) {
  return `shot-${theme}-${w}`;
}

async function u_shots(browser, base, theme, w, h, out) {
  const [ctx, pg, errs] = await u_ctx(browser, w, h, theme);
  const tag = `${theme}-${w}`;
  try {
    await u_go(pg, base, "/settings/users", "login");
    await pg.fill("#lu", u_shot_user(theme, w));
    await pg.fill("#lp", "not the password");
    await click_wait(pg, ".login-form button[type=submit]", "login");
    check((await pg.innerText("[data-autherr]")).includes("Wrong username or password"), `users ${tag}: bad password error shown`);
    await pg.screenshot({ path: path.join(out, `signin-wrong-${tag}.png`) });
    await pg.fill("#lp", PW);
    await click_wait(pg, ".login-form button[type=submit]", "users");
    check((await pg.locator("tr[data-uid]").count()) > 0, `users ${tag}: list rows after sign-in`);
    await pg.screenshot({ path: path.join(out, `users-${tag}.png`) });
    await u_go(pg, base, "/settings/users?sel=sortiz", "users");
    check((await pg.locator(".au-drawer[role=dialog]").count()) === 1, `users ${tag}: drawer opens from ?sel`);
    await pg.screenshot({ path: path.join(out, `drawer-${tag}.png`) });
    await u_go(pg, base, "/settings/access", "access");
    await pg.screenshot({ path: path.join(out, `access-${tag}.png`), fullPage: true });
    await u_go(pg, base, "/account", "account");
    await pg.screenshot({ path: path.join(out, `account-${tag}.png`) });
    await u_go(pg, base, "/", "wb");
    check((await pg.locator(".qr-rail [data-acct]").count()) === 1, `users ${tag}: the rail has the account button`);
    await pg.screenshot({ path: path.join(out, `workbench-${tag}.png`) });
    const sw = await pg.evaluate("document.documentElement.scrollWidth <= window.innerWidth + 1");
    check(sw, `users ${tag}: no horizontal overflow`);
    check(!truthy(errs), `users ${tag}: no page errors ${pyrepr(errs.slice(0, 2))}`);
  } finally {
    await ctx.close();
  }
}

async function g_users(S, browser) {
  const cfg = path.join(S.dir, "users.yaml");
  write(cfg, USERS_YAML);
  const out = path.join(SHOTS, "users");
  rmtree(out);
  fs.mkdirSync(out);
  const base = await S.serve("users", "pilot_users", cfg);
  let c = new Http({ base_url: base, timeout: 60 });
  try {
    const info = (await c.get("/api/auth")).json();
    check(info.mode === "none" && info.switchable === true && info.users === 0, `users: fresh install is no sign-in, switchable, no users ${pyrepr(info)}`);
  } finally {
    c.aclose();
  }
  const shot_none = [];
  for (const theme of ["dark", "light"]) {
    for (const [w, h] of USERS_SIZES) shot_none.push([theme, w, h]);
  }

  const none_shots = async (theme, w, h) => {
    const [ctx, pg, errs] = await u_ctx(browser, w, h, theme);
    const tag = `${theme}-${w}`;
    try {
      await u_go(pg, base, "/", "wb");
      check((await pg.locator("[data-nosign]").count()) === 1 && (await pg.locator("[data-acct]").count()) === 0, `users ${tag}: no sign-in header has the pill, no account menu`);
      await pg.screenshot({ path: path.join(out, `none-workbench-${tag}.png`) });
      await u_go(pg, base, "/settings/access", "access");
      check(await pg.locator("input[name=aumode][value=none]").isChecked(), `users ${tag}: Access shows no sign-in selected`);
      let r = await pg.evaluate(NAV_JS);
      if (w <= 760) {
        check(truthy(r.tabs) && eq(r.tab, ["more"]) && eq(r.sect, ["access"]) && r.over <= 1, `users ${tag}: tab bar marks More, section Access ${pyrepr(r)}`);
      } else {
        const sects = await pg.$$eval(".qr-sect a[data-sect]", "els => els.map((e) => e.dataset.sect)");
        check(eq(r.on, ["admin"]) && eq(r.sect, ["access"]) && eq(sects, ["rules", "access", "users", "roles"]), `users ${tag}: rail Admin lists Access, Users, Roles ${pyrepr(r)} ${pyrepr(sects)}`);
        const s = await seq(pg);
        await pg.click(".qr-sect a[data-sect=users]");
        await wait_ready(pg, "users", s);
        r = await pg.evaluate(NAV_JS);
        const um = (await pg.innerText(".qr-sect a[data-sect=users] .qr-n")).trim();
        check(eq(r.sect, ["users"]) && pg.url().includes("/settings/users") && um === "0", `users ${tag}: Admin section opens Users with its count ${pyrepr(r.sect)} '${um}'`);
        await pg.screenshot({ path: path.join(out, `none-users-${tag}.png`) });
      }
      await pg.screenshot({ path: path.join(out, `none-access-${tag}.png`), fullPage: true });
      check(!truthy(errs), `users ${tag}: no page errors in no sign-in mode ${pyrepr(errs.slice(0, 2))}`);
    } finally {
      await ctx.close();
    }
  };
  await Promise.all(shot_none.map(([t, w, h]) => none_shots(t, w, h)));

  const [ctx, pg, errs] = await u_ctx(browser, 1440, 900, "dark");
  try {
    await u_go(pg, base, "/settings/access", "access");
    check(await pg.locator("[data-first]").isHidden(), "users: first-admin form hidden while no sign-in is selected");
    const s0 = await seq(pg);
    await pg.check("input[name=aumode][value=users]");
    await wait_ready(pg, "access", s0);
    check(await pg.locator("[data-first]").isVisible(), "users: choosing accounts on an empty DB shows the first-admin form");
    check((await pg.innerText("[data-apply]")).trim() === "Create admin and apply", "users: Apply reads Create admin and apply");
    await pg.fill("#fa-name", "Riley Kim");
    await pg.fill("#fa-user", "rkim");
    await pg.fill("#fa-pw", PW);
    await pg.fill("#fa-pw2", PW + "x");
    await click_wait(pg, "[data-apply]", "access");
    check((await pg.innerText("[data-p=access] [data-err]")).includes("do not match"), "users: first admin checks the repeated password");
    await pg.fill("#fa-pw2", "short");
    await pg.fill("#fa-pw", "short");
    await click_wait(pg, "[data-apply]", "access");
    check((await pg.innerText("[data-p=access] [data-err]")).toLowerCase().includes("at least"), "users: server password rule shown on first admin");
    await pg.screenshot({ path: path.join(out, "access-first-admin-error-dark-1440.png"), fullPage: true });
    await pg.fill("#fa-pw", PW);
    await pg.fill("#fa-pw2", PW);
    await click_wait(pg, "[data-apply]", "access");
    const info = await pg.evaluate("() => fetch('/api/auth').then(r => r.json())");
    check(info.mode === "users" && info.admins === 1, `users: accounts on with one admin ${pyrepr(info)}`);
    check((await pg.locator(".qr-rail [data-acct]").count()) === 1 && (await pg.locator("[data-nosign]").count()) === 0, "users: the rail switches to the account menu");
    await pg.click(".qr-rail [data-acct]");
    await pg.waitForSelector(".au-menu [data-signout]");
    await pg.screenshot({ path: path.join(out, "account-menu-dark-1440.png") });
    await click_wait(pg, ".au-menu [data-signout]", "login");
    check((await pg.locator("[data-login=password]").count()) === 1, "users: sign out lands on the sign-in page");
    await pg.fill("#lu", "rkim");
    await pg.fill("#lp", "not the password");
    await click_wait(pg, ".login-form button[type=submit]", "login");
    const t = await pg.innerText("[data-autherr]");
    check(t.includes("Wrong username or password") && t.includes("attempts left"), `users: bad password shows the error with attempts left '${t}'`);
    check((await pg.locator("#lp.bad").count()) === 1, "users: bad password marks the password field");
    await pg.fill("#lp", PW);
    await click_wait(pg, ".login-form button[type=submit]", "wb");
    await u_go(pg, base, "/settings/users", "users");
    check((await pg.innerText("#aumatch")).startsWith("1 "), "users: list starts with the first admin");
    await click_wait(pg, "[data-new]", "users");
    check((await pg.locator(".au-drawer [data-newform]").count()) === 1, "users: New user opens the create drawer");
    await pg.fill("#nu-id", "sortiz");
    await pg.fill("#nu-name", "Sam Ortiz");
    await pg.fill("#nu-pw", PW);
    await pg.fill("#nu-pw2", PW);
    await pg.check("[data-nroles] [data-role=editor]");
    await click_wait(pg, "[data-create]", "users");
    check((await pg.locator(".au-drawer-wrap .au-drawer").count()) === 1 && (await pg.innerText("[data-uname]")) === "Sam Ortiz", "users: create opens the new user's drawer");
    check((await pg.locator("tr[data-uid=sortiz]").count()) === 1, "users: new user in the list");
    await pg.uncheck(".au-drawer [data-role=editor]");
    await pg.check(".au-drawer [data-role=steward]");
    check(await pg.locator("[data-saveroles]").isEnabled(), "users: role change enables Save roles");
    await click_wait(pg, "[data-saveroles]", "users");
    const u = await pg.evaluate("() => fetch('/api/users/sortiz').then(r => r.json())");
    check(eq(u.roles, ["steward"]), `users: role change saved ${pyrepr(u.roles ?? null)}`);
    check((await pg.innerText("tr[data-uid=sortiz]")).includes("steward"), "users: list row shows the new role");
    await u_go(pg, base, "/settings/users?sel=rkim", "users");
    await pg.uncheck(".au-drawer [data-role=admin]");
    await click_wait(pg, "[data-saveroles]", "drawer");
    check((await pg.innerText(".au-drawer [data-derr]")).includes("no admin"), "users: removing the last admin is refused with the server error");
    check(!truthy(errs), `users: no page errors ${pyrepr(errs.slice(0, 2))}`);
  } finally {
    await ctx.close();
  }
  c = new Http({ base_url: base, timeout: 60 });
  try {
    let r = await c.post("/api/login", { json: { username: "rkim", password: PW } });
    c.hdrs["X-CSRF-Token"] = r.json().csrf;
    for (const i of range(60)) {
      const n = String(i).padStart(3, "0");
      await c.post("/api/users", { json: { id: `user${n}`, name: `User ${n}`, roles: [i % 3 ? "viewer" : "reviewer"] } });
    }
    for (const t of ["dark", "light"]) {
      for (const [w] of USERS_SIZES) {
        r = await c.post("/api/users", { json: { id: u_shot_user(t, w), name: "Riley Kim", roles: ["admin", "steward"], password: PW } });
        check(r.status_code === 201, `users: shot admin created ${r.status_code} ${r.text.slice(0, 200)}`);
      }
    }
    for (const _ of range(5)) {
      await new Http({ base_url: base }).post("/api/login", { json: { username: "sortiz", password: "wrong wrong wrong" } });
    }
  } finally {
    c.aclose();
  }
  const jobs = [];
  for (const t of ["dark", "light"]) for (const [w, h] of USERS_SIZES) jobs.push(u_shots(browser, base, t, w, h, out));
  await Promise.all(jobs);
}

async function run_auth(groups, db, port) {
  const S = new AuthSrv(db, port);
  try {
    const jobs = [];
    if (groups.includes("auth")) jobs.push(["auth", () => g_auth(S)]);
    let browser = null;
    if (groups.includes("fresh") || groups.includes("users")) browser = await launch();
    if (groups.includes("fresh")) jobs.push(["fresh", () => g_fresh(S, browser)]);
    if (groups.includes("users")) jobs.push(["users", () => g_users(S, browser)]);
    for (const [g, job] of jobs) {
      const t = mono();
      try {
        await job();
      } catch (e) {
        check(false, `group ${g} raised ${errmsg(e)}`);
      }
      console.log(`group ${g} ${(mono() - t).toFixed(1)}s`);
    }
    if (browser) await browser.close();
  } finally {
    await S.close();
  }
}
const EMPTY_GROUPS = ["empty"];
const EMPTY_NONE = "urn:quadra:pilot:none";
const EMPTY_SIZES = [[1440, 900], [1024, 768], [390, 844]];
const EMPTY_VIEWS = [["workbench", "/"], ["search", "/search"], ["search-q", "/search?q=rail"], ["term", "/term?iri=" + quote(EMPTY_NONE)],
  ["approvals", "/approvals"], ["changesets", "/changesets"], ["promotions", "/promotions"], ["query", "/query"],
  ["query-run", "/query?" + urlencode({ text: "SELECT ?s ?p ?o WHERE { ?s ?p ?o } LIMIT 10", run: "1" })], ["versions", "/versions"],
  ["diff", "/versions?from=0&to=0"], ["rules", "/rules"], ["rule-new", "/rules?sel=new&edit=1"], ["workspaces", "/workspaces"],
  ["deprecations", "/deprecations"], ["audit", "/audit"]];
const EMPTY_EXPECTED_404 = ["/api/terms?iri=", "/api/terms/preview?iri="];

class Empty {
  constructor(db, port) {
    this.db = db;
    this.port = free_port(port);
    this.base = `http://127.0.0.1:${this.port}`;
    this.dir = path.join(SHOTS, "empty");
    this.env = {};
    for (const [k, v] of Object.entries(process.env)) if (k !== "QUADRA_CONFIG" && !k.startsWith("DGS_")) this.env[k] = v;
    Object.assign(this.env, { QUADRA_PG_URL: db, QUADRA_SCHEMA: "pilot_empty" });
    delete this.env.QUADRA_EMBED_MODEL;
    delete this.env.QUADRA_AUTH;
    this.proc = null;
  }

  async cli(...args) {
    return await run(cli_cmd(...args), { cwd: this.dir, env: this.env });
  }

  async start() {
    rmtree(this.dir);
    makedirs(this.dir);
    const r = await this.cli("init", "--reset");
    check(r.returncode === 0, `empty: init with no config and no --example ${r.stderr.slice(-300)}`);
    this.proc = popen(cli_cmd("serve", "--port", String(this.port)), { cwd: this.dir, env: this.env, log: path.join(SHOTS, "server-empty.log") });
    if (!(await wait_http(this.base + "/api/session", this.proc))) {
      throw new Error("empty server did not start " + read(path.join(SHOTS, "server-empty.log")).slice(-500));
    }
    this.A = new Api(this.base);
    this.c = new Http({ base_url: this.base, timeout: 30 });
  }

  async close() {
    if (this.c) {
      await this.c.aclose();
    }
    if (this.A) {
      await this.A.close();
    }
    if (this.proc) {
      this.proc.terminate();
      try {
        await this.proc.wait(5);
      } catch (e) {
        this.proc.kill();
      }
    }
  }
}

async function g_empty_api(E) {
  const c = E.c;
  const s = await j(await c.get("/api/session"));
  check((s.person ?? {}).id === "admin" && eq(s.head, 0), `empty: session opens without sign-in at version 0 ${pyrepr(s).slice(0, 200)}`);
  check(Object.entries(s.counts ?? {}).filter(([k]) => k !== "rules").every(([, v]) => v === 0 || v === false), `empty: session counts are zero ${pyrepr(s.counts)}`);
  check(!truthy((s.instance ?? {}).namespaces) && !truthy((s.instance ?? {}).modules) && eq(((s.instance ?? {}).dev ?? {}).logins, 0),
    `empty: no example namespaces, modules or fixture logins ${pyrepr(s.instance).slice(0, 200)}`);
  let r = await c.post("/sparql", { content: "SELECT (COUNT(*) AS ?n) WHERE { { ?s ?p ?o } UNION { GRAPH ?g { ?s ?p ?o } } }",
    headers: { "Content-Type": "application/sparql-query", Accept: "application/sparql-results+json" } });
  check(r.status_code === 200 && r.json().results.bindings[0].n.value === "0", `empty: the store holds no triples ${r.status_code} ${r.text.slice(0, 200)}`);
  const gets = ["/api/versions?releases=1&size=20", "/api/versions?size=8", "/api/graphs", "/api/embeddings", "/api/search?q=rail", "/api/search?q=",
    "/api/changesets", "/api/changesets?state=open", "/api/changesets/counts", "/api/changesets?action=promote", "/api/queries", "/api/queries?scope=team",
    "/api/rules", "/api/workspaces?page=1", "/api/deprecations?page=1", "/api/audit", "/api/events", "/api/diff?from=0&to=0&size=200",
    "/api/diff/count?from=0&to=0", "/api/ontology", "/api/catalog", "/api/config", `/api/terms/count?iri=${quote(EMPTY_NONE)}&tab=facts`,
    `/api/comments?limit=100&target=${quote(EMPTY_NONE)}`, `/api/terms/facts?iri=${quote(EMPTY_NONE)}&dir=out`];
  const res = await Promise.all(gets.map((u) => c.get(u)));
  const bad = zip(gets, res).filter(([u, x]) => x.status_code !== 200).map(([u, x]) => [u, x.status_code, x.text.slice(0, 120)]);
  check(!truthy(bad), `empty: every list endpoint answers 200 on an empty store ${pyrepr(bad.slice(0, 4))}`);
  const lists = {};
  for (const [u, x] of zip(gets, res)) if (x.status_code === 200) lists[u] = x.json();
  const v = lists["/api/versions?releases=1&size=20"] ?? {};
  check(eq(v.items, []) && eq(v.releases, 0), `empty: no releases ${pyrepr(v).slice(0, 160)}`);
  const cs = lists["/api/changesets"] ?? {};
  check(eq(cs.items, []) && eq(cs.total, 0), `empty: no change sets ${pyrepr(cs).slice(0, 160)}`);
  check(eq((lists["/api/graphs"] ?? {}).items, []), `empty: no graphs ${pyrepr(lists["/api/graphs"]).slice(0, 160)}`);
  const e = lists["/api/embeddings"] ?? {};
  check(eq(e.models, []), `empty: no embedding models ${pyrepr(e).slice(0, 160)}`);
  for (const q of ['PREFIX quadra: <urn:quadra:>\nSELECT ?node ?score WHERE { ?node quadra:similar ("rail" ?score) } ORDER BY DESC(?score) LIMIT 20',
    "SELECT ?s ?p ?o WHERE { ?s ?p ?o } LIMIT 10"]) {
    r = await c.post("/api/query", { json: { query: q, page: 1, size: 20 } });
    const b = r.headers.get("content-type", "").startsWith("application/json") ? r.json() : {};
    check(r.status_code === 200 && eq(b.rows, []) && eq(b.total, 0), `empty: ${split(q).at(-6)} query returns zero rows ${r.status_code} ${r.text.slice(0, 200)}`);
  }
}

const EMPTY_JS = String.raw`() => {
  const over = document.scrollingElement.scrollWidth - innerWidth;
  const clipped = [...document.querySelectorAll('button, a, input, select, .chip, .big, .wb-pill, .wb-ms')].filter((e) => e.checkVisibility() && e.getBoundingClientRect().right > innerWidth + 1 && !(e.closest('.qr-sect') && getComputedStyle(e.closest('.qr-sect')).overflowX === 'auto')).map((e) => (e.id || e.className || e.tagName) + ':' + Math.round(e.getBoundingClientRect().right));
  const text = document.body.innerText;
  const bad = ['undefined', 'NaN', '[object Object]', 'null'].filter((w) => new RegExp('(^|\\W)' + w.replace(/[\[\]]/g, '\\$&') + '(\\W|$)').test(text));
  return { over, clipped: clipped.slice(0, 6), bad, ready: document.documentElement.dataset.ready || '' };
}`;

async function g_empty_ui(browser, E, theme, w, h) {
  const ctx = await browser.newContext({ viewport: { width: w, height: h } });
  ctx.setDefaultTimeout(8000);
  await ctx.addInitScript(`if (!sessionStorage.getItem('pilot-init')) { sessionStorage.setItem('pilot-init', '1'); localStorage.clear(); localStorage.setItem('quadra.theme', '${theme}'); }`);
  const pg = await ctx.newPage();
  const errs = [], http = [];
  pg.on("pageerror", (e) => errs.push(String(e.message).slice(0, 200)));
  pg.on("console", (m) => (m.type() === "error" && !m.text().includes("404") ? errs.push(m.text().slice(0, 200)) : null));
  const body = async (r) => {
    try {
      http.push([r.status(), r.url(), (await r.text()).slice(0, 160)]);
    } catch (e) {
      http.push([r.status(), r.url(), String(e?.message ?? e).slice(0, 80)]);
    }
  };
  pg.on("response", (r) => (r.status() >= 400 && !EMPTY_EXPECTED_404.some((x) => r.url().includes(x)) ? body(r) : null));
  const tag = `${theme} ${w}`;
  try {
    for (const [name, vpath] of EMPTY_VIEWS) {
      const n0 = errs.length, h0 = http.length;
      const s = await seq(pg);
      await pg.goto(E.base + vpath);
      try {
        await pg.waitForFunction("([a]) => { const r = document.documentElement.dataset.ready || ''; return r && +r.split(':')[1] > a; }", [s ? -1 : 0]);
      } catch (e) {
        check(false, `empty ${tag} ${name}: view signals ready ${String(e?.message ?? e).slice(0, 80)}`);
        continue;
      }
      if (name === "workbench") {
        await pg.waitForFunction("() => document.querySelector('#wbout') && (document.querySelector('#wbcattotal').textContent !== '…' || document.querySelector('#wbcat .wb-err'))");
        const ce = await pg.evaluate("() => (document.querySelector('#wbcat .wb-err') || {}).textContent || ''");
        check(!truthy(ce), `empty ${tag} wb: catalog loads ${pyrepr(ce.slice(0, 160))}`);
      }
      let r = await pg.evaluate(EMPTY_JS);
      const nm = r.ready.split(":")[0];
      check(name === "term" ? nm === "notfound" : !["error", "unreachable", "login", "notfound"].includes(nm), `empty ${tag} ${name}: renders its view, not ${nm}`);
      check(r.over <= 0 && !truthy(r.clipped), `empty ${tag} ${name}: fits the viewport (overflow ${r.over}, clipped ${pyrepr(r.clipped)})`);
      check(!truthy(r.bad), `empty ${tag} ${name}: no undefined/NaN/null text ${pyrepr(r.bad)}`);
      await pg.screenshot({ path: path.join(E.dir, `${name}-${w}-${theme}.png`) });
      if (name === "workbench") {
        const cnt = (await pg.innerText("#wbcnt")).trim();
        const stats = (await pg.innerText("#wbstats")).trim();
        const total = (await pg.innerText("#wbcattotal")).trim();
        check(stats === "0 triples · 0 graphs" && total === "0", `empty ${tag} wb: header and catalog count zero ${pyrepr(stats)} ${pyrepr(total)}`);
        check(["0 rows", ""].includes(cnt), `empty ${tag} wb: default query shows 0 rows ${pyrepr(cnt)}`);
        for (const v of ["json", "graph", "table"]) {
          const q0 = await pseq(pg, "query");
          await pg.click(`#wbview [data-v=${v}]`);
          await wait_p(pg, "query", q0);
          if (v !== "table") {
            await pg.screenshot({ path: path.join(E.dir, `workbench-${v}-${w}-${theme}.png`) });
          }
          r = await pg.evaluate(EMPTY_JS);
          check(r.over <= 0 && !truthy(r.bad), `empty ${tag} wb ${v}: renders with no rows ${pyrepr(r)}`);
        }
        if (w < 1240) {
          await pg.click("#wbswitch [data-to=vector]");
        }
        let v0 = await pseq(pg, "vector");
        await pg.fill("#wbvq", "rail");
        await pg.press("#wbvq", "Enter");
        await wait_p(pg, "vector", v0);
        const vt = (await pg.innerText("#wbmatches")).trim();
        check(vt === "0 matches" && (await pg.locator("#wbmatches .wb-err").count()) === 0, `empty ${tag} wb: vector search with no embeddings returns 0 matches ${pyrepr(vt.slice(0, 120))}`);
        await pg.screenshot({ path: path.join(E.dir, `workbench-vector-${w}-${theme}.png`) });
        v0 = await pseq(pg, "vector");
        await pg.click(".wb-vtabs [data-vt=indexes]");
        await wait_p(pg, "vector", v0);
        check((await pg.locator("#wbvindexes .wb-err").count()) === 0, `empty ${tag} wb: Indexes tab renders`);
        await pg.click(".wb-vtabs [data-vt=search]");
        await pg.fill("#wbvq", "");
        await pg.press("#wbvq", "Enter");
        if (w < 1240) {
          await pg.click("#wbswitch [data-to=catalog]");
          if (await pg.locator("#wbswitch [data-to=query]").isVisible()) {
            await pg.click("#wbswitch [data-to=query]");
          }
        }
      }
      check(errs.length === n0, `empty ${tag} ${name}: no console or page errors ${pyrepr(errs.slice(n0, n0 + 3))}`);
      check(http.length === h0, `empty ${tag} ${name}: every request answers 2xx ${pyrepr(http.slice(h0, h0 + 3))}`);
    }
  } finally {
    await ctx.close();
  }
}

async function run_empty(groups, db, port) {
  const E = new Empty(db, port);
  try {
    const t = mono();
    await E.start();
    console.log(`empty setup ${(mono() - t).toFixed(1)}s, server ${E.base}`);
    await g_empty_api(E);
    const browser = await launch();
    let active = 0;
    const waiting = [];
    const acquire = async () => {
      if (active < 3) {
        active += 1;
        return;
      }
      await new Promise((r) => waiting.push(r));
    };
    const release = () => {
      const nx = waiting.shift();
      if (nx) nx();
      else active -= 1;
    };
    const one = async (th, w, h) => {
      await acquire();
      try {
        await g_empty_ui(browser, E, th, w, h);
      } finally {
        release();
      }
    };
    const jobs = [];
    for (const th of ["dark", "light"]) for (const [w, h] of EMPTY_SIZES) jobs.push(one(th, w, h));
    const res = (await Promise.allSettled(jobs)).map((x) => (x.status === "fulfilled" ? x.value : x.reason instanceof Error ? x.reason : new Error(String(x.reason))));
    for (const r of res) {
      if (r instanceof Error) {
        check(false, `empty raised ${errmsg(r)}`);
      }
    }
    await browser.close();
    console.log(`group empty ${(mono() - t).toFixed(1)}s`);
  } finally {
    await E.close();
  }
}

const IX_GROUPS = ["ixboot"];
const IXQ = "Core array clock gating";

class IxSrv {
  constructor(db, port) {
    this.db = db;
    this.port = port;
    this.procs = {};
    this.env = { ...process.env, QUADRA_PG_URL: db, QUADRA_SCHEMA: "pilot_ixboot", QUADRA_CONFIG: path.join(ROOT, FIXTURE_CONFIG) };
    delete this.env.QUADRA_IX_HOLD;
  }

  async sql(q, args = []) {
    return await with_db(this.db, { autocommit: true }, async (d) => {
      const cur = await d.execute(q, args);
      return cur.fields.length ? cur.fetchone() : null;
    });
  }

  async serve(name, hold, schema = "pilot_ixboot", env = null) {
    this.port = free_port(this.port + 1);
    env = truthy(env) ? env : this.env;
    env = hold ? { ...env, QUADRA_IX_HOLD: "1" } : env;
    const log = path.join(SHOTS, `server-ix-${name}.log`);
    const p = popen(cli_cmd("--schema", schema, "serve", "--port", String(this.port)), { cwd: ROOT, env, log });
    this.procs[name] = [p, log];
    const base = `http://127.0.0.1:${this.port}`;
    const t = mono();
    if (!(await wait_http(base + "/api/login/fixtures", p))) {
      throw new Error(`ixboot ${name} server did not start ` + read(log).slice(-600));
    }
    return [base, mono() - t];
  }

  async stop(name) {
    const [p] = this.procs[name] ?? [null, null];
    delete this.procs[name];
    if (p && p.poll() === null) {
      p.terminate();
      try {
        await p.wait(5);
      } catch (e) {
        p.kill();
      }
    }
  }

  log(name) {
    return read(path.join(SHOTS, `server-ix-${name}.log`));
  }

  async close() {
    for (const n of Object.keys(this.procs)) {
      await this.stop(n);
    }
  }
}

async function ix_wait(c, wh, timeout = 20) {
  const r = await c.get("/api/index/status", { params: { while: wh, timeout }, timeout: timeout + 10 });
  return await j(r);
}

async function ix_badge(browser, base, theme, w, h) {
  const tag = `ixboot ${w} ${theme}`;
  const ctx = await browser.newContext({ viewport: { width: w, height: h } });
  ctx.setDefaultTimeout(8000);
  await ctx.addInitScript(`try { localStorage.setItem('quadra.theme', '${theme}') } catch (_) {}`);
  await ctx.addCookies([{ name: "quadra_token", value: "dev-admin", url: base }]);
  const pg = await ctx.newPage();
  const errs = [];
  pg.on("pageerror", (e) => errs.push(String(e.message)));
  await nav(pg, base, "/search", "search");
  const b = pg.locator("#ixbadge");
  const shown = (await b.count()) === 1 && (await b.innerText()).trim() === "Index rebuilding";
  const box = shown ? await b.boundingBox() : null;
  check(shown && box && box.x >= 0 && box.x + box.width <= w && box.height <= 24, `${tag}: Terms header shows the Index rebuilding badge in view ${pyrepr(box)}`);
  const head = await pg.locator(".rhead").boundingBox();
  const lst = await pg.locator("#results").boundingBox();
  await pg.screenshot({ path: path.join(SHOTS, `ixboot-${w}-${theme}.png`) });
  return [ctx, pg, errs, head, lst];
}

async function ix_badge_after(pg, errs, head, lst, tag, want) {
  await pg.waitForSelector("#ixbadge", { state: "detached", timeout: 20000 });
  await pg.waitForFunction("() => (document.documentElement.dataset.ready || '').startsWith('search:')");
  const h2 = await pg.locator(".rhead").boundingBox();
  const l2 = await pg.locator("#results").boundingBox();
  check(Math.abs(h2.height - head.height) < 0.5 && Math.abs(l2.y - lst.y) < 0.5, `${tag}: badge clears with no layout shift (${head.height}->${h2.height}, list ${lst.y}->${l2.y})`);
  const tot = parseInt((await pg.innerText("#total")).replace(/,/g, "").replace(/\++$/, ""), 10);
  check(tot === want, `${tag}: Terms list refreshes after the rebuild (${tot} terms, want ${want})`);
  check(!truthy(errs), `${tag}: no page errors ${pyrepr(errs.slice(0, 2))}`);
}

async function g_ixboot(X) {
  const n0 = (await X.sql("select count(*) from pilot_ixboot.ix"))[0];
  await X.sql("update pilot_ixboot.ix_state set config = 'pilot-stale' where id = 1");
  const [base, up] = await X.serve("a", true);
  const A = new Api(base);
  try {
    const c = A.as_("dev-admin");
    let st = await ix_wait(c, "starting");
    check(st.state === "rebuilding" && st.reason === "config", `ixboot: server answers while the stale index rebuilds (${up.toFixed(2)}s to listen) ${pyrepr(st)}`);
    st = await ix_wait(c, "rebuilding:");
    check(st.held === true, `ixboot: rebuild reaches the hold point ${pyrepr(st)}`);
    let t = mono();
    let r = await j(await c.get("/api/search", { params: { q: IXQ }, timeout: 5 }));
    let dt = mono() - t;
    check(dt < 2 && r.index === "rebuilding" && (r.items ?? []).some((i) => i.label.startsWith(IXQ)),
      `ixboot: search reads the previous index during the rebuild (${dt.toFixed(2)}s, ${pyrepr(r.total)} hits, index=${pyrepr(r.index)})`);
    const uniq = sha256(String(BigInt(Date.now()) * 1000000n + (process.hrtime.bigint() % 1000000n)), 10);
    const lab = `Ixboot fresh term ${uniq}`;
    t = mono();
    const ld = await c.post("/api/load?graph=hw/power", { content: Buffer.from(`<urn:pilot:ixboot:${uniq}> <http://www.w3.org/2000/01/rdf-schema#label> "${lab}" .\n`),
      headers: { "Content-Type": "application/n-triples" }, timeout: 10 });
    dt = mono() - t;
    check(ld.status_code < 300 && dt < 3, `ixboot: a write during the rebuild returns without waiting on it (${ld.status_code}, ${dt.toFixed(2)}s) ${ld.text.slice(-300)}`);
    {
      const browser = await launch();
      const views = await Promise.all([["dark", 1440, 700], ["light", 1440, 700], ["light", 390, 800], ["dark", 390, 800]].map(([th, w, h]) => ix_badge(browser, base, th, w, h)));
      await c.post("/api/admin/ix", { json: { release: true } });
      st = await ix_wait(c, "rebuilding");
      check(st.state === "ready" && truthy(st.finished), `ixboot: rebuild finishes ${pyrepr(st)}`);
      await Promise.all(zip([["dark", 1440, 0], ["light", 1440, 0], ["light", 390, 0], ["dark", 390, 0]], views).map(([[th, w], [, pg, errs, head, lst]]) => ix_badge_after(pg, errs, head, lst, `ixboot ${w} ${th}`, n0 + 1)));
      for (const v of views) {
        await v[0].close();
      }
      await browser.close();
    }
    r = await j(await c.get("/api/search", { params: { q: lab } }));
    check((r.items ?? []).some((i) => i.label === lab) && !py_in("index", r), `ixboot: the write made during the rebuild is indexed after it (${pyrepr(r.total)})`);
    const [n1, cfgv] = await X.sql("select (select count(*) from pilot_ixboot.ix), (select config from pilot_ixboot.ix_state where id = 1)");
    check(n1 === n0 + 1 && cfgv !== "pilot-stale", `ixboot: index holds every term after the rebuild (${n0} -> ${n1})`);
    check(count(X.log("a"), "ix rebuild config") === 1, "ixboot: one full rebuild logged on start");
    await X.stop("a");
    const [base_b] = await X.serve("b", false);
    const ab = new Api(base_b);
    st = await ix_wait(ab.as_("dev-admin"), "starting");
    await ab.close();
    check(st.state === "ready" && !X.log("b").includes("ix rebuild"), `ixboot: restart with a current index skips the rebuild ${pyrepr(st)}`);
    await X.stop("b");
    await X.sql("delete from pilot_ixboot.ix_state");
    await X.sql("delete from pilot_ixboot.ix");
    const [base_c] = await X.serve("c", true);
    const cc = new Api(base_c);
    const c3 = cc.as_("dev-admin");
    await ix_wait(c3, "starting");
    st = await ix_wait(c3, "rebuilding:");
    t = mono();
    r = await j(await c3.get("/api/search", { params: { q: IXQ }, timeout: 5 }));
    dt = mono() - t;
    check(st.reason === "new" && dt < 2 && eq(r.total, 0) && r.index === "rebuilding",
      `ixboot: with no index, search answers at once and reports the rebuild (${dt.toFixed(2)}s, ${pyrepr(r.total)}, ${pyrepr(st)})`);
    const [base_d] = await X.serve("d", false);
    const cd = new Api(base_d);
    const c4 = cd.as_("dev-admin");
    let st4 = await ix_wait(c4, "starting", 10);
    check(st4.state === "rebuilding", `ixboot: a second server on the same DB waits on the first one's rebuild ${pyrepr(st4)}`);
    await c3.post("/api/admin/ix", { json: { release: true } });
    st = await ix_wait(c3, "rebuilding");
    st4 = await ix_wait(c4, "rebuilding");
    check(st.state === "ready" && st4.state === "ready", `ixboot: both servers report ready (${pyrepr(st.state)}, ${pyrepr(st4.state)})`);
    const logs = X.log("c") + X.log("d");
    check(count(logs, "ix rebuild new") === 1 && !X.log("d").includes("ix rebuild config"), `ixboot: two servers starting together rebuild once (${count(logs, "ix rebuild")})`);
    r = await j(await c4.get("/api/search", { params: { q: IXQ } }));
    const n2 = (await X.sql("select count(*) from pilot_ixboot.ix"))[0];
    check(n2 === n1 && (r.items ?? []).some((i) => i.label.startsWith(IXQ)), `ixboot: Terms results match after a rebuild from nothing (${n2} vs ${n1})`);
    await cc.close();
    await cd.close();
  } finally {
    await A.close();
  }
}

async function g_ixrestart(X) {
  const repos = path.join(SHOTS, "ix-ontologies");
  const env = { ...X.env, QUADRA_SCHEMA: "pilot_ixfw", QUADRA_CONFIG: path.join(ROOT, "examples/two-teams/firmware.yaml"), DGS_ONTOLOGY_REPOS: repos,
    DGS_ONTOLOGY_CACHE: path.join(SHOTS, "ix-ontology-cache"), DGS_CATALOG_URL: `http://127.0.0.1:${free_port(X.port + 50)}`, DGS_CATALOG_TOKEN: "pilot-catalog" };
  const fwdir = path.join(repos, "firmware");
  if (!(fs.existsSync(fwdir) && fs.statSync(fwdir).isDirectory())) {
    const r = await run(cli_cmd("example-repos", "--out", repos), { cwd: ROOT, env });
    check(r.returncode === 0, `ixrestart: example-repos ${r.stderr.slice(-300)}`);
  }
  await ensure_seed(env, X.db, "pilot_ixfw");
  for (const name of ["e", "f"]) {
    const [base, up] = await X.serve(name, false, "pilot_ixfw", env);
    const a = new Api(base);
    const st = await ix_wait(a.as_("dev-fw-lead"), "starting");
    await a.close();
    await X.stop(name);
    if (name === "f") {
      check(st.state === "ready" && !X.log("f").includes("ix rebuild") && !X.log("f").includes("insert into ix"),
        `ixrestart: restart of an ontology-pinned server with unchanged data does no index work (${up.toFixed(2)}s to listen) ${pyrepr(st)} ${pyrepr(splitlines(X.log("f")).filter((l) => l.includes("ix")).slice(0, 3))}`);
    }
  }
}

async function run_ix(db, port) {
  const X = new IxSrv(db, port);
  try {
    const t = mono();
    await ensure_seed(X.env, db, "pilot_ixboot");
    await g_ixboot(X);
    await g_ixrestart(X);
    console.log(`group ixboot ${(mono() - t).toFixed(1)}s`);
  } finally {
    await X.close();
  }
}

function out_line(s) {
  const b = Buffer.from(s + "\n");
  let o = 0;
  while (o < b.length) {
    try {
      o += fs.writeSync(1, b, o);
    } catch (e) {
      if (e.code !== "EAGAIN") throw e;
    }
  }
}

console.log = (...a) => out_line(a.map((x) => (typeof x === "string" ? x : pyrepr(x))).join(" "));

let WATCHDOG = null;

function hard_stop(secs) {
  const msg = `FAIL over budget: hard stop after ${secs.toFixed(0)}s`;
  WATCHDOG = spawn("sh", ["-c", `sleep ${secs}; [ "$(ps -o ppid= -p $$ | tr -d ' ')" = "${process.pid}" ] || exit 0; echo "${msg}"; kids=$(pgrep -P ${process.pid} | grep -v "^$$\\$"); kill -9 ${process.pid} $kids 2>/dev/null; exit 0`], { stdio: ["ignore", "inherit", "ignore"], detached: true });
  WATCHDOG.unref();
}

function finish(code) {
  if (WATCHDOG) {
    try {
      process.kill(-WATCHDOG.pid, "SIGKILL");
    } catch {}
  }
  for (const p of PROCS) {
    try {
      p.kill("SIGKILL");
    } catch {}
  }
  process.exit(code);
}

async function main() {
  const all = ["embed", "tls", "vecmem", ...GROUPS, ...BULK_GROUPS, ...VEC_GROUPS, ...QUERY_GROUPS, ...QPERF_GROUPS, ...SRV_GROUPS, ...AUTH_GROUPS, ...GV_GROUPS, ...CNT_GROUPS, ...GVS_GROUPS, ...TEAM_GROUPS, ...EMPTY_GROUPS, ...IX_GROUPS];
  const help = `usage: pilot [-h] [--groups GROUPS] [--budget BUDGET] [--port PORT] [--db DB] [--san]

End-to-end pilot: API, approval rules, web UI (desktop and narrow) and MCP.

options:
  -h, --help       show this help message and exit
  --groups GROUPS  comma-separated groups: ${all.join(", ")}; cutscale (opt-in) builds a scratch quadra_cutscale DB of AMD-size dated ticket graphs, times Terms, term page, Facts and MCP with and without cuts, then drops it (PILOT_CS_KEEP=1 keeps it)
  --budget BUDGET  fail when the run takes longer than this many seconds
  --port PORT      first port to try for the pilot server
  --db DB          Postgres URL (default $QUADRA_PG_URL or postgresql://onto@127.0.0.1:5498/onto)
  --san            run the ASan+UBSan build of quadra; any sanitizer report fails the run`;
  let a;
  try {
    a = parseArgs({ options: { groups: { type: "string", default: all.join(",") }, budget: { type: "string", default: "60" }, port: { type: "string", default: "7381" },
      db: { type: "string", default: process.env.QUADRA_PG_URL || "postgresql://onto@127.0.0.1:5498/onto" }, san: { type: "boolean", default: false }, help: { type: "boolean", short: "h", default: false } } }).values;
  } catch (e) {
    console.log(help);
    console.log(`pilot: error: ${e.message}`);
    return 2;
  }
  if (a.help) {
    console.log(help);
    return 0;
  }
  a.budget = parseFloat(a.budget);
  a.port = parseInt(a.port, 10);
  MODE.san = a.san;
  hard_stop(a.budget + 60 + 240 + (a.san ? 150 : 0) + 20);
  process.env.QUADRA_AUTH = "users";
  const groups = a.groups.split(",").filter((g) => g);
  const drop = (g) => groups.splice(groups.indexOf(g), 1);
  const summary = (dt, budget) => {
    console.log(`${PASSES[0]} passed, ${FAILS.length} failed, ${dt.toFixed(1)}s (budget ${budget.toFixed(0)}s)`);
    return FAILS.length || dt > budget ? 1 : 0;
  };
  const solo = async (name, fn) => {
    const t = mono();
    try {
      await fn();
    } catch (e) {
      check(false, `group ${name} raised ${errmsg(e)}`);
    }
    console.log(`group ${name} ${(mono() - t).toFixed(1)}s`);
  };
  let embed_task = null;
  if (groups.includes("embed")) {
    drop("embed");
    if (!groups.length) {
      const t = mono();
      await solo("embed", g_embed);
      return summary(mono() - t, a.budget);
    }
    embed_task = solo("embed", g_embed);
  }
  const t0 = mono();
  makedirs(SHOTS);
  await EMBED_BUILT?.catch(() => {});
  await run(["make", "-s"], { cwd: ROOT, check: true });
  if (groups.includes("cutscale")) {
    await solo("cutscale", () => g_cutscale(a.db));
    drop("cutscale");
    if (!groups.length) return summary(mono() - t0, a.budget + (MODE.cs_seeded ? 240 : 0));
  }
  process.env.PGGSSENCMODE ??= "disable";
  process.env.QUADRA_ENGINES ??= "2";
  if (MODE.san) {
    await run(["make", "-s", "SAN=1", "quadra"], { cwd: ROOT, check: true });
    const sdir = path.join(SHOTS, "san");
    rmtree(sdir);
    makedirs(sdir);
    process.env.ASAN_OPTIONS = `halt_on_error=1:abort_on_error=0:detect_leaks=0:quarantine_size_mb=1:thread_local_quarantine_size_kb=64:log_path=${sdir}/asan`;
    process.env.UBSAN_OPTIONS = `halt_on_error=1:print_stacktrace=1:log_path=${sdir}/ubsan`;
  }
  let vecmem_task = null;
  if (groups.includes("vecmem")) {
    drop("vecmem");
    if (!groups.length) {
      await solo("vecmem", () => g_vecmem(a.db));
      return summary(mono() - t0, a.budget);
    }
    vecmem_task = solo("vecmem", () => g_vecmem(a.db));
  }
  let tls_task = null;
  if (groups.includes("tls")) {
    drop("tls");
    if (!groups.length) {
      await solo("tls", g_tls);
      return summary(mono() - t0, a.budget);
    }
    tls_task = solo("tls", g_tls);
  }
  const env = { ...process.env, QUADRA_PG_URL: a.db, QUADRA_SCHEMA: "pilot", QUADRA_CONFIG: path.join(ROOT, FIXTURE_CONFIG) };
  if ((await run(["pg_isready", "-d", a.db])).returncode !== 0) await run(cli_cmd("db", "start", "--pg-port", String(new URL(a.db).port || 5498)), { cwd: ROOT, env, check: true });
  const tgroups = groups.filter((g) => TEAM_GROUPS.includes(g));
  let seeded = groups.some((g) => !EMPTY_GROUPS.includes(g) && !IX_GROUPS.includes(g)) ? await ensure_seed(env, a.db) : false;
  const run_main = async () => {
    let port = a.port;
    while (!port_free(port)) port += 1;
    const base = `http://127.0.0.1:${port}`;
    const srv = popen(cli_cmd("--schema", "pilot", "serve", "--port", String(port)), { cwd: ROOT, env, log: path.join(SHOTS, "server.log") });
    const A = new Api(base);
    try {
      const c = new Http();
      try {
        for (let i = 0; i < 400; i++) {
          try {
            if ((await c.get(base + "/api/login/fixtures")).status_code === 200) break;
          } catch {}
          await asleep(0.025);
        }
      } finally {
        c.aclose();
      }
      const tb = A.as_("dev-admin");
      await tb.post("/api/admin/clock", { json: { set: T0 } });
      const mk = await tb.post("/api/admin/reset", { json: { mark: "seed" } });
      if (mk.status_code === 404) await tb.post("/api/admin/mark", { json: { name: "seed" } });
      console.log(`setup ${(mono() - t0).toFixed(1)}s${seeded ? " (seeded)" : ""}, server ${base}`);
      for (const g of ["api", "rules", "reindex", "notfound", "gvis"]) {
        if (groups.includes(g)) {
          const t = mono();
          await (g === "api" ? g_api(A, base) : g === "rules" ? g_rules(A, base) : g === "notfound" ? g_notfound(A, base) : g === "gvis" ? g_gvis(A) : g_reindex(A, a.db));
          console.log(`group ${g} ${(mono() - t).toFixed(1)}s`);
          await tb.post("/api/admin/reset", { json: { mark: "seed" } });
          await tb.post("/api/admin/clock", { json: { set: T0 } });
        }
      }
      if (groups.includes("codelinks")) {
        const t = mono();
        await g_codelinks(base);
        console.log(`group codelinks ${(mono() - t).toFixed(1)}s`);
      }
      if (groups.includes("approve")) {
        const t = mono();
        await g_approve(A, base);
        console.log(`group approve ${(mono() - t).toFixed(1)}s`);
        await tb.post("/api/admin/reset", { json: { mark: "seed" } });
        await tb.post("/api/admin/clock", { json: { set: T0 } });
      }
      const par = groups.filter((g) => ["ui", "nav", "account", "narrow", "mcp", "busy", "detail", "offline", "fmt", "qback", "sclear", "inst", "selects", "termload", "rowclick", "vdiff", "terms"].includes(g));
      if (par.includes("terms")) {
        const ld = await tb.post("/api/load?graph=hw/power", { content: Buffer.from(TERMS_NONE), headers: { "Content-Type": "application/n-triples" } });
        check(ld.status_code < 300, `terms: load unprefixed terms ${ld.status_code} ${ld.text.slice(0, 200)}`);
      }
      if (par.length) {
        const t = mono();
        const browser = await launch();
        try {
          const fns = { ui: () => g_ui(browser, base, A), nav: () => g_nav(browser, base, A), account: () => g_account(browser, base, env), narrow: () => g_narrow(browser, base, A), mcp: () => g_mcp(base),
            busy: () => g_busy(browser, base, A, a.db), detail: () => g_detail(browser, base, A), offline: () => g_offline(browser, base), fmt: () => g_fmt(browser, base, A),
            qback: () => g_qback(browser, base), sclear: () => g_sclear(browser, base), inst: () => g_inst(browser, base), selects: () => g_selects(browser, base),
            termload: () => g_termload(browser, base, A), rowclick: () => g_rowclick(browser, base), vdiff: () => g_vdiff(browser, base, A, a.db), terms: () => g_terms(browser, base, A, a.db) };
          const order = ["ui", "nav", "account", "narrow", "mcp", "busy", "detail", "offline", "fmt", "qback", "sclear", "inst", "selects", "termload", "rowclick", "vdiff", "terms"];
          const jobs = order.filter((g) => par.includes(g));
          const res = await Promise.allSettled(jobs.map((g) => fns[g]()));
          jobs.forEach((g, i) => {
            if (res[i].status === "rejected") check(false, `group ${g} raised ${errmsg(res[i].reason)}`);
          });
        } finally {
          await browser.close();
        }
        console.log(`groups ${par.join(",")} ${(mono() - t).toFixed(1)}s`);
        await tb.post("/api/admin/reset", { json: { mark: "seed" } });
      }
    } finally {
      await A.close();
      await srv.stop(5);
    }
  };
  const guard = async (name, p) => {
    try {
      return await p;
    } catch (e) {
      check(false, `${name} raised ${errmsg(e)}`);
    }
  };
  const runners = [];
  if (groups.some((g) => GROUPS.includes(g))) runners.push(guard("main", run_main()));
  const bgroups = groups.filter((g) => BULK_GROUPS.includes(g));
  if (bgroups.length) runners.push(guard("bulk", run_bulk(bgroups, a.db, a.port + 200)));
  const vgroups = groups.filter((g) => VEC_GROUPS.includes(g));
  if (vgroups.length) runners.push(guard("vec", run_vec(vgroups, a.db, a.port + 300)));
  const qgroups = groups.filter((g) => QUERY_GROUPS.includes(g));
  if (qgroups.length) runners.push(guard("query", run_query(qgroups, a.db, a.port + 400)));
  const qpg = groups.filter((g) => QPERF_GROUPS.includes(g));
  if (qpg.length) runners.push(guard("qperf", run_qperf(qpg, a.db, a.port + 1100)));
  const agroups = groups.filter((g) => AUTH_GROUPS.includes(g));
  if (agroups.length) runners.push(guard("auth", run_auth(agroups, a.db, a.port + 700)));
  const ggroups = groups.filter((g) => GV_GROUPS.includes(g));
  if (ggroups.length) runners.push(guard("gview", run_gview(ggroups, a.db, a.port + 800)));
  if (groups.includes("counts")) runners.push(guard("counts", run_counts(a.db, a.port + 1200)));
  const vsgroups = groups.filter((g) => GVS_GROUPS.includes(g));
  if (vsgroups.length) runners.push(guard("gvscale", run_gvscale(vsgroups, a.db, a.port + 900)));
  const sgroups = groups.filter((g) => SRV_GROUPS.includes(g));
  if (sgroups.length) runners.push(guard("srv", run_srv(sgroups, a.db, a.port + 500)));
  if (groups.includes("empty")) runners.push(guard("empty", run_empty(groups, a.db, a.port + 600)));
  if (groups.includes("ixboot")) runners.push(guard("ixboot", run_ix(a.db, a.port + 1000)));
  if (tgroups.length) runners.push(guard("teams", run_teams(tgroups, a.db, a.port + 100)));
  const res = await Promise.all(runners);
  if (tgroups.length) seeded = res.at(-1) || seeded;
  if (embed_task) await embed_task;
  if (tls_task) await tls_task;
  if (vecmem_task) await vecmem_task;
  if (MODE.san) {
    const sdir = path.join(SHOTS, "san");
    const reports = fs.existsSync(sdir) ? fs.readdirSync(sdir).sort() : [];
    check(!reports.length, `san: no sanitizer reports (${reports.join(", ").slice(0, 300)})`);
    for (const n of reports.slice(0, 3)) console.log(read(path.join(sdir, n)).slice(-2000));
  }
  const dt = mono() - t0;
  const budget = a.budget + (seeded ? 60 : 0) + (MODE.ts_seeded || MODE.cs_seeded ? 240 : 0) + (MODE.san ? 150 : 0) + (embed_task ? 20 : 0);
  console.log(`${PASSES[0]} passed, ${FAILS.length} failed, ${dt.toFixed(1)}s (budget ${budget.toFixed(0)}s)`);
  if (dt > budget) {
    console.log("FAIL over budget");
    return 1;
  }
  return FAILS.length ? 1 : 0;
}

process.on("SIGINT", () => finish(130));
process.on("SIGTERM", () => finish(143));

main().then(finish, (e) => {
  console.log(`pilot raised ${e && e.stack ? e.stack : e}`);
  finish(1);
});
