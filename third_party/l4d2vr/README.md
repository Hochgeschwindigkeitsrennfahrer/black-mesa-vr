# L4D2VR (vendored parts)

Black Mesa VR started from [L4D2VR](https://github.com/keyou91/l4d2vr) by keyou91
(imported in commit `0ba6240`, 2026-08-17). The game-side code has since been
rewritten in `src/`. Only the parts the build still uses are kept here:

| Path | What |
|---|---|
| `dxvk_new/` | DXVK-GPLALL 2.6.8-2 with L4D2VR's VR additions (`IDirect3DVR9`, eye capture, Present → `VR::Update`) and BMVR changes. Upgrade guide: `docs/DXVK-UPGRADE.md` |
| `L4D2VR/vr_hands/` | glTF hand asset loader and its type/math headers |
| `thirdparty/cgltf/` | [cgltf](https://github.com/jkuhlmann/cgltf), used by the hand loader |

The rest of the original import (L4D2VR's own `vr.cpp`/`hooks.cpp`/`game.cpp`,
configs, pose server, ozz-animation, Ghidra scripts, the ReShade VR bridge) was
removed on 2026-11-30. It is still in git history:
`git show 0ba6240:third_party/l4d2vr/<path>`, or check out `0ba6240`. For how
L4D2VR does something today, read the current upstream repo instead.

## L4D2VR credits
L4D2VR utilizes code from
[VirtualFortress2](https://github.com/PinkMilkProductions/VirtualFortress2),
[gmcl_openvr](https://github.com/Planimeter/gmcl_openvr/),
[DXVK](https://github.com/doitsujin/dxvk) and
[hl2sdk/l4d2](https://github.com/alliedmodders/hl2sdk/tree/l4d2).
