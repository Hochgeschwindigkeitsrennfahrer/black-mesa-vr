cmake_minimum_required(VERSION 3.20)
project(BMVR LANGUAGES C CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "Black Mesa is Win32. Configure with: cmake -A Win32 -B build")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(DXVK "${ROOT}/third_party/l4d2vr/dxvk_new")
set(SRC_LIST "${ROOT}/tools/dxvk_sources.txt")

if(NOT EXISTS "${SRC_LIST}")
  message(FATAL_ERROR "Missing ${SRC_LIST}")
endif()

file(STRINGS "${SRC_LIST}" DXVK_REL_SOURCES)
set(DXVK_SOURCES "")
foreach(rel ${DXVK_REL_SOURCES})
  string(STRIP "${rel}" rel)
  if(rel STREQUAL "")
    continue()
  endif()
  list(APPEND DXVK_SOURCES "${DXVK}/${rel}")
endforeach()

set(BMVR_SOURCES
  src/dllmain.cpp
  src/bmvr_queued_space.cpp
  src/game.cpp
  src/hooks.cpp
  src/vr.cpp
  src/vr_audio_focus.cpp
  src/offset_checks.cpp
  src/vr_button_map.cpp
  src/vr_controller_models.cpp
  src/vr_crowbar.cpp
  src/vr_gun_collision.cpp
  src/vr_xen_fog.cpp
  src/vr_godrays.cpp
  src/vr_xen_fog_patch.cpp
  src/vr_sprite_face.cpp
  src/vr_sprite_face_patch.cpp
  src/vr_shotgun_bolt_patch.cpp
  src/vr_console_meter_patch.cpp
  src/vr_close_layers.cpp
  src/vr_arm_clip.cpp
  src/vr_ladder_rungs.cpp
  src/vr_mirror_camera.cpp
  src/vr_valves.cpp
  src/vr_tram.cpp
  src/vr_yellow_tram_model.cpp
  src/vr_mounted_gun.cpp
  src/vr_cart.cpp
  src/vr_screen_shake.cpp
  src/vr_test_session.cpp
  src/vr_carry.cpp
  src/vr_pickup_signal.cpp
  src/vr_prop_grip.cpp
  src/vr_prop_grip_game.cpp
  src/vr_prop_touch.cpp
  src/vr_finger_touch_game.cpp
  src/vr_prop_weight.cpp
  src/vr_game_lift.cpp
  src/vr_heavy_props.cpp
  src/vr_held_touch.cpp
  src/vr_held_clutter.cpp
  src/vr_npc_touch.cpp
  src/vr_satchel_release.cpp
  src/vr_second_prop.cpp
  src/vr_carry_weapon.cpp
  src/vr_glass_sound.cpp
  src/vr_crowbar_hit.cpp
  src/vr_glass_smash.cpp
  src/vr_body_radius.cpp
  src/vr_prop_push.cpp
  src/vr_pickup.cpp
  src/vr_throw_gaze.cpp
  src/bmvr_lzma.cpp
  src/bmvr_vamap.cpp
  src/vr_sound_cuts.cpp
  src/vr_menu_saves.cpp
    src/vr_save_list.cpp
  src/vr_grab_zones.cpp
  src/bmvr_crashinfo.cpp
  src/vr_weapon_menu.cpp
  src/vr_holo_look.cpp
  src/vr_world_hints.cpp
  src/vr_wrist_hud.cpp
  src/vr_haptics.cpp
  src/vr_heartbeat.cpp
  src/vr_settings_panel.cpp
  src/vr_hands.cpp
  src/vr_pose_edit.cpp
  src/vr_bm_hands.cpp
  src/hevr_render.cpp
  src/vr_held_water.cpp
  src/vr_wet_blood.cpp
  src/vr_wet_blood_tex.cpp
  src/vr_reload_ghost.cpp
  src/vm_autopose.cpp
  src/vr_hand_renderer_d3d9.cpp
  src/vr_runtime_backend.cpp
  src/openxr_helper_bridge.cpp
  src/vr_fake_helper.cpp
  src/openxr_loader_util.cpp
  src/bmvr_flags.cpp
  src/bmvr_prof.cpp
  src/bmvr_sampler.cpp
  src/bmvr_session_log.cpp
  src/bmvr_glowtrace.cpp
  src/bmvr_cvars.cpp
  src/bmvr_seh.cpp
  src/bmvr_restart_guard.cpp
  src/sdk/checksum_crc.cpp
  third_party/minhook/src/buffer.c
  third_party/minhook/src/hook.c
  third_party/minhook/src/trampoline.c
  third_party/minhook/src/hde/hde32.c
)

add_library(d3d9 SHARED ${DXVK_SOURCES} ${BMVR_SOURCES})

# Release name + commit for the log header (src/dllmain.cpp).
set(BMVR_VERSION_H "${CMAKE_CURRENT_BINARY_DIR}/generated/bmvr_version.h")
add_custom_target(bmvr_version
  COMMAND "${CMAKE_COMMAND}" -DSRC=${ROOT} -DOUT=${BMVR_VERSION_H} -P "${ROOT}/cmake/bmvr_version.cmake"
  BYPRODUCTS "${BMVR_VERSION_H}"
  COMMENT "BMVR version header"
  VERBATIM
)
add_dependencies(d3d9 bmvr_version)
# Bare __try is a build error: see src/bmvr_seh.h.
add_custom_target(bmvr_seh_guards
  COMMAND "${CMAKE_COMMAND}" -DSRC_DIR=${ROOT}/src -P "${ROOT}/tools/check_seh_guards.cmake"
  COMMENT "BMVR: check __try guards"
  VERBATIM
)
add_dependencies(d3d9 bmvr_seh_guards)
# offsets.h changed without regenerating the boot check table is a build error.
option(BMVR_ALLOW_STALE_OFFSETS "Local experiments only: warn instead of stopping on a stale offsets_checks.inc" OFF)
add_custom_target(bmvr_offset_table
  COMMAND "${CMAKE_COMMAND}" -DSRC_DIR=${ROOT}/src -DALLOW_STALE=${BMVR_ALLOW_STALE_OFFSETS}
          -P "${ROOT}/tools/check_offset_table.cmake"
  COMMENT "BMVR: check the offset table"
  VERBATIM
)
add_dependencies(d3d9 bmvr_offset_table)
# New copy-pasted code is a warning, never an error (skipped without Python).
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_custom_command(TARGET d3d9 POST_BUILD
    COMMAND "${Python3_EXECUTABLE}" -I "${ROOT}/tools/check_tls_align.py" "$<TARGET_FILE:d3d9>" VERBATIM)
  add_custom_target(bmvr_duplicates
    COMMAND "${Python3_EXECUTABLE}" -I "${ROOT}/tools/find_duplicates.py" --new
    COMMENT "BMVR: check for new duplicate code"
    VERBATIM
  )
  add_dependencies(d3d9 bmvr_duplicates)
endif()
set_target_properties(d3d9 PROPERTIES
  OUTPUT_NAME "d3d9"
  PREFIX ""
  WINDOWS_EXPORT_ALL_SYMBOLS OFF
)

target_compile_definitions(d3d9 PRIVATE
  WIN32
  _WINDOWS
  _USRDLL
  NOMINMAX
  DXVK_WSI_WIN32
  _CRT_SECURE_NO_WARNINGS
  $<$<CONFIG:Release>:NDEBUG>
)

target_include_directories(d3d9 PRIVATE
  "${CMAKE_CURRENT_BINARY_DIR}/generated"
  "${ROOT}"
  "${ROOT}/src"
  "${ROOT}/src/sdk"
  "${ROOT}/L4D2VR"
  "${ROOT}/third_party/l4d2vr/L4D2VR/vr_hands"
  "${ROOT}/third_party/l4d2vr/thirdparty/cgltf"
  "${DXVK}"
  "${DXVK}/include"
  "${DXVK}/include/vulkan/include"
  "${DXVK}/include/spirv/include"
  "${DXVK}/include/shaders"
  "${DXVK}/src"
  "${DXVK}/src/dxvk"
  "${DXVK}/src/d3d9"
  "${DXVK}/src/d3d9/shaders"
  "${DXVK}/subprojects/libdisplay-info"
  "${DXVK}/subprojects/libdisplay-info/include"
  "${ROOT}/third_party/minhook/include"
  "${ROOT}/third_party/openvr/include"
  "${ROOT}/third_party/openxr/include"
)

target_compile_options(d3d9 PRIVATE
  /MP
  /bigobj
  /W3
  /wd4244
  /wd4267
  /wd4018
  /wd4996
  /wd4305
  /wd4100
  /wd4458
  /wd4456
  /Zc:__cplusplus
)

target_link_directories(d3d9 PRIVATE
  "${DXVK}/lib32"
)

target_link_libraries(d3d9 PRIVATE
  vulkan-1
  synchronization
  setupapi
  psapi
  winmm
  shell32
  ole32
  windowscodecs
  gdi32
  user32
  advapi32
)

set_target_properties(d3d9 PROPERTIES
  LINK_FLAGS "/DEF:\"${DXVK}/src/d3d9/d3d9.def\" /INCREMENTAL:NO"
)

if(MSVC)
  set_source_files_properties(
    third_party/minhook/src/buffer.c
    third_party/minhook/src/hook.c
    third_party/minhook/src/trampoline.c
    third_party/minhook/src/hde/hde32.c
    PROPERTIES LANGUAGE C
  )
  set(LIBDISPLAY_C
    "${DXVK}/subprojects/libdisplay-info/cta.c"
    "${DXVK}/subprojects/libdisplay-info/displayid.c"
    "${DXVK}/subprojects/libdisplay-info/dmt-table.c"
    "${DXVK}/subprojects/libdisplay-info/edid.c"
    "${DXVK}/subprojects/libdisplay-info/gtf.c"
    "${DXVK}/subprojects/libdisplay-info/info.c"
    "${DXVK}/subprojects/libdisplay-info/log.c"
    "${DXVK}/subprojects/libdisplay-info/memory-stream.c"
    "${DXVK}/subprojects/libdisplay-info/pnp-id-table.c"
  )
  set_source_files_properties(${LIBDISPLAY_C} PROPERTIES
    LANGUAGE C
    COMPILE_DEFINITIONS "static_array=;ssize_t=intptr_t"
  )
endif()

# Reproducible build: the same commit gives the same bytes in any folder (docs/RELEASING.md). No build time in the
# file (the PE time stamp becomes a hash of the contents) and no source path (it names the anonymous namespaces).
if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  target_compile_options(d3d9 PRIVATE /Brepro "/clang:-ffile-prefix-map=${ROOT}=.")
  target_link_options(d3d9 PRIVATE /Brepro)
endif()
