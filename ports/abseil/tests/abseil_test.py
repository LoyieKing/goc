#!/usr/bin/env python3
"""abseil_test.py [options] [TEST...]

Abseil's own tests: all in its tree, or TEST such as
container/flat_hash_map_test. What fails, and why, is in abseil.expect.
"""
import glob
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path[:0] = [os.path.join(HERE, "..", "..", "tools"), os.path.join(HERE, "..")]
import build  # noqa: E402
import cxxflags  # noqa: E402
import gocbuild  # noqa: E402
import gtest  # noqa: E402

# What several tests share, linked into each.
SUPPORT = """base/internal/atomic_hook_test_helper base/internal/scoped_set_env debugging/internal/stack_consumption random/internal/chi_square
    container/internal/hash_generator_testing container/internal/test_instance_tracker
    flags/flag_test_defs log/internal/test_actions log/internal/test_helpers log/internal/test_matchers log/scoped_mock_log
    random/internal/distribution_test_util status/internal/status_matchers time/internal/cctz/src/test_time_zone_names
    time/internal/test_util""".split()
MORE = {"functional/any_invocable_test": ["functional/any_invocable_test_inst%d" % i for i in (1, 2, 3, 4)],
        "random/internal/nanobenchmark_test": ["random/internal/nanobenchmark"]}
# As many readers as processors spin without a call; Go cannot preempt C, so
# the writer needs a processor that is left over.
SPINS = {"flags_internal_sequence_lock_test": {"GOMAXPROCS": "%d" % (2 * (os.cpu_count() or 1) + 2)}}


def main():
    a = gtest.parser(__doc__).parse_args()
    tree = build.TREE
    tests = a.tests or sorted(f[len("absl/"):-len(".cc")] for f in glob.glob("absl/**/*_test.cc", root_dir=tree, recursive=True))
    if not a.tests:
        tests.append("base/spinlock_test_common")
    sw = gtest.switches(a)
    clang = cxxflags.args() + ["-w", "-I.", "-I" + tree, "-DNDEBUG"]
    b = gocbuild.Builder(a.j)

    def unit(name):
        return gocbuild.Unit("absl/%s.cc" % name, tree, "main", clang + gtest.INCLUDE, sw + gtest.MAIN)

    support = b.compile_all(gtest.framework(clang, sw, main=False) + [unit(n) for n in SUPPORT], "test support")
    gmain = b.compile_all(gtest.framework(clang, sw), "main")
    b.keep_going = True
    units = {n: unit(n) for t in tests for n in [t] + MORE.get(t, [])}
    b.compile_all(list(units.values()), "tests")
    programs = []
    for t in tests:
        objs = [b.compile(units[n])[0] for n in [t] + MORE.get(t, [])]
        with open(os.path.join(tree, "absl", t + ".cc")) as f:
            own = "int main(" in f.read()
        programs.append((t.replace("/", "_"), None if None in objs else support + ([] if own else gmain) + objs))
    zones = os.path.join(tree, "absl/time/internal/cctz/testdata/zoneinfo")
    gtest.run_all(a, ("libc", "libcxx", "abseil"), os.path.join(HERE, "main"), os.path.join(gocbuild.BUILD, "abseil-test"), programs,
                  gtest.expected(os.path.join(HERE, "abseil.expect")), {"TZDIR": zones}, SPINS)


if __name__ == "__main__":
    main()
