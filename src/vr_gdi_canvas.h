#pragma once
// Text and boxes painted with GDI into a texture (VR panel, toasts, usage hints).
#include <Windows.h>
#include <d3d9.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

namespace bmvr
{
    // GDI canvas: top-down 32-bit DIB.
    struct Canvas
    {
        HDC dc = nullptr;
        HBITMAP bmp = nullptr;
        HGDIOBJ old = nullptr;
        uint32_t* px = nullptr;
        int w = 0, h = 0;
        const char* face = "Arial";   // a font that is missing falls back to a similar one
        Canvas(int width, int height) : w(width), h(height)
        {
            BITMAPINFO bi{};
            bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
            bi.bmiHeader.biWidth = width;
            bi.bmiHeader.biHeight = -height;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            dc = CreateCompatibleDC(nullptr);
            void* bits = nullptr;
            bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
            px = static_cast<uint32_t*>(bits);
            if (dc && bmp)
                old = SelectObject(dc, bmp);
            SetBkMode(dc, TRANSPARENT);
        }
        ~Canvas()
        {
            if (dc && old) SelectObject(dc, old);
            if (bmp) DeleteObject(bmp);
            if (dc) DeleteDC(dc);
        }
        bool ok() const { return dc && bmp && px; }
        void fill(int x0, int y0, int x1, int y1, COLORREF c)
        {
            RECT r{ x0, y0, x1, y1 };
            HBRUSH b = CreateSolidBrush(c);
            FillRect(dc, &r, b);
            DeleteObject(b);
        }
        int textWidth(const char* s, int height, bool bold)
        {
            HFONT f = CreateFontA(-height, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                DEFAULT_PITCH | FF_SWISS, face);
            HGDIOBJ of = SelectObject(dc, f);
            SIZE sz{};
            GetTextExtentPoint32A(dc, s, static_cast<int>(std::strlen(s)), &sz);
            SelectObject(dc, of);
            DeleteObject(f);
            return sz.cx;
        }
        void text(const char* s, int x0, int y0, int x1, int y1, COLORREF c, int height, bool bold, UINT align)
        {
            HFONT f = CreateFontA(-height, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, FALSE, FALSE, FALSE,
                ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                DEFAULT_PITCH | FF_SWISS, face);
            HGDIOBJ of = SelectObject(dc, f);
            SetTextColor(dc, c);
            RECT r{ x0, y0, x1, y1 };
            DrawTextA(dc, s, -1, &r, align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(dc, of);
            DeleteObject(f);
        }
        // GDI leaves alpha undefined; the whole panel gets one opacity.
        void setAlpha(uint8_t a)
        {
            GdiFlush();
            for (int i = 0; i < w * h; ++i)
                px[i] = (px[i] & 0x00FFFFFFu) | (static_cast<uint32_t>(a) << 24);
        }
        // Painted white on black: white on a transparent background, alpha from brightness.
        void whiteOnClear()
        {
            GdiFlush();
            for (int i = 0; i < w * h; ++i)
            {
                const uint32_t p = px[i];
                const uint32_t a = (std::max)({ p & 0xFF, (p >> 8) & 0xFF, (p >> 16) & 0xFF });
                px[i] = (a << 24) | 0x00FFFFFFu;
            }
        }
        // After whiteOnClear: the letters' alpha, blurred over r pixels, as red: the glow round them.
        void glowInRed(int r)
        {
            std::vector<float> a(static_cast<size_t>(w) * h), b(a.size());
            for (size_t i = 0; i < a.size(); ++i)
                a[i] = static_cast<float>(px[i] >> 24);
            auto blur = [r](const std::vector<float>& from, std::vector<float>& to, int n, int lines, int step, int lineStep) {
                for (int l = 0; l < lines; ++l)
                {
                    float sum = 0.f;
                    for (int i = -r; i < n; ++i)
                    {
                        if (i + r < n)
                            sum += from[static_cast<size_t>(l) * lineStep + static_cast<size_t>(i + r) * step];
                        if (i - r - 1 >= 0)
                            sum -= from[static_cast<size_t>(l) * lineStep + static_cast<size_t>(i - r - 1) * step];
                        if (i >= 0)
                            to[static_cast<size_t>(l) * lineStep + static_cast<size_t>(i) * step] = sum / (2 * r + 1);
                    }
                }
            };
            for (int pass = 0; pass < 2; ++pass)
            {
                blur(a, b, w, h, 1, w);
                blur(b, a, h, w, w, 1);
            }
            for (size_t i = 0; i < a.size(); ++i)
                px[i] = (px[i] & 0xFF00FFFFu) | (static_cast<uint32_t>((std::min)(a[i] * 1.6f, 255.f)) << 16);
        }
        void setAlpha(uint8_t a, const RECT& r)
        {
            GdiFlush();
            const int x0 = (std::max)(0, static_cast<int>(r.left)), x1 = (std::min)(w, static_cast<int>(r.right));
            for (int y = (std::max)(0, static_cast<int>(r.top)); y < (std::min)(h, static_cast<int>(r.bottom)); ++y)
                for (int x = x0; x < x1; ++x)
                {
                    uint32_t& p = px[static_cast<size_t>(y) * w + x];
                    p = (p & 0x00FFFFFFu) | (static_cast<uint32_t>(a) << 24);
                }
        }
    };

    // Both textures are created when null.
    inline bool Upload(IDirect3DDevice9* device, const Canvas& c, IDirect3DTexture9*& sys, IDirect3DTexture9*& gpu)
    {
        if (!sys && FAILED(device->CreateTexture(c.w, c.h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &sys, nullptr)))
            return false;
        if (!gpu && FAILED(device->CreateTexture(c.w, c.h, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &gpu, nullptr)))
            return false;
        D3DLOCKED_RECT lr{};
        if (FAILED(sys->LockRect(0, &lr, nullptr, 0)))
            return false;
        for (int y = 0; y < c.h; ++y)
            std::memcpy(static_cast<uint8_t*>(lr.pBits) + static_cast<size_t>(y) * lr.Pitch,
                c.px + static_cast<size_t>(y) * c.w, static_cast<size_t>(c.w) * 4u);
        sys->UnlockRect(0);
        return SUCCEEDED(device->UpdateTexture(sys, gpu));
    }
}
