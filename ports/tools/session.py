"""Many small programs against one set of libraries, for test suites.

A go build of the whole program takes seconds, nearly all of it for packages
that are the same in every test. A Session builds those once (go list
-export), and links a test with Go's compiler and linker alone. A test that
changes how the libraries' symbols are settled, because it replaces a weak one
such as operator new, gets a go build of its own.
"""
import json
import os
import shutil
import subprocess
import sys

import gocbuild
from gocbuild import GOC


def run(cmd, what, **kw):
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", **kw)
    if r.returncode:
        raise LinkError("%s: %s" % (what, r.stdout[-6000:]))
    return r.stdout


class LinkError(Exception):
    pass


class Session:
    def __init__(self, main, lists, work, move=False):
        """main: directory of a Go main package whose C functions the test
        defines. lists: the libraries' object lists. move: on the runtime of
        test/stackmove.sh."""
        self.main, self.work = os.path.abspath(main), os.path.abspath(work)
        self.lists = lists
        shutil.rmtree(self.work, ignore_errors=True)
        os.makedirs(self.work)
        self.go = "go"
        if move:
            run([os.path.join(gocbuild.ROOT, "test/stackmove.sh"), os.path.join(self.work, "move")], "stackmove.sh")
            self.go = os.path.join(self.work, "move", "go")
        self.env = dict(os.environ, CGO_ENABLED="0", GOFLAGS="", GOTOOLCHAIN="local", GOPROXY="off", GOSUMDB="off", GOMAXPROCS="2")
        base = os.path.join(self.work, "base")
        args = [GOC, "resolve"]
        for l in lists:
            args += ["-objects", l]
        run(args + ["--out", base], "goc resolve")
        self.base = os.path.join(base, "objects")
        with open(self.base) as f:
            self.words = f.read().split()[1:]  # without -resolved
        self.libs = os.path.join(self.work, "libs")
        with open(self.libs, "w") as f:
            f.write("\n".join(self.words) + "\n")
        self.tools = {t: run(["go", "tool", "-n", t], "go tool", env=self.env).strip() for t in ("asm", "compile", "link")}
        self._packages(move)

    def save(self):
        """For load, in another process."""
        with open(os.path.join(self.work, "session.json"), "w") as f:
            json.dump(vars(self), f)

    @staticmethod
    def load(work):
        s = Session.__new__(Session)
        with open(os.path.join(work, "session.json")) as f:
            vars(s).update(json.load(f))
        return s

    def _packages(self, move):
        env = dict(self.env, GOCACHE=os.path.join(self.work, "gocache"))
        env.pop("GOMAXPROCS")
        cmd = ["go", "list", "-export", "-deps", "-json=ImportPath,Export,Standard,Name", "-toolexec", "%s toolexec -objects %s --" % (GOC, self.base)]
        if move:
            cmd.append("-overlay=" + os.path.join(self.work, "move", "overlay.json"))
        # The main package has no bodies for its C functions here: -e.
        r = subprocess.run(cmd + ["-e", "."], cwd=self.main, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.cfg = os.path.join(self.work, "importcfg")
        dec, text, lines = json.JSONDecoder(), r.stdout, []
        while text.strip():
            p, n = dec.raw_decode(text.lstrip())
            text = text.lstrip()[n:]
            if p.get("Name") != "main":
                if not p.get("Export") and p["ImportPath"] != "unsafe":
                    raise LinkError("go list: no archive of %s\n%s" % (p["ImportPath"], r.stderr[-3000:]))
                if p.get("Export"):
                    lines.append("packagefile %s=%s\n" % (p["ImportPath"], p["Export"]))
        with open(self.cfg, "w") as f:
            f.writelines(lines)
        self.gofiles = [os.path.join(self.main, f) for f in sorted(os.listdir(self.main)) if f.endswith(".go")]
        self.marker = [os.path.join(self.main, f) for f in sorted(os.listdir(self.main)) if f.endswith("_amd64.s")][0]

    def link(self, objs, out):
        """Links objs (package main) and the libraries to out. Returns how:
        "fast", or "full" for a go build."""
        work = out + ".link"
        shutil.rmtree(work, ignore_errors=True)
        os.makedirs(work)
        try:
            run([GOC, "resolve", "-objects", self.libs, "-pkg", "main"] + objs + ["--out", work], "goc resolve", env=self.env)
            with open(os.path.join(work, "objects")) as f:
                words = f.read().split()[1:]
            n = len(self.words)
            if words[:n] != self.words or words[n:n + 2] != ["-pkg", "main"]:
                self._full(objs, out)
                return "full"
            mine = os.path.join(work, "main.list")
            with open(mine, "w") as f:
                f.write("\n".join(["-resolved", "-pkg", "main"] + words[n + 2:]) + "\n")
            tool = [GOC, "toolexec", "-objects", mine, "--"]
            env = dict(self.env, TMPDIR=work)
            a, abis = os.path.join(work, "main.a"), os.path.join(work, "symabis")
            run(tool + [self.tools["asm"], "-p", "main", "-gensymabis", "-o", abis, self.marker], "asm", env=env)
            run(tool + [self.tools["compile"], "-o", a, "-p", "main", "-importcfg", self.cfg, "-symabis", abis, "-pack"] + self.gofiles, "compile", env=env)
            run([GOC, "toolexec", "--", self.tools["link"], "-o", out, "-importcfg", self.cfg, "-buildmode=exe", "-s", "-w", a], "link", env=env)
            return "fast"
        finally:
            shutil.rmtree(work, ignore_errors=True)

    def _full(self, objs, out):
        gocbuild.link(self.main, self.lists, out, go_env={"GOMAXPROCS": "2"}, extra=[("main", o) for o in objs], go=self.go)
        shutil.rmtree(out + ".link", ignore_errors=True)
