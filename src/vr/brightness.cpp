#include "brightness.h"
#include "vr_session.h"

#include "../common/config.h"
#include "../common/log.h"

#include <windows.h>
#include <cmath>
#include <cstdlib>

// fxc output of shaders/gamma_ps.hlsl.
#include "shaders/gamma_ps.h"

namespace psyvr
{
    namespace
    {
        D3DGAMMARAMP g_ramp{};
        bool g_have_ramp = false;
        bool g_ramp_dirty = false;      // the ramp texture needs filling
        bool g_identity = true;
        // What the real device was last given: the game's ramp (false = the
        // identity, while the mod applies it itself).
        bool g_device_has_ramp = false;

        IDirect3DDevice9* g_device = nullptr;
        IDirect3DTexture9* g_ramp_tex = nullptr;
        IDirect3DTexture9* g_copy = nullptr;
        IDirect3DSurface9* g_copy_surf = nullptr;
        unsigned g_copy_w = 0, g_copy_h = 0;
        D3DFORMAT g_copy_format = D3DFMT_UNKNOWN;
        IDirect3DPixelShader9* g_ps = nullptr;
        bool g_failed = false;

        bool owns()
        {
            return vr_ready() && config().game_brightness;
        }

        bool is_identity(const D3DGAMMARAMP& r)
        {
            // Within a step and a half of 8-bit colour everywhere: the game's
            // default Brightness gives 0.99, at most 243 / 65535 off the
            // identity, and the pass costs a copy and a draw of the frame.
            for (int i = 0; i < 256; ++i)
            {
                const int want = i * 257;
                if (abs((int)r.red[i] - want) > 384 || abs((int)r.green[i] - want) > 384 ||
                    abs((int)r.blue[i] - want) > 384)
                    return false;
            }
            return true;
        }

        D3DGAMMARAMP identity_ramp()
        {
            D3DGAMMARAMP r{};
            for (int i = 0; i < 256; ++i)
                r.red[i] = r.green[i] = r.blue[i] = (WORD)(i * 257);
            return r;
        }

        void release_targets()
        {
            if (g_copy_surf)
                g_copy_surf->Release();
            if (g_copy)
                g_copy->Release();
            g_copy_surf = nullptr;
            g_copy = nullptr;
            g_copy_w = g_copy_h = 0;
        }

        bool ensure(IDirect3DDevice9* device, const D3DSURFACE_DESC& desc)
        {
            if (device != g_device)
            {
                brightness_release();
                g_device = device;
                g_failed = false;
            }
            if (g_failed)
                return false;
            if (!g_ps && FAILED(device->CreatePixelShader(reinterpret_cast<const DWORD*>(kGammaPs), &g_ps)))
            {
                log("brightness: the gamma pixel shader would not create; the game's brightness stays off "
                    "the headset");
                g_failed = true;
                return false;
            }
            if (!g_ramp_tex)
            {
                if (FAILED(device->CreateTexture(256, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_ramp_tex,
                                                 nullptr)))
                {
                    log("brightness: could not create the ramp texture");
                    g_failed = true;
                    return false;
                }
                g_ramp_dirty = true;
            }
            if (g_ramp_dirty)
            {
                D3DLOCKED_RECT lr{};
                if (SUCCEEDED(g_ramp_tex->LockRect(0, &lr, nullptr, 0)))
                {
                    DWORD* row = static_cast<DWORD*>(lr.pBits);
                    for (int i = 0; i < 256; ++i)
                        row[i] = 0xFF000000u | ((DWORD)(g_ramp.red[i] >> 8) << 16) |
                                 ((DWORD)(g_ramp.green[i] >> 8) << 8) | (DWORD)(g_ramp.blue[i] >> 8);
                    g_ramp_tex->UnlockRect(0);
                    g_ramp_dirty = false;
                }
            }
            if (!g_copy || g_copy_w != desc.Width || g_copy_h != desc.Height || g_copy_format != desc.Format)
            {
                release_targets();
                if (FAILED(device->CreateTexture(desc.Width, desc.Height, 1, D3DUSAGE_RENDERTARGET, desc.Format,
                                                 D3DPOOL_DEFAULT, &g_copy, nullptr)) ||
                    !g_copy || FAILED(g_copy->GetSurfaceLevel(0, &g_copy_surf)))
                {
                    log("brightness: could not create the %ux%u copy of the back buffer", desc.Width, desc.Height);
                    release_targets();
                    g_failed = true;
                    return false;
                }
                g_copy_w = desc.Width;
                g_copy_h = desc.Height;
                g_copy_format = desc.Format;
            }
            return true;
        }

        struct Vertex
        {
            float x, y, z, rhw;
            float u, v;
        };
    }

    bool brightness_take_ramp(const D3DGAMMARAMP* ramp)
    {
        if (!ramp)
            return false;
        g_ramp = *ramp;
        g_have_ramp = true;
        g_ramp_dirty = true;
        const bool was_identity = g_identity;
        g_identity = is_identity(g_ramp);
        // The game's ramp is pow(i / 255, 1 / b): b back from the middle.
        const float mid = g_ramp.green[128] / 65535.0f;
        const float b = mid > 0.0f && mid < 1.0f ? logf(128.0f / 255.0f) / logf(mid) : 1.0f;
        static unsigned told = 0;
        if (told++ < 20 || was_identity != g_identity)
            log("brightness: the game set its gamma ramp (brightness %.2f%s)%s", b,
                g_identity ? ", the identity" : "",
                owns() ? "; applied to the eye images" : "; passed to the window as before");
        const bool take = owns();
        g_device_has_ramp = !take;
        return take;
    }

    void brightness_apply(IDirect3DDevice9* device, IDirect3DSurface9* back_buffer)
    {
        if (!device || !back_buffer || !g_have_ramp)
            return;
        // [graphics] game_brightness changed live: the real device gets the
        // ramp back (off: the window only, as before), or the identity (on).
        const bool take = owns();
        if (take == g_device_has_ramp)
        {
            g_device_has_ramp = !take;
            const D3DGAMMARAMP r = take ? identity_ramp() : g_ramp;
            device->SetGammaRamp(0, D3DSGR_NO_CALIBRATION, &r);
            log("brightness: [graphics] game_brightness %s: the ramp %s", take ? "on" : "off",
                take ? "goes to the eye images" : "goes to the window only");
        }
        if (!take || g_identity)
            return;

        D3DSURFACE_DESC desc{};
        if (FAILED(back_buffer->GetDesc(&desc)) || !desc.Width || !desc.Height || !ensure(device, desc))
            return;
        // The frame as it is, to read from (resolved if multisampled).
        if (FAILED(device->StretchRect(back_buffer, nullptr, g_copy_surf, nullptr, D3DTEXF_NONE)))
            return;

        IDirect3DStateBlock9* saved = nullptr;
        if (FAILED(device->CreateStateBlock(D3DSBT_ALL, &saved)) || !saved)
            return;
        IDirect3DSurface9* saved_rt = nullptr;
        IDirect3DSurface9* saved_ds = nullptr;
        device->GetRenderTarget(0, &saved_rt);
        device->GetDepthStencilSurface(&saved_ds);

        device->SetRenderTarget(0, back_buffer);
        device->SetDepthStencilSurface(nullptr);
        D3DVIEWPORT9 vp{ 0, 0, desc.Width, desc.Height, 0.0f, 1.0f };
        device->SetViewport(&vp);
        device->SetVertexShader(nullptr);
        device->SetPixelShader(g_ps);
        device->SetFVF(D3DFVF_XYZRHW | D3DFVF_TEX1);
        device->SetTexture(0, g_copy);
        device->SetTexture(1, g_ramp_tex);
        for (DWORD s = 2; s < 8; ++s)
            device->SetTexture(s, nullptr);
        for (DWORD s = 0; s < 2; ++s)
        {
            device->SetSamplerState(s, D3DSAMP_MINFILTER, s == 0 ? D3DTEXF_POINT : D3DTEXF_LINEAR);
            device->SetSamplerState(s, D3DSAMP_MAGFILTER, s == 0 ? D3DTEXF_POINT : D3DTEXF_LINEAR);
            device->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
            device->SetSamplerState(s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
            device->SetSamplerState(s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
            device->SetSamplerState(s, D3DSAMP_SRGBTEXTURE, FALSE);
        }
        device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
        device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
        device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        device->SetRenderState(D3DRS_FOGENABLE, FALSE);
        device->SetRenderState(D3DRS_COLORWRITEENABLE, 0x7);
        device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);

        // One quad over both eyes, texel centres on pixel centres.
        const float w = (float)desc.Width, h = (float)desc.Height;
        const Vertex v[4] = {
            { -0.5f, -0.5f, 0.0f, 1.0f, 0.0f, 0.0f },
            { w - 0.5f, -0.5f, 0.0f, 1.0f, 1.0f, 0.0f },
            { -0.5f, h - 0.5f, 0.0f, 1.0f, 0.0f, 1.0f },
            { w - 0.5f, h - 0.5f, 0.0f, 1.0f, 1.0f, 1.0f },
        };
        // (hud_draw_panel draws here without a scene of its own; one may be open.)
        const bool began = SUCCEEDED(device->BeginScene());
        device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, v, sizeof(Vertex));
        if (began)
            device->EndScene();

        saved->Apply();
        saved->Release();
        device->SetRenderTarget(0, saved_rt);
        device->SetDepthStencilSurface(saved_ds);
        if (saved_rt)
            saved_rt->Release();
        if (saved_ds)
            saved_ds->Release();

        static bool told = false;
        if (!told)
        {
            told = true;
            log("brightness: the game's gamma ramp applied to the %ux%u eye images", desc.Width, desc.Height);
        }
    }

    void brightness_release()
    {
        release_targets();
        if (g_ramp_tex)
            g_ramp_tex->Release();
        g_ramp_tex = nullptr;
        if (g_ps)
            g_ps->Release();
        g_ps = nullptr;
        g_device = nullptr;
        g_ramp_dirty = true;
    }
}
