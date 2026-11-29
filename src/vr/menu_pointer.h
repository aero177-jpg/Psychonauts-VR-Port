#pragma once
// The menu pointer ([pointer]): a controller points at the game's menu screen
// or at the settings panel, and its trigger clicks.
//
// The game's Options pages are mouse-driven (docs/findings.md 2026-11-27, "The
// pause journal's menus"): a row is chosen when the mouse cursor is over it,
// and the pad cannot reach some of them. So on the game's menu screen the
// pointer moves the game's own cursor (game_psy.cpp feeds it in as mouse
// movement) and the trigger is the left mouse button (game_psy.cpp sends the
// game a button event), so lists pick the row under the cursor, not the pad's
// selection. The game draws its own cursor there, so no dot of ours. On the
// settings panel it is ImGui's mouse.

#include <d3d9.h>

#include "vr_math.h"

namespace psyvr
{
    // At Present, after hud_composite (this frame's menu screen) and before
    // overlay_vr_frame: where the pointer points now.
    void pointer_update();

    // The settings panel as overlay_vr_frame placed it (panel space -> room
    // metres, half size in metres, `pixels` square), or shown = false.
    // Taken by the next pointer_update.
    void pointer_set_panel(bool shown, const Mat4& panel_to_room, float half_w, float half_h,
                           float pixels);

    // The pointer on the settings panel: panel pixels, and the trigger.
    bool pointer_on_panel(float* x, float* y, bool* down);

    // The pointer on the game's menu screen: where the game's cursor should
    // be, in its 640 x 480 menu units. Any thread.
    bool pointer_game_target(float* x, float* y);

    // For the pad (vr_pad.cpp): true while the trigger of `*hand` is the
    // pointer's click on a game menu (the game does not get that trigger).
    bool pointer_owns_trigger(int* hand);

    // The left mouse button the pointer holds on a game menu: a press that
    // began on the menu screen, until the trigger is let go. Any thread.
    bool pointer_mouse_down();

    // Tests (control pipe `pointer`): a scripted hit instead of the
    // controller, on the menu screen (panel = false) or the settings panel,
    // at s, t across and down its visible part (0..1), trigger down or not.
    struct PointerScript
    {
        bool on = false;
        bool panel = false;
        float s = 0.5f, t = 0.5f;
        bool down = false;
    };
    void pointer_set_script(const PointerScript& script);
}
