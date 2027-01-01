#pragma once
// Button models: the drawn buttons that sit inside a Use box too big to push
// with a finger, and the palm-sized ones (slam) in a Use box of any size
// (vr_valves.cpp, PhysicalButtonServerTick). The map's Use box
// is an invisible func_button around a strip or a whole machine (a vending
// machine's 8 soda buttons in one 8x12x46 box, bm_c2a5c's two shutter
// switches at either end of one 139 u strip, the microwave); the finger
// presses at the drawn part instead (user 2026-12-21). Boxes are in the
// model's own frame (x forward, y left, z up) as the game poses it: LOD0
// vertices (tools/mdl_preview.py) through the default sequence. Models that
// are not $staticprop (soda button, lift panel, microwave) are turned 90
// degrees by it ((x, y) -> (-y, x)), the lift panel also lowered by 24: raw
// vertices gave zones on the wrong spot (user 2026-12-21). Matched on the file name, so the folder's
// slash direction and letter case do not matter.
#include <cstring>

namespace bmvr::buttonmodels
{
    struct Model
    {
        const char* name;          // file name (Of)
        float mn[3], mx[3];        // pressable part, model frame
        bool slam = false;         // a big button: flat-hand slam (palm, quick move), not the finger
        bool recess = false;       // sits in a recess the collision around it covers (front = +y): the pointing
                                   // hand ignores collision there, its fingertip stops at the box's front
        // The button's own top where it is tilted, or lower than the box: outward normal and how far out along it
        // (model frame), from the area-weighted normals of its mesh in the box. The drawn hand rests there
        // (vr_valves.cpp, m_ButtonStop). {0,0,0}: the box's faces.
        float top[3] = {}, topAt = 0.f;
        bool plain = false;        // a desk's own little buttons: only when no other known button is in the Use box
        bool face = false;         // pressed at the plane of `top`, not at the box's faces: a wide slope, whose box has a lot of
                                   // air over its low end
        bool fist = false;         // with slam: knocked on with a closed fist, lighter than a slam (kKnockSpeedCmS)
        bool sunk = false;         // the collision stands in front of what is drawn: the hand at it passes, up to `top`
    };
    inline constexpr Model kModels[] = {
        // Vending machine soda button (prop_dynamic, 8 in a column, 2 u apart; drawn x +-1.92, y +-0.56, z +-0.73,
        // front +y): a little wider, so the column has no dead gaps, and deep into the machine, so a quick poke
        // does not jump through. The machine's collision is one box 3.9 u in front of the buttons.
        { "soda_machine_button.mdl", { -2.2f, -6.f, -1.35f }, { 2.2f, 0.56f, 1.35f }, false, true },
        // Shutter switch (static prop): the switch box at the bottom, not the
        // conduit pipe that runs up to z 48.75.
        { "shutterswitch01.mdl", { 0.f, -2.75f, -5.5f }, { 3.8f, 2.75f, 7.93f } },
        // Red emergency stop put on desk consoles (bm_c2a5d bunker door, bm_c1a4a lift, bm_c1a4d reactor): whole model.
        { "c1a4_powerconsole_button.mdl", { -1.7f, -1.7f, -0.9f }, { 1.7f, 1.7f, 0.9f }, true, false, { 0.f, 0.f, 1.f }, 0.44f },
        // Lift call post: the tilted button panel on top (z 16.3..28.5), not the post.
        { "lift_button.mdl", { -5.0f, -4.8f, 16.3f }, { 5.5f, 4.8f, 28.5f }, false, false, { -0.707f, 0.f, 0.707f }, 18.6f },
        // Microwave: the control strip right of the door on the front (+x)
        // face; the door spans y -14.4..~6.2. 2 u deep into the case.
        { "microwave01.mdl", { 8.4f, 6.5f, -7.6f }, { 10.4f, 14.66f, 7.6f } },
        // Big red button on its desk console (bm_c2a2a bridge_button, bm_c1a3a SiloSwitch, bm_c2a1a, bm_c2a5g; the Use
        // box is the whole console): the round cap (mesh piece x -15..-12, y 0..2.6, z 8.5..10.9) on its bolted ring
        // (x -16.1..-10.9, y -1.6..3.4, z 7..11.5) on the sloped top. Not the square plate at the other end
        // (x 16..20): that was the zone at first, and real slams on the button did nothing (user 2026-12-21).
        // Slammed with a flat hand (on the button, never anywhere on the desk).
        { "desk_console2_wgh.mdl", { -16.1f, -1.6f, 7.f }, { -10.9f, 3.4f, 11.5f }, true, false, { 0.f, 0.657f, 0.754f }, 8.71f },
        // Fire box (bm_c1a3a / c1a3b fire doors): the red knob in the recess (piece x -2..2, y 3..5, z -8..-4; the
        // opening faces +y, glass clips at y 8.5..9.5), reaching 2 u toward the opening for the palm. Active only
        // once the glass pane in front is broken (vr_valves.cpp ModelZone::pane); the glass breaks by a hand / gun
        // smash (vent smash path), which already closes the door through the map's relay.
        { "wgh_firebutton.mdl", { -3.f, 3.f, -9.f }, { 3.f, 7.f, -3.f }, true, false, { 0.f, 1.f, 0.f }, 5.f },
        // More palm-sized buttons (user 2026-12-22: "smash buttons", not the finger). Most sit in a small Use box, whose
        // size says nothing about the button drawn (the HEV cabinet's 14x14x4.5, a 3 u wall button's 16x16x24): the
        // model decides. Boxes = the button's mesh pieces with their ring, ~0.5 u wider.
        // HEV cabinet panel (bm_c1a0a): the middle white knob (suit 2, the one its Use box is around), on its base.
        { "hev_controlpanel.mdl", { 21.9f, -12.4f, 33.7f }, { 27.6f, -7.9f, 37.6f }, true, false, { 0.274f, 0.f, 0.962f }, 42.79f },
        // Desk console with the red emergency stop at the other end (bm_c1a4a, addons), and Blue Shift's desk console.
        { "desk_console3.mdl", { 16.3f, -1.2f, 8.1f }, { 20.4f, 2.5f, 11.6f }, true, false, { 0.f, 0.662f, 0.750f }, 8.36f },
        { "bs_desk_console1.mdl", { -16.1f, -1.6f, 7.f }, { -10.9f, 3.4f, 11.5f }, true, false, { 0.f, 0.657f, 0.754f }, 8.71f },
        // Rocket launch (bm_c2a2c), Gargantua static discharge (bm_c2a1a), laser fire consoles (bm_c2a4g).
        { "oar_launch_console.mdl", { 24.6f, -2.3f, 15.2f }, { 28.7f, 2.3f, 19.9f }, true, false, { -0.834f, 0.f, 0.552f }, -11.69f },
        { "pu_gargkill_console_v2.mdl", { -2.5f, 0.1f, 33.6f }, { 2.5f, 5.1f, 36.7f }, true, false, { 0.f, 0.34f, 0.94f }, 34.53f },
        { "qe_auxconsole.mdl", { -2.5f, 2.2f, 35.6f }, { 2.5f, 6.8f, 39.6f }, true, false, { 0.f, 0.6f, 0.8f }, 33.43f },
        // Surgery button (bm_c2a4f), emergency tesla discharge (bm_c2a4e / c2a4f).
        { "qe_dissection_control.mdl", { -16.3f, -2.2f, 34.4f }, { -11.7f, 2.2f, 38.6f }, true, false, { -0.555f, 0.f, 0.832f }, 39.24f },
        { "qe_teslaconsole.mdl", { -5.f, -17.f, 3.4f }, { 5.f, -7.1f, 7.4f }, true, false, { 0.f, 0.f, 1.f }, 6.86f },
        // The last red buttons that were left to Use (2026-12-23; measured from the .vvd, all $staticprop): the launch
        // platform console's RAISE button (bm_c2a2b), the snark / zapper pen consoles' mushroom button (bm_c2a4e), the
        // laser's TEST FIRE button on the long curved desk (bm_c2a4g).
        { "oar_liftcon.mdl", { 17.3f, -15.f, 7.6f }, { 20.6f, -11.1f, 11.4f }, true, false, { 0.83f, 0.f, 0.559f }, 21.43f },
        { "snark_pen_console.mdl", { 16.f, -5.4f, 39.6f }, { 21.f, -0.6f, 42.2f }, true, false, { 0.f, 0.f, 1.f }, 41.74f },
        { "qe_primeconsole.mdl", { -254.7f, 15.4f, 35.8f }, { -250.f, 19.9f, 39.8f }, true, false, { 0.424f, 0.424f, 0.8f }, -68.8f },
        // Blast Pit's FIRE button in the silo's long console (bm_c1a4b), by finger until 2026-12-28 (user: "clearly a big red
        // smash style button"): the round cap (x +-1.54, y -1.95..0.19, z 8.93..11.79) with its ring, on the sloped front.
        { "silo_console.mdl", { -2.6f, -2.3f, 7.2f }, { 2.7f, 1.6f, 12.8f }, true, false, { 0.f, -0.849f, 0.529f }, 6.72f },
        // Add-ons (2026-12-23). Freight yard console: the round green button at its left end (Blue Shift bs_c3m1b's two
        // cranes); by finger, as bm_c2a2b's blast door on the same console.
        { "consolepanelloadingbay.mdl", { -6.f, -29.7f, 16.4f }, { -2.4f, -25.4f, 19.8f } },
        // Desk console without the red button: its two rows of little lit buttons (Azure Sheep as_c3map04, gate).
        { "desk_console2.mdl", { -2.6f, -1.3f, 6.8f }, { 12.8f, 3.7f, 11.2f }, false, false, {}, 0.f, true },
        // Blue Shift's incident lift (bs_c1m0c): the flat keypad panel (front = -x), 2 u deep.
        { "bs_incident_elevator_console.mdl", { 79.5f, -82.f, -11.f }, { 82.f, -62.f, 10.2f } },
        // Blue Shift's Xen relay (bs_c4m2a): the big round knob on top, as posed once the console is open, and the red
        // button on its front, the one the map lights up: slams on it did nothing (user 2026-12-27, the palm 10 u from
        // the knob every time).
        { "bs_xen_relaysite_controls.mdl", { 19.3f, -2.5f, 18.4f }, { 24.4f, 2.5f, 23.f }, true, false, { 0.f, 0.f, 1.f }, 22.48f },
        { "bs_xen_relaysite_controls.mdl", { 29.f, -2.2f, 14.3f }, { 32.5f, 2.1f, 18.5f }, true, false, { 1.f, 0.f, 0.f }, 32.5f },
        // Storm drain console, HATCH RELEASE (bm_c2a5b, c2a5c; front = -y): the plate with the red button.
        { "st_drain_bottomconsole.mdl", { 15.6f, -3.3f, -1.6f }, { 21.6f, -1.f, 4.4f }, true, false, { 0.f, -1.f, 0.f }, 2.75f },
        // Xen survey box door (Blue Shift), Hazard Course door button.
        { "bs_xen_survey_modbox_door_button.mdl", { 0.f, -3.5f, -3.5f }, { 2.7f, 3.5f, 3.5f }, true, false, { 1.f, 0.f, 0.f }, 2.2f },
        { "fnahc_button.mdl", { -2.4f, -2.4f, 0.f }, { 2.4f, 2.4f, 1.7f }, true },
        // Things that only answered the Use button (2026-12-29's list, done 2027-01-01): any spot on the keys, the screen or
        // the panel, by finger. Keyboard (bm_c1a0a's two lab counters): the key tops.
        { "computer_keyboard01.mdl", { -5.2f, -13.1f, -1.f }, { 5.4f, 13.1f, 2.6f }, false, false, { 0.213f, 0.f, 0.977f }, 1.3f, true, true },
        // Laptop on Xen (bm_c4a2a): the keyboard half.
        { "open_laptop.mdl", { -3.8f, -13.f, 0.f }, { 13.f, 13.f, 2.05f }, false, false, {}, 0.f, true },
        // Wall display at the tram stop (bm_c1a0a; front = +x): its screen, and the keys beside it, both sunk in the frame.
        { "wallunit_display.mdl", { -7.f, -12.f, -6.5f }, { -3.9f, 1.5f, 6.5f }, false, false, {}, 0.f, true },
        { "wallunit_display.mdl", { -6.f, 2.5f, -5.f }, { -1.9f, 9.5f, 3.f }, false, false, {}, 0.f, true },
        // Army radio (bm_c2a4g, c2a5i, c4a2a; no $staticprop, front = +y as posed): its whole front.
        { "army_radio.mdl", { -18.f, 8.5f, 1.f }, { 18.f, 12.4f, 23.3f }, false, false, {}, 0.f, true },
        // Control room desks (bm_c1a0a, c1a1b; front = +x): the sloped panel with the keys, and the steep one behind it.
        { "console02a.mdl", { -4.f, -35.f, 33.f }, { 23.5f, 35.f, 40.5f }, false, false, { 0.154f, 0.f, 0.988f }, 38.9f, true, true },
        { "console02a.mdl", { -14.f, -35.f, 40.f }, { -4.f, 35.f, 52.5f }, false, false, { 0.832f, 0.f, 0.555f }, 19.1f, true, true },
        { "console02b.mdl", { -4.f, -35.f, 33.f }, { 23.5f, 35.f, 40.5f }, false, false, { 0.154f, 0.f, 0.988f }, 38.9f, true, true },
        { "console02b.mdl", { -14.f, -35.f, 40.f }, { -4.f, 35.f, 52.5f }, false, false, { 0.832f, 0.f, 0.555f }, 19.f, true, true },
        { "console02c.mdl", { -4.f, -35.f, 33.f }, { 23.5f, 35.f, 40.5f }, false, false, { 0.154f, 0.f, 0.988f }, 38.9f, true, true },
        { "console02c.mdl", { -14.f, -35.f, 40.f }, { -4.f, 35.f, 52.5f }, false, false, { 0.832f, 0.f, 0.555f }, 18.8f, true, true },
        // Cabinet with the robot arm (bm_c1a0a; front = +y): the slanted keys along its top edge, and the plate with the lock.
        { "surgical_laser.mdl", { -12.5f, 11.5f, 42.7f }, { 6.2f, 16.5f, 47.2f }, false, false, { 0.f, 0.772f, 0.635f }, 40.2f, true, true },
        { "surgical_laser.mdl", { 6.2f, 13.5f, 42.5f }, { 12.6f, 16.6f, 47.f }, false, false, {}, 0.f, true },
        // Dumpster with the scientist in it (bm_c1a1c; front = -y): both halves of the lid (the other one is a prop of its own), knocked on.
        { "dumpster.mdl", { -44.f, -36.f, 46.f }, { 44.f, 20.f, 79.f }, true, false, { 0.f, -0.342f, 0.94f }, 66.6f, false, true, true },
        // Round elevator (bm_c1a0b, bm_c1a1a): the up / down plate on its wall, which is drawn 3 u behind its collision (user
        // 2027-01-02: the hand stopped 7 cm in front of it).
        { "elev01_am.mdl", { 56.5f, 43.5f, 55.f }, { 63.f, 50.f, 67.f }, false, false, { -0.686f, -0.728f, 0.f }, -74.3f, true, true, false, true },
        // Hand dryer's round button, 12 cm across (bm_c1a0a washroom, and as a wall button in Lambda Core); front = +y.
        { "hand_dryer_button.mdl", { -8.9f, 7.6f, -2.8f }, { -3.3f, 9.8f, 2.8f }, true, false, { 0.f, 1.f, 0.f }, 9.61f },
    };
    inline constexpr int kCount = static_cast<int>(sizeof(kModels) / sizeof(kModels[0]));

    // Index into kModels for a model path, or -1. Not guarded: callers
    // reading a game string wrap it in BMVR_TRY.
    inline int Of(const char* path, size_t len)
    {
        for (int i = 0; i < kCount; ++i)
        {
            const size_t n = std::strlen(kModels[i].name);
            for (size_t p = 0; p + n <= len; ++p)
                // The place and the first letter first: a comparison at every letter of every prop's path took 4 ms, once a second.
                if ((p == 0 || path[p - 1] == '/' || path[p - 1] == '\\') && (path[p] | 0x20) == (kModels[i].name[0] | 0x20)
                    && _strnicmp(path + p, kModels[i].name, n) == 0)
                    return i;
        }
        return -1;
    }

    // A model with several buttons has a row for each: Of gives the first, this the next one, or -1.
    inline int Next(int row)
    {
        for (int i = row + 1; i < kCount; ++i)
            if (std::strcmp(kModels[i].name, kModels[row].name) == 0)
                return i;
        return -1;
    }
}
