#pragma once
// Present interval (vsync), applied to the game's presentation parameters at
// CreateDevice and at every Reset (the game's Options -> Graphics -> VSync
// resets the device). With the headset, xrWaitFrame paces the frames; the
// desktop window's own vsync only added a wait for the monitor on every
// Present, which held the game to the monitor's rate and broke the headset's
// (a player report, 2026-12-02). So [graphics] vsync = -1 (auto, the default)
// turns it off while VR runs and leaves the game's own setting when the game
// runs flat on the monitor, where vsync is what keeps the frame rate sane.

#include "../common/config.h"

#include <d3d9.h>

namespace psyvr
{
    // Writes the interval [graphics] vsync asks for. Returns what it forced
    // ("IMMEDIATE" / "ONE"), or nullptr when the game's own value stays.
    inline const char* vsync_apply(D3DPRESENT_PARAMETERS* pp, bool vr)
    {
        if (!pp)
            return nullptr;
        const int v = config().vsync;
        const bool off = v == 0 || (v < 0 && vr);
        if (off)
        {
            pp->PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
            return "IMMEDIATE";
        }
        if (v == 1)
        {
            pp->PresentationInterval = D3DPRESENT_INTERVAL_ONE;
            return "ONE";
        }
        return nullptr;
    }
}
