#include "stereo.h"
#include "psy_stereo_math.h"
#include "psy_shader_scan.h"
#include "psy_theatre.h"
#include "vr_session.h"

#include "../common/config.h"
#include "../common/log.h"
#include "../proxy/game_psy.h"

#include <windows.h>

// fxc output (shaders/water_ps.hlsl) and the game's originals.
#include "shaders/water_ps.h"
#include "shaders/cheapwater_ps.h"
#include "shaders/water_ps_game.h"

#include <cmath>
#include <cstring>
#include <unordered_map>

// Same-frame side-by-side stereo for Psychonauts (docs/shaders.md).
//
// The back buffer holds both eyes side by side; the game draws over all of it
// and each per-eye draw gets its half through the viewport.
//
// Classification per draw, from what the vertex shader reads (scanned from
// its bytecode when created; the game's shaders are hand-written assembly
// with no constant table):
//   * reads c6 (the WVP every 3D shader ends with):
//       - orthographic WVP: 2D (HUD, menus, full-screen images)
//       - perspective: drawn per eye with WVP * M_eye, where
//         M_eye = P_game^-1 * (game view -> eye view) * P_eye.
//         P_game is recovered from the WVP itself (psy_stereo_math.h).
//       - particle billboards (also read c10 and c14: clip-space corner
//         offsets) get c10/c14 multiplied by M_eye too.
//   * no c6 (Sprite.vsh: screen position from c10/c11), or no vertex shader:
//     2D, or a screen-space pass when a scene copy is bound.
// Targets of any other shape (shadow maps, reflections, small effects) are
// drawn as the game drew them.

namespace psyvr
{
    namespace
    {
        unsigned g_back_w = 0, g_back_h = 0;

        // Per vertex shader: what it reads (psy_shader_scan.h).
        SRWLOCK g_shader_lock = SRWLOCK_INIT;
        std::unordered_map<const void*, PsyShaderInfo> g_shader_info;
        PsyShaderInfo g_vs;
        bool g_have_vs = false;
        const void* g_vs_ptr = nullptr;

        PsyShaderInfo scan_shader(const DWORD* code)
        {
            static_assert(sizeof(DWORD) == sizeof(uint32_t), "token size");
            return psy_scan_shader(reinterpret_cast<const uint32_t*>(code));
        }
        // The game's c6..c9 and c0..c63 as last uploaded.
        float g_wvp[4][4] = {};
        float g_c[64][4] = {};

        bool g_rt_stereo = false;
        unsigned g_rt_w = 0, g_rt_h = 0;

        IDirect3DSurface9* g_rt_ptr = nullptr;
        // The texture g_rt_ptr belongs to (null = not a texture's level: the
        // back buffer or a plain render target). Only compared, never used.
        const void* g_rt_texture = nullptr;
        // The texture on stage 0 (only compared).
        const void* g_tex0_ptr = nullptr;
        // The last planned draw was the Sprite.vsh triangle over the whole
        // target (set in plan_game_draw).
        bool g_fullscreen_sprite = false;
        bool g_blend = false;

        // Fading objects ([graphics] fast_fades; docs/findings.md
        // 2026-11-16). The game draws a thing that is fading in or out (by
        // distance and size on screen, the entity fade at 0x43E4B0) through
        // a back-buffer-sized target of its own: a full-screen Sprite.vsh
        // triangle clears it to (0, 0, 0, 0) (c2 = 0, no texture, no blend),
        // the object is drawn into it opaque, and a full-screen triangle
        // lays the target over the back buffer with the fade in c2.w (src
        // alpha / inverse src alpha). Outside the object the target is 0, so
        // the composite changes nothing there, but each one is two passes
        // over the whole headset frame: 43 such objects in `gpc` cost ~13 ms
        // a frame at Quest size on a GTX 1070. The clear becomes a Clear
        // (plan 6), the object is also marked in a stencil bit of the back
        // buffer's depth-stencil (plan 7) and the composite is drawn only
        // there (plan 8): the same picture, paid for the object's pixels.
        IDirect3DSurface9* g_fade_rt = nullptr;     // the cleared target; null = none open
        const void* g_fade_tex = nullptr;           // its texture
        bool g_fade_ok = false;                     // every draw into it was marked
        unsigned g_fade_marked = 0;                 // draws marked since the clear
        unsigned g_fade_count = 0;                  // composites shortened, for the log
        // Where the objects drawn since the clear are on the back buffer
        // (pixels, both eyes), from their vertex boxes; g_fade_rect_all =
        // one could not be placed (the composite then covers everything).
        // The stencil keeps the picture exact; the scissor only stops the
        // composite paying for the whole frame (~0.1 ms each at Quest size).
        float g_fade_rect[4] = {};
        bool g_fade_rect_any = false, g_fade_rect_all = false;
        // Set for the composite's stereo_before_single_draw.
        bool g_fade_scissor = false;
        RECT g_fade_scissor_rect{};
        // The last draw's vertex box (stereo_note_vertex_box) for the fade.
        bool g_vbox_ok = false;
        float g_vbox[6] = {};
        // The stereo targets drawn into so far this frame. A skipped
        // full-screen pass ([debug] skip_fullscreen_passes) that would have
        // been the first, opaque, draw into one is not skipped: it is what
        // replaces last frame's image (the item and pause menus draw the
        // frozen scene that way), and without it the eyes kept every frame.
        IDirect3DSurface9* g_drawn_targets[8] = {};
        unsigned g_drawn_count = 0;
        bool first_draw_into_target()
        {
            for (unsigned i = 0; i < g_drawn_count; ++i)
                if (g_drawn_targets[i] == g_rt_ptr)
                    return false;
            if (g_drawn_count < 8)
                g_drawn_targets[g_drawn_count++] = g_rt_ptr;
            return true;
        }
        D3DVIEWPORT9 g_vp{ 0, 0, 0, 0, 0.0f, 1.0f };
        unsigned g_scene_copy_stages = 0;

        // LLLL's underwater warp (docs/findings.md 2026-12-08). The level
        // draws its bubble's surfaces into a full-size layer of their own
        // (per eye, against a depth pre-pass), then a screen pass warps a
        // 640 x 480 copy of the frame into a half-size target with a map on
        // stage 0 and the copy on stage 1, laid back over the frame. With the
        // camera inside the bubble the map is that layer, so the warp shows
        // only on the bubble. Outside it the game first fills the layer with
        // a plain ripple texture (a full-screen draw, blend off) and gives
        // the warp that texture as its map, so it covers the whole frame,
        // one flat picture across both eyes, stuck to the face. In VR that
        // warp is drawn per eye (plan 1, each eye's half of its target),
        // each from a copy of that eye's half of the back buffer put into
        // the game's 640 x 480 copy just before (stereo_begin_eye), so each
        // eye gets its own frame and the whole map; its composite (its
        // target over the back buffer) is drawn at kWarpOpacity (plan 10,
        // blend factor instead of its alpha). Inside the bubble nothing
        // changes. (Drawing it with the layer as its map instead blurred the
        // whole view.) g_warp_out: the warp's target this frame.
        const float kWarpOpacity = 0.5f;
        // reduce_underwater_effects: inside the bubble the composite's alpha
        // times kWarpInsideAlpha; outside it at kWarpReducedOpacity (fainter
        // ripple lines). A flat map instead of the ripple (no lines) made
        // the warp flicker with camera movement and pulse, drawn once or per
        // eye (user 2026-12-08): the shader uses its map for more than the
        // offset.
        const float kWarpInsideAlpha = 0.75f;
        const float kWarpReducedOpacity = 0.25f;
        // Outside the bubble the composite's colour (c2, the game's blue
        // (0.1, 0.5, 0.8)) times this, for a bluer tint.
        const float kWarpTint[3] = { 0.6f, 0.8f, 1.0f };
        // Diagnostics: the frames the warp was drawn inside / outside the
        // bubble, and how often that changed, logged every 5 s while it runs.
        int g_warp_last_mode = -1;
        unsigned g_warp_mode_flips = 0, g_warp_mode_frames[2] = {};
        ULONGLONG g_warp_mode_since = 0;
        void warp_mode_note(int mode)
        {
            if (g_warp_last_mode >= 0 && mode != g_warp_last_mode)
                ++g_warp_mode_flips;
            g_warp_last_mode = mode;
            ++g_warp_mode_frames[mode];
            const ULONGLONG now = GetTickCount64();
            if (!g_warp_mode_since)
                g_warp_mode_since = now;
            if (now - g_warp_mode_since >= 5000)
            {
                if (g_warp_mode_flips)
                    log("stereo: underwater warp: %u frames inside the bubble, %u outside, %u changes in %.1f s",
                        g_warp_mode_frames[0], g_warp_mode_frames[1], g_warp_mode_flips,
                        (now - g_warp_mode_since) / 1000.0);
                g_warp_mode_flips = 0;
                g_warp_mode_frames[0] = g_warp_mode_frames[1] = 0;
                g_warp_mode_since = now;
            }
        }
        const void* g_warp_out = nullptr;
        float warp_opacity()
        {
            return config().reduce_underwater ? kWarpReducedOpacity : kWarpOpacity;
        }
        DWORD g_warp_copy_stage = 0;    // the stage with the 640 x 480 copy
        bool g_warp_eye = false;        // this draw: the warp, per eye
        bool g_warp_blend = false;      // this draw: its composite
        bool g_warp_blend_set = false;
        bool g_warp_inside = false;     // g_warp_out: the warp on the bubble (camera inside it)
        bool g_warp_half_alpha = false; // this draw: the composite inside, at half its alpha
        DWORD g_warp_rs[3] = {};        // SRCBLEND, DESTBLEND, BLENDFACTOR as the game had them
        // Any render-target texture bound (any size): a 2D draw sampling one
        // is a screen effect (glow, distortion), not HUD art.
        unsigned g_rt_tex_stages = 0;
        bool g_tex0_is_target = false;

        // The projection's x/y scales from the last clean estimate.
        PsyProjection g_proj;
        bool g_have_scales = false;

        // This draw, per eye.
        Mat4 g_eye_m[2];
        Mat4 g_eye_view_from_game[2];
        Mat4 g_eye_proj[2];
        Mat4 g_eye_vm[2];               // game view -> eye clip (g_eye_m without the inverse)
        float g_draw_sx = 1.0f, g_draw_sy = 1.0f;
        float g_depth_kept[4][2];
        unsigned g_depth_used = 0;

        enum Kind { KindMono, KindCamera, KindScreen, Kind2D, KindReticle, KindTint, KindTintOff, KindPicture, KindPower };
        Kind g_kind = KindMono;
        bool g_patched_wvp = false;
        uint64_t g_patched_bb = 0;      // billboard registers holding an eye's values
        // A loading screen's 2D backdrop (KindPicture from 2D art): the
        // factor its x is scaled by in each eye (c10.x, c11.x), so the eye
        // shows the middle of the game's 2D screen at the theatre's shape,
        // as the 3D is. 0 = not one.
        float g_backdrop_x = 0.0f;

        unsigned g_counts[9] = {};
        unsigned g_frame_index = 0;
        bool g_frame_scene = false, g_last_frame_scene = false;
        bool g_announced = false;

        Mat4 g_main_eye_proj[2];
        Mat4 g_main_view_to_eye[2];     // game view -> eye view, as the main pass drew
        unsigned g_main_frame = ~0u;

        // The lock-on reticle ([hud] lock_reticle; docs/findings.md
        // 2026-11-15): a 2D draw with a 64 x 128 DXT5 texture on stage 0,
        // Sprite-style shader (screen position = v0 * c10 + c11, v0 in the
        // game's 640 x 480 2D units). While locked on it is drawn in each
        // eye at the target instead of on the HUD screen: c10 / c11 per eye
        // put the sprite's centre on the target's position in that eye, at
        // the HUD's angular scale.
        unsigned g_tex0_w = 0, g_tex0_h = 0;
        D3DFORMAT g_tex0_fmt = D3DFMT_UNKNOWN;
        bool g_box_ok = false;
        float g_box[4] = {};
        bool g_reticle_eye_ok[2] = {};
        float g_reticle_c[2][2][4] = {};    // [eye][c10, c11]
        bool g_reticle_was_on = false;
        bool g_reticle_this_frame = false;

        bool reticle_candidate()
        {
            return config().hud_lock_reticle && g_rt_stereo && g_rt_w == g_back_w && g_have_vs &&
                   !g_vs.reads_wvp && g_vs.reads_c10 && g_tex0_w == 64 && g_tex0_h == 128 &&
                   g_tex0_fmt == (D3DFORMAT)MAKEFOURCC('D', 'X', 'T', '5') &&
                   g_main_frame == g_frame_index;
        }

        // For a reticle draw whose vertex box was read: the target, and each
        // eye's c10 / c11. False = not locked on (the draw stays as it was).
        bool plan_reticle()
        {
            float pos[3], view[4][4];
            if (!g_box_ok || !game_lock_target(pos, view))
                return false;
            g_reticle_this_frame = true;
            const float h = config().hud_lock_reticle_height * config().world_scale;
            const float w[4] = { pos[0], pos[1] + h, pos[2], 1.0f };
            float v[4];
            for (int c = 0; c < 4; ++c)
                v[c] = w[0] * view[0][c] + w[1] * view[1][c] + w[2] * view[2][c] + w[3] * view[3][c];
            // The camera's view (+0x50) is right-handed (looks down -z: the
            // game builds its projection with D3DXMatrixPerspectiveFovRH);
            // the eye matrices here look down +z.
            v[2] = -v[2];
            const float centre_x = 0.5f * (g_box[0] + g_box[2]);
            const float centre_y = 0.5f * (g_box[1] + g_box[3]);
            // The HUD screen shows the middle 640 units of the 2D across
            // [hud] width_degrees: the same angle per unit here.
            const float unit = tanf(config().hud_width_degrees / 640.0f * 0.01745329f) *
                               config().hud_lock_reticle_scale;
            for (int eye = 0; eye < 2; ++eye)
            {
                const Mat4& to_eye = g_main_view_to_eye[eye];
                const Mat4& proj = g_main_eye_proj[eye];
                float e[4], clip[4];
                for (int c = 0; c < 4; ++c)
                    e[c] = v[0] * to_eye.m[0][c] + v[1] * to_eye.m[1][c] + v[2] * to_eye.m[2][c] +
                           v[3] * to_eye.m[3][c];
                for (int c = 0; c < 4; ++c)
                    clip[c] = e[0] * proj.m[0][c] + e[1] * proj.m[1][c] + e[2] * proj.m[2][c] +
                              e[3] * proj.m[3][c];
                g_reticle_eye_ok[eye] = clip[3] > 1e-3f;
                // Behind the eye: moved far off screen (the draw still runs).
                const float nx = g_reticle_eye_ok[eye] ? clip[0] / clip[3] : 100.0f;
                const float ny = g_reticle_eye_ok[eye] ? clip[1] / clip[3] : 100.0f;
                const float kx = fabsf(proj.m[0][0]) * unit;
                const float ky = fabsf(proj.m[1][1]) * unit;
                float* c10 = g_reticle_c[eye][0];
                float* c11 = g_reticle_c[eye][1];
                // 2D y runs down the screen, clip y up.
                c10[0] = kx;
                c10[1] = -ky;
                c10[2] = g_c[10][2];
                c10[3] = g_c[10][3];
                c11[0] = nx - centre_x * kx;
                c11[1] = ny + centre_y * ky;
                c11[2] = g_c[11][2];
                c11[3] = g_c[11][3];
            }
            if (!g_reticle_was_on)
            {
                g_reticle_was_on = true;
                static unsigned told = 0;
                if (told++ < 10)
                    log("stereo: lock-on reticle in 3D: target %.0f %.0f %.0f, sprite centre %.1f %.1f, "
                        "eyes %d %d",
                        pos[0], pos[1], pos[2], centre_x, centre_y, g_reticle_eye_ok[0] ? 1 : 0,
                        g_reticle_eye_ok[1] ? 1 : 0);
            }
            return true;
        }

        // Full-screen tints (docs/findings.md 2026-11-16): Sprite.vsh quads
        // over exactly the game's 2D screen with a tiny texture on stage 0,
        // coloured by the vertex colours: fades to black (1 x 1 L8, 20..40
        // frames at an area change or a load) and colour flashes (the ground
        // pound's orange: 32 x 32 DXT1, about 20 frames). On the HUD screen
        // they were a floating panel; [hud] screen_fades / screen_flashes
        // send them over the whole view or leave them out. HUD art is never
        // that small and full-screen; the 512 x 512 overlay drawn after a
        // load (bigger than the screen, pulsing) stays on the HUD.
        enum Tint { TintNone, TintFade, TintFlash };
        bool g_tint_box_ok = false;

        // A tint's texture is a small one stretched over the screen: 1 x 1
        // for fades, 32 x 32 DXT1 (FXTextures/orangeblock) for the ground
        // pound's flash. Texture packs enlarge those (Shibanauts HD makes
        // orangeblock 256 x 256, and 507 of the game's textures of 64 x 64
        // or less larger), so with [graphics] texture_pack_compat compressed
        // ones count up to 256. The 512 x 512 A8R8G8B8 overlay after a save
        // load stays out either way (docs/findings.md).
        bool tint_texture_small()
        {
            const bool dxt = g_tex0_fmt == D3DFMT_DXT1 || g_tex0_fmt == D3DFMT_DXT2 || g_tex0_fmt == D3DFMT_DXT3 ||
                             g_tex0_fmt == D3DFMT_DXT4 || g_tex0_fmt == D3DFMT_DXT5;
            const unsigned limit = dxt && config().texture_pack_compat ? 256u : 64u;
            return g_tex0_w >= 1 && g_tex0_w <= limit && g_tex0_h >= 1 && g_tex0_h <= limit;
        }

        bool tint_candidate()
        {
            const Config& c = config();
            return (c.hud_screen_fades != 0 || c.hud_screen_flashes != 0) && g_rt_stereo && g_rt_w == g_back_w &&
                   g_rt_tex_stages == 0 && !g_tex0_is_target && hud_enabled() && g_have_vs && !g_vs.reads_wvp &&
                   g_vs.reads_c10 && tint_texture_small() &&
                   !(fabsf(g_c[10][0]) >= 1.99f && fabsf(g_c[10][1]) >= 1.99f);
        }

        // This draw (its vertex box read): a tint, and which.
        Tint classify_tint()
        {
            if (!g_tint_box_ok || !tint_candidate())
                return TintNone;
            // Screen position = v0 * c10 + c11 (NDC).
            float lo[2], hi[2];
            for (int k = 0; k < 2; ++k)
            {
                const float a = g_box[k] * g_c[10][k] + g_c[11][k];
                const float b = g_box[k + 2] * g_c[10][k] + g_c[11][k];
                lo[k] = a < b ? a : b;
                hi[k] = a < b ? b : a;
            }
            if (lo[0] > -0.98f || lo[1] > -0.98f || hi[0] < 0.98f || hi[1] < 0.98f)
                return TintNone;
            return g_tex0_w == 1 && g_tex0_h == 1 ? TintFade : TintFlash;
        }

        // [hud] power_slots (hud.h): the power slots, the button slots at the
        // bottom right (docs/findings.md 2026-11-30). A gameplay 2D draw of
        // HUD art (Sprite.vsh: screen = v0 * c10 + c11) whose vertex box lies
        // inside their corner (hud.h: fixed units, kPowerSlotsX0 .. + W, H up from the 2D
        // screen's bottom right) goes to their own texture (plan 9), with
        // c10 / c11 set so the corner fills it. A larger box that only
        // overlaps the corner (a dialogue box) stays on the HUD screen. Only
        // after a camera draw this frame: menus have no scene, and their
        // buttons there are not the slots.
        bool g_power_box_ok = false;
        float g_power_c[2][4] = {};     // c10, c11 for the power slots' texture

        bool power_candidate()
        {
            return config().hud_power_slots != 0 && g_frame_scene && g_rt_stereo && g_rt_w == g_back_w &&
                   g_rt_tex_stages == 0 && !g_tex0_is_target && hud_enabled() && g_have_vs && !g_vs.reads_wvp &&
                   g_vs.reads_c10 && fabsf(g_c[10][0]) > 1e-6f && fabsf(g_c[10][1]) > 1e-6f &&
                   !(fabsf(g_c[10][0]) >= 1.99f && fabsf(g_c[10][1]) >= 1.99f);
        }

        bool plan_power()
        {
            if (!g_power_box_ok || !power_candidate())
                return false;
            // The corner (hud.h): fixed 2D units across, from the 2D screen's
            // bottom edge (NDC y = -1) up.
            const float x0 = kPowerSlotsX0, right = kPowerSlotsX0 + kPowerSlotsUnitsW;
            const float bottom = (-1.0f - g_c[11][1]) / g_c[10][1];
            const float y0 = bottom - kPowerSlotsUnitsH;
            const float screen_right = (1.0f - g_c[11][0]) / g_c[10][0];
            // Its centre in the corner and no bigger than it: the power icon
            // is one draw of four quads (icon, glow, cool-down) whose box
            // reaches a little past the corner; what lies outside is cut
            // off on the hand's panel. A dialogue box or a full-screen draw
            // is bigger, so it stays.
            const float cx = 0.5f * (g_box[0] + g_box[2]), cy = 0.5f * (g_box[1] + g_box[3]);
            const bool overlaps = g_box[2] > x0 && g_box[3] > y0;
            const bool inside = cx >= x0 && cx <= right && cy >= y0 && cy <= bottom &&
                                g_box[2] - g_box[0] <= kPowerSlotsUnitsW && g_box[3] - g_box[1] <= kPowerSlotsUnitsH;
            // The log: not the full-screen draws (a 1 x 1 tint every frame
            // used up the lines before a power icon appeared).
            const bool screen_sized = g_box[2] - g_box[0] > 0.5f * (screen_right - (-1.0f - g_c[11][0]) / g_c[10][0]);
            // Each distinct draw near the corner once (texture size and box
            // to a unit; at most 64), so something that appears later (a
            // power's icon) is logged too.
            if (overlaps && !screen_sized)
            {
                const unsigned sig = (g_tex0_w * 131u + g_tex0_h) * 2654435761u ^ (unsigned)(int)g_box[0] * 40503u ^
                                     (unsigned)(int)g_box[1] * 9973u ^ (unsigned)(int)g_box[2] * 7919u ^
                                     (unsigned)(int)g_box[3] * 104729u ^ (inside ? 1u : 0u);
                static unsigned seen[64] = {};
                static unsigned seen_n = 0;
                bool new_sig = seen_n < 64;
                for (unsigned k = 0; k < seen_n && new_sig; ++k)
                    new_sig = seen[k] != sig;
                if (new_sig)
                {
                    seen[seen_n++] = sig;
                    log("stereo: power slots: 2D draw box x %.1f .. %.1f, y %.1f .. %.1f (%ux%u texture), corner "
                        "x %.1f .. %.1f, y %.1f .. %.1f: %s",
                        g_box[0], g_box[2], g_box[1], g_box[3], g_tex0_w, g_tex0_h, x0, right, y0, bottom,
                        inside ? "to the hand" : "overlaps only, stays on the HUD");
                }
            }
            if (!inside)
                return false;
            float* c10 = g_power_c[0];
            float* c11 = g_power_c[1];
            c10[0] = 2.0f / (right - x0);
            c11[0] = -1.0f - x0 * c10[0];
            c10[1] = -2.0f / (bottom - y0);
            c11[1] = 1.0f - y0 * c10[1];
            c10[2] = g_c[10][2];
            c10[3] = g_c[10][3];
            c11[2] = g_c[11][2];
            c11[3] = g_c[11][3];
            return true;
        }

        // Per draw: work out the projection and each eye's matrix.
        bool plan_camera()
        {
            PsyProjection p;
            bool clean = false;
            if (!psy_projection_from_regs(g_wvp, &p, &clean))
                return false;
            if (clean)
            {
                if (!g_have_scales || fabsf(p.sy - g_proj.sy) > 1e-3f * g_proj.sy ||
                    fabsf(p.sx - g_proj.sx) > 1e-3f * g_proj.sx)
                {
                    static unsigned told = 0;
                    if (told++ < 8)
                        log("stereo: game projection %.1f x %.1f deg (sx %.4f sy %.4f), near %.3f far %.1f",
                            2.0f * atanf(1.0f / p.sx) * 57.29578f, 2.0f * atanf(1.0f / p.sy) * 57.29578f,
                            p.sx, p.sy, p.near_z, p.far_z);
                }
                g_proj = p;
                g_have_scales = true;
            }
            else if (g_have_scales)
            {
                p.sx = g_proj.sx;
                p.sy = g_proj.sy;
            }
            psy_share_depth_terms(&p, g_depth_kept, 4, &g_depth_used);
            g_draw_sx = p.sx;
            g_draw_sy = p.sy;
            // A sky: drawn round the camera (the model's origin is the camera:
            // no translation in WVP; near 0.1, no far plane). Its eyes get the
            // head's rotation only, no eye offset or head movement, so it is at
            // infinity instead of a dome a few metres away.
            const bool sky = fabsf(g_wvp[3][3]) < 1e-3f && fabsf(g_wvp[0][3]) < 1e-3f && fabsf(g_wvp[1][3]) < 1e-3f;
            const Mat4 p_inv = psy_projection_inverse(p);
            // Start menu near limit: a layer nearer the (zoomed) eyes than the
            // limit gets its eyes moved back, so it is not passed through.
            float forward = 0.0f, near_limit = 0.0f;
            vr_view_forward(&forward, &near_limit);
            const float shift = sky ? 0.0f : psy_near_limit_shift(forward, near_limit, g_wvp[3][3]);
            // Theatre (psy_theatre.h): the game camera's own view, the eyes
            // only moved apart, the game's own vertical field of view at the
            // screen's shape. No head: hud.cpp puts the pictures on a screen
            // in the room.
            TheatreEyes theatre{};
            const bool in_theatre = game_theatre_eyes(&theatre);
            if (in_theatre && theatre.style == kTheatreWindow)
            {
                // Window: the real eyes about the game camera (the anchor),
                // the world warped about it to fit the game's shot to the
                // window, the headset's own lens (hud.cpp cuts the window out).
                const Mat4 warp = theatre_fit_warp(theatre.fit_s);
                for (int eye = 0; eye < 2; ++eye)
                {
                    Mat4 view_to_eye;
                    if (!invert(theatre.eye_to_view[eye], &view_to_eye))
                        return false;
                    view_to_eye = warp * view_to_eye;
                    if (sky)
                        view_to_eye.m[3][0] = view_to_eye.m[3][1] = view_to_eye.m[3][2] = 0.0f;
                    g_eye_view_from_game[eye] = view_to_eye;
                    g_eye_proj[eye] = vr_eye_projection(eye, p.near_z, p.near_z * 1000.0f);
                    g_eye_proj[eye].m[2][2] = p.q;
                    g_eye_proj[eye].m[3][2] = p.q32;
                    g_eye_vm[eye] = view_to_eye * g_eye_proj[eye];
                    g_eye_m[eye] = p_inv * view_to_eye * g_eye_proj[eye];
                }
                return true;
            }
            if (in_theatre)
            {
                for (int eye = 0; eye < 2; ++eye)
                {
                    Mat4 view_to_eye = translation(sky ? 0.0f : -theatre.x_units[eye], 0.0f, 0.0f);
                    g_eye_view_from_game[eye] = view_to_eye;
                    g_eye_proj[eye] = theatre_projection(p.sy, theatre.aspect, theatre.ndc_shift[eye], p.q, p.q32);
                    g_eye_vm[eye] = view_to_eye * g_eye_proj[eye];
                    g_eye_m[eye] = p_inv * view_to_eye * g_eye_proj[eye];
                }
                return true;
            }
            Mat4 sky_turn;
            const bool sky_turned = sky && game_sky_correction(&sky_turn);
            for (int eye = 0; eye < 2; ++eye)
            {
                Mat4 eye_to_view, view_to_eye;
                if (!vr_eye_to_game_view(eye, &eye_to_view))
                    return false;
                eye_to_view.m[3][2] += shift;
                if (!invert(eye_to_view, &view_to_eye))
                    return false;
                if (sky)
                {
                    // [vr] sky_lock: the sky turned to its held heading
                    // first (game_psy.cpp sky_frame), in game view space.
                    if (sky_turned)
                        view_to_eye = sky_turn * view_to_eye;
                    view_to_eye.m[3][0] = view_to_eye.m[3][1] = view_to_eye.m[3][2] = 0.0f;
                }
                g_eye_view_from_game[eye] = view_to_eye;
                // The eye's field of view with the game's own depth terms, so
                // depth (and the depth buffer) matches the game's exactly.
                g_eye_proj[eye] = vr_eye_projection(eye, p.near_z, p.near_z * 1000.0f);
                g_eye_proj[eye].m[2][2] = p.q;
                g_eye_proj[eye].m[3][2] = p.q32;
                g_eye_vm[eye] = view_to_eye * g_eye_proj[eye];
                g_eye_m[eye] = p_inv * view_to_eye * g_eye_proj[eye];
            }
            return true;
        }

        void row_times(const float in[4], const Mat4& m, float out[4])
        {
            for (int c = 0; c < 4; ++c)
                out[c] = in[0] * m.m[0][c] + in[1] * m.m[1][c] + in[2] * m.m[2][c] + in[3] * m.m[3][c];
        }
    }

    void stereo_set_layout(unsigned back_width, unsigned back_height)
    {
        g_back_w = back_width;
        g_back_h = back_height;
    }

    bool stereo_active()
    {
        return g_back_w != 0 && g_back_h != 0;
    }

    void stereo_new_frame()
    {
        ++g_frame_index;
        g_last_frame_scene = g_frame_scene;
        g_frame_scene = false;
        g_drawn_count = 0;
        g_fade_rt = nullptr;
        g_warp_out = nullptr;
        if (!g_reticle_this_frame && g_reticle_was_on)
        {
            g_reticle_was_on = false;
            static unsigned told = 0;
            if (told++ < 10)
                log("stereo: lock-on reticle in 3D: off");
        }
        g_reticle_this_frame = false;
    }

    bool stereo_last_frame_had_scene()
    {
        return g_last_frame_scene;
    }

    bool stereo_main_projection(float out[3])
    {
        if (!g_have_scales || !out)
            return false;
        out[0] = g_proj.near_z;
        out[1] = g_proj.q;
        out[2] = g_proj.q32;
        return true;
    }

    void stereo_note_constants(UINT start, const float* data, UINT count)
    {
        if (!data)
            return;
        for (UINT i = 0; i < count; ++i)
        {
            const UINT reg = start + i;
            const float* v = data + i * 4;
            if (reg >= 6 && reg <= 9)
                memcpy(g_wvp[reg - 6], v, sizeof(float) * 4);
            if (reg < 64)
                memcpy(g_c[reg], v, sizeof(float) * 4);
        }
    }

    void stereo_note_render_target(IDirect3DSurface9* rt0)
    {
        D3DSURFACE_DESC d{};
        g_rt_stereo = false;
        if (rt0 && SUCCEEDED(rt0->GetDesc(&d)))
        {
            g_rt_stereo = stereo_active() && d.Width >= 2 && d.Width <= g_back_w &&
                          (unsigned long long)d.Width * g_back_h ==
                              (unsigned long long)d.Height * g_back_w;
            g_rt_w = d.Width;
            g_rt_h = d.Height;
            g_rt_ptr = rt0;
            g_rt_texture = nullptr;
            IDirect3DTexture9* tex = nullptr;
            if (SUCCEEDED(rt0->GetContainer(__uuidof(IDirect3DTexture9), reinterpret_cast<void**>(&tex))) && tex)
            {
                g_rt_texture = tex;
                tex->Release();
            }
            g_vp = { 0, 0, d.Width, d.Height, 0.0f, 1.0f };
        }
    }

    void stereo_note_viewport(const D3DVIEWPORT9& vp)
    {
        g_vp = vp;
    }

    void stereo_note_alpha_blend(bool enabled)
    {
        g_blend = enabled;
    }

    void stereo_note_vertex_shader_created(IDirect3DVertexShader9* shader, const DWORD* bytecode, bool patched)
    {
        if (!shader)
            return;
        // `bytecode` is the game's; the only patch is psy_patch_screen_coords.
        PsyShaderInfo info = scan_shader(bytecode);
        if (patched)
            info.reads_game_wvp = true;
        AcquireSRWLockExclusive(&g_shader_lock);
        g_shader_info[shader] = info;
        ReleaseSRWLockExclusive(&g_shader_lock);
    }

    namespace
    {
        DWORD g_bytecode[16384];
    }

    void stereo_note_vertex_shader(IDirect3DVertexShader9* shader)
    {
        g_have_vs = shader != nullptr;
        g_vs_ptr = shader;
        g_vs = PsyShaderInfo{};
        if (!shader)
            return;
        AcquireSRWLockShared(&g_shader_lock);
        const auto it = g_shader_info.find(shader);
        const bool known = it != g_shader_info.end();
        if (known)
            g_vs = it->second;
        ReleaseSRWLockShared(&g_shader_lock);
        if (!known)
        {
            UINT size = 0;
            if (SUCCEEDED(shader->GetFunction(nullptr, &size)) && size && size <= sizeof(g_bytecode) &&
                SUCCEEDED(shader->GetFunction(g_bytecode, &size)))
            {
                stereo_note_vertex_shader_created(shader, g_bytecode, false);
                g_vs = scan_shader(g_bytecode);
            }
        }
    }

    void stereo_note_texture(DWORD stage, IDirect3DBaseTexture9* texture)
    {
        if (stage >= 16)
            return;
        bool scene_copy = false, is_rt = false;
        if (stage == 0)
        {
            g_tex0_w = g_tex0_h = 0;
            g_tex0_fmt = D3DFMT_UNKNOWN;
            g_tex0_ptr = texture;
        }
        if (texture && texture->GetType() == D3DRTYPE_TEXTURE)
        {
            D3DSURFACE_DESC d{};
            const bool have = SUCCEEDED(static_cast<IDirect3DTexture9*>(texture)->GetLevelDesc(0, &d));
            if (have && stage == 0)
            {
                g_tex0_w = d.Width;
                g_tex0_h = d.Height;
                g_tex0_fmt = d.Format;
            }
            is_rt = have && (d.Usage & D3DUSAGE_RENDERTARGET) != 0;
            if (is_rt)
                scene_copy = g_back_w != 0 && d.Width >= 2 && d.Width <= g_back_w &&
                             (unsigned long long)d.Width * g_back_h ==
                                 (unsigned long long)d.Height * g_back_w;
        }
        if (scene_copy)
            g_scene_copy_stages |= 1u << stage;
        else
            g_scene_copy_stages &= ~(1u << stage);
        g_tex0_is_target = g_scene_copy_stages != 0;
        if (is_rt)
            g_rt_tex_stages |= 1u << stage;
        else
            g_rt_tex_stages &= ~(1u << stage);
    }

    const char* stereo_last_draw_kind()
    {
        switch (g_kind)
        {
        case KindCamera: return g_vs.billboard ? "billboard, per eye" : "camera, per eye";
        case KindScreen: return "screen-space, once across both eyes";
        case Kind2D:     return hud_enabled() ? "2D, to the virtual screen" : "2D, copied into each eye";
        case KindReticle: return "lock-on reticle, per eye at the target";
        case KindTint:   return "full-screen tint, over the whole view";
        case KindTintOff: return "full-screen tint, left out";
        case KindPicture: return "full-screen picture, per eye";
        case KindPower:  return "power slots, to the hand's panel";
        default:         return "mono target";
        }
    }

    namespace
    {
        // Clairvoyance's picture of Raz (docs/findings.md 2026-12-02): seen
        // through another character's eyes he is a flat, lit quad standing
        // where he is, turned to the camera about the vertical (its x axis is
        // the camera's right, its origin on the camera's axis, no scale). At
        // the game's size it looks huge in the headset, so its model axes are
        // scaled by [vr] clairvoyance_raz_scale about the middle of its bottom
        // edge (from its vertex box), and he still stands on the ground.
        bool g_card_want = false;       // this draw looks like it (before plan)
        bool g_card_draw = false;       // planned as a camera draw: scale it
        bool g_card_box_ok = false;
        float g_card_box[6] = {};       // model space: min x, min y, max x, max y, min z, max z

        bool card_candidate()
        {
            if (!g_rt_stereo || !g_have_vs || !g_vs.reads_wvp || config().clairvoyance_raz_scale >= 0.999f)
                return false;
            const float* x = g_c[6];    // view x row (times the projection's sx)
            const float* y = g_c[7];
            const float* z = g_c[9];    // view z row
            if (!(z[3] > 1.0f) || !(x[0] > 1e-3f))
                return false;
            // Model x = view x only; model y and z with no view x; origin on
            // the camera's axis; model y, z unit length in view y / z.
            if (fabsf(y[0]) > 1e-3f || fabsf(z[0]) > 1e-3f || fabsf(x[1]) > 1e-3f * x[0] ||
                fabsf(x[2]) > 1e-3f * x[0] || fabsf(x[3]) > 0.5f * x[0] ||
                fabsf(z[1] * z[1] + z[2] * z[2] - 1.0f) > 0.01f)
                return false;
            return game_clairvoyance_active();
        }

        // Scale the model axes of `v` (model -> game view, row vectors) about
        // the pivot.
        void card_scale(Mat4* v)
        {
            const float s = config().clairvoyance_raz_scale;
            float p[3] = {};
            if (g_card_box_ok)
            {
                p[0] = 0.5f * (g_card_box[0] + g_card_box[2]);
                p[1] = g_card_box[1];
                p[2] = 0.5f * (g_card_box[4] + g_card_box[5]);
            }
            for (int c = 0; c < 3; ++c)
            {
                v->m[3][c] += (1.0f - s) * (p[0] * v->m[0][c] + p[1] * v->m[1][c] + p[2] * v->m[2][c]);
                v->m[0][c] *= s;
                v->m[1][c] *= s;
                v->m[2][c] *= s;
            }
        }
    }

    bool stereo_wants_vertex_box()
    {
        g_box_ok = false;
        g_tint_box_ok = false;
        g_vbox_ok = false;
        g_power_box_ok = false;
        g_card_box_ok = false;
        g_card_want = card_candidate();
        const bool fade = g_fade_rt && g_rt_ptr == g_fade_rt;
        return reticle_candidate() || tint_candidate() || fade || power_candidate() || g_card_want;
    }

    void stereo_note_vertex_box(const float* box)
    {
        g_box_ok = box != nullptr;
        g_tint_box_ok = box != nullptr;
        g_vbox_ok = box != nullptr;
        g_power_box_ok = box != nullptr;
        g_card_box_ok = box != nullptr;
        if (box)
        {
            memcpy(g_box, box, sizeof(g_box));
            memcpy(g_vbox, box, sizeof(g_vbox));
            memcpy(g_card_box, box, sizeof(g_card_box));
        }
    }
    // Water's reflection coordinates through the game camera
    // (psy_patch_screen_coords): the reflection texture is rendered once,
    // through it.
    bool stereo_patch_vertex_shader(const DWORD* in, DWORD* out, size_t capacity, size_t* out_len)
    {
        static_assert(sizeof(DWORD) == sizeof(uint32_t), "token size");
        const bool ok = psy_patch_screen_coords(reinterpret_cast<const uint32_t*>(in),
                                                reinterpret_cast<uint32_t*>(out), capacity, out_len);
        if (ok)
        {
            static unsigned told = 0;
            if (told++ < 4)
                log("stereo: water shader patched: reflection looked up through the game camera (c%u..c%u)",
                    kPsyGameWvpReg, kPsyGameWvpReg + 3);
        }
        return ok;
    }

    // The game's Water.fpo / CheapWater.fpo -> shaders/water_ps.hlsl, which
    // read the game camera's clip position from oT4 (psy_patch_screen_coords)
    // and divide it per pixel.
    bool stereo_patch_pixel_shader(const DWORD* in, DWORD* out, size_t capacity, size_t* out_len)
    {
        if (!in)
            return false;
        auto same = [in](const uint32_t* game, size_t n) {
            for (size_t i = 0; i < n; ++i)
                if (in[i] != game[i])
                    return false;
            return true;
        };
        const BYTE* code = nullptr;
        size_t bytes = 0;
        const char* name = nullptr;
        if (same(kGameWaterPs, sizeof(kGameWaterPs) / 4))
        {
            code = kWaterPs;
            bytes = sizeof(kWaterPs);
            name = "Water";
        }
        else if (same(kGameCheapWaterPs, sizeof(kGameCheapWaterPs) / 4))
        {
            code = kCheapWaterPs;
            bytes = sizeof(kCheapWaterPs);
            name = "CheapWater";
        }
        if (!code || bytes % 4 || bytes / 4 > capacity)
            return false;
        memcpy(out, code, bytes);
        *out_len = bytes / 4;
        log("stereo: %s pixel shader replaced: reflection divided per pixel", name);
        return true;
    }

    namespace
    {
        // A patched shader's c56..c59: the game's WVP, as it set c6..c9.
        void set_game_wvp(IDirect3DDevice9* device)
        {
            if (!g_have_vs || !g_vs.reads_game_wvp)
                return;
            float regs[4][4];
            memcpy(regs, g_wvp, sizeof(regs));
            device->SetVertexShaderConstantF(kPsyGameWvpReg, &regs[0][0], 4);
            // The replacement pixel shaders' texbem matrices (stages 1..3)
            // in c28..c30: BUMPENVMAT00, 01, 10, 11.
            float bem[3][4] = {};
            for (DWORD s = 1; s <= 3; ++s)
                for (DWORD k = 0; k < 4; ++k)
                {
                    DWORD v = 0;
                    if (SUCCEEDED(device->GetTextureStageState(s, (D3DTEXTURESTAGESTATETYPE)(D3DTSS_BUMPENVMAT00 + k), &v)))
                        memcpy(&bem[s - 1][k], &v, 4);
                }
            device->SetPixelShaderConstantF(28, &bem[0][0], 3);
        }
    }

    void stereo_before_single_draw(IDirect3DDevice9* device)
    {
        set_game_wvp(device);
        // The underwater warp's composite (plan 10): at kWarpOpacity.
        // stereo_end puts the game's blend back.
        if (g_warp_blend)
        {
            g_warp_blend = false;
            device->GetRenderState(D3DRS_SRCBLEND, &g_warp_rs[0]);
            device->GetRenderState(D3DRS_DESTBLEND, &g_warp_rs[1]);
            device->GetRenderState(D3DRS_BLENDFACTOR, &g_warp_rs[2]);
            const DWORD k = (DWORD)(warp_opacity() * 255.0f + 0.5f);
            device->SetRenderState(D3DRS_BLENDFACTOR, D3DCOLOR_ARGB(k, k, k, k));
            device->SetRenderState(D3DRS_SRCBLEND, D3DBLEND_BLENDFACTOR);
            device->SetRenderState(D3DRS_DESTBLEND, D3DBLEND_INVBLENDFACTOR);
            g_warp_blend_set = true;
            const float c2[4] = { g_c[2][0] * kWarpTint[0], g_c[2][1] * kWarpTint[1], g_c[2][2] * kWarpTint[2],
                                  g_c[2][3] };
            device->SetVertexShaderConstantF(2, c2, 1);
            g_patched_bb |= 1ull << 2;
        }
        // Its composite inside the bubble with reduce_underwater_effects
        // (plan 10): half the alpha of its colour (c2.w); stereo_end puts
        // the game's c2 back.
        if (g_warp_half_alpha)
        {
            g_warp_half_alpha = false;
            float c2[4] = { g_c[2][0], g_c[2][1], g_c[2][2], g_c[2][3] * kWarpInsideAlpha };
            device->SetVertexShaderConstantF(2, c2, 1);
            g_patched_bb |= 1ull << 2;
        }
        // The power slots (plan 9): their corner over the whole of their
        // texture. stereo_end puts the game's c10 / c11 back.
        if (g_kind == KindPower)
        {
            device->SetVertexShaderConstantF(10, &g_power_c[0][0], 2);
            g_patched_bb |= (1ull << 10) | (1ull << 11);
        }
        // A fading object's composite (plan 8): only over where the object
        // is. The shim puts the game's scissor state back after the draw.
        if (g_fade_scissor)
        {
            g_fade_scissor = false;
            device->SetScissorRect(&g_fade_scissor_rect);
            device->SetRenderState(D3DRS_SCISSORTESTENABLE, TRUE);
        }
    }

    namespace
    {
        int plan_game_draw();

        // Adds where the camera draw just planned lands on the back buffer
        // (both eyes, through each eye's WVP as stereo_begin_eye sets it) to
        // g_fade_rect. False = it cannot be placed: no vertex box, or a corner
        // at or behind the eye.
        bool fade_rect_add()
        {
            if (!g_vbox_ok || g_kind != KindCamera)
                return false;
            const Mat4 view = psy_view_from_wvp(g_wvp, g_draw_sx, g_draw_sy);
            const float half = (float)(g_rt_w / 2);
            for (int eye = 0; eye < 2; ++eye)
            {
                float r[4][4];
                psy_regs_from_wvp(view * g_eye_vm[eye], r);
                const float vx = (float)(g_vp.X / 2) + (float)eye * half, vw = (float)(g_vp.Width / 2);
                const float vy = (float)g_vp.Y, vh = (float)g_vp.Height;
                for (int c = 0; c < 8; ++c)
                {
                    const float p[4] = { g_vbox[(c & 1) ? 2 : 0], g_vbox[(c & 2) ? 3 : 1], g_vbox[(c & 4) ? 5 : 4], 1.0f };
                    float clip[4];
                    for (int i = 0; i < 4; ++i)
                        clip[i] = r[i][0] * p[0] + r[i][1] * p[1] + r[i][2] * p[2] + r[i][3] * p[3];
                    if (!(clip[3] > 1e-3f))
                        return false;
                    const float x = vx + (clip[0] / clip[3] * 0.5f + 0.5f) * vw;
                    const float y = vy + (0.5f - clip[1] / clip[3] * 0.5f) * vh;
                    if (!g_fade_rect_any)
                    {
                        g_fade_rect[0] = g_fade_rect[2] = x;
                        g_fade_rect[1] = g_fade_rect[3] = y;
                        g_fade_rect_any = true;
                    }
                    g_fade_rect[0] = x < g_fade_rect[0] ? x : g_fade_rect[0];
                    g_fade_rect[1] = y < g_fade_rect[1] ? y : g_fade_rect[1];
                    g_fade_rect[2] = x > g_fade_rect[2] ? x : g_fade_rect[2];
                    g_fade_rect[3] = y > g_fade_rect[3] ? y : g_fade_rect[3];
                }
            }
            return true;
        }

        // A fading object's cycle (see g_fade_rt), on top of the plan the
        // draw would get anyway.
        int plan_fade(int plan)
        {
            if (!config().fast_fades || config().debug_skip_fullscreen)
            {
                g_fade_rt = nullptr;
                return plan;
            }
            // The clear: a full-screen opaque Sprite.vsh triangle of
            // colour 0, no texture, into a back-buffer-sized texture target.
            if (plan == 0 && g_fullscreen_sprite && g_rt_texture && !g_blend && g_rt_tex_stages == 0 &&
                g_rt_w == g_back_w && g_rt_h == g_back_h && g_c[2][0] == 0.0f && g_c[2][1] == 0.0f &&
                g_c[2][2] == 0.0f && g_c[2][3] == 0.0f)
            {
                g_fade_rt = g_rt_ptr;
                g_fade_tex = g_rt_texture;
                g_fade_ok = true;
                g_fade_marked = 0;
                g_fade_rect_any = g_fade_rect_all = false;
                return 6;
            }
            if (!g_fade_rt)
                return plan;
            if (g_rt_ptr == g_fade_rt)
            {
                // The object (once per eye). Anything else drawn into the
                // target cannot be marked: the composite is then drawn whole.
                if (plan == 1)
                {
                    ++g_fade_marked;
                    if (!fade_rect_add())
                        g_fade_rect_all = true;
                    return 7;
                }
                g_fade_ok = false;
                return plan;
            }
            // The composite: the target laid over the back buffer.
            if (plan == 0 && g_fullscreen_sprite && g_blend && !g_rt_texture && g_tex0_ptr == g_fade_tex)
            {
                const bool ok = g_fade_ok;
                const unsigned marked = g_fade_marked;
                g_fade_rt = nullptr;
                if (!ok)
                    return plan;
                if (marked == 0)
                    return 3;       // nothing drawn: the target is all 0
                if (g_fade_count++ == 0)
                    log("stereo: a fading object drawn only where it is (its target cleared, the "
                        "composite limited by stencil; [graphics] fast_fades)");
                // A margin for the half-pixel offset and rounding; whole
                // back buffer at most.
                g_fade_scissor = g_fade_rect_any && !g_fade_rect_all;
                if (g_fade_scissor)
                {
                    const float m = 4.0f;
                    const float l = g_fade_rect[0] - m, t = g_fade_rect[1] - m;
                    const float rr = g_fade_rect[2] + m, b = g_fade_rect[3] + m;
                    g_fade_scissor_rect.left = l < 0.0f ? 0 : (LONG)l;
                    g_fade_scissor_rect.top = t < 0.0f ? 0 : (LONG)t;
                    g_fade_scissor_rect.right = rr > (float)g_back_w ? (LONG)g_back_w : (LONG)rr + 1;
                    g_fade_scissor_rect.bottom = b > (float)g_back_h ? (LONG)g_back_h : (LONG)b + 1;
                    if (g_fade_scissor_rect.right <= g_fade_scissor_rect.left ||
                        g_fade_scissor_rect.bottom <= g_fade_scissor_rect.top)
                        return 3;   // off screen: nothing to lay over
                }
                return 8;
            }
            return plan;
        }
    }

    int stereo_plan_draw()
    {
        g_fullscreen_sprite = false;
        g_backdrop_x = 0.0f;
        const int plan = plan_fade(plan_game_draw());
        g_card_draw = g_card_want && g_kind == KindCamera;
        g_card_want = false;
        if (g_card_draw)
        {
            static unsigned told = 0;
            if (told++ < 4)
            {
                if (g_card_box_ok)
                    log("stereo: clairvoyance's picture of Raz (%ux%u texture, %.0f x %.0f units, bottom %.0f): "
                        "scaled %.2f about its bottom edge",
                        g_tex0_w, g_tex0_h, g_card_box[2] - g_card_box[0], g_card_box[3] - g_card_box[1],
                        g_card_box[1], config().clairvoyance_raz_scale);
                else
                    log("stereo: clairvoyance's picture of Raz (%ux%u texture, no vertex box): scaled %.2f about "
                        "its origin",
                        g_tex0_w, g_tex0_h, config().clairvoyance_raz_scale);
            }
        }
        return plan;
    }

    namespace
    {
    // A loading screen's 2D backdrop drawn into each eye (kind P), laid out
    // for a 2D screen of shape `shape` (width / height): the factor its x is
    // scaled by about the middle. In the theatre's screen style the eye is
    // shown at the theatre's shape (as the 3D is drawn), so the eye shows the
    // middle of that screen at the theatre's shape; 1 otherwise.
    float picture_x_scale(float shape)
    {
        TheatreEyes theatre{};
        if (shape > 0.1f && game_theatre_eyes(&theatre) && theatre.style == kTheatreScreen && theatre.aspect > 0.1f)
            return shape / theatre.aspect;
        return 1.0f;
    }

    // LLLL's underwater warp outside the bubble (g_warp_out above): 3 = the
    // warp with a plain map, left out; 0 = anything else.
    int plan_underwater_warp()
    {
        if (!g_rt_stereo || !g_rt_texture || !g_tex0_ptr || config().debug_skip_fullscreen)
            return 0;
        // The warp: into a half-size target, with a render target that is
        // not scene-shaped (the 640 x 480 copy of the frame, stage 2; stage 1
        // still holds a blur target) on a later stage, and its map on stage
        // 0.
        const unsigned copies = g_rt_tex_stages & ~g_scene_copy_stages & 0xEu;
        if (g_rt_w * 2 != g_back_w || g_rt_h * 2 != g_back_h || !copies)
            return 0;
        const bool reduce = config().reduce_underwater;
        // Inside the bubble: the map is the bubble's layer (a full-size
        // render target). Drawn as the game does; with
        // reduce_underwater_effects its composite at half its alpha.
        if ((g_scene_copy_stages & 1u) && g_tex0_w == g_back_w && g_tex0_h == g_back_h)
        {
            warp_mode_note(0);
            if (!reduce)
                return 0;
            g_warp_out = g_rt_texture;
            g_warp_inside = true;
            static unsigned told = 0;
            if (told++ < 2)
                log("stereo: underwater warp on the bubble (camera inside it): laid over at %.0f %% of its alpha "
                    "(reduce_underwater_effects)",
                    kWarpInsideAlpha * 100.0f);
            return 0;
        }
        // Outside it: a plain square texture (not a render target) as the
        // map, over the whole frame.
        if ((g_rt_tex_stages & 1u) || g_tex0_w < 256 || g_tex0_w != g_tex0_h)
            return 0;
        g_warp_out = g_rt_texture;
        g_warp_inside = false;
        warp_mode_note(1);
        g_kind = KindScreen;
        g_warp_copy_stage = 1;
        while (!(copies & (1u << g_warp_copy_stage)))
            ++g_warp_copy_stage;
        g_warp_eye = true;
        static unsigned told[2] = {};
        if (told[reduce ? 1 : 0]++ < 2)
            log("stereo: underwater warp over the whole frame (%ux%u map, camera outside the bubble): drawn per "
                "eye from each eye's own copy (stage %lu), laid over at %.0f %%%s",
                g_tex0_w, g_tex0_h, g_warp_copy_stage, warp_opacity() * 100.0f,
                reduce ? " (reduce_underwater_effects)" : "");
        return 1;
    }

    // The warp's composite: its target over the back buffer.
    bool underwater_warp_composite()
    {
        return g_warp_out && g_tex0_ptr == g_warp_out && !g_rt_texture && g_rt_w == g_back_w && g_rt_h == g_back_h;
    }

    int plan_game_draw()
    {
        if (const int warp = plan_underwater_warp())
            return warp;
        if (underwater_warp_composite())
        {
            g_warp_out = nullptr;
            g_kind = KindScreen;
            // Inside: kWarpInsideAlpha of the alpha it draws with (c2.w,
            // Sprite.vsh's colour; stereo_end puts it back). Outside: at
            // kWarpOpacity.
            if (g_warp_inside)
                g_warp_half_alpha = true;
            else
                g_warp_blend = true;
            return 10;
        }
        if (!g_rt_stereo)
            g_kind = KindMono;
        else if (g_have_vs && g_vs.reads_wvp)
        {
            if (psy_is_orthographic(g_wvp))
                g_kind = g_tex0_is_target ? KindScreen : Kind2D;
            else if (plan_camera())
            {
                g_kind = KindCamera;
            }
            else
            {
                g_kind = KindScreen;
                static unsigned told = 0;
                if (told++ < 6)
                    log("stereo: perspective WVP rejected (vs %p): c6 [%g %g %g %g] c7 [%g %g %g %g] c8 [%g %g %g %g] c9 [%g %g %g %g]",
                        g_vs_ptr, g_wvp[0][0], g_wvp[0][1], g_wvp[0][2], g_wvp[0][3], g_wvp[1][0], g_wvp[1][1],
                        g_wvp[1][2], g_wvp[1][3], g_wvp[2][0], g_wvp[2][1], g_wvp[2][2], g_wvp[2][3], g_wvp[3][0],
                        g_wvp[3][1], g_wvp[3][2], g_wvp[3][3]);
            }
        }
        else
            g_kind = g_tex0_is_target ? KindScreen : Kind2D;

        // Only the full-size target carries the HUD; 2D on smaller
        // scene-shaped targets is an intermediate image.
        // Except menu art drawn from a small render target of its own while
        // the game is paused: Oleander's photo viewer rolls its photos as
        // Sprite.vsh quads sampling 128 x 128 blurred copies (draw log
        // roll_hold1, docs/findings.md 2026-12-08). As screen-space they were
        // spread over the whole side-by-side buffer, huge in front of the
        // eyes; on the HUD screen they roll inside the viewer's frame. The
        // pause notebook's map page is drawn the same way: the page (tabs,
        // banner, map, marker) into a 1024 x 1024 target, then that target
        // as one quad (draw log map_page, draw 576). Square targets only:
        // the glow passes' 1280 x 960 composite is not menu art.
        const bool menu_art_from_target =
            g_kind == Kind2D && g_rt_tex_stages != 0 && g_rt_w == g_back_w && g_rt_h == g_back_h && g_have_vs &&
            !g_vs.reads_wvp && g_vs.reads_c10 && fabsf(g_c[10][0]) > 1e-6f && fabsf(g_c[10][1]) > 1e-6f &&
            !(fabsf(g_c[10][0]) >= 1.99f && fabsf(g_c[10][1]) >= 1.99f) && g_tex0_w > 0 &&
            g_tex0_w == g_tex0_h && g_tex0_w <= 1024 && game_paused_popup();
        if (g_kind == Kind2D && (g_rt_w != g_back_w || g_rt_tex_stages != 0) && !menu_art_from_target)
            g_kind = KindScreen;
        // The lock-on reticle while locked on: per eye, at the target.
        if (g_kind == Kind2D && g_box_ok && reticle_candidate() && plan_reticle())
        {
            g_box_ok = false;
            g_kind = KindReticle;
            ++g_counts[g_kind];
            return 1;
        }
        // The power slots: to their own texture, for the hand.
        if (g_kind == Kind2D && plan_power())
        {
            g_box_ok = false;
            g_tint_box_ok = false;
            g_power_box_ok = false;
            g_kind = KindPower;
            ++g_counts[g_kind];
            return 9;
        }
        g_power_box_ok = false;
        g_box_ok = false;
        // A full-screen tint: over the whole view (once across both eyes,
        // as a screen pass) or left out, instead of on the HUD screen.
        const Tint tint = g_kind == Kind2D ? classify_tint() : TintNone;
        g_tint_box_ok = false;
        if (tint != TintNone)
        {
            const int mode = tint == TintFade ? config().hud_screen_fades : config().hud_screen_flashes;
            if (mode != 0)
            {
                first_draw_into_target();
                static unsigned told[2] = {};
                if (told[tint - 1]++ < 3)
                    log("stereo: full-screen %s (%ux%u texture): %s", tint == TintFade ? "fade" : "flash", g_tex0_w,
                        g_tex0_h, mode == 1 ? "over the whole view" : "left out");
                g_kind = mode == 1 ? KindTint : KindTintOff;
                ++g_counts[g_kind];
                return mode == 2 ? 3 : 0;
            }
        }
        // A loading screen's 2D backdrop: 2D art drawn before any camera
        // draw of a loader thread's frame, e.g. the vortex behind the falling
        // Raz while the main menu loads (a 512 x 512 texture on a rotating
        // quad larger than the screen; docs/findings.md 2026-11-28). On the
        // HUD screen it sat in front of Raz and filled the game's wide 2D
        // screen; drawn into each eye like the other loading screens'
        // pictures, it is behind him, at the theatre's shape. Not the
        // full-screen triangle (|c10| >= 2, below): the level loads' 640 x 480
        // sky is one, already the eye's shape; its c10 (2, -2) read as a
        // square screen and squeezed it to 3/4 of the theatre's width (user
        // 2026-11-29).
        if (g_kind == Kind2D && !g_frame_scene && g_tex0_w >= 64 && g_tex0_h >= 64 &&
            !(fabsf(g_c[10][0]) >= 1.99f && fabsf(g_c[10][1]) >= 1.99f) && game_loading_screen())
        {
            g_kind = KindPicture;
            ++g_counts[KindScreen];
            // c10 = (2 / width, -2 / height) of the 2D screen in units:
            // its shape is |c10.y| / |c10.x|.
            g_backdrop_x = fabsf(g_c[10][0]) > 1e-6f ? picture_x_scale(fabsf(g_c[10][1]) / fabsf(g_c[10][0])) : 1.0f;
            static unsigned told = 0;
            if (told++ < 4)
                log("stereo: a loading screen's 2D backdrop (%ux%u texture): drawn into each eye, x scaled %.3f",
                    g_tex0_w, g_tex0_h, g_backdrop_x);
            return 1;
        }
        // Sprite.vsh (screen position = v0 * c10 + c11) scaled to cover the
        // whole screen (the game's full-screen triangle: c10 (2, -4), c11
        // (-1, 1)): a pass over the scene buffer, not HUD art.
        const bool fullscreen_sprite = g_have_vs && !g_vs.reads_wvp && g_vs.reads_c10 &&
                                       fabsf(g_c[10][0]) >= 1.99f && fabsf(g_c[10][1]) >= 1.99f;
        g_fullscreen_sprite = fullscreen_sprite;
        if (g_kind == Kind2D && fullscreen_sprite)
            g_kind = KindScreen;
        const bool first_into_target = g_rt_stereo && first_draw_into_target();
        // The item wheel (and other menus over a paused game) starts its
        // frame with an opaque full-screen copy of the last scene into the
        // back buffer, before any camera draw; gameplay frames start with a
        // camera draw. That copy is one flat picture across both eyes, stuck
        // to the head, so it is replaced by black (user 2026-11-15).
        if (fullscreen_sprite && first_into_target && !g_blend && !g_frame_scene &&
            g_rt_w == g_back_w && g_rt_tex_stages != 0)
        {
            static unsigned told = 0;
            if (told++ < 4)
                log("stereo: a frozen copy of the scene (menu over a paused game): black instead");
            return 5;
        }
        // A loading screen's first frames lay a copy of the last gameplay
        // frame (the back-buffer-sized render target on stage 0, a 512 x 512
        // wipe mask on stage 1, its own shader, after the birds) over the sky
        // and wipe it away. Drawn once across the side-by-side buffer it
        // showed half of that frame in each eye; left out, the loading screen
        // shows from its first frame (user 2026-11-29; docs/findings.md).
        if (g_kind == KindScreen && g_rt_stereo && g_tex0_is_target && g_tex0_w == g_back_w &&
            g_tex0_h == g_back_h && g_rt_w == g_back_w && !g_rt_texture && game_loading_screen())
        {
            static unsigned told = 0;
            if (told++ < 4)
                log("stereo: a loading screen's copy of the last frame: left out");
            return 3;
        }
        if (fullscreen_sprite && g_rt_stereo && config().debug_skip_fullscreen &&
            !(first_into_target && !g_blend))
            return 3;
        // A picture over the whole back buffer: the full-screen triangle
        // with an ordinary texture (not a render target, so not a pass over
        // the scene), e.g. the loading screen's 640 x 480 sky (draw log
        // `load_19`, docs/findings.md 2026-11-17). Drawn once across the
        // side-by-side buffer it was split between the eyes, half the sky in
        // each; drawn into each eye's half, both see all of it, flat (in the
        // theatre, on its screen).
        if (fullscreen_sprite && g_kind == KindScreen && g_rt_w == g_back_w && g_rt_h == g_back_h &&
            !g_rt_texture && g_rt_tex_stages == 0 && g_tex0_w > 1 && g_tex0_h > 1)
        {
            g_kind = KindPicture;
            ++g_counts[KindScreen];
            static unsigned told = 0;
            if (told++ < 4)
                log("stereo: a full-screen picture (%ux%u texture): drawn into each eye", g_tex0_w, g_tex0_h);
            return 1;
        }

        ++g_counts[g_kind];
        if (g_kind == KindCamera)
        {
            g_frame_scene = true;
            if (g_rt_w == g_back_w)
            {
                g_main_eye_proj[0] = g_eye_proj[0];
                g_main_eye_proj[1] = g_eye_proj[1];
                g_main_view_to_eye[0] = g_eye_view_from_game[0];
                g_main_view_to_eye[1] = g_eye_view_from_game[1];
                g_main_frame = g_frame_index;
            }
        }

        if (g_rt_stereo && !g_announced)
        {
            g_announced = true;
            log("stereo: drawing both eyes side by side into a %ux%u back buffer", g_back_w, g_back_h);
        }
        static unsigned total = 0;
        if (++total == 100000 || total % 2000000 == 0)
            log("stereo: draws so far: %u camera (per eye), %u screen-space, %u 2D, %u mono target; "
                "projection scales %s",
                g_counts[KindCamera], g_counts[KindScreen], g_counts[Kind2D], g_counts[KindMono],
                g_have_scales ? "known" : "NOT known");

        if (g_kind == Kind2D && hud_enabled())
            return 2;
        return (g_kind == KindCamera || g_kind == Kind2D) ? 1 : 0;
    }
    }

    void stereo_begin_eye(IDirect3DDevice9* device, int eye)
    {
        set_game_wvp(device);
        const DWORD half = g_rt_w / 2;
        D3DVIEWPORT9 vp = g_vp;
        vp.X = g_vp.X / 2 + (DWORD)eye * half;
        vp.Width = g_vp.Width / 2;
        device->SetViewport(&vp);

        // The underwater warp per eye: this eye's half of the back buffer
        // into the game's 640 x 480 copy of the frame first.
        if (g_warp_eye)
        {
            IDirect3DBaseTexture9* base = nullptr;
            IDirect3DSurface9* bb = nullptr;
            if (SUCCEEDED(device->GetTexture(g_warp_copy_stage, &base)) && base &&
                base->GetType() == D3DRTYPE_TEXTURE &&
                SUCCEEDED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb)
            {
                IDirect3DSurface9* copy = nullptr;
                if (SUCCEEDED(static_cast<IDirect3DTexture9*>(base)->GetSurfaceLevel(0, &copy)) && copy)
                {
                    const RECT src = { (LONG)(eye * (g_back_w / 2)), 0, (LONG)((eye + 1) * (g_back_w / 2)),
                                       (LONG)g_back_h };
                    const HRESULT hr = device->StretchRect(bb, &src, copy, nullptr, D3DTEXF_LINEAR);
                    static unsigned told = 0;
                    if (FAILED(hr) && told++ < 4)
                        log("stereo: underwater warp: copying eye %d failed (0x%08lX)", eye, (unsigned long)hr);
                    copy->Release();
                }
            }
            if (bb)
                bb->Release();
            if (base)
                base->Release();
        }

        if (g_kind == KindReticle)
        {
            device->SetVertexShaderConstantF(10, &g_reticle_c[eye][0][0], 2);
            g_patched_bb |= (1ull << 10) | (1ull << 11);
        }
        if (g_kind == KindPicture && g_backdrop_x > 0.0f && g_backdrop_x != 1.0f)
        {
            float c[2][4];
            memcpy(c, g_c[10], sizeof(c));
            c[0][0] *= g_backdrop_x;
            c[1][0] *= g_backdrop_x;
            device->SetVertexShaderConstantF(10, &c[0][0], 2);
            g_patched_bb |= (1ull << 10) | (1ull << 11);
        }
        if (g_kind == KindCamera)
        {
            Mat4 v = psy_view_from_wvp(g_wvp, g_draw_sx, g_draw_sy);
            if (g_card_draw)
                card_scale(&v);
            const Mat4 w = v * g_eye_vm[eye];
            float regs[4][4];
            psy_regs_from_wvp(w, regs);
            device->SetVertexShaderConstantF(6, &regs[0][0], 4);
            g_patched_wvp = true;
            // Particle corner offsets: clip-space vectors added to the clip
            // position, so the same linear map applies (psy_shader_scan.h).
            for (unsigned r = 0; r < 64; ++r)
                if (g_vs.billboard & (1ull << r))
                {
                    float o[4];
                    row_times(g_c[r], g_eye_m[eye], o);
                    device->SetVertexShaderConstantF(r, o, 1);
                    g_patched_bb |= 1ull << r;
                }
        }
    }

    void stereo_end(IDirect3DDevice9* device)
    {
        g_warp_eye = false;
        if (g_warp_blend_set)
        {
            g_warp_blend_set = false;
            device->SetRenderState(D3DRS_SRCBLEND, g_warp_rs[0]);
            device->SetRenderState(D3DRS_DESTBLEND, g_warp_rs[1]);
            device->SetRenderState(D3DRS_BLENDFACTOR, g_warp_rs[2]);
        }
        if (g_patched_wvp)
        {
            device->SetVertexShaderConstantF(6, &g_wvp[0][0], 4);
            g_patched_wvp = false;
        }
        for (unsigned r = 0; r < 64 && g_patched_bb; ++r)
            if (g_patched_bb & (1ull << r))
            {
                device->SetVertexShaderConstantF(r, g_c[r], 1);
                g_patched_bb &= ~(1ull << r);
            }
        device->SetViewport(&g_vp);
    }
}
