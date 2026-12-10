"""Median ns per call of bench/callcost/run.sh; prints a Markdown table.

  summarize.py RAW SUMMARY.json [CHART_DIR]
"""
import json
import os
import sys
from collections import defaultdict

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
from lib.stats import med  # noqa: E402

IMPLS = ["go", "goc", "cgo", "purego"]
CASES = ["empty", "int2", "int6", "ptr", "float3", "cb_int2", "cb_floor", "spawn", "grow"]

raw, out = sys.argv[1], sys.argv[2]
ns = defaultdict(list)
for line in open(raw):
    _, rnd, js = line.split(" ", 2)
    d = json.loads(js)
    ns[(d["impl"], d["case"])].append(d["ns"])

summary = {}
for impl in IMPLS:
    for case in CASES:
        xs = ns.get((impl, case))
        if xs:
            summary.setdefault(impl, {})[case] = {"median": med(xs), "min": min(xs), "max": max(xs), "n": len(xs)}
json.dump(summary, open(out, "w"), indent=1)


def cell(impl, case):
    c = summary.get(impl, {}).get(case)
    if not c:
        return "–"
    return "%.2f" % c["median"] if c["median"] < 100 else "%.0f" % c["median"]


print("| case | " + " | ".join(IMPLS) + " |")
print("|---|" + "---:|" * len(IMPLS))
for case in CASES:
    print("| %s | %s |" % (case, " | ".join(cell(i, case) for i in IMPLS)))
g = summary.get("goc", {})
if "grow" in g and "spawn" in g:
    print("\ngoc grow - spawn: %.0f ns (morestack + copy on a goc frame)" % (g["grow"]["median"] - g["spawn"]["median"]))
o = summary.get("go", {})
if "grow" in o and "spawn" in o:
    print("go  grow - spawn: %.0f ns (morestack + copy on a Go frame)" % (o["grow"]["median"] - o["spawn"]["median"]))

if len(sys.argv) > 3:
    from lib.plot import plt, LEG, saver, title, plain_log

    COLOR = {"go": "#334155", "goc": "#1d4ed8", "cgo": "#f59e0b", "purego": "#94a3b8"}
    LABEL = {"go": "Go → Go", "goc": "goc", "cgo": "cgo", "purego": "purego"}
    CALLS = [("empty", "empty()"), ("int2", "int2(a, b)"), ("int6", "int6(a..f)"),
             ("ptr", "ptr(&x)"), ("float3", "float3(x, y, z)"), ("cb_int2", "C → Go int2")]
    fig, (a1, a2) = plt.subplots(1, 2, figsize=(11, 4.4), gridspec_kw={"width_ratios": [3, 2]})
    h = 0.8 / len(IMPLS)
    for j, impl in enumerate(IMPLS):
        ys = [i + (j - (len(IMPLS) - 1) / 2) * h for i in range(len(CALLS))]
        vals = [summary.get(impl, {}).get(c, {}).get("median", 0) for c, _ in CALLS]
        bars = a1.barh(ys, vals, h, color=COLOR[impl], label=LABEL[impl])
        for b, v in zip(bars, vals):
            a1.annotate("%.1f" % v if v < 100 else "%.0f" % v, (v, b.get_y() + h / 2), xytext=(2, 0),
                        textcoords="offset points", va="center", fontsize=7)
    a1.set_yticks(range(len(CALLS)), [l for _, l in CALLS])
    a1.invert_yaxis()
    a1.set_xscale("log")
    plain_log(a1.xaxis)
    a1.set_xlabel("ns per call (log scale, lower is faster)")
    title(a1, "One call across the Go / C boundary",
          "median of 5 runs; 'C → Go' is a C loop calling Go\n(Go → Go row: a Go loop calling Go)")
    a1.legend(loc="upper center", bbox_to_anchor=(0.5, -0.14), ncol=4, **LEG)
    w = 0.38
    for k, (case, lab, alpha) in enumerate([("spawn", "new goroutine + empty call", 0.45),
                                            ("grow", "same, callee frame 16 KiB (stack grows)", 1.0)]):
        xs = [i + (k - 0.5) * w for i in range(len(IMPLS))]
        vals = [summary.get(i, {}).get(case, {}).get("median", 0) for i in IMPLS]
        bars = a2.bar(xs, vals, w, color=[COLOR[i] for i in IMPLS], alpha=alpha)
        a2.bar([0], [0], 0, color="#64748b", alpha=alpha, label=lab)  # legend swatch
        for b, v in zip(bars, vals):
            a2.annotate("%.0f" % v, (b.get_x() + w / 2, v), xytext=(0, 2), textcoords="offset points",
                        ha="center", fontsize=7)
    a2.set_xticks(range(len(IMPLS)), [LABEL[i] for i in IMPLS])
    a2.set_ylabel("ns per op")
    title(a2, "Stack growth", "cgo and purego run C on the system stack:\nnothing grows there")
    a2.legend(loc="upper center", bbox_to_anchor=(0.5, -0.1), fontsize=8, **LEG)
    saver(sys.argv[3])(fig, "callcost")
