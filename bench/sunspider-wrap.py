#!/usr/bin/env python3
"""Wrap WebKit SunSpider 1.0.2 tests for docs/benchmark/README.md.

Each test body goes into `function __t(){...}`; `document.write` and
`getElementById` are stubbed; `console.log` falls back to `print`. The
footer calls __t() until 150 ms have passed (warm-up, fixing n), then runs
5 batches of n calls and prints the best batch as ms per call:
  "<name> <ms/iter> <n>"
Timing is Date.now(), so ms resolution over a >=150 ms batch.
The footer's globals are __-prefixed: some tests assign undeclared globals
(3d-raytrace sets `i = 14`), and a footer counter named `i` then never
reaches n once n > 15, hanging the run on a fast enough engine.

Usage: sunspider-wrap.py SRC_DIR OUT_DIR   (SRC_DIR holds <test>.js files)
"""
import os, sys

HEAD = ('if (typeof console === "undefined") globalThis.console = { log: print };\n'
        'var document={write:function(){},getElementById:function(){return {getContext:function(){return {}}}}};\n'
        'function __t(){\n')
FOOT = ('var __t0=Date.now(),__n=0; do { __t(); __n++; } while (Date.now()-__t0 < 150);\n'
        'var __best=1e9; for (var __r=0;__r<5;__r++){ __t0=Date.now(); for (var __i=0;__i<__n;__i++) __t(); var __d=(Date.now()-__t0)/__n; if(__d<__best)__best=__d; }\n'
        'console.log("%s "+__best.toFixed(4)+" "+__n);\n')

def main():
    src, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    for f in sorted(os.listdir(src)):
        if not f.endswith(".js"):
            continue
        name = f[:-3]
        body = open(os.path.join(src, f), encoding="utf-8").read()
        with open(os.path.join(out, f), "w", encoding="utf-8") as o:
            o.write(HEAD + body + "\n}\n" + FOOT % name)

if __name__ == "__main__":
    main()
