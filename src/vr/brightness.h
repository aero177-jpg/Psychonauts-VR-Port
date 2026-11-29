#pragma once
// The game's Brightness (Options -> Graphics) in the headset ([graphics]
// game_brightness).
//
// The game sets brightness as a gamma ramp, IDirect3DDevice9::SetGammaRamp
// (docs/findings.md 2026-11-27, "Brightness does not reach the headset"). DXVK
// applies a ramp only when it presents to the window, and the eye images go
// to OpenXR before that, so in VR the setting changed nothing. Instead the
// ramp is kept here, not given to DXVK, and applied to the back buffer (both
// eyes) just before the frame is submitted; the desktop window shows the same
// back buffer, so it matches.

#include <d3d9.h>

namespace psyvr
{
    // From the proxy's SetGammaRamp: keeps the ramp. True if it was taken
    // (VR and [graphics] game_brightness on): then it must not also go to
    // the real device, or the desktop window would get it twice.
    bool brightness_take_ramp(const D3DGAMMARAMP* ramp);

    // At Present, after the HUD and before the settings panel and the
    // submit: the ramp over `back_buffer`, unless it is (nearly) the identity.
    void brightness_apply(IDirect3DDevice9* device, IDirect3DSurface9* back_buffer);

    // Before Reset and when the device goes.
    void brightness_release();
}
