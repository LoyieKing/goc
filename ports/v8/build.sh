#!/usr/bin/env bash
# build.sh KIND [TARGET...]: build V8 with its own clang, for the host.
#
#   base   the pristine tree: what every other build is compared with
#   dual   our patches, generated code on its own stack
#   instr  dual, and every C++ function checks that it is not on the JS stack
#
# TARGET defaults to d8; cctest and v8_unittests are the C++ tests. Output:
# <tree>/out/<cpu>.<kind>. V8_DIR is what fetch.sh filled, CPU the target,
# JOBS the number of parallel compiles.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
dir="$(cd "${V8_DIR:-$here/../../third_party/v8}" && pwd)"
kind="${1:?usage: build.sh base|dual|instr [target...]}"
shift
case "$(uname -m)" in
  arm64 | aarch64) cpu="${CPU:-arm64}" ;;
  *) cpu="${CPU:-x64}" ;;
esac

tree=v8-goc
[[ "$kind" == base ]] && tree=v8
out="out/$cpu.$kind"
cd "$dir/$tree"
export PATH="$dir/depot_tools:$PATH" DEPOT_TOOLS_METRICS=0 DEPOT_TOOLS_UPDATE=0

mkdir -p "$out"
{
  cat <<E2
target_cpu="$cpu"
v8_target_cpu="$cpu"
is_debug=false
dcheck_always_on=false
symbol_level=1
is_component_build=false
use_remoteexec=false
use_siso=false
use_glib=false
treat_warnings_as_errors=false
v8_enable_pointer_compression=false
v8_enable_sandbox=false
v8_enable_i18n_support=false
v8_enable_temporal_support=false
v8_enable_webassembly=false
v8_use_external_startup_data=false
v8_control_flow_integrity=false
v8_enable_test_features=true
v8_enable_verify_heap=true
v8_enable_disassembler=true
v8_enable_object_print=true
E2
  case "$kind" in
    base) ;;
    dual) echo "v8_enable_dual_stack=true" ;;
    instr) printf 'v8_enable_dual_stack=true\nv8_instrument_dual_stack=true\n' ;;
    *) echo "build.sh: unknown kind $kind" >&2; exit 2 ;;
  esac
} > "$out/args.gn.new"
if cmp -s "$out/args.gn.new" "$out/args.gn"; then
  rm "$out/args.gn.new"
else
  mv "$out/args.gn.new" "$out/args.gn"
fi
[[ -f "$out/build.ninja" ]] || gn gen "$out"
ninja ${JOBS:+-j "$JOBS"} -C "$out" "${@:-d8}"
