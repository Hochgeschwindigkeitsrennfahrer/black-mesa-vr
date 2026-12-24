#!/bin/bash
# Builds and runs crowbar_pose_test.cpp on src/vr_gun_collision.cpp (or the file given). About 15 s.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
src=${1:-$here/../../src/vr_gun_collision.cpp}
out=$(mktemp -d); trap 'rm -r "$out"' EXIT
python3 -I "$here/crowbar_pose_extract.py" "$src" "$out/crowbar_pose_test.inc"
clang++ -std=c++20 -O2 -w -fms-extensions -D__forceinline=inline -D__cdecl= -I"$here/../../src" -I"$out" \
	"$here/crowbar_pose_test.cpp" -o "$out/t"
pids=()
"$out/t" -5 & pids+=($!)
"$out/t" -4 & pids+=($!)
for i in 0 1 2 3 4 5; do CHECK=1 "$out/t" -9 0 700 $((i * 700)) & pids+=($!); done
"$out/t" -6 0 1500 & pids+=($!)       # "Collision search": New against As before
"$out/t" -6 0 1500 0 10 & pids+=($!)  # and running out of time
"$out/t" -7 0 1500 & pids+=($!)
bad=0; for p in "${pids[@]}"; do wait "$p" || bad=1; done
(( bad )) && { echo FAILED; exit 1; }
echo ok
