#pragma once
// The boundary between the shim (d3d9.dll) and the logic DLL (psyvr_logic.dll).
//
// The shim owns everything that must survive a rebuild: the D3D device and
// every resource, the OpenXR session, the config, the log, the game hooks.
// The logic DLL owns the draw classification and shader patching
// (stereo.cpp) and god mode's per-frame camera logic (god_frame.cpp,
// god_seat.cpp; the shim keeps the hook, the seat state and the camera
// writes) and nothing else, so it can be rebuilt and swapped
// while the game runs (proxy/logic_host.h). It never owns a D3D resource that
// outlives it; what it knows of the device it is told through the stereo_*
// calls, and the shim replays that state into a freshly loaded copy.
//
// Function pointers only, plain data, no STL, no exceptions and no heap
// ownership crossing the boundary. Bump kLogicAbiVersion whenever LogicHost
// or LogicApi changes, or the layout of Config, Mat4, GodSeatState or
// god_frame.h's structs does: the logic DLL refuses a host it does not match.
// Strings the logic returns (stereo_last_draw_kind) are valid only until the
// next reload.

#include "config.h"
#include "../vr/god_frame.h"
#include "../vr/body_ik.h"
#include "../vr/psy_theatre.h"
#include "../vr/vr_math.h"

#include <d3d9.h>

#include <cstddef>

namespace psyvr
{
    const unsigned kLogicAbiVersion = 70;       // 70: Config god_palm_lift_cm. 69: Config god_palm_tip_deg. 68: Config god_zone_gate_scale / _m replace god_pickup_zone_small. 67: Config god_pickup_zone_small, god_palm, god_head_wiggle. 66: Config god_throw_spin, god_pickup_show_zone. 65: Config god_ragdoll. 64: Config god_pickup, god_pickup_zone, god_throw_scale. 63: Config horizon_lock_gravity_hold, GodFrameIn regrav. 62: Config reduce_underwater. 61: stereo plan 10 (once, state put back by stereo_end). 60: LogicHost paused_popup. 59: Config live_popups. 58: LogicHost clairvoyance_active, Config clairvoyance_raz_scale, target_with_head, target_cone, lock_follows_gaze, debug_show_targets. 57: Config body_hide_eye_glow. 56: Config shield_spread. 55: LogicApi main_projection; Config show_hands int, ghost_hands_opacity. 54: LogicApi without note_ps_constants / main_pass; Config without debug_head_yaw_test / wobble / sway_test, body_curl_test. 53: Config overlay_show_advanced. 52: Config body_raz_height, body_raise_head. 51: Config hud_power_slots*, stereo plan 9 (power slots). 50: Config horizon_lock_gravity_levels replaces horizon_lock_gravity. 49: Config show_hands, show_hands_scale. 48: Config horizon_lock_gravity, GodFrameIn gravity. 47: Config fire_outstretch, fire_reach. 46: LogicHost sky_correction, Config sky_lock. 45: Config tap_clairvoyance, tap_hold_seconds. 44: Config tap_interact, tap_distance. 43: Config swat_palm_cone. 42: Config levitate_push. 41: Config raise_float. 40: Config body_turn_raz, BodyPoseOut turn. 39: Config pound_melee. 38: Config melee_strike_ms. 37: Config tk_aim_hand / near / far / smooth (no tk_aim_range / deadzone / invert_y / response). 36: GodFrameIn raz_up, GodSeatState grav, BodyPoseIn grav. 35: LogicHost loading_screen. 34: Config body_hide_wrists. 33: Config swat_left, push_*, melee_force_step, tk_aim_response. 32: BodyArmIn shoulder, BodyArmOut shoulder, Config body_thumb_up. 31: Config body_arms int, hand_scale, finger_curl, curl_test; BodyArmsIn mode / hand_scale, BodyArmOut fold. 30: Config body_follow_lean, tk_*. 29: Config first_person_body, GodSeatState body_*, LogicApi body_arms / body_pose, Config body_*

    // The shim -> the logic.
    struct LogicHost
    {
        unsigned abi_version;
        unsigned config_size;       // sizeof(Config)
        unsigned mat4_size;         // sizeof(Mat4)
        unsigned god_size;          // sizeof(GodSeatState) + sizeof(GodFrameIn) + sizeof(GodFrameOut)
        void (*log)(const char* text);      // already formatted
        const Config* (*config)();
        bool (*hud_enabled)();
        bool (*vr_eye_to_game_view)(int eye, Mat4* out);
        void (*vr_eye_projection)(int eye, float near_z, float far_z, Mat4* out);
        void (*vr_view_forward)(float* forward_units, float* near_limit_units);
        // game_psy.h: game_lock_target (lock-on held: the target and the
        // camera's world -> view).
        bool (*lock_target)(float pos[3], float view[4][4]);
        // game_psy.h: game_theatre_eyes (the theatre shows: its virtual
        // eyes, psy_theatre.h).
        bool (*theatre_eyes)(TheatreEyes* out);
        // game_psy.h: game_loading_screen (the calling thread is a loader
        // thread drawing a loading screen).
        bool (*loading_screen)();
        // game_psy.h: game_sky_correction ([vr] sky_lock: a sky draw's
        // rotation of game view space).
        bool (*sky_correction)(Mat4* out);
        // game_psy.h: game_clairvoyance_active.
        bool (*clairvoyance_active)();
        // game_psy.h: game_paused_popup (the game is paused under a popup
        // or menu).
        bool (*paused_popup)();
    };

    // The logic -> the shim: stereo.h's functions, one each.
    struct LogicApi
    {
        unsigned abi_version;
        void (*set_layout)(unsigned back_width, unsigned back_height);
        bool (*active)();
        void (*new_frame)();
        bool (*last_frame_had_scene)();
        bool (*main_projection)(float out[3]);
        void (*note_constants)(UINT start, const float* data, UINT count);
        void (*note_render_target)(IDirect3DSurface9* rt0);
        void (*note_viewport)(const D3DVIEWPORT9* vp);
        void (*note_vertex_shader)(IDirect3DVertexShader9* shader);
        void (*note_alpha_blend)(bool enabled);
        void (*note_vertex_shader_created)(IDirect3DVertexShader9* shader, const DWORD* bytecode,
                                           bool patched);
        bool (*patch_vertex_shader)(const DWORD* in, DWORD* out, size_t capacity, size_t* out_len);
        bool (*patch_pixel_shader)(const DWORD* in, DWORD* out, size_t capacity, size_t* out_len);
        void (*before_single_draw)(IDirect3DDevice9* device);
        void (*note_texture)(DWORD stage, IDirect3DBaseTexture9* texture);
        bool (*wants_vertex_box)();
        void (*note_vertex_box)(const float* box);
        const char* (*last_draw_kind)();
        int (*plan_draw)();
        void (*begin_eye)(IDirect3DDevice9* device, int eye);
        void (*end)(IDirect3DDevice9* device);
        // God mode (god_frame.h): after the game's chase update, and the
        // seat against the game's camera at draw time (god_seat_to_game_view).
        void (*god_frame)(const GodFrameIn* in, GodSeatState* seat, GodFrameOut* out);
        void (*god_seat_to_view)(const float seat_pos[3], const float seat_rot[3][3],
                                 const float cam_pos[3], const float cam_rot[3][3], Mat4* out);
        // First person in Raz's body (body_ik.h): his arms to the controllers.
        void (*body_arms)(const BodyArmsIn* in, BodyArmsOut* out);
        void (*body_pose)(const BodyPoseIn* in, BodyPoseOut* out);
    };
}

// Exported by psyvr_logic.dll (src/logic/psyvr_logic.def). Create returns
// false, after logging why through host->log, if the host does not match.
extern "C"
{
    typedef bool (*PsyvrLogicCreate)(const psyvr::LogicHost* host, psyvr::LogicApi* api);
    typedef void (*PsyvrLogicDestroy)();
    bool psyvr_logic_create(const psyvr::LogicHost* host, psyvr::LogicApi* api);
    void psyvr_logic_destroy();
}
