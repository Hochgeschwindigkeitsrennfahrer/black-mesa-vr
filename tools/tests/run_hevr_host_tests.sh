#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
d="$(mktemp -d)"
trap 'rm -rf "$d"' EXIT
cxx="${CXX:-g++}"
common=(-std=c++17 -O1 -g -Wall -Wextra -Wpedantic -Werror -Isrc -Ithird_party/l4d2vr/L4D2VR/vr_hands)
if [[ "${HEVR_SANITIZE:-1}" == 1 ]]; then common+=(-fsanitize=address,undefined -fno-omit-frame-pointer); fi
host() {
    "$cxx" "${common[@]}" tools/tests/hevr_native_test.cpp -o "$d/host"
    "$d/host" "$@"
}
room() {
    "$cxx" "${common[@]}" tools/tests/hevr_roomscale_test.cpp -o "$d/room"
    "$d/room"
}
# Exact adapter copy to avoid quoted includes preferring Windows-specific
# local headers. Platform APIs are mocked; actual VPK reader is used.
mock() {
    mkdir "$d/adapter"
    cp src/hevr_render.{cpp,h} "$d/adapter/"
    "$cxx" -Itools/tests/hevr_mock -I"$d/adapter" "${common[@]}" "$d/adapter/hevr_render.cpp" tools/tests/hevr_renderer_contract_test.cpp -o "$d/mock"
    "$d/mock" "$d/stock"
}
stock() {
    [[ -n "${HEVR_MDL_DIR:-}" ]] || return 0
    "$cxx" "${common[@]}" tools/tests/hevr_stock_motion_test.cpp -o "$d/stock-test"
    "$d/stock-test" "$HEVR_MDL_DIR"/{bmdm_male_anims,mp_scientist,hev_gordon,mp_scientist_hev}.mdl
}
# Independent of each other: side by side, each one's output in one piece.
names=(host room mock stock)
pids=()
for n in "${names[@]}"; do (set -e; "$n" "$@") > "$d/$n.log" 2>&1 & pids+=($!); done
failed=0
for i in "${!names[@]}"; do
    ok=1; wait "${pids[$i]}" || ok=0
    cat "$d/${names[$i]}.log"
    if [[ $ok == 0 ]]; then echo "FAILED: ${names[$i]}"; failed=1; fi
done
exit "$failed"
