"""Compiling C and C++ trees with goc, for the ports: in parallel, each result
kept under the hash of everything that went into it.

A compile's key is the hash of the tools, the Go release, the switches, and
the contents of the source and of every header it read (clang's -MD). Objects
stay in the cache and are used from there; nothing ever changes them
(goc resolve --out writes elsewhere).
"""
import concurrent.futures
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.realpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
BUILD = os.path.join(ROOT, "build", "ports")
GOC = os.path.join(ROOT, "bin", "goc")
RESOURCE = os.path.join(ROOT, "third_party/llvm-19.1.7-clang-build/lib/clang/19/include")  # clang's own headers
V8 = os.path.join(os.environ.get("V8_DIR") or os.path.join(ROOT, "third_party", "v8"), "v8")  # ports/v8/fetch.sh
DEFAULT_SWITCHES = ["-O2", "--default-ptr-color", "cptr", "--fast-stack-alloca"]

_hashes = {}
_hash_lock = threading.Lock()


def file_hash(path):
    """sha256 of a file, read once per run; None if it is not there."""
    with _hash_lock:
        if path in _hashes:
            return _hashes[path]
    try:
        with open(path, "rb") as f:
            h = hashlib.sha256(f.read()).hexdigest()
    except OSError:
        h = None
    with _hash_lock:
        _hashes[path] = h
    return h


def digest(*parts):
    return hashlib.sha256(json.dumps(parts, sort_keys=True).encode()).hexdigest()


def tool_id():
    """What compiles: goc, the LLVM tools it runs, and the Go it writes for."""
    env = {}
    for line in subprocess.run([GOC, "env"], check=True, capture_output=True, text=True).stdout.splitlines():
        k, _, v = line.partition(": ")
        env[k] = v
    go = subprocess.run(["go", "env", "GOVERSION", "GOEXPERIMENT", "GOAMD64"], check=True, capture_output=True, text=True).stdout
    include = sorted(os.path.join(env["include"], f) for f in os.listdir(env["include"]))
    return digest([file_hash(env[t]) for t in ("clang", "opt", "llvm-mc", "goc-llc", "passes")],
                  [file_hash(f) for f in include + [GOC]], go)


class Unit:
    """One file to compile: src relative to cwd (goc names static functions
    after it), switches of goc, arguments of clang."""

    def __init__(self, src, cwd, pkg, args, switches=None):
        self.src, self.cwd, self.pkg, self.args = src, cwd, pkg, list(args)
        self.switches = list(switches if switches is not None else DEFAULT_SWITCHES)

    def name(self):
        parts = [p for p in os.path.normpath(self.src).split(os.sep) if p not in ("..", "")]
        return "_".join(parts[-4:])


class Builder:
    def __init__(self, jobs=None, cache=None, keep_going=False, quiet=False):
        self.jobs = jobs or int(os.environ.get("GOC_JOBS") or min(12, os.cpu_count() or 1))
        self.cache = cache or os.path.join(BUILD, "cache")
        self.keep_going, self.quiet = keep_going, quiet
        self.tools = tool_id()
        self.failed, self.hits, self.times = [], 0, []
        os.makedirs(self.cache, exist_ok=True)

    def _dir(self, key):
        return os.path.join(self.cache, key[:2], key[2:34])

    def compile(self, u):
        """The object of u: (path or None, compiler output)."""
        base = digest(self.tools, u.src, u.cwd, u.pkg, u.switches, u.args)
        memo = self._dir(base) + ".deps"
        try:
            with open(memo) as f:
                deps = json.load(f)
        except (OSError, ValueError):
            deps = None
        obj = u.name() + ".goobj"
        if deps is not None:
            key = digest(base, [(d, file_hash(d)) for d in deps])
            path = os.path.join(self._dir(key), obj)
            if os.path.exists(path):
                self.hits += 1
                return path, ""
        os.makedirs(os.path.dirname(memo), exist_ok=True)
        tmp = tempfile.mkdtemp(prefix="tmp.", dir=self.cache)
        try:
            dep = os.path.join(tmp, "deps.d")
            cmd = [GOC, "build", u.src, "-o", os.path.join(tmp, obj)] + u.switches + ["--pkg", u.pkg, "--"] + u.args + ["-MD", "-MF", dep, "-MT", "x"]
            t = time.time()
            r = subprocess.run(cmd, cwd=u.cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace")
            self.times.append((time.time() - t, u.src))
            if r.returncode != 0:
                return None, " ".join(cmd) + "\n" + r.stdout
            with open(dep) as f:
                words = f.read().replace("\\\n", " ").split()[1:]
            os.unlink(dep)
            deps = sorted({os.path.normpath(os.path.join(u.cwd, w)) for w in words})
            key = digest(base, [(d, file_hash(d)) for d in deps])
            final = self._dir(key)
            os.makedirs(os.path.dirname(final), exist_ok=True)
            try:
                os.rename(tmp, final)
            except OSError:  # another build was faster
                if not os.path.exists(os.path.join(final, obj)):
                    raise
            os.chmod(final, 0o755)
            with open(memo + ".%d" % threading.get_ident(), "w") as f:
                json.dump(deps, f)
            os.replace(f.name, memo)
            # goc's own warnings can mean wrong code; clang's are turned off.
            return os.path.join(final, obj), "".join(l + "\n" for l in r.stdout.splitlines() if "not rebased" in l)
        finally:
            shutil.rmtree(tmp, ignore_errors=True)

    def compile_all(self, units, label):
        """Compiles units; returns their objects in order. Prints failures;
        ends the program on any, unless keep_going."""
        start = time.time()
        hits = self.hits
        objs, failed = [], []
        with concurrent.futures.ThreadPoolExecutor(self.jobs) as pool:
            for u, (obj, log) in zip(units, pool.map(self.compile, units)):
                if obj:
                    objs.append(obj)
                    if log:
                        print("%s: %s" % (u.src, log), end="", file=sys.stderr)
                else:
                    failed.append((u, log))
                    if not self.quiet:
                        print("FAIL %s\n%s" % (u.src, log[-3000:]), file=sys.stderr)
        self.failed += failed
        print("%s: %d objects, %d from the cache, %d failed, %.1f s" % (label, len(objs), self.hits - hits, len(failed), time.time() - start))
        if failed and not self.keep_going:
            sys.exit(1)
        return objs


def write_list(path, pkg, objs):
    """A file for goc resolve -objects: the objects of one Go package."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    text = "".join(["-pkg %s\n" % pkg] + [o + "\n" for o in objs])
    with open(path + ".tmp", "w") as f:
        f.write(text)
    os.replace(path + ".tmp", path)


def install(src, dst):
    """Copies a file if its contents changed, so that times stay put."""
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    with open(src, "rb") as f:
        data = f.read()
    put(data, dst)


def put(data, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    if isinstance(data, str):
        data = data.encode()
    try:
        with open(dst, "rb") as f:
            if f.read() == data:
                return
    except OSError:
        pass
    with open(dst, "wb") as f:
        f.write(data)


def link(main, lists, out, go_env=None, extra=(), go="go"):
    """Builds the Go program in directory main with the objects of the list
    files and of extra (package, object) pairs. Returns seconds for resolve
    and for go build."""
    work = out + ".link"
    shutil.rmtree(work, ignore_errors=True)
    os.makedirs(work)
    args = [GOC, "resolve"]
    for l in lists:
        args += ["-objects", l]
    for pkg, obj in extra:
        args += ["-pkg", pkg, obj]
    t0 = time.time()
    r = subprocess.run(args + ["--out", work], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode:
        raise RuntimeError("goc resolve: " + r.stdout[-4000:])
    t1 = time.time()
    env = dict(os.environ, CGO_ENABLED="0", GOFLAGS="", GOTOOLCHAIN="local", GOPROXY="off", GOSUMDB="off", **(go_env or {}))
    r = subprocess.run([go, "build", "-a", "-o", out, "-toolexec", "%s toolexec -objects %s --" % (GOC, os.path.join(work, "objects")), "."],
                       cwd=main, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode:
        raise RuntimeError("go build: " + r.stdout[-6000:])
    return t1 - t0, time.time() - t1
