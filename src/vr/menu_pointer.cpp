#include "menu_pointer.h"
#include "hud.h"
#include "stereo.h"
#include "vr_session.h"
#include "xr_runtime.h"

#include "../common/config.h"
#include "../common/log.h"

#include <windows.h>
#include <cmath>

namespace psyvr
{
    namespace
    {
        // What pointer_update found, read by the overlay, the pad and the
        // game's mouse hook (the game's thread; Present is normally on it,
        // a loading screen's on another).
        struct State
        {
            bool panel_hit = false;
            float panel_x = 0.0f, panel_y = 0.0f;
            bool menu_hit = false;
            float game_x = 0.0f, game_y = 0.0f;
            bool trigger = false;           // the pointing hand's trigger (with hysteresis)
            bool click_latched = false;     // a press that began on the menu, until let go
            int hand = 1;
        };
        SRWLOCK g_lock = SRWLOCK_INIT;
        State g_state;

        // The settings panel, from overlay_vr_frame.
        bool g_panel_shown = false;
        Mat4 g_panel_to_room = Mat4::identity();
        float g_panel_half_w = 0.0f, g_panel_half_h = 0.0f, g_panel_pixels = 0.0f;

        PointerScript g_script;

        float dot3(const float a[3], const float b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

        // The ray (origin o, direction d, room metres) against a panel
        // (panel space -> room, +z away from the viewer): the hit in the
        // panel's own x, y (metres) and how far along the ray. False when it
        // misses the plane, faces away, or the panel is behind.
        bool hit_plane(const float o[3], const float d[3], const Mat4& panel_to_room,
                       float* x, float* y, float* dist)
        {
            const float* ax = panel_to_room.m[0];
            const float* ay = panel_to_room.m[1];
            const float* n = panel_to_room.m[2];
            const float* p = panel_to_room.m[3];
            const float denom = dot3(d, n);
            if (fabsf(denom) < 1e-5f)
                return false;
            const float to[3] = { p[0] - o[0], p[1] - o[1], p[2] - o[2] };
            const float t = dot3(to, n) / denom;
            if (t <= 0.0f)
                return false;
            const float h[3] = { o[0] + d[0] * t - p[0], o[1] + d[1] * t - p[1], o[2] + d[2] * t - p[2] };
            const float lx = sqrtf(dot3(ax, ax)), ly = sqrtf(dot3(ay, ay));
            if (lx < 1e-6f || ly < 1e-6f)
                return false;
            *x = dot3(h, ax) / (lx * lx);
            *y = dot3(h, ay) / (ly * ly);
            *dist = t;
            return true;
        }

        // A point of the menu screen (s, t: 0..1 across and down its visible
        // part) in the game's 640 x 480 menu units. The 2D screen is
        // screen_aspect x 1 with the 640 x 480 layout at full height in its
        // middle (the HUD's Sprite.vsh scale, 2 / 877 x -2 / 480 on a Quest
        // 3); [u0, u1] of it is visible.
        void menu_units(const HudMenuScreen& m, float s, float t, float* gx, float* gy)
        {
            const float u = m.u0 + s * (m.u1 - m.u0);
            const float width = 480.0f * m.screen_aspect;
            *gx = u * width - (width - 640.0f) * 0.5f;
            *gy = t * 480.0f;
        }
    }

    void pointer_set_panel(bool shown, const Mat4& panel_to_room, float half_w, float half_h, float pixels)
    {
        g_panel_shown = shown;
        if (shown)
        {
            g_panel_to_room = panel_to_room;
            g_panel_half_w = half_w;
            g_panel_half_h = half_h;
            g_panel_pixels = pixels;
        }
    }

    void pointer_set_script(const PointerScript& script)
    {
        g_script = script;
        log("pointer: script %s", !script.on ? "off" : script.panel ? "on the settings panel" : "on the menu screen");
    }

    void pointer_update()
    {
        const Config& c = config();
        State s;
        s.hand = c.pointer_hand == 0 ? 0 : 1;
        {
            AcquireSRWLockShared(&g_lock);
            s.trigger = g_state.trigger;
            s.click_latched = g_state.click_latched;
            ReleaseSRWLockShared(&g_lock);
        }
        const bool panel_shown = g_panel_shown;
        g_panel_shown = false;      // the overlay says so again each frame it draws
        HudMenuScreen menu;
        const bool menu_shown = hud_menu_screen(&menu);

        bool have_ray = false;
        float o[3] = {}, d[3] = {};
        bool trigger = false;
        if (g_script.on)
        {
            trigger = g_script.down;
        }
        else if (c.pointer_enabled && stereo_active() && xr_input_active())
        {
            Mat4 aim;
            if (vr_aim_in_room_metres(s.hand, &aim))
            {
                for (int k = 0; k < 3; ++k)
                {
                    o[k] = aim.m[3][k];
                    d[k] = aim.m[2][k];
                }
                have_ray = true;
            }
            const float v = xr_input_trigger(s.hand);
            trigger = s.trigger ? v > 0.4f : v > 0.6f;
        }

        // The settings panel first: while it is open the game has no input.
        if (panel_shown)
        {
            float x = 0, y = 0, dist = 0;
            bool hit = false;
            if (g_script.on && g_script.panel)
            {
                x = (g_script.s * 2.0f - 1.0f) * g_panel_half_w;
                y = (1.0f - g_script.t * 2.0f) * g_panel_half_h;
                hit = true;
            }
            else if (have_ray && hit_plane(o, d, g_panel_to_room, &x, &y, &dist))
                hit = fabsf(x) <= g_panel_half_w && fabsf(y) <= g_panel_half_h;
            if (hit)
            {
                s.panel_hit = true;
                s.panel_x = (x / g_panel_half_w + 1.0f) * 0.5f * g_panel_pixels;
                s.panel_y = (1.0f - y / g_panel_half_h) * 0.5f * g_panel_pixels;
            }
        }
        else if (menu_shown && menu.half_w > 0.0f && menu.half_h > 0.0f)
        {
            float x = 0, y = 0, dist = 0;
            bool hit = false;
            if (g_script.on && !g_script.panel)
            {
                x = (g_script.s * 2.0f - 1.0f) * menu.half_w;
                y = (1.0f - g_script.t * 2.0f) * menu.half_h;
                hit = true;
            }
            else if (have_ray && hit_plane(o, d, menu.screen_to_room, &x, &y, &dist))
                hit = fabsf(x) <= menu.half_w && fabsf(y) <= menu.half_h;
            if (hit)
            {
                s.menu_hit = true;
                menu_units(menu, (x / menu.half_w + 1.0f) * 0.5f, (1.0f - y / menu.half_h) * 0.5f,
                           &s.game_x, &s.game_y);
            }
        }

        // The trigger is the click while the pointer is on the menu screen,
        // and stays it until let go (a press that slid off still releases the
        // button).
        // A press that begins elsewhere never clicks.
        const bool was_down = s.trigger;
        s.trigger = trigger;
        if (!trigger)
            s.click_latched = false;
        else if (!was_down && s.menu_hit)
            s.click_latched = true;

        static bool was_on = false;
        const bool on = s.menu_hit || s.panel_hit;
        if (on != was_on)
        {
            was_on = on;
            static unsigned told = 0;
            if (told++ < 400)
                log("pointer: %s", !on ? "off the menus" : s.panel_hit ? "on the settings panel" : "on the menu screen");
        }

        AcquireSRWLockExclusive(&g_lock);
        g_state = s;
        ReleaseSRWLockExclusive(&g_lock);
    }

    bool pointer_on_panel(float* x, float* y, bool* down)
    {
        AcquireSRWLockShared(&g_lock);
        const State s = g_state;
        ReleaseSRWLockShared(&g_lock);
        if (!s.panel_hit)
            return false;
        *x = s.panel_x;
        *y = s.panel_y;
        *down = s.trigger;
        return true;
    }

    bool pointer_game_target(float* x, float* y)
    {
        AcquireSRWLockShared(&g_lock);
        const State s = g_state;
        ReleaseSRWLockShared(&g_lock);
        if (!s.menu_hit)
            return false;
        *x = s.game_x;
        *y = s.game_y;
        return true;
    }

    bool pointer_owns_trigger(int* hand)
    {
        AcquireSRWLockShared(&g_lock);
        const State s = g_state;
        ReleaseSRWLockShared(&g_lock);
        if (!s.menu_hit && !s.click_latched)
            return false;
        *hand = s.hand;
        return true;
    }

    bool pointer_mouse_down()
    {
        AcquireSRWLockShared(&g_lock);
        const bool down = g_state.trigger && g_state.click_latched;
        ReleaseSRWLockShared(&g_lock);
        return down;
    }
}
