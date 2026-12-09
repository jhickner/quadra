import asyncio
import json
import os


class EngineError(Exception):
    def __init__(self, body, rc=1):
        super().__init__(body.get("error", "engine error"))
        self.body = body
        self.rc = rc


class Engine:
    def __init__(self, path, db, size=2):
        self.path, self.db, self.size = path, db, size
        self.procs = []
        self.free = None
        self.running = {}
        self.cancelled = set()
        self.n = 0
        self.fns = None

    def _spawn_args(self):
        self.n += 1
        name = f"onto-engine-{os.getpid()}-{self.n}"
        if "://" in self.db:
            db = self.db + ("&" if "?" in self.db else "?") + "application_name=" + name
        else:
            db = self.db + " application_name=" + name
        return name, db

    async def _spawn(self):
        name, db = self._spawn_args()
        p = await asyncio.create_subprocess_exec(self.path, "--db", db, stdin=asyncio.subprocess.PIPE,
                                                 stdout=asyncio.subprocess.PIPE, limit=1 << 26)
        p.appname = name
        return p

    async def start(self):
        self.free = asyncio.Queue()
        for _ in range(self.size):
            p = await self._spawn()
            self.procs.append(p)
            self.free.put_nowait(p)

    async def stop(self):
        for p in self.procs:
            if p.returncode is None:
                p.stdin.close()
                try:
                    await asyncio.wait_for(p.wait(), 2)
                except asyncio.TimeoutError:
                    p.kill()
        self.procs = []

    async def _restart(self, p):
        try:
            p.kill()
        except ProcessLookupError:
            pass
        self.procs.remove(p)
        q = await self._spawn()
        self.procs.append(q)
        return q

    async def cancel(self, run, pool):
        self.cancelled.add(run)
        hit = run in self.running
        for _ in range(200):
            name = self.running.get(run)
            if not name:
                break
            async with pool.connection() as c:
                await c.execute("select pg_cancel_backend(pid) from pg_stat_activity where application_name = %s and state = 'active'", (name,))
            await asyncio.sleep(0.05)
        return hit

    async def call(self, cmd, parts=(), run=None, **kw):
        if cmd in ("query", "update") and self.fns:
            kw.setdefault("fns", self.fns)
        enc = [x.encode() for x in parts]
        fields = [cmd] + [f"{k}={v}" for k, v in kw.items() if v is not None and v != ""]
        for f in fields:
            if "\t" in f or "\n" in f:
                raise EngineError({"error": "argument contains a tab or newline"})
        fields.append("parts=" + ",".join(str(len(e)) for e in enc))
        p = await self.free.get()
        if run:
            if run in self.cancelled:
                self.cancelled.discard(run)
                self.free.put_nowait(p)
                raise EngineError({"error": "Query cancelled", "cancelled": True})
            self.running[run] = p.appname
        try:
            p.stdin.write(("\t".join(fields) + "\n").encode() + b"".join(enc))
            await p.stdin.drain()
            head = await p.stdout.readline()
            if not head:
                p = await self._restart(p)
                raise EngineError({"error": "engine exited"})
            rc, n = head.split()
            body = json.loads(await p.stdout.readexactly(int(n)))
        except (BrokenPipeError, ConnectionResetError):
            p = await self._restart(p)
            raise EngineError({"error": "engine exited"})
        finally:
            self.free.put_nowait(p)
            if run:
                self.running.pop(run, None)
        rc = int(rc)
        if rc == 1 and run and (run in self.cancelled or "due to user request" in body.get("error", "")):
            self.cancelled.discard(run)
            raise EngineError({"error": "Query cancelled", "cancelled": True})
        if run:
            self.cancelled.discard(run)
        if rc == 1:
            raise EngineError(body, 1)
        body["_rc"] = rc
        return body


def engines_size():
    v = (os.environ.get("ONTO_ENGINES") or "").strip()
    if v.isdigit() and int(v) > 0:
        return int(v)
    return max(4, min(32, os.cpu_count() or 4))


def default_path():
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    return os.environ.get("ONTO_ENGINE", os.path.join(here, "build", "bin", "onto-engine" + (".exe" if os.name == "nt" else "")))
