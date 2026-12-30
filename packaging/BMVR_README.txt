Black Mesa VR
=============

A free, unofficial VR mod for the Steam version of Black Mesa (and Blue Shift).
Full guide, screenshots and bug tracker:
  https://github.com/Hochgeschwindigkeitsrennfahrer/black-mesa-vr


1) What you need
----------------
- Black Mesa on Steam, up to date: the normal version or the public
  beta, both work.
  On Linux, use the Proton version of the game, not a native build.
- A PC VR headset with an OpenXR runtime: SteamVR, Meta Link,
  Virtual Desktop (VDXR), WMR and others.


2) Install
----------
1. Quit Black Mesa. A running game does not pick up the new files.
2. Copy EVERYTHING inside this folder into your Black Mesa folder, the one
   that contains bms.exe (Steam -> Black Mesa -> Manage -> Browse local
   files). Replace files when asked.
   This puts d3d9.dll in all three places it has to be:
     d3d9.dll
     bin\d3d9.dll
     bin\thirdparty\dxvk-windows-x86\d3d9.dll
3. Steam -> Black Mesa -> Properties -> Launch Options:
     -high -novid -windowed -enabledxvk
   -enabledxvk makes the game load the mod whatever renderer its video
   menu shows. If your launch options still have
   -heapsize 524288 -processheap from an earlier release, remove them:
   they only reserve memory the game never uses. The game's new menu works well in VR now, so -oldgameui is
   no longer needed. If you run into a problem in the game, we may ask you
   to check whether it also happens with -oldgameui added (the classic
   menu); bmvr_log.txt records which menu was used.
   Linux, optional: after a VR session Steam often spends a while
   "Processing Vulkan shaders" for Black Mesa. Steam's shader pre-cache
   doesn't cover the mod's DXVK, so it recompiles what you played. The mod
   keeps its own shader cache, so you can skip that step for Black Mesa
   only by starting the launch options with
     DISABLE_VK_LAYER_VALVE_steam_fossilize_1=1 %command%
   followed by the options above.
4. Turn off Steam Input for Black Mesa
   (Properties -> Controller -> Disable Steam Input).
5. Pick ONE OpenXR runtime and start it before the game:
   - SteamVR: SteamVR -> Settings -> OpenXR -> Set SteamVR as OpenXR runtime.
   - Meta Link (Quest): uses the Link / Oculus OpenXR runtime.
   - Virtual Desktop: Streamer -> Options -> OpenXR Runtime = VDXR.
     "SteamVR" in that dropdown shows the world upside-down.
6. Launch Black Mesa from Steam. bmvr_log.txt next to bms.exe should appear
   and start with "Black Mesa VR" and the release name.

Blue Shift: subscribe to Black Mesa: Blue Shift on the Steam Workshop,
start Black Mesa as usual and pick Blue Shift in the game's addon list; the
game restarts into it in VR. No extra install or launch options.
Juniez's Classic Weapons Pack (Steam Workshop) is supported too.

Optional launcher (Windows, separate download BMVR-Launcher-<version>.zip on
the release page, not in this zip): BMVR-Launcher.exe next to bms.exe checks the
setup (DLL copies, launch options, OpenXR runtime), starts the game, keeps
the frame times of past sessions, sets the render scale and exports a bug
report zip. It tells you when a new release is out but never downloads or
installs anything: get the zip from GitHub and update as below. You never
need it to play.

Updating: copy the new files over the old install the same way. The zip
has no VR\config.txt, so your settings are kept: that file holds only what
you changed (the VR panel writes it). Installs from before 2026-11-26 get
it cleaned up once on the first start: the old shipped defaults and
comments are removed, your own changes stay, the old file is kept as
VR\config.txt.bak.


3) Default controls
-------------------
PS VR2 button names first, Quest / Touch names in brackets.

Left controller                     Right controller
  Stick         move                  Stick         turn; up jump,
  Stick click   sprint (toggle)                     down crouch (hold)
  Trigger       use                   Stick click   weapon menu
  Grip          hold a gun with       Trigger       fire
                two hands             Grip          flashlight
  Triangle (Y)  pause;                Circle (B)    alt-fire
                hold: VR settings     Cross (A)     reload
  Square (X)    previous weapon

Grabbing: with your hand at a prop, item, door handle, valve or lever,
grip and trigger both take it. From a distance only the trigger takes
items and props. The hand with a gun fires with its trigger.

Items: push health and batteries into your chest to use them. Store ammo in
your ammo pouch (left hip or left shoulder by default), or push a magazine straight into your
gun. You can also pull ammo out of guns that lie around. Prefer to have items
used at once? VR menu, Hands & Weapons: Picking up items = Both.

Grab gestures: reach behind a shoulder, to a hip or (left hand) to your
forehead and squeeze grip. By default the right hand draws the crowbar
(right shoulder), pistol (right hip) and MP5 (left hip); the left hand
takes ammo (left shoulder or left hip) and toggles the
flashlight (forehead). The left hip and left shoulder are Dynamic: a short
grip draws the weapon there, holding grip puts the one in your hand there.

Menus: point the right controller at them and pull the trigger or press
Cross (A). Circle (B) or Triangle (Y) goes back a page.

Every button and gesture can be changed in the VR settings panel.


4) VR settings panel
--------------------
Hold Triangle (Y) for about half a second, or click VR SETTINGS on the
pause menu. Tabs: General, Hands & Weapons, Gestures, Controls, Graphics, Debug.
Most changes apply right away and are saved into VR\config.txt.

Good to know:
- Trains and trams turn your view with them in corners. If you are
  sensitive to motion sickness, turn that off: General -> View ->
  Trains turn the view. Cutscene cameras move the view is next to it.
- Gun feel (Hands & Weapons) sets gun weight, recoil and bullet spread:
  Light, Standard (default), Heavy or Legacy. Gun interaction sets how
  much of a reload you do by hand.
- Doors, valves, levers and buttons work by hand, and the Use button
  no longer works on them. If you can't reach one, set it to Both
  under General (Physical interactions, Betas for doors).

Graphics tips:
- Foveated rendering: Eye-tracked (default). It falls back to the lens
  centre on headsets without eye tracking.
- MSAA 2x if your GPU has room. Keep FXAA on next to it (Sharp preset).


5) Settings only in VR\config.txt
---------------------------------
A few settings set up the eye images when the game starts, so they are
only in this file. Quit the game fully before you edit it. If there is no
VR\config.txt yet, create it (plain text, one Key=value per line).

  RenderScale=1.0     Multiplier on the headset's recommended eye size.
                      1.2-1.4 = supersampling: sharper, much less shimmer,
                      at a GPU cost. 0.8-0.9 if you are GPU-bound.
  MaxEyeSize=4096     Largest eye side in pixels. Raise only if a high
                      RenderScale hits it (bmvr_log.txt shows the size used).

VR\config.example.txt lists these settings and more, with explanations;
it is never read itself.


6) If it does not work
----------------------
- No bmvr_log.txt next to bms.exe: the mod did not load. Check that the
  game was closed while you copied, that d3d9.dll is in all three places,
  and that -enabledxvk is in the launch options.
- Steam "Verify integrity of game files" puts the game's own d3d9.dll
  back in the DXVK folder: copy the mod files again afterwards.
- World upside-down with Virtual Desktop: set its OpenXR Runtime to VDXR.
- The first launch after an update recompiles shaders: expect some hitches
  in the first minutes.

Reporting a bug: attach bmvr_log.txt (next to bms.exe). For visual problems,
VR settings -> Debug -> Capture debug frame while the problem is visible
helps a lot. Please report problems to our issue tracker on GitHub, not to
Crowbar Collective or Valve.


7) Uninstall
------------
Quit the game, then delete in the Black Mesa folder: d3d9.dll,
BMVR_README.txt, bmvr_* files, the VR folder, bin\d3d9.dll,
bms\cfg\bmvr.cfg and bms\sound\bmvr (if you played Blue Shift: also
sound\bmvr in its Workshop folder,
steamapps\workshop\content\362890\2424633574\bshift). Installs from before 2026-11 may also have openvr_api.dll next
to bms.exe, bin\thirdparty\dxvk-windows-x86\openvr_api.dll and
bin\sourcevr.dll.disabled: delete those too.
Then Steam -> Black Mesa -> Properties -> Installed Files -> Verify
integrity of game files, and remove the launch options.


Disclaimer
----------
This is an unofficial, free fan project and is not affiliated with,
endorsed by, or supported by Crowbar Collective or Valve Corporation. You
need a legitimate copy of Black Mesa. This mod does not include or
distribute any Black Mesa or Valve game files or assets (it uses parts of
Valve's freely licensed Source SDK, see THIRD_PARTY_NOTICES.txt), and it is
not sold. Black Mesa is a trademark of Crowbar Collective. Half-Life is a
trademark of Valve Corporation.


Third-party licenses
--------------------
Black Mesa VR includes open-source software (DXVK, MinHook, OpenVR and
OpenXR headers, the OpenXR loader and others). Their copyright notices and
licenses are in THIRD_PARTY_NOTICES.txt next to this file.
