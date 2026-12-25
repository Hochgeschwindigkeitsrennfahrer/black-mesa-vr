#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
d="$(mktemp -d)"
trap 'rm -rf "$d"' EXIT
cxx="${CXX:-g++}"
common=(-std=c++17 -O1 -g -Wall -Wextra -Wpedantic -Werror -Isrc -Ithird_party/l4d2vr/L4D2VR/vr_hands)
if [[ "${HEVR_SANITIZE:-1}" == 1 ]]; then common+=(-fsanitize=address,undefined -fno-omit-frame-pointer); fi
"$cxx" "${common[@]}" tools/tests/hevr_native_test.cpp -o "$d/host"
"$d/host" "$@"
"$cxx" "${common[@]}" tools/tests/hevr_roomscale_test.cpp -o "$d/room"
"$d/room"
# Exact adapter copy to avoid quoted includes preferring Windows-specific
# local headers. Platform APIs are mocked; actual VPK reader is used.
cp src/hevr_render.{cpp,h} "$d/"
"$cxx" -Itools/tests/hevr_mock -I"$d" "${common[@]}" "$d/hevr_render.cpp" tools/tests/hevr_renderer_contract_test.cpp -o "$d/mock"
"$d/mock" "$d/stock"
