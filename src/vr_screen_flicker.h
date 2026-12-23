#pragma once

// Computer and TV screens: most of the game's screen materials carry a "Sine" material proxy that swings
// their brightness between 0.85 and 1 with a period of 0.01 s (100 Hz: ceiling TVs, wall units, the menu
// lobby's screens) or 0.05 s (20 Hz: security desks, lab consoles). The proxy samples that sine once per
// frame (client.dll CSineProxy::OnBind, curtime), so a headset cannot show 100 Hz: 90 fps turns it into a
// 10 Hz beat, 98 fps into 2 Hz, 60 and 120 fps into 20 Hz. The eye is most sensitive to flicker near 10 Hz.
// Proxies this fast keep their average brightness and only part of the swing (bmvr::g_ScreenFlicker).
namespace bmvr
{
    // CFloatInput: a constant, or a material variable when var is set.
    struct SineProxyInput
    {
        float value;
        void* var;
        int component;
    };

    // CSineProxy; the signature of Offsets::SineProxyOnBind contains the four input offsets.
    struct SineProxy
    {
        void* vtable;
        void* result;
        int resultComponent;
        SineProxyInput period;     // 0x0C
        SineProxyInput max;        // 0x18
        SineProxyInput min;        // 0x24
        SineProxyInput timeOffset; // 0x30
    };
    static_assert(sizeof(void*) != 4 || sizeof(SineProxy) == 0x3C, "CSineProxy layout");

    // Slower pulses are meant to be seen (generator lamps 0.11 s and up).
    constexpr float kScreenFlickerMaxPeriod = 0.09f;

    // Narrows p's swing to `strength` of itself around the middle. False = leave this proxy alone.
    inline bool SoftenSineProxy(SineProxy& p, float strength)
    {
        if (p.period.var || p.min.var || p.max.var || strength >= 1.f
            || !(p.period.value > 0.f && p.period.value < kScreenFlickerMaxPeriod))
            return false;
        const float middle = (p.max.value + p.min.value) * 0.5f;
        const float half = (p.max.value - p.min.value) * 0.5f * (strength > 0.f ? strength : 0.f);
        p.max.value = middle + half;
        p.min.value = middle - half;
        return true;
    }
}
