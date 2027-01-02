# Black Mesa VR
<a href="https://youtube.com/watch?v=SyoCSsr9ar4">
  <img src="docs/images/overview-video.jpg" alt="Black Mesa VR: Hands-On Update Trailer on YouTube" width="90%">
</a>

[![ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/P5P56X4HH)

All donations are shared between both developers!



A VR mod for the Steam version of **Black Mesa**: true stereo rendering, 6DOF motion controls, OpenXR, and
weapon handling built for VR. The whole campaign is playable from start to finish, and **Black Mesa: Blue Shift** (Steam
Workshop) works too.

The VR foundation is based on the approach pioneered by **[L4D2VR](https://github.com/keyou91/l4d2vr)**, adapted and
extended for Black Mesa, with weapon selection, crowbar swinging and more adapted from **HL2VR**.

A macOS version lives here: https://github.com/armax9/black-mesa-vr-macos

**Download:** [Releases page](https://github.com/Hochgeschwindigkeitsrennfahrer/black-mesa-vr/releases): get the latest release.

## Features

### Playing
- **6DOF motion controls**, the gun follows your hand, and you aim with the controller while you walk where you
  look, or where your move-stick hand points (General > Turning > Walk direction).
- **Two-handed weapons:** put your off-hand on the forend of a rifle, shotgun, MP5, crossbow and so on and hold grip;
  the glove sits on the gun and steadies it. Hands & Weapons tab, Weapon grip: **Toggle grip** (squeeze once to hold,
  again to let go) and **Grip area scale** (up to 3x if the gun is hard to take; on long guns it grows sideways, down
  and forward only, so it keeps clear of the bolt, pump and magazine).
- **Gun interaction** (Hands & Weapons > Gun interaction): **Arcade** (button reloads), **Casual** (forgiving
  physical reloads), **Simulation** (default: every manual step) or **Custom** (any row changed).
- **Gun feel** (Hands & Weapons > Gun feel): every gun has its own weight, recoil pushes against that weight, and a
  second hand steadies it. Shots go where the gun points instead of being scattered at random. **Light**, **Standard**
  (default), **Heavy**, or **Legacy** (no weight, a fixed kick and the flat game's random spread). Recoil can be off.
- **Vibration tuned per action:** each gun, reload step, crowbar hit and menu tick has its own strength, length and pitch.
- **Manual reloads:** pull the magazine, take a new one from your hip or behind your shoulder and seat it, rack the slide or bolt, load
  shotgun shells one by one. On by default; Hands & Weapons > Gun interaction > Physical weapons off = reload with a button.
- **Left-handed mode** (Controls > Layout > **Gun hand: Left**): the gun in the left hand, with the weapon model,
  gloves, grab zones (ammo at the right hip and shoulder, pistol at the left hip) and manual reloads mirrored. With the buttons
  still at their defaults it also switches to the **Left-handed** button preset: the controllers swapped, so fire is
  on the left trigger and the right stick walks. If you changed buttons yourself, they are kept: pick the
  Left-handed preset in the same section if you want it.
- **Reload guides:** an orange, VHS-style hologram on the gun shows the next reload step: where the ejected magazine
  goes back in, then the slide or charging handle to pull, the shotgun's loading port and pump, and the grenade's pin.
  It shows once a magazine comes out or the trigger clicks on an empty gun, and brightens as your hand gets there.
  Hands & Weapons > Gun interaction > Reload guides. Shotgun shells go in one at a time; **Shotgun: two shells at
  once** (same section) loads pairs.
- **Grab gestures:** a hand behind a shoulder, at a hip or (left hand) at the forehead + grip. Each zone has a setting
  per hand: the right hand draws a weapon (default: right shoulder crowbar, right hip pistol, left shoulder and above
  the left hip "Dynamic", the hip starting with the MP5), the left hand does an action (quick save, flashlight, ammo, quick
  load, screenshot into the Steam library, recenter; default: left shoulder and left hip ammo, forehead flashlight).
  **Dynamic holsters** keep the weapon you put there: a short grip draws it, holding grip puts the one in your hand there
  instead (an empty zone takes it at once). A weapon with its own fixed zone is never stored in a Dynamic one.
- **Crowbar swinging** that hits where you swing (HL2VR style); the claw can pull props.
- **Free crowbar:** hold the crowbar with both hands, pass it from hand to hand, drop it and pick it up again. On by default
  on Index and Steam Frame controllers; set Hands & Weapons > Crowbar > **Free crowbar** to **On** to use it with any controller.
- **Weapons collide with world (beta):** guns lower or stop at walls, railings, pipes, floors and props, the crowbar stops instead of swinging through, and the controller vibrates on contact. One toggle, on by default.
- **Two-handed aiming around the trigger hand (beta):** a gun held in both hands turns around the hand on the trigger, so the drawn hand stays on yours. On by default; **Guns turn around the trigger hand** (Hands & weapons > Betas) turns it off.
- **HL2VR-style weapon wheel** with a hologram look; guns with no ammo at all show red and can still be drawn. Tilt,
  animations and an optional VR settings gear: General > Weapon menu.
- **Grenades thrown at the speed of your hand.**
- **Crossbow scope you look through:** bring the scope up to your eye and its lens shows a magnified view (about
  2.5-3x) with a crosshair on the bolt's line, shaped like the curved glass; aim is smoothed a little while you look
  through it. Alt-fire still zooms.
- **Mounted guns** (50 cal, TOW) held by their grips: squeeze the grip buttons to take hold, aim with your hands, fire with
  a trigger, let go to get off.
- **Ladders that work in VR:** push the stick roughly towards a ladder to get on, also while swimming; no need to
  face it exactly as the game normally wants. By default (General tab, **Ladders**: By hand) you climb hand
  over hand by the rungs, also on ladders that only appear later (ceiling hatches, fire escapes that drop down) or
  can break.
- **Ammo, health and items by hand:** point your free hand at an item within reach and it lights up; pull the trigger and
  it flies to your hand. Push health and batteries into your chest to use them, bring ammo to your ammo pouch, or push a
  magazine, shell or rocket straight into its gun. You can also pull the ammo out of an MP5, Glock or shotgun that lies
  around. Walking over items does not pick them up; for that, set **Picking up items** (Hands & Weapons > Hands) to
  Walking over or Both.
- **Dropped magazines (beta, off by default):** with **Ammo in dropped magazines** (Hands & Weapons > Betas) on Pick it up,
  a magazine you drop keeps its rounds and lies there until you fetch it.
- **An item or prop in each hand**, also with your gun out in the other hand. You can walk right up to loose crates,
  barrels and cans: your body no longer pushes them away before your hands get there.
- **Valves and power switches by hand (on by default):** grip a valve wheel and turn it with one or both hands,
  pull a power switch handle to throw it, or back again (General > Physical interactions). Long valves turn hand
  over hand. Breakers, freezer doors and crane
  levers work the same way.
- **Xen's long levers by hand (on by default):** give the lever a good shove with your hand or gun and it goes over, or
  grip it and push. Same setting as the other levers (**Levers**).
- **Small buttons by finger (on by default):** point at a keypad, door or elevator button and push it; your index
  finger points by itself when you get close (same section, **Buttons**). Big red buttons take a smack with your flat
  hand, blasting plungers are pushed down by their handle, and the round locks on the reactor consoles are turned with
  your wrist. The Use button no longer presses a button your hand can; set **Buttons** to Both to get it back.
- **Blue Shift's machines by hand:** grab the throttle handle in the freight engine to drive it (middle is stop, let go
  and it keeps its speed), and grab a forklift's lever to send the forks up or down.
- **Doors by hand (beta, on by default):** press a door handle and swing the door open. The Use button does not open
  these doors; set **Doors** (General > Betas) to Both or Use button if you want it to.
- **Health and HEV chargers by hand:** rest your palm on one to charge.
- **Grip or trigger:** with your hand at a prop, an item, a door handle, valve or lever, either button takes it and you
  hold it until you let go. From a distance the trigger takes the item or prop that glows. The hand with a gun keeps its
  trigger for firing. Handles set to Both keep the trigger as the Use button.
- **Physical carrying:** a prop stays in your hand the way you grabbed it and turns with your hand; swing and open your
  grip to throw it with your hand's speed; heavy props leave slower, and big or heavy ones take both hands (orange outline). Grab it with your free hand to pass it over.
  Flares sit in your hand like a real one.
- **Props react to you:** hands, guns and the crowbar push loose props, and a thrown supply crate breaks open.
- **Gun, hands, HUD and laser locked together:** all drawn from one tracking sample for both eyes, so nothing jitters
  or lags behind in heavy scenes or fast moves.
- **Health, suit and ammo on your hands**, an ammo counter on the weapon (with health next to it while both hands hold
  the gun), and a **short red flash over the view when
  you get hit**. HUD style **Wrists** (inside your wrists, the default), **Large** or **Compact**, sizes and placement: Hands & Weapons > HUD.
- **Usage hints:** a small hologram by your hand the first times something is not plain to see (which button drops the
  magazine, where the ammo is, how to flick the revolver shut, a mounted gun), with a line to a see-through model of
  your own controller and the button to press on it. It goes once you have done the step. General tab > Usage hints.
- **Aim marker and laser:** one preset: off, a red dot only on guns without sights (tau, gluon, crossbow; default), a red dot on every gun, or a red dot with a laser beam. Dot and beam glow in the world itself: water reflects them, and haze and dust light up in the beam.
- **Flashlight** on the right grip (an empty hand at something it can take grabs that instead), optionally in the left hand or on the left Square/X button.
  While the free crowbar is on for your controller it needs the grip, so the flashlight's default moves to X: right X on
  Steam Frame, left X/Square on Touch-style controllers (hold it for the previous weapon), left A on Index. Vive and G2 keep the grip.
- Snap or smooth turning, crouch while held or toggle, sprint toggle, recenter. Cutscene cameras can take your view
  with them as the scene was made; turn that off if it is too much for your VR legs.
- **Trains and trams turn your view with them** in corners, so you keep facing the same way inside (on by default).
  **If you are sensitive to motion sickness, turn it off:** General > View > **Trains turn the view**.
- **Physical crouching** (optional, General tab): crouch in real life to crouch in the game.
- **Roomscale (on by default):** walk around your play space and your body follows your head, also on trains
  and trams. Stepping off your spot without thinking (a drink in passthrough, a step aside) no longer lets your view drift away
  from your in-game body, which you would only notice later when grabs missed or you slid into walls. General > View.
- **Subtitles / closed captions** below your view when they are on in the game's audio options; height and size in
  General > View.
- **Your hands are the game's own hands:** both hands are drawn by the game in every situation (empty, carrying,
  climbing, on the gun), in your suit's sleeves and lit like the world, so they always look the same and keep the
  grime of a fight. Bare hands until you get the HEV suit (and throughout Blue Shift), HEV gloves after that.
- **VR main menu and pause menu** in the world, with a motion-controller pointer: pull the trigger or press
  Cross/A on what you point at, Circle/B or Triangle/Y goes back a page. Works with the game's new menu and with the
  classic one (`-oldgameui`).
- **Black loading screens with 3D text:** while an area loads, you see a plain black space with solid LOADING letters
  floating in front of you. Before, the last picture of the level stayed stuck to your head while the game loaded, which
  could make you nauseous at load zones, and the flat text on it looked odd in a headset. Both parts are on by default
  and can be turned off separately: General > View > **Black loading screen** and **3D loading text**.

### Image quality and performance
- **True stereo rendering** with each eye's own field of view, so no pixels are wasted outside the lenses, at the
  headset's full resolution or above it.
- **Foveated rendering:** the edges of each eye are shaded at a lower rate, which you hardly notice in the headset
  but gives a large speed-up in heavy scenes. **Eye-tracked** on headsets with eye tracking (the sharp area follows
  where you look), fixed at the lens centre on headsets without it. On by default.
- **MSAA on the eyes** (2x / 4x): much smoother edges on walls, pipes, cables, models and the gun, optionally also on
  leaves and fences.
- **FXAA tuned for VR**, with Sharp / Balanced / Smooth presets.
- **Less shimmer:** calmer cubemap reflections on shiny walls and floors (Full / Balanced / Subtle), lens flares,
  light glows and smoke that stay level and agree between the eyes.
- **God rays made for VR:** the blur runs at quarter size (blur 0.80 -> 0.17 ms per frame, same look), and the shafts
  stay steady when you look up or down.
- **MulticoreMode:** the game's render thread runs next to the game, and heavy outdoor areas keep a much higher
  frame rate than before.
- Many fixes for things that only break in VR: water and mirror reflections per eye, objects popping in one eye,
  glows shining through walls, Xen fog, and more.

### The VR settings panel
**Hold Triangle/Y** (about half a second) or click **VR SETTINGS** on the pause menu or the main menu. Six tabs:
- **General:** turning and walk direction, physical ladders, valves, levers, buttons and doors, physical crouching, view
  (roomscale, recenter, cutscene cameras, trains, subtitles, usage hints), weapon menu, this panel.

  <img src="docs/images/panel-general.jpg" alt="VR settings: General tab" width="90%">

- **Hands & Weapons:** gun interaction (manual reloads), gun feel (weight, recoil, spread), HUD, hands, flashlight,
  picking up items, weapon grip, aim marker and laser, betas (dropped magazines, weapon collision, two-handed aiming),
  ammo feedback, weapon auto-switch, pistols.

  <img src="docs/images/panel-hands.jpg" alt="VR settings: Hands & Weapons tab" width="90%">

- **Gestures:** what each hand does in each grab zone, on a picture of the HEV suit. A zone lights up while your hand
  is in it. While this tab is open each hand's zones show around your body as orange holograms when the hand comes
  near one: put the hand in it, hold grip and move it to where you want it (saved when you close the panel; Reset tab puts them back).

  <img src="docs/images/panel-gestures.jpg" alt="VR settings: Gestures tab" width="90%">

- **Controls:** gun hand (left-handed mode), and every button of both controllers, shown on pictures of your own
  controllers (PS VR2 Sense, Quest Touch, Index, WMR / Reverb G2, Steam Frame; pictures only with SteamVR,
  other runtimes show the button list). Pick a preset or set each press and hold yourself.

  <img src="docs/images/panel-controls.png" alt="VR settings: Controls tab with PS VR2 Sense controller pictures" width="90%">

- **Graphics:** Black Mesa's own video options with what they cost in VR, foveated rendering, frame cap, MSAA, FXAA,
  reflections, bloom.

  <img src="docs/images/panel-graphics.jpg" alt="VR settings: Graphics tab" width="90%">

- **Debug:** diagnostics, logs and debug captures for bug reports.

Most changes apply right away. Settings you changed show in amber (the screenshots show a player's own setup):
**hold the trigger on the setting's name** for about a second to put that one back to its default, or use Reset tab for
the whole tab. The panel only saves those into `VR\config.txt`, so improved
defaults reach you with each update.

## Install

### What you need
- **Black Mesa on Steam**, up to date: the normal version or the public beta, both work. On **Linux** use the **Proton** version
  of the game (Properties → Compatibility), not a native build.
- A PC VR headset with an **OpenXR runtime**: SteamVR, Meta Link, Virtual Desktop (VDXR), WMR and others.
- An AMD, NVIDIA or **Intel Arc** graphics card. Arc support is new: confirmed by a player on an Arc B580 (Windows,
  Virtual Desktop).

### Steps
1. **Quit Black Mesa.** A running game does not pick up the new files.
2. Download the zip from the [Releases page](https://github.com/Hochgeschwindigkeitsrennfahrer/black-mesa-vr/releases)
   and extract it.
3. Copy **everything inside** `drop-into-Black-Mesa-folder` into your Black Mesa folder, the one that contains
   `bms.exe` (Steam → Black Mesa → Manage → Browse local files). Replace files when asked.
   This puts `d3d9.dll` in all three places it has to be: the game folder, `bin\` and `bin\thirdparty\dxvk-windows-x86\`.
4. **Steam → Black Mesa → Properties → Launch Options:**
   ```text
   -high -novid -windowed -enabledxvk
   ```
   `-enabledxvk` makes the game load the mod whatever renderer its video menu shows. If your launch options still
   have `-heapsize 524288 -processheap` from an earlier release, remove them: they only reserve memory the game
   never uses, and the 32-bit game needs every bit of its address space in VR.

   The game's new menu works well in VR now, so `-oldgameui` is no longer needed. If you run into a problem in the
   game, we may ask you to check whether it also happens with `-oldgameui` added (the classic menu); `bmvr_log.txt`
   records which menu was used.

   **Linux, optional:** after a VR session Steam often spends a while "Processing Vulkan shaders" for Black Mesa.
   Steam's shader pre-cache doesn't cover the mod's DXVK, so it recompiles what you played. The mod keeps its own
   shader cache, so you can skip that step for Black Mesa only by starting the launch options with
   `DISABLE_VK_LAYER_VALVE_steam_fossilize_1=1 %command%`, followed by the options above.
5. **Turn off Steam Input for Black Mesa** (Properties → Controller → Disable Steam Input).
6. Pick **one OpenXR runtime** and start it before the game:
   - **SteamVR:** SteamVR → Settings → OpenXR → Set SteamVR as OpenXR runtime.
   - **Meta Link (Quest):** uses the Link / Oculus OpenXR runtime.
   - **Virtual Desktop:** Streamer → Options → **OpenXR Runtime = VDXR**. "SteamVR" in that dropdown shows the
     world upside-down.
7. Launch Black Mesa from Steam. `bmvr_log.txt` next to `bms.exe` should appear and start with `Black Mesa VR` and the release name.

**Updating:** copy the new zip over the old install the same way. The zip has no `VR\config.txt`, so your settings
are kept: that file holds only what you changed. Installs from before release 26768221.5 get it cleaned up once on the first
start (old shipped defaults and comments removed, your own changes kept, the old file saved as `VR\config.txt.bak`).

**Uninstall:** quit the game, then in the Black Mesa folder delete `d3d9.dll`, `BMVR_README.txt`, `bmvr_*` files,
the `VR\` folder, `bin\d3d9.dll`, `bms\cfg\bmvr.cfg` and `bms\sound\bmvr\` (if you played Blue Shift: also
`sound\bmvr\` in its own folder, `steamapps\workshop\content\362890\2424633574\bshift\`). Installs from before 2026-11 may also have `openvr_api.dll` next to `bms.exe`,
`bin\thirdparty\dxvk-windows-x86\openvr_api.dll` and `bin\sourcevr.dll.disabled`: delete those too. Then run Steam → Black Mesa → Properties → Installed Files → **Verify integrity of game files**:
it restores the game's own `d3d9.dll` in the DXVK folder, `bin\openvr_api.dll` and `bin\sourcevr.dll`. Verify alone
is not enough: it does not delete the mod's extra files. Remove the launch options too.

**Blue Shift:** subscribe to Black Mesa: Blue Shift on the Steam Workshop, start Black Mesa as usual and pick Blue
Shift in the game's addon list; the game restarts into it in VR. No extra install or launch options. Calhoun keeps
bare hands for the whole campaign, and the weapon wheel and wrist HUD turn security-guard blue. Other addons
(such as Azure Sheep: Reborn) start the same way but have had very little testing.

**Classic Weapons Pack:** Juniez's Classic Weapons Pack from the Steam Workshop is supported: hands, manual reloads and
the crossbow's scope fit its guns.

### Optional: the launcher (Windows)

`BMVR-Launcher.exe` is optional and a separate download: `BMVR-Launcher-<version>.zip` on the release page, not part
of the mod zip. Put it next to `bms.exe`. It:
- launches Black Mesa VR or Blue Shift VR after a few checks (OpenXR runtime running, launch options, all three copies
  of `d3d9.dll` the same, with a one-click repair);
- shows how each session performed: frames on time and the roughest maps;
- has the few VR settings the in-headset panel can't change (render scale, also one for Blue Shift; reflection
  resolution; shrinking a large eye image; which eye the desktop window shows);
- builds a bug report zip with your logs and settings (user name, computer name and Steam IDs taken out; nothing is
  uploaded);
- tells you when a new release is out. It never downloads or installs anything itself: the mod isn't code-signed, and
  an auto-updater would turn a hijacked account or release into malware on players' PCs. You update from GitHub.

<p align="center">
  <img src="docs/images/launcher.webp" alt="The Black Mesa VR launcher" width="90%">
</p>

## Recommended setup

### In the VR settings panel (Graphics tab)
- **Foveated rendering: Eye-tracked** (default). The "Foveation now" row shows what it is actually doing: eye-tracked,
  fixed, or off because your GPU has no variable-rate shading. Without eye tracking it falls back to the lens centre
  by itself. Turning it on from off needs a game restart; the row tells you.
- **MSAA: 2x** if your GPU has room. It costs about 2 ms per frame in a heavy room on an RX 9070; 4x roughly
  doubles that. Keep **"MSAA on leaves + fences"** on.
- **Keep FXAA on next to MSAA.** MSAA smooths geometry edges; it cannot reach Black Mesa's lighting, so thin lit
  objects (railings) and specular sparkle need FXAA. Start with the **Sharp** preset.
- **Reflections (shimmer): Balanced** (default). **Subtle** if shiny floors still shimmer, **Full** for the game's
  original look.

### Black Mesa's own video options
You can change these from inside VR: **VR settings, GRAPHICS tab, "Black Mesa video options"**. Most of them cost little.
The numbers below are extra time per frame, measured on an RX 9070 standing still in heavy scenes; walking around costs more
and yours will differ. For comparison: at 90 Hz a whole frame may take 11.1 ms.
- **Dynamic lights** cost the most on Xen: about 2 ms at High, 3 at Ultra and 6 at Ridiculous, for a small difference in
  the picture. Medium is a good level; lower gains nothing. High holds up in many places, but drops frames in big areas.
- **Xen terrain detail** at Full costs about 3 ms on Xen and is hard to see. The game's own menu switches it to Full together
  with dynamic lights at High; in the VR panel it is a row of its own.
- **Sun shadows** clearly change the picture outdoors. Potato and Low cost about 1 ms there or less. From High they drop
  frames in big outdoor areas such as the dam in Surface Tension, with dynamic lights on High as well most of all.
- **Dynamic shadows** at High can cost 2 ms of processor time more than Medium.
- **Shadow detail, shadow softness and god rays** made no measurable difference in our tests.
- Leave **FXAA On**: the mod tunes it for the headset.
- Only the levels that cost a lot get a warning sign. **"Turn down the heavy ones"** lowers those to what we recommend and
  leaves the rest alone. A game update or an addon can raise them without telling you, so one warning shows in the headset;
  turn it off with "Warn about heavy options".
- Moving dynamic lights between Medium and High needs a game restart to take full effect.

### In `VR\config.txt` (not in the panel)
A few settings can only be changed in this file, because they set up the eye images when the game starts.
**Quit the game fully before you edit it**; it is read once at launch. No `VR\config.txt` yet: create it (plain
text, one `Key=value` per line).

| Setting | Default | What it does |
|---|---|---|
| `RenderScale` | `1.0` | Multiplier on the headset's recommended eye size. **Above 1.0 = supersampling: sharper and much less shimmer**, at a GPU cost (1.2 renders about 44 % more pixels). If your PC can handle it, **1.2–1.4 is the biggest single image upgrade**; foveated rendering makes this a lot more affordable. Below 1.0 (0.8–0.9) if you are GPU-bound. |
| `RenderScale.<game folder>` | empty | The same for one game only, e.g. `RenderScale.bshift=1.0` keeps Blue Shift (heavier in places) at 1.0 while Black Mesa uses a higher `RenderScale`. |
| `OpenXRHelperDownsample` | empty | `box`: with RenderScale above 1.0, the mod scales the big eye image down to the headset size itself, for cleaner edges. Try it together with a higher RenderScale. |
| `MaxEyeSize` | `4096` | Largest eye side in pixels. Raise it (up to 5456 with MulticoreMode) only if a high RenderScale hits the cap; `bmvr_log.txt` shows the eye size that was used. Far above 4096 can run the 32-bit game out of memory. |
| `ReflectionRtScale` | `0.5` | Resolution of **water and mirror-floor reflections**, as a fraction of the eye size. Higher = sharper reflections and less shimmer at floor and wall edges, but costs GPU in rooms with big reflective floors. `0` = the game's fixed 1024×1024, which shimmers badly at headset resolution. |
| `RefractCopyRtScale` | `0.5` | Resolution of the screen copy that **shiny floors and wired glass** sample. At the game's 1024×1024 the edges where floors meet walls look jagged. It is only a copy, so it is cheap: leave it at 0.5. |
| `OffCenterEyes` | `true` | Renders each eye's own field of view instead of one wide view for both eyes. Most headsets see further outward than inward, so this is sharper at the same cost. Set to `false` only if the view looks wrong on your headset. |
| `DesktopEye` | `right` | Which eye the desktop window (and stream/recording) shows: `right` or `left`. |

`VR\config.example.txt` lists these and more settings with explanations; it is never read itself.

## Known issues
- **Thin lit objects stay jagged even with MSAA 4x** (railings, thin bars). Black Mesa lights the scene in a separate
  pass at 1x that MSAA cannot reach. FXAA softens it.
- **Very heavy outdoor views can still drop below the headset's refresh rate:** the game draws each eye separately,
  and its render thread is the limit there.
- **Switching to an addon from the game's new menu (Blue Shift, Azure Sheep: Reborn, ...) restarts the game:** the
  game would restart its engine in place, which the mod cannot follow, so the mod closes the game and starts it again
  with the addon. This takes as long as a normal start.
- **Subtitle height and size do not apply while other titles are on screen** (e.g. the intro credits on the tram).
- **Blue Shift is a heavier game than Black Mesa** and can run slower on the same PC: that is the game's own
  rendering. A lower `RenderScale.bshift` (above) helps.
- **Not by hand yet, press Use on them:** the alarm on the lobby's front desk, and four round dials in Blue Shift (a lab
  door in *Captive Freight*, two airlock doors and a crane in *Focal Point*).
- The first launch after an update recompiles shaders: expect some hitches in the first minutes.
- **Weapon mods with hands of their own:** a mod that replaces a weapon model may bring hands the VR poses do not fit. Black
  Mesa's own hands are then shown for your free hand and with no weapon out (`bmvr_log.txt` names the model), so the
  two hands may not match.

**Reporting a bug:** [open an issue](https://github.com/Hochgeschwindigkeitsrennfahrer/black-mesa-vr/issues/new/choose)
and pick the form that fits. Attach `bmvr_log.txt` (next to `bms.exe`) and
`VR\openxr_helper64\openxr_helper64_from_game.log`. For visual problems, **Debug → Capture debug frame** while the
problem is visible helps a lot.

## Antivirus warnings

Windows Defender sometimes flags the mod or the launcher, for example as `Trojan:Script/Wacatac.C!ml` or
`Wacatac.H!ml`. The `!ml` means a machine-learning guess, not a match with known malware, so it can differ from PC to PC.
We believe these are false positives: the mod replaces `d3d9.dll`, hooks into the game, and is not code-signed, which
can look suspicious.

- Only download from our [Releases page](https://github.com/Hochgeschwindigkeitsrennfahrer/black-mesa-vr/releases), and check that the SHA-256 of
  your file is the one shown there (PowerShell: `Get-FileHash <file>`). If it differs, delete the file.
- Report the file to [Microsoft](https://www.microsoft.com/en-us/wdsi/filesubmission) as incorrectly detected. That is
  what gets it fixed.
- Please don't turn your antivirus off. The launcher is optional: the mod works without it. If you would rather not
  run our files, you can read the source and build it yourself.

Hash the same as on the Releases page? Then there is no need to open an issue: we can't change the detection from here.
Please do open one if the hash differs.

## Credits

**Developers:** [Hochgeschwindigkeitsrennfahrer](https://github.com/Hochgeschwindigkeitsrennfahrer) (original author)
and [marnovdm](https://github.com/marnovdm).

Huge thanks to:
- **wormslayer** for HL2VR.
- **keyou91** for [L4D2VR](https://github.com/keyou91/l4d2vr), the foundation of the VR implementation.
- **martysl1** (Discord), whose AA4 experiment showed that multisampling only the eye images works with Black Mesa's
  deferred renderer; that idea is the basis of the MSAA feature.
- Our testers and contributors, for their patience and help:
  - TheRealBubble
  - SilentVortiguant ([check out his YouTube](https://www.youtube.com/@SilentVortigauntVR))
  - yakupagagaming

Third-party code (a modified DXVK, MinHook, OpenVR and OpenXR headers, the OpenXR loader and others) and its
licenses: [`THIRD_PARTY_NOTICES.txt`](THIRD_PARTY_NOTICES.txt), also included in the release zip.

## Disclaimer

This is an **unofficial, free fan project** and is not affiliated with, endorsed by,
or supported by Crowbar Collective or Valve Corporation.

- **You need a legitimate copy of Black Mesa** (e.g. on Steam) to use this mod.
- This mod does **not** include or distribute any Black Mesa or Valve game files or assets. (It uses parts of Valve's
  freely licensed Source SDK; see [`THIRD_PARTY_NOTICES.txt`](THIRD_PARTY_NOTICES.txt).)
- This mod is **not sold** and never will be. It's made purely for the love of the game.
- Please don't report problems with this mod to Crowbar Collective or Valve.
  Use our [issue tracker](https://github.com/Hochgeschwindigkeitsrennfahrer/black-mesa-vr/issues) instead.

Black Mesa is a trademark of Crowbar Collective. Half-Life is a trademark of Valve Corporation.
