#!/usr/bin/env python3
"""compare.py BASE.json OTHER.json: tests that fail in only one of two runs.

Exits with 1 if a test fails only in OTHER.
"""
import json
import sys


def failures(path):
    with open(path) as f:
        data = json.load(f)
    failed = {}
    for r in data["results"]:
        if r["result"] not in r.get("expected", ["PASS"]):
            failed[r["name"], r.get("variant")] = r["result"]
    return data.get("test_total", "?"), failed


base_total, base = failures(sys.argv[1])
other_total, other = failures(sys.argv[2])
print(f"base:  {base_total} tests, {len(base)} failed")
print(f"other: {other_total} tests, {len(other)} failed")
for key in sorted(base.keys() - other.keys(), key=str):
    print("only base ", *key, base[key])
new = sorted(other.keys() - base.keys(), key=str)
for key in new:
    print("ONLY OTHER", *key, other[key])
sys.exit(bool(new))
