import datetime as dt
import hashlib
import hmac
import json
import os
import re
import secrets
import sys

from argon2 import PasswordHasher, Type
from argon2.exceptions import InvalidHashError, VerificationError, VerifyMismatchError

from .changes import Rejected

ADMIN = "admin"
ADMIN_CAN = ("users", "propose", "approve", "comment", "release")
KINDS = ("human", "service", "agent")
ID_RE = re.compile(r"[a-z0-9][a-z0-9._-]{0,63}")
SESSION_COOKIE = "quadra_session"
FIXTURE_COOKIE = "onto_token"
TOKEN_PREFIX = "qt_"
MAX_PASSWORD = 1024
MAX_AGENT = 300
PH = PasswordHasher(time_cost=2, memory_cost=19456, parallelism=1, hash_len=32, salt_len=16, type=Type.ID)
DUMMY = PH.hash("quadra-dummy-password-for-timing")
SAFE = ("GET", "HEAD", "OPTIONS")
TABLES = ("auth_user", "auth_session", "auth_token", "auth_attempt", "auth_setting")
POLICY = {"min_password": (8, 128, 12), "lock_failures": (3, 50, 5), "lock_minutes": (1, 1440, 15), "session_idle_minutes": (5, 10080, 480),
          "session_max_hours": (1, 2160, 168)}
MODE_LOCK = 7275617761
MODES = ("none", "users")
SESSION_ID = 16


def sha(s):
    return hashlib.sha256(s.encode()).hexdigest()


def csrf_for(tok):
    return sha("quadra-csrf:" + tok)


def new_secret(prefix=""):
    return prefix + secrets.token_urlsafe(32)


def hash_password(pw):
    return PH.hash(pw)


def verify_password(h, pw):
    try:
        return PH.verify(h or DUMMY, pw) and bool(h)
    except (VerifyMismatchError, VerificationError, InvalidHashError):
        return False


def iso(v):
    return v.astimezone(dt.timezone.utc).isoformat() if isinstance(v, dt.datetime) else v


def merged_mcp(cfg, roles, kind):
    ms = [cfg.mcp[r] for r in roles if cfg.mcp.get(r)]
    if not ms:
        return cfg.mcp.get(kind) or {"tools": [], "sparql_update": False}
    if len(ms) == 1:
        return ms[0]
    tools = []
    for m in ms:
        for t in m.get("tools") or []:
            if t not in tools:
                tools.append(t)
    out = {"sparql_update": any(bool(m.get("sparql_update")) for m in ms)}
    star = [m for m in ms if "*" in (m.get("tools") or [])]
    if star:
        named = {t for t in tools if t != "*"}
        deny = [d for d in (star[0].get("deny") or []) if all(d in (m.get("deny") or []) for m in star[1:]) and d not in named]
        out["tools"] = ["*"]
        if deny:
            out["deny"] = deny
    else:
        out["tools"] = tools
    return out


def roles_of(p):
    if p.get("roles") is not None:
        return list(p["roles"])
    return [p["role"]] if p.get("role") else []


class Db:
    def __init__(self, c):
        self.c = c

    async def q(self, sql, args=None):
        cur = await self.c.execute(sql, args)
        return await cur.fetchall() if cur.description else []

    async def q1(self, sql, args=None):
        r = await self.q(sql, args)
        return r[0] if r else None

    async def x(self, sql, args=None):
        await self.c.execute(sql, args)


class Auth:
    def __init__(self, app):
        self.app = app
        self.cfg = app.cfg
        c = self.cfg.raw.get("auth") or {}
        self.conf = c
        self.base = {k: int(c.get(k, d)) for k, (_, _, d) in POLICY.items()}
        self.apply_policy(self.base)
        self.ip_n = int(c.get("ip_failures", 50))
        self.pin = None
        self.mode = None
        self.mode_source = None

    def apply_policy(self, pol):
        self.pol = dict(pol)
        self.idle = dt.timedelta(minutes=pol["session_idle_minutes"])
        self.max = dt.timedelta(hours=pol["session_max_hours"])
        self.min_pw = pol["min_password"]
        self.lock_n = pol["lock_failures"]
        self.lock_win = dt.timedelta(minutes=pol["lock_minutes"])

    def policy(self):
        return dict(self.pol)

    @property
    def switchable(self):
        return self.pin is None

    async def refresh(self, db=None):
        st = await (db or self.store).q1("select mode, policy from auth_setting where id = 1")
        pol = dict(self.base)
        for k, v in ((st or {}).get("policy") or {}).items():
            if k in POLICY and isinstance(v, int) and not isinstance(v, bool):
                pol[k] = v
        self.apply_policy(pol)
        if self.pin:
            self.mode, self.mode_source = self.pin
        elif st and st["mode"] in MODES:
            self.mode, self.mode_source = st["mode"], "db"
        else:
            self.mode, self.mode_source = "none", "default"

    async def set_policy(self, b):
        if not isinstance(b, dict) or not b:
            raise Rejected("policy fields required: " + ", ".join(POLICY), 400)
        for k, v in b.items():
            if k not in POLICY:
                raise Rejected(f"unknown policy field {k}", 400)
            lo, hi, _ = POLICY[k]
            if not isinstance(v, int) or isinstance(v, bool) or v < lo or v > hi:
                raise Rejected(f"{k} must be a whole number from {lo} to {hi}", 400, {"field": k})
        await self.refresh()
        was = self.policy()
        await self.store.x("""insert into auth_setting (id, policy, updated) values (1, %s::jsonb, %s)
                              on conflict (id) do update set policy = auth_setting.policy || excluded.policy, updated = excluded.updated""",
                           (json.dumps(b), self.now()))
        await self.refresh()
        return self.policy(), "; ".join(f"{k}: {was[k]} -> {v}" for k, v in b.items() if was[k] != v)

    async def set_mode(self, mode, admin, by):
        if mode not in MODES:
            raise Rejected("mode must be none or users", 400)
        async with self.store.pool.connection() as c:
            async with c.transaction():
                db = Db(c)
                await db.x("select pg_advisory_xact_lock(%s)", (MODE_LOCK,))
                await self.refresh(db)
                if self.pin:
                    raise Rejected(f"auth mode is set by {'QUADRA_AUTH' if self.pin[1] == 'env' else 'the config file'}", 409, {"source": self.pin[1]})
                was = self.mode
                u, ended = None, 0
                if mode == "users":
                    n = await self.admin_count(db=db)
                    if admin is not None and n > 0:
                        raise Rejected("setup is done: an admin exists", 409)
                    if n == 0:
                        if admin is None:
                            raise Rejected("switching to users needs an admin: give admin {username, password}", 400)
                        u = await self.first_admin(admin, by, db)
                if mode == "none":
                    ended = (await db.q1("with d as (delete from auth_session returning 1) select count(*) as n from d"))["n"]
                await db.x("""insert into auth_setting (id, mode, updated) values (1, %s, %s)
                              on conflict (id) do update set mode = excluded.mode, updated = excluded.updated""", (mode, self.now()))
        await self.refresh()
        return was, u, ended

    async def failures(self, username, ip):
        now = self.now()
        rows = await self.store.q("""select at from auth_attempt where username = %s and not ok and at > greatest(%s,
                                     coalesce((select max(at) from auth_attempt b where b.username = %s and b.ok), '-infinity'),
                                     coalesce((select unlocked from auth_user u where u.id = %s), '-infinity')) order by at desc limit %s""",
                                  (username, now - self.lock_win, username, username, self.lock_n))
        left = max(0, self.lock_n - len(rows))
        until = [rows[self.lock_n - 1]["at"] + self.lock_win] if len(rows) >= self.lock_n else []
        if ip:
            rows = await self.store.q("select at from auth_attempt where ip = %s and not ok and at > %s order by at desc limit %s",
                                      (ip, now - self.lock_win, self.ip_n))
            left = min(left, max(0, self.ip_n - len(rows)))
            if len(rows) >= self.ip_n:
                until.append(rows[self.ip_n - 1]["at"] + self.lock_win)
        return left, max(until) if until else None

    async def unlock(self, uid):
        await self.get(uid)
        now = self.now()
        await self.store.x("update auth_user set unlocked = %s, updated = %s where id = %s", (now, now, uid))

    def live_sql(self, t=""):
        now = self.now()
        return f"{t}expires > %s and {t}seen > %s", [now, now - self.idle]

    async def sessions(self, uid, current, page, size):
        w, a = self.live_sql()
        total = (await self.store.q1(f"select count(*) as n from auth_session where user_id = %s and {w}", [uid] + a))["n"]
        rows = await self.store.q(f"select * from auth_session where user_id = %s and {w} order by seen desc, id limit %s offset %s",
                                  [uid] + a + [size, (page - 1) * size])
        return total, [self.session_view(r, current) for r in rows]

    def session_view(self, s, current=None):
        return {"id": s["id"], "user": s["user_id"], "created": iso(s["created"]), "seen": iso(s["seen"]), "expires": iso(min(s["expires"], s["seen"] + self.idle)),
                "ip": s["ip"], "user_agent": s["user_agent"], "current": bool(current) and s["hash"] == current}

    async def end_sessions(self, uid, keep=None):
        r = await self.store.q1("with d as (delete from auth_session where user_id = %s and hash <> %s returning 1) select count(*) as n from d",
                                (uid, keep or ""))
        return r["n"]

    async def end_session(self, sid, owner=None):
        if not isinstance(sid, str) or not re.fullmatch(r"[0-9a-f]{%d}" % (2 * SESSION_ID), sid):
            raise Rejected(f"unknown session {sid}", 404)
        r = await self.store.q1("select user_id, hash from auth_session where id = %s", (sid,))
        if not r or (owner is not None and r["user_id"] != owner):
            raise Rejected(f"unknown session {sid}", 404)
        await self.store.x("delete from auth_session where id = %s", (sid,))
        return r["user_id"], r["hash"]

    @property
    def store(self):
        return self.app.store

    def now(self):
        return self.app.clock.now()

    @property
    def fixtures(self):
        return bool(self.cfg.dev.get("fixture_logins"))

    async def start(self):
        want = (os.environ.get("QUADRA_AUTH") or "").strip()
        src, label = "env", "QUADRA_AUTH"
        if not want:
            want = str((self.conf or {}).get("mode") or "").strip()
            src, label = "config", "config"
        if want and want not in MODES:
            raise ValueError(f"auth mode {want!r} from {label}: use none or users")
        self.pin = (want, src) if want else None
        await self.refresh()
        await self.bootstrap_env()
        if self.mode == "none" and self.app.register:
            print("WARNING auth mode none: no sign-in, every request acts as admin", file=sys.stderr, flush=True)

    async def admin_count(self, exclude=None, db=None):
        r = await (db or self.store).q1("select count(*) as n from auth_user where not disabled and kind = 'human' and %s = any(roles) and id <> %s",
                                        (ADMIN, exclude or ""))
        return r["n"]

    async def bootstrap_env(self):
        uid = (os.environ.get("QUADRA_ADMIN_USER") or "").strip().lower()
        pw = os.environ.get("QUADRA_ADMIN_PASSWORD") or ""
        if not uid or not pw:
            return
        if await self.admin_count() > 0 or await self.store.q1("select 1 as x from auth_user where id = %s", (uid,)):
            return
        await self.create({"id": uid, "name": uid, "roles": [ADMIN], "password": pw}, by="QUADRA_ADMIN_USER")
        print(f"created admin user {uid} from QUADRA_ADMIN_USER", file=sys.stderr, flush=True)

    def finish(self, p, kind):
        rs = [r for r in p["roles"] if r != ADMIN and r in self.cfg.roles]
        can = []
        for r in rs:
            for c in self.cfg.roles[r].get("can") or []:
                if c not in can:
                    can.append(c)
        admin = ADMIN in p["roles"]
        if admin:
            can += [c for c in ADMIN_CAN if c not in can]
            if self.cfg.board not in p["groups"]:
                p["groups"] = p["groups"] + [self.cfg.board]
        p["role"] = rs[0] if rs else None
        p["admin"] = admin
        p["_role"] = {"kind": kind, "can": can}
        p["_mcp"] = merged_mcp(self.cfg, rs, kind)
        return p

    def none_person(self):
        roles = [k for k, v in self.cfg.roles.items() if (v or {}).get("kind", "human") == "human"] + [ADMIN]
        p = {"id": "admin", "name": "Admin", "title": "", "roles": roles, "groups": list(self.cfg.groups.keys()), "_via": "none"}
        return self.finish(p, "human")

    def user_person(self, u, roles=None, via="session"):
        have = list(u["roles"] or [])
        rs = have if roles is None else [r for r in roles if r in have]
        p = {"id": u["id"], "name": u["name"] or u["id"], "title": u["title"] or "", "roles": rs, "groups": list(u["groups"] or []), "_via": via, "_user": True}
        return self.finish(p, u["kind"])

    def cookie(self, req, name):
        return req.cookies.get(name)

    async def identify(self, req):
        await self.refresh()
        if self.mode == "none":
            return self.none_person(), None
        h = req.headers.get("authorization", "")
        bearer = h[7:].strip() if h.lower().startswith("bearer ") else ""
        now = self.now()
        if bearer:
            if bearer.startswith(TOKEN_PREFIX):
                return await self.from_token(bearer, now), None
            p = self.cfg.tokens.get(bearer) if self.fixtures else None
            return (dict(p, _via="fixture") if p else None), None
        st = self.cookie(req, SESSION_COOKIE)
        if st:
            p = await self.from_session(st, now)
            if p:
                return p, st
        ft = self.cookie(req, FIXTURE_COOKIE)
        if ft and self.fixtures:
            ft = ft.strip('"')
            p = self.cfg.tokens.get(ft)
            if p and self.cfg.kind_of(p) == "human":
                return dict(p, _via="fixture"), ft
        return None, None

    async def from_token(self, tok, now):
        r = await self.store.q1("""select t.id as token_id, t.roles as token_roles, t.expires, t.revoked, t.last_used, u.*
                                   from auth_token t join auth_user u on u.id = t.user_id where t.hash = %s""", (sha(tok),))
        if not r or r["revoked"] or r["disabled"] or (r["expires"] and r["expires"] <= now):
            return None
        if not r["last_used"] or now - r["last_used"] > dt.timedelta(seconds=60):
            await self.store.x("update auth_token set last_used = %s where id = %s", (now, r["token_id"]))
        p = self.user_person(r, r["token_roles"], via="token")
        p["_token"] = r["token_id"]
        return p

    async def from_session(self, tok, now):
        h = sha(tok)
        r = await self.store.q1("""select s.seen, s.expires as s_expires, s.created as s_created, u.* from auth_session s join auth_user u on u.id = s.user_id
                                   where s.hash = %s""", (h,))
        if not r:
            return None
        if r["disabled"] or r["kind"] != "human" or r["s_expires"] <= now or r["seen"] + self.idle <= now:
            await self.store.x("delete from auth_session where hash = %s", (h,))
            return None
        if now - r["seen"] > dt.timedelta(seconds=60):
            await self.store.x("update auth_session set seen = %s where hash = %s", (now, h))
        p = self.user_person(r, via="session")
        p["_session"] = h
        p["_session_expires"] = r["s_expires"]
        return p

    def csrf_ok(self, req, tok):
        if req.method in SAFE:
            return True
        got = req.headers.get("x-csrf-token", "")
        return hmac.compare_digest(got.encode(), csrf_for(tok).encode())

    def secure(self, req):
        if req.url.scheme == "https" or req.headers.get("x-forwarded-proto", "").lower() == "https":
            return True
        if self.conf.get("cookie_secure") is True:
            return True
        return str(self.cfg.instance.get("url", "")).startswith("https://")

    def ip(self, req):
        return req.client.host if req.client else ""

    async def locked(self, username, ip, now):
        since = now - self.lock_win
        r = await self.store.q1("""select count(*) as n from auth_attempt a where username = %s and not ok and at > greatest(%s,
                                   coalesce((select max(at) from auth_attempt b where b.username = %s and b.ok), '-infinity'),
                                   coalesce((select unlocked from auth_user u where u.id = %s), '-infinity'))""", (username, since, username, username))
        if r["n"] >= self.lock_n:
            return True
        if ip:
            r = await self.store.q1("select count(*) as n from auth_attempt where ip = %s and not ok and at > %s", (ip, since))
            if r["n"] >= self.ip_n:
                return True
        return False

    def check_password(self, pw):
        if not isinstance(pw, str) or len(pw) < self.min_pw:
            raise Rejected(f"password must be at least {self.min_pw} characters", 400)
        if len(pw) > MAX_PASSWORD:
            raise Rejected(f"password must be at most {MAX_PASSWORD} characters", 400)

    async def login(self, username, pw, ip, agent=""):
        now = self.now()
        await self.store.x("delete from auth_attempt where at < %s", (now - dt.timedelta(days=1),))
        if await self.locked(username, ip, now):
            await self.store.x("insert into auth_attempt (at, username, ip, ok) values (%s, %s, %s, false)", (now, username, ip))
            return None, "locked"
        u = await self.store.q1("select * from auth_user where id = %s", (username,))
        good = u is not None and not u["disabled"] and u["kind"] == "human" and bool(u["password"])
        ok = verify_password(u["password"] if good else None, pw if isinstance(pw, str) and len(pw) <= MAX_PASSWORD else "") and good
        await self.store.x("insert into auth_attempt (at, username, ip, ok) values (%s, %s, %s, %s)", (now, username, ip, ok))
        if not ok:
            return None, "wrong"
        return await self.open_session(u, ip, agent), None

    async def open_session(self, u, ip, agent=""):
        now = self.now()
        tok = new_secret()
        await self.store.x("""insert into auth_session (hash, id, user_id, created, seen, expires, ip, user_agent)
                              values (%s, %s, %s, %s, %s, %s, %s, %s)""",
                           (sha(tok), secrets.token_hex(SESSION_ID), u["id"], now, now, now + self.max, ip, (agent or "")[:MAX_AGENT]))
        await self.store.x("update auth_user set last_login = %s where id = %s", (now, u["id"]))
        p = self.user_person(u, via="session")
        p["_session"] = sha(tok)
        p["_session_expires"] = now + self.max
        return p, tok

    async def setup_open(self):
        return self.mode == "users" and not self.fixtures and await self.admin_count() == 0

    async def setup(self, b, ip, agent=""):
        if self.mode == "none":
            raise Rejected("sign-in is off: auth mode is none", 400)
        async with self.store.pool.connection() as c:
            async with c.transaction():
                db = Db(c)
                await db.x("select pg_advisory_xact_lock(%s)", (MODE_LOCK,))
                if await self.admin_count(db=db) > 0:
                    raise Rejected("setup is done: an admin exists", 409)
                u = await self.first_admin(b, "setup", db)
        return await self.open_session(u, ip, agent)

    async def first_admin(self, b, by, db=None):
        if not isinstance(b, dict):
            raise Rejected("username and password required", 400)
        uid = b.get("username", b.get("id"))
        if not isinstance(uid, str) or b.get("password") is None:
            raise Rejected("username and password required", 400)
        roles = [k for k, v in self.cfg.roles.items() if (v or {}).get("kind", "human") == "human"] + [ADMIN]
        return await self.create({"id": uid.strip().lower(), "name": b.get("name") or "", "title": b.get("title") or "", "roles": roles,
                                  "groups": list(self.cfg.groups.keys()), "password": b.get("password")}, by=by, db=db)

    async def logout(self, p):
        if p and p.get("_session"):
            await self.store.x("delete from auth_session where hash = %s", (p["_session"],))

    def check_roles(self, kind, roles):
        if not isinstance(roles, list) or not all(isinstance(r, str) for r in roles):
            raise Rejected("roles must be a list of role names", 400)
        for r in roles:
            if r == ADMIN:
                if kind != "human":
                    raise Rejected("only human users can hold the admin role", 400)
                continue
            rc = self.cfg.roles.get(r)
            if rc is None:
                raise Rejected(f"unknown role {r}", 400)
            if (rc or {}).get("kind", "human") != kind:
                raise Rejected(f"role {r} is for {(rc or {}).get('kind', 'human')} accounts, not {kind}", 400)
        out = []
        for r in roles:
            if r not in out:
                out.append(r)
        return out

    def check_groups(self, groups):
        if not isinstance(groups, list) or not all(isinstance(g, str) for g in groups):
            raise Rejected("groups must be a list of group names", 400)
        for g in groups:
            if g not in self.cfg.groups:
                raise Rejected(f"unknown group {g}", 400)
        out = []
        for g in groups:
            if g not in out:
                out.append(g)
        return out

    async def create(self, b, by, db=None):
        db = db or self.store
        uid = b.get("id")
        if not isinstance(uid, str) or not ID_RE.fullmatch(uid):
            raise Rejected("id must be 1-64 lowercase letters, digits, '.', '_' or '-', starting with a letter or digit", 400)
        kind = b.get("kind") or "human"
        if kind not in KINDS:
            raise Rejected("kind must be human, service or agent", 400)
        if uid in self.cfg.people:
            raise Rejected(f"id {uid} is taken by a configured identity", 409)
        roles = self.check_roles(kind, b.get("roles") or [])
        groups = self.check_groups(b.get("groups") or [])
        pw = b.get("password")
        if pw is not None and kind != "human":
            raise Rejected(f"{kind} accounts sign in with API tokens, not passwords", 400)
        if ADMIN in roles and not pw:
            raise Rejected("an admin needs a password", 400)
        if pw is not None:
            self.check_password(pw)
        name, title = b.get("name") or "", b.get("title") or ""
        if not isinstance(name, str) or not isinstance(title, str) or len(name) > 200 or len(title) > 200:
            raise Rejected("name and title must be text of at most 200 characters", 400)
        if await db.q1("select 1 as x from auth_user where id = %s", (uid,)):
            raise Rejected(f"user {uid} exists", 409)
        now = self.now()
        await db.x("""insert into auth_user (id, name, title, kind, roles, groups, password, created, updated, created_by)
                              values (%s, %s, %s, %s, %s, %s, %s, %s, %s, %s)""",
                           (uid, name, title, kind, roles, groups, hash_password(pw) if pw else None, now, now, by))
        return await self.get(uid, db)

    async def get(self, uid, db=None):
        u = await (db or self.store).q1("select * from auth_user where id = %s", (uid,))
        if not u:
            raise Rejected(f"unknown user {uid}", 404)
        return u

    async def update(self, uid, b, me):
        u = await self.get(uid)
        changes = []
        sets = {}
        if "name" in b or "title" in b:
            for k in ("name", "title"):
                if k in b:
                    v = b[k]
                    if not isinstance(v, str) or len(v) > 200:
                        raise Rejected(f"{k} must be text of at most 200 characters", 400)
                    if v != u[k]:
                        sets[k] = v
                        changes.append(f"{k}: {u[k]} -> {v}")
        if "roles" in b:
            rs = self.check_roles(u["kind"], b["roles"])
            if rs != list(u["roles"]):
                if ADMIN in rs and not u["password"]:
                    raise Rejected("an admin needs a password", 400)
                sets["roles"] = rs
                changes.append(f"roles: {','.join(u['roles'])} -> {','.join(rs)}")
        if "groups" in b:
            gs = self.check_groups(b["groups"])
            if gs != list(u["groups"]):
                sets["groups"] = gs
                changes.append(f"groups: {','.join(u['groups'])} -> {','.join(gs)}")
        if "disabled" in b:
            if not isinstance(b["disabled"], bool):
                raise Rejected("disabled must be true or false", 400)
            if b["disabled"] != u["disabled"]:
                sets["disabled"] = b["disabled"]
                changes.append(f"disabled: {str(u['disabled']).lower()} -> {str(b['disabled']).lower()}")
        if not sets:
            return u, ""
        was_admin = ADMIN in u["roles"] and not u["disabled"] and u["kind"] == "human"
        still = ADMIN in sets.get("roles", u["roles"]) and not sets.get("disabled", u["disabled"])
        if was_admin and not still and await self.admin_count(exclude=uid) == 0:
            raise Rejected("this change would leave no admin", 409)
        cols = list(sets.keys())
        await self.store.x(f"update auth_user set {', '.join(c + ' = %s' for c in cols)}, updated = %s where id = %s",
                           [sets[c] for c in cols] + [self.now(), uid])
        if sets.get("disabled"):
            await self.store.x("delete from auth_session where user_id = %s", (uid,))
        return await self.get(uid), "; ".join(changes)

    async def set_password(self, uid, pw, keep_session=None):
        u = await self.get(uid)
        if u["kind"] != "human":
            raise Rejected(f"{u['kind']} accounts sign in with API tokens, not passwords", 400)
        self.check_password(pw)
        now = self.now()
        await self.store.x("update auth_user set password = %s, unlocked = %s, updated = %s where id = %s", (hash_password(pw), now, now, uid))
        await self.store.x("delete from auth_session where user_id = %s and hash <> %s", (uid, keep_session or ""))

    async def locked_user(self, uid):
        return await self.locked(uid, "", self.now())

    async def issue_token(self, owner, name, roles, days, by):
        if not isinstance(name, str) or not name.strip() or len(name) > 200:
            raise Rejected("name must be text of 1-200 characters", 400)
        now = self.now()
        exp = None
        if days is not None:
            if not isinstance(days, int) or isinstance(days, bool) or days < 1 or days > 3650:
                raise Rejected("expires_days must be a whole number from 1 to 3650", 400)
            exp = now + dt.timedelta(days=days)
        tok = new_secret(TOKEN_PREFIX)
        r = await self.store.q1("""insert into auth_token (hash, user_id, name, roles, created, expires, created_by)
                                   values (%s, %s, %s, %s, %s, %s, %s) returning *""", (sha(tok), owner, name.strip(), roles, now, exp, by))
        return r, tok


def user_view(u, locked=None):
    out = {"id": u["id"], "name": u["name"] or u["id"], "title": u["title"] or "", "kind": u["kind"], "roles": list(u["roles"] or []),
           "groups": list(u["groups"] or []), "disabled": u["disabled"], "has_password": bool(u.get("password")),
           "last_login": iso(u["last_login"]), "created": iso(u["created"]), "updated": iso(u["updated"])}
    if locked is not None:
        out["locked"] = locked
    return out


def token_view(t):
    return {"id": t["id"], "user": t["user_id"], "name": t["name"], "roles": list(t["roles"] or []), "created": iso(t["created"]),
            "expires": iso(t["expires"]), "last_used": iso(t["last_used"]), "revoked": iso(t["revoked"]), "created_by": t["created_by"]}
