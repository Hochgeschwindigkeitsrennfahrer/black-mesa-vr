# Fails the build when a constant or signature in src/offsets.h changed but
# src/offsets_checks.inc was not regenerated: the boot check would then test the old
# value, or not know the constant at all. Comments and layout do not count.
# The generator writes the same hash (offsets_stamp in tools/offsets/gen_offset_checks.py).
#   cmake -DSRC_DIR=<repo>/src [-DALLOW_STALE=ON] -P tools/check_offset_table.cmake
if(NOT SRC_DIR)
  message(FATAL_ERROR "check_offset_table: SRC_DIR not set")
endif()

file(READ "${SRC_DIR}/offsets.h" _text)
string(REGEX REPLACE "//[^\n]*" "" _text "${_text}")
string(REGEX REPLACE "[ \t\r\n]+" "" _text "${_text}")
# No ';' or '[' ']' left: they are special in CMake lists.
string(REPLACE ";" "@" _text "${_text}")
string(REPLACE "[" "<" _text "${_text}")
string(REPLACE "]" ">" _text "${_text}")
string(REGEX MATCHALL "(static(constexpr|inline)|Offset[A-Za-z0-9_]+{)[^@]*@" _decls "${_text}")
list(JOIN _decls "" _decls)
string(SHA256 _now "${_decls}")

file(STRINGS "${SRC_DIR}/offsets_checks.inc" _line REGEX "^// offsets.h stamp: " LIMIT_COUNT 1)
string(REGEX REPLACE "^// offsets.h stamp: ([0-9a-f]*).*" "\\1" _was "${_line}")

if(NOT _now STREQUAL _was)
  if(ALLOW_STALE)
    set(_kind WARNING)
  else()
    set(_kind FATAL_ERROR)
  endif()
  message(${_kind} "src/offsets.h changed, but src/offsets_checks.inc was not regenerated, so the boot check "
    "does not cover the change. Run tools/offsets/gen_offset_checks.py (docs/DEVELOPING.md section 4). "
    "For a local experiment only: configure with -DBMVR_ALLOW_STALE_OFFSETS=ON.")
endif()
