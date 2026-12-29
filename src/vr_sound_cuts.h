#pragma once

// Short clips cut from Black Mesa's own weapon sounds (VR reload steps).
namespace bmvr::soundcuts
{
    enum Clip
    {
        kGlockMagOut,   // glock reload.wav: magazine out
        kGlockMagIn,    // glock reload.wav: new magazine pushed in
        kGlockSlide,    // glock reload.wav: slide
        kMp5MagOut,
        kMp5MagIn,
        kCrossbowMagOut,
        kCrossbowMagIn,
        kMp5Bolt,       // MP5 reload_long.wav: charging handle pulled back
        kGlockSlideBack,    // glock reload.wav: slide pulled back only
        kGlockSlideForward, // glock reload.wav: slide let go (snaps forward)
        kMp5Slap,       // MP5 reload_long.wav: charging handle slapped home
        kCrossbowDraw,  // crossbow draw_string.wav: handle taken and the string drawn
        kCrossbowCatch, // crossbow draw_string.wav: the string caught at the back
        kClipCount
    };
    // Sample name for PlayUiSound ("bmvr/..."), or fallback when the clip
    // could not be made. Makes the clips on the first call (game thread).
    const char* Sample(Clip clip, const char* fallback);
    // Black Mesa's own version of a sound ("common/..."): Blue Shift ships others under the same names, twice as long
    // (user 2026-12-29: odd noises from the weapon wheel). In Black Mesa itself the name as it is.
    const char* BlackMesaSample(const char* sample);
}
