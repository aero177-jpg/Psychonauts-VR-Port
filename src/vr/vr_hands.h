#pragma once
// Ghost hands ([body] show_hands = 2): the mod's own hand model (the WebXR
// generic hand, hand_model.h, from the Underworld mod) at each controller in
// the views other than first person in Raz's body, translucent and rim-lit,
// with the fingers following the controller (finger_input.h: the index with
// the trigger, the others with the grip, the thumb with its touch sensor).
//
// Drawn at Present into the side-by-side back buffer, once per eye, before
// the HUD: posed in each eye's space (vr_hand_to_eye) and seen through that
// eye's projection with the game's own depth terms (stereo_main_projection),
// against the depth buffer still bound from the scene, so the world in front
// hides them. Real size: a metre of hand model is a metre in the room at
// the current scale (god mode's too). Fixed function; every device state
// touched is put back.

#include <d3d9.h>

namespace psyvr
{
    // At Present, before the HUD composite (proxy_swapchain.cpp). `device`:
    // the real device; `back`: the back buffer.
    void vr_hands_draw(IDirect3DDevice9* device, IDirect3DSurface9* back);
    // Before Reset and when the device goes: drops the depth surface held.
    void vr_hands_release();
}
