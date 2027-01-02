#pragma once
// LOADING during an in-game load: solid letters in the room, a stack of quads from the back of the letters to their front.
// The game stalls for seconds and its last eye pair can only be turned with the head; quads are drawn anew by the runtime
// every frame, so the letters have real depth and stay in place as the head moves (user 2027-01-01).

#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#include "../third_party/openxr/include/openxr/openxr.h"

namespace loading_letters
{
    constexpr uint32_t kSlices = 12, kRows = 4;                // rows: front, then the sides from light to dark
    constexpr uint32_t kTexW = 1024, kRowH = 224;
    constexpr float kWidthM = 1.10f, kHeightM = kWidthM * kRowH / kTexW, kDepthM = 0.07f;
    constexpr float kDistanceM = 2.0f, kBelowEyesM = 0.12f;
    constexpr float kFollowStart = 0.70f, kFollowStop = 0.05f;  // radians: looked away this far, the letters come along
    constexpr uint32_t kColour[kRows] = { 0xFFB432, 0xA8660F, 0x7A4708, 0x4E2C04 };

    // kTexW x kRowH*kRows, 4 bytes per pixel, straight alpha.
    inline bool Paint(std::vector<uint8_t>& out, bool rgba)
    {
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = kTexW;
        bi.bmiHeader.biHeight = -static_cast<LONG>(kRowH);
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP bmp = dc ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
        HFONT font = nullptr;
        bool ok = false;
        if (bmp && bits)
        {
            HGDIOBJ oldBmp = SelectObject(dc, bmp);
            HGDIOBJ oldFont = nullptr;
            const wchar_t* text = L"LOADING";
            SIZE size{};
            for (int px = 200; px >= 60; px -= 4)   // the largest that leaves a margin, whatever font the system has
            {
                if (font)
                {
                    SelectObject(dc, oldFont);
                    DeleteObject(font);
                }
                font = CreateFontW(-px, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                    CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
                if (!font)
                    break;
                oldFont = SelectObject(dc, font);
                SetTextCharacterExtra(dc, px / 12);
                if (GetTextExtentPoint32W(dc, text, 7, &size) && size.cx <= static_cast<LONG>(kTexW) - 24
                    && size.cy <= static_cast<LONG>(kRowH) - 8)
                    break;
            }
            if (font && size.cx > 0)
            {
                std::memset(bits, 0, kTexW * kRowH * 4);
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, RGB(255, 255, 255));
                ExtTextOutW(dc, (static_cast<int>(kTexW) - size.cx) / 2, (static_cast<int>(kRowH) - size.cy) / 2, 0, nullptr, text, 7, nullptr);
                GdiFlush();
                out.resize(kTexW * kRowH * kRows * 4);
                const uint8_t* src = static_cast<const uint8_t*>(bits);
                for (uint32_t row = 0; row < kRows; ++row)
                    for (uint32_t i = 0; i < kTexW * kRowH; ++i)
                    {
                        uint8_t* p = &out[(row * kTexW * kRowH + i) * 4];
                        p[rgba ? 0 : 2] = static_cast<uint8_t>(kColour[row] >> 16);
                        p[1] = static_cast<uint8_t>(kColour[row] >> 8);
                        p[rgba ? 2 : 0] = static_cast<uint8_t>(kColour[row]);
                        p[3] = src[i * 4 + 1];
                        ok = ok || p[3] > 200;
                    }
            }
            if (font)
            {
                SelectObject(dc, oldFont);
                DeleteObject(font);
            }
            SelectObject(dc, oldBmp);
        }
        if (bmp)
            DeleteObject(bmp);
        if (dc)
            DeleteDC(dc);
        return ok;
    }

    // Where they are: upright, ahead of where the head looked when they came, and along once it looks far away from them.
    struct Place
    {
        bool shown = false, following = false;
        float yaw = 0.f;
        XrVector3f at{};

        void Update(const XrVector3f& head, const XrQuaternionf& q, float dt)
        {
            const float fx = -2.f * (q.x * q.z + q.w * q.y), fz = -(1.f - 2.f * (q.x * q.x + q.y * q.y));
            const bool level = fx * fx + fz * fz > 0.04f;   // not straight up or down: no direction there
            const float want = level ? std::atan2(-fx, -fz) : yaw;
            const float diff = std::remainder(want - yaw, 6.2831853f);
            if (!shown)
            {
                shown = true;
                following = false;
                yaw = want;
                at = Ahead(head);
                return;
            }
            following = following ? std::fabs(diff) > kFollowStop : std::fabs(diff) > kFollowStart;
            if (!following)
                return;
            const float k = 1.f - std::exp(-5.f * std::clamp(dt, 0.f, 0.1f));
            yaw += diff * k;
            at = Ahead(head);
        }

        XrVector3f Ahead(const XrVector3f& head) const
        {
            return { head.x - std::sin(yaw) * kDistanceM, head.y - kBelowEyesM, head.z - std::cos(yaw) * kDistanceM };
        }

        // Slice 0 = the back, kSlices-1 = the front; drawn in that order.
        XrPosef Slice(uint32_t i) const
        {
            const float back = kDepthM * static_cast<float>(kSlices - 1 - i) / static_cast<float>(kSlices - 1);
            XrPosef p{};
            p.orientation = { 0.f, std::sin(yaw * 0.5f), 0.f, std::cos(yaw * 0.5f) };
            p.position = { at.x - std::sin(yaw) * back, at.y, at.z - std::cos(yaw) * back };
            return p;
        }

        static uint32_t Row(uint32_t i)
        {
            return i == kSlices - 1 ? 0u : 1u + (kSlices - 2 - i) * (kRows - 1) / (kSlices - 1);
        }
    };
}
