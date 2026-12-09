#include "config.h"
#include "default_ini.h"
#include "log.h"
#include "settings_changes.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cwchar>

namespace psyvr
{
    namespace
    {
        Config g_config;
        Config g_saved;     // the file as last read (config_saved)
        unsigned g_added = 0;
        wchar_t g_path[MAX_PATH] = L"";
        bool g_created_default = false;

        // Warnings about values that were out of range. The log is not open
        // yet when the file is first read (dllmain opens it afterwards), so
        // they are held and written by config_flush_warnings().
        char g_warnings[24][200];
        unsigned g_warning_count = 0;
        bool g_log_ready = false;

        void warn(const char* fmt, ...)
        {
            char line[200];
            va_list args;
            va_start(args, fmt);
            vsnprintf(line, sizeof(line), fmt, args);
            va_end(args);
            if (g_log_ready)
            {
                log("config: %s", line);
            }
            else if (g_warning_count < 24)
            {
                strcpy_s(g_warnings[g_warning_count], line);
                ++g_warning_count;
            }
        }

        // Keeps a numeric setting inside its sensible range, saying so.
        void limit_int(const char* name, int& v, int lo, int hi)
        {
            const int was = v;
            if (v < lo) v = lo;
            if (v > hi) v = hi;
            if (v != was)
                warn("%s = %d is outside %d..%d; using %d", name, was, lo, hi, v);
        }

        void limit_float(const char* name, float& v, float lo, float hi, float fallback)
        {
            const float was = v;
            if (!(v >= lo && v <= hi))      // also catches NaN
            {
                v = (v != v) ? fallback : (v < lo ? lo : hi);
                warn("%s = %g is outside %g..%g; using %g", name, (double)was, (double)lo,
                     (double)hi, (double)v);
            }
        }

        bool has_key(const wchar_t* section, const wchar_t* key)
        {
            wchar_t probe[8]{};
            // A sentinel default no real value would use.
            GetPrivateProfileStringW(section, key, L"\x01", probe, 8, g_path);
            return probe[0] != L'\x01';
        }

        void ensure(const wchar_t* section, const wchar_t* key, const wchar_t* value)
        {
            if (has_key(section, key))
                return;
            WritePrivateProfileStringW(section, key, value, g_path);
            ++g_added;
        }

        void read_string(const wchar_t* section, const wchar_t* key,
                         wchar_t* out, DWORD size)
        {
            wchar_t def[MAX_PATH]{};
            wcscpy_s(def, out);
            ensure(section, key, def);
            GetPrivateProfileStringW(section, key, def, out, size, g_path);
        }

        int read_int(const wchar_t* section, const wchar_t* key, int def)
        {
            wchar_t text[32]{};
            swprintf_s(text, L"%d", def);
            ensure(section, key, text);
            return (int)GetPrivateProfileIntW(section, key, def, g_path);
        }

        float read_float(const wchar_t* section, const wchar_t* key, float def)
        {
            wchar_t text[64]{};
            swprintf_s(text, L"%g", def);
            ensure(section, key, text);
            wchar_t out[64]{};
            GetPrivateProfileStringW(section, key, text, out, 64, g_path);
            wchar_t* end = nullptr;
            const float v = wcstof(out, &end);
            return end != out ? v : def;
        }

        // "F8", "R", "7" -> a virtual-key code; "none" or unknown -> 0.
        int read_key(const wchar_t* section, const wchar_t* key, int def_vk, const wchar_t* def_name)
        {
            wchar_t text[16]{};
            wcscpy_s(text, def_name);
            read_string(section, key, text, 16);
            if (!text[0] || _wcsicmp(text, L"none") == 0)
                return 0;
            if ((text[0] == L'F' || text[0] == L'f') && text[1] >= L'1' && text[1] <= L'9')
            {
                const int n = _wtoi(text + 1);
                if (n >= 1 && n <= 24)
                    return 0x6F + n;                        // VK_F1 = 0x70
            }
            if (text[1] == 0)
            {
                const wchar_t ch = (wchar_t)towupper(text[0]);
                if ((ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9'))
                    return (int)ch;
            }
            log("config: %S = %S is not a key (F1..F24, A..Z, 0..9, none); using %S", key, text, def_name);
            return def_vk;
        }

        struct SourceName { const wchar_t* name; ControlSource src; };
        const SourceName kSources[] = {
            { L"none", SrcNone },
            { L"right_a", SrcRightPrimary },   { L"right_b", SrcRightSecondary },
            { L"left_x", SrcLeftPrimary },     { L"left_y", SrcLeftSecondary },
            { L"left_menu", SrcLeftMenu },     { L"right_menu", SrcRightMenu },
            { L"left_stick", SrcLeftStick },   { L"right_stick", SrcRightStick },
            { L"left_grip", SrcLeftGrip },     { L"right_grip", SrcRightGrip },
            { L"left_trigger", SrcLeftTrigger }, { L"right_trigger", SrcRightTrigger },
        };

        ControlSource read_source(const wchar_t* key, ControlSource def)
        {
            const wchar_t* def_name = L"none";
            for (const auto& s : kSources)
                if (s.src == def)
                    def_name = s.name;
            wchar_t text[32]{};
            wcscpy_s(text, def_name);
            read_string(L"controls", key, text, 32);
            for (const auto& s : kSources)
                if (_wcsicmp(s.name, text) == 0)
                    return s.src;
            log("config: [controls] %S = %S is not a control; using %S", key, text, def_name);
            return def;
        }


        bool read_bool(const wchar_t* section, const wchar_t* key, bool def)
        {
            return read_int(section, key, def ? 1 : 0) != 0;
        }

        // A setting with named values ("off", "auto", "on"): the name, or its
        // index as a number. Unknown -> warn and keep the default.
        int read_choice(const wchar_t* section, const wchar_t* key,
                        const wchar_t* const* names, int count, int def)
        {
            wchar_t text[32]{};
            wcscpy_s(text, def >= 0 && def < count ? names[def] : L"");
            read_string(section, key, text, 32);
            for (int i = 0; i < count; ++i)
                if (_wcsicmp(text, names[i]) == 0)
                    return i;
            wchar_t* end = nullptr;
            const long n = wcstol(text, &end, 10);
            if (end != text && *end == 0 && n >= 0 && n < count)
                return (int)n;
            log("config: [%S] %S = %S is not one of the choices; using %S", section, key, text,
                names[def]);
            return def;
        }

        const wchar_t* const kHorizonLockNames[] = { L"off", L"auto", L"on" };
        const wchar_t* const kHandNames[] = { L"left", L"right" };

    }

    const Config& config()
    {
        return g_config;
    }

    const Config& config_saved()
    {
        return g_saved;
    }

    unsigned config_defaults_added()
    {
        return g_added;
    }

    namespace
    {
    void read_all(Config& c)
    {
        read_string(L"proxy", L"backend", c.backend, MAX_PATH);
        c.logging = read_bool(L"proxy", L"logging", c.logging);

        c.force_windowed = read_bool(L"window", L"force_windowed", c.force_windowed);
        c.window_width = read_int(L"window", L"width", c.window_width);
        c.window_height = read_int(L"window", L"height", c.window_height);
        c.window_borderless = read_bool(L"window", L"borderless", c.window_borderless);
        c.pause_when_unfocused = read_bool(L"window", L"pause_when_unfocused", c.pause_when_unfocused);
        c.release_cursor_unfocused =
            read_bool(L"window", L"release_cursor_unfocused", c.release_cursor_unfocused);

        c.msaa = read_int(L"graphics", L"msaa", c.msaa);
        c.max_frame_rate = read_int(L"graphics", L"max_frame_rate", c.max_frame_rate);
        c.fast_fades = read_bool(L"graphics", L"fast_fades", c.fast_fades);
        c.reduce_underwater = read_bool(L"graphics", L"reduce_underwater_effects", c.reduce_underwater);
        c.texture_pack_compat = read_bool(L"graphics", L"texture_pack_compat", c.texture_pack_compat);
        c.game_brightness = read_bool(L"graphics", L"game_brightness", c.game_brightness);
        c.vsync = read_int(L"graphics", L"vsync", c.vsync);
        c.video_memory_mb = read_int(L"graphics", L"video_memory_mb", c.video_memory_mb);

        c.vr_enabled = read_bool(L"vr", L"enabled", c.vr_enabled);
        read_string(L"vr", L"xr_runtime_json", c.xr_runtime_json, MAX_PATH);
        c.resolution_scale = read_float(L"vr", L"resolution_scale", c.resolution_scale);
        c.world_scale = read_float(L"vr", L"world_scale", c.world_scale);
        c.cull_fov_degrees = read_float(L"vr", L"cull_fov_degrees", c.cull_fov_degrees);
        c.detail_culling = read_bool(L"vr", L"detail_culling", c.detail_culling);
        c.lod_distance = read_float(L"vr", L"lod_distance", c.lod_distance);
        c.prop_distance = read_float(L"vr", L"prop_distance", c.prop_distance);
        c.full_detail = read_bool(L"vr", L"full_detail", c.full_detail);
        c.loading_screens = read_int(L"vr", L"loading_screens", c.loading_screens);
        limit_int("[vr] loading_screens", c.loading_screens, 0, 2);
        c.live_popups = read_bool(L"vr", L"live_popups", c.live_popups);
        c.horizon_lock = read_choice(L"vr", L"horizon_lock", kHorizonLockNames, 3,
                                     Config::HorizonAuto);
        read_string(L"vr", L"horizon_lock_off_levels", c.horizon_lock_off_levels,
                    _countof(c.horizon_lock_off_levels));
        read_string(L"vr", L"horizon_lock_gravity_levels", c.horizon_lock_gravity_levels,
                    _countof(c.horizon_lock_gravity_levels));
        c.horizon_lock_gravity_hold = fminf(fmaxf(read_float(L"vr", L"horizon_lock_gravity_hold",
                                                             c.horizon_lock_gravity_hold), 0.0f), 180.0f);
        c.sky_lock = read_bool(L"vr", L"sky_lock", c.sky_lock);
        c.clairvoyance_raz_scale = read_float(L"vr", L"clairvoyance_raz_scale", c.clairvoyance_raz_scale);
        // [theatre] mode. Before it, enabled = 1 was the theatre all the time
        // (now 2); enabled = 0 predates the cutscene theatre, so it keeps the
        // default. The key is written with the result.
        if (!has_key(L"theatre", L"mode") && has_key(L"theatre", L"enabled") &&
            read_bool(L"theatre", L"enabled", false))
            c.theatre_mode = 2;
        c.theatre_mode = read_int(L"theatre", L"mode", c.theatre_mode);
        c.theatre_style = read_int(L"theatre", L"style", c.theatre_style);
        c.theatre_depth = read_float(L"theatre", L"depth", c.theatre_depth);
        c.theatre_distance = read_float(L"theatre", L"distance", c.theatre_distance);
        c.theatre_width_degrees = read_float(L"theatre", L"width_degrees", c.theatre_width_degrees);
        c.theatre_aspect = read_float(L"theatre", L"aspect", c.theatre_aspect);
        c.recenter_vk = read_key(L"vr", L"recenter_key", c.recenter_vk, L"F8");
        c.chase_radius_scale = read_float(L"camera", L"chase_radius_scale", c.chase_radius_scale);
        c.camera_shake = read_bool(L"camera", L"camera_shake", c.camera_shake);
        c.first_person_stays = read_bool(L"camera", L"first_person_stays", c.first_person_stays);
        c.zoom_input = read_bool(L"camera", L"zoom_input", c.zoom_input);
        c.start_menu_zoom = read_float(L"camera", L"start_menu_zoom", c.start_menu_zoom);
        c.start_menu_near_limit = read_float(L"camera", L"start_menu_near_limit", c.start_menu_near_limit);
        c.god_mode = read_bool(L"god", L"enabled", c.god_mode);
        c.god_raz_height_cm = read_float(L"god", L"raz_height_cm", c.god_raz_height_cm);
        c.god_distance = read_float(L"god", L"distance", c.god_distance);
        c.god_height = read_float(L"god", L"height", c.god_height);
        c.god_leash = read_float(L"god", L"leash", c.god_leash);
        c.god_leash_height = read_float(L"god", L"leash_height", c.god_leash_height);
        c.god_turn_speed = read_float(L"god", L"turn_speed", c.god_turn_speed);
        c.god_steer_camera = read_bool(L"god", L"steer_camera", c.god_steer_camera);
        c.god_aim_with_head = read_bool(L"god", L"aim_with_head", c.god_aim_with_head);
        c.god_pickup = read_bool(L"god", L"pickup", c.god_pickup);
        c.god_pickup_zone = read_float(L"god", L"pickup_zone", c.god_pickup_zone);
        c.god_throw_scale = read_float(L"god", L"throw_scale", c.god_throw_scale);
        c.god_ragdoll = read_float(L"god", L"ragdoll", c.god_ragdoll);
        c.god_throw_spin = read_float(L"god", L"throw_spin", c.god_throw_spin);
        c.god_pickup_show_zone = read_bool(L"god", L"pickup_show_zone", c.god_pickup_show_zone);
        {
            static const wchar_t* const kGate[3] = { L"small", L"medium", L"large" };
            for (int i = 0; i < 3; ++i)
            {
                wchar_t key[48];
                swprintf_s(key, L"zone_%s_scale", kGate[i]);
                c.god_zone_gate_scale[i] = read_float(L"god", key, c.god_zone_gate_scale[i]);
                swprintf_s(key, L"zone_%s_m", kGate[i]);
                c.god_zone_gate_m[i] = read_float(L"god", key, c.god_zone_gate_m[i]);
            }
        }
        c.god_palm = read_bool(L"god", L"palm", c.god_palm);
        c.god_palm_tip_deg = read_float(L"god", L"palm_tip_deg", c.god_palm_tip_deg);
        c.god_head_wiggle = read_float(L"god", L"head_wiggle", c.god_head_wiggle);
        c.god_palm_lift_cm = read_float(L"god", L"palm_lift_cm", c.god_palm_lift_cm);
        c.body_scale = read_float(L"body", L"world_scale", c.body_scale);
        c.body_eye_height = read_float(L"body", L"eye_height", c.body_eye_height);
        c.body_raz_height = read_bool(L"body", L"raz_height", c.body_raz_height);
        c.body_raise_head = read_bool(L"body", L"raise_head", c.body_raise_head);
        c.body_hide_eye_glow = read_bool(L"body", L"hide_eye_glow", c.body_hide_eye_glow);
        c.body_eye_forward = read_float(L"body", L"eye_forward", c.body_eye_forward);
        c.body_turn_deadzone = read_float(L"body", L"turn_deadzone", c.body_turn_deadzone);
        c.body_turn_seconds = read_float(L"body", L"turn_seconds", c.body_turn_seconds);
        c.body_follow_lean = read_bool(L"body", L"follow_lean", c.body_follow_lean);
        c.body_turn_raz = read_bool(L"body", L"turn_raz", c.body_turn_raz);
        c.body_arms = read_int(L"body", L"arms", c.body_arms);
        c.body_hand_scale = read_float(L"body", L"hand_scale", c.body_hand_scale);
        c.body_finger_curl = read_bool(L"body", L"finger_curl", c.body_finger_curl);
        c.body_thumb_up = read_float(L"body", L"thumb_up", c.body_thumb_up);
        c.body_hide_wrists = read_bool(L"body", L"hide_wrists", c.body_hide_wrists);
        c.swat_melee = read_bool(L"body", L"swat_melee", c.swat_melee);
        c.swat_left = read_bool(L"body", L"swat_left", c.swat_left);
        c.push_melee = read_bool(L"body", L"push_melee", c.push_melee);
        c.push_speed = read_float(L"body", L"push_speed", c.push_speed);
        c.pound_melee = read_bool(L"body", L"pound_melee", c.pound_melee);
        c.raise_float = read_bool(L"body", L"raise_float", c.raise_float);
        c.levitate_push = read_bool(L"body", L"levitate_push", c.levitate_push);
        c.tap_interact = read_bool(L"body", L"tap_interact", c.tap_interact);
        c.tap_distance = read_float(L"body", L"tap_distance", c.tap_distance);
        c.tap_clairvoyance = read_bool(L"body", L"tap_clairvoyance", c.tap_clairvoyance);
        c.tap_hold_seconds = read_float(L"body", L"tap_hold_seconds", c.tap_hold_seconds);
        c.fire_outstretch = read_bool(L"body", L"fire_outstretch", c.fire_outstretch);
        c.shield_spread = read_bool(L"body", L"shield_spread", c.shield_spread);
        c.blast_with_head = read_bool(L"body", L"blast_with_head", c.blast_with_head);
        c.target_with_head = read_bool(L"body", L"target_with_head", c.target_with_head);
        c.target_cone = read_float(L"body", L"target_cone", c.target_cone);
        c.lock_follows_gaze = read_bool(L"body", L"lock_follows_gaze", c.lock_follows_gaze);
        c.show_hands = read_int(L"body", L"show_hands", c.show_hands);
        c.ghost_hands_opacity = read_float(L"body", L"ghost_hands_opacity", c.ghost_hands_opacity);
        c.show_hands_scale = read_float(L"body", L"show_hands_scale", c.show_hands_scale);
        c.fire_reach = read_float(L"body", L"fire_reach", c.fire_reach);
        c.melee_force_step = read_bool(L"body", L"melee_force_step", c.melee_force_step);
        c.melee_strike_ms = read_float(L"body", L"melee_strike_ms", c.melee_strike_ms);
        c.swat_speed = read_float(L"body", L"swat_speed", c.swat_speed);
        c.swat_cone = read_float(L"body", L"swat_cone", c.swat_cone);
        c.swat_palm_cone = read_float(L"body", L"swat_palm_cone", c.swat_palm_cone);
        c.swat_cooldown = read_float(L"body", L"swat_cooldown", c.swat_cooldown);
        c.swat_press = read_float(L"body", L"swat_press", c.swat_press);
        c.tk_hand_aim = read_bool(L"body", L"tk_hand_aim", c.tk_hand_aim);
        c.tk_aim_hand = read_int(L"body", L"tk_aim_hand", c.tk_aim_hand);
        c.tk_aim_near = read_float(L"body", L"tk_aim_near", c.tk_aim_near);
        c.tk_aim_far = read_float(L"body", L"tk_aim_far", c.tk_aim_far);
        c.tk_aim_smooth = read_float(L"body", L"tk_aim_smooth", c.tk_aim_smooth);
        c.hud_enabled = read_bool(L"hud", L"enabled", c.hud_enabled);
        c.hud_distance = read_float(L"hud", L"distance", c.hud_distance);
        c.hud_width_degrees = read_float(L"hud", L"width_degrees", c.hud_width_degrees);
        c.hud_menu_distance = read_float(L"hud", L"menu_distance", c.hud_menu_distance);
        c.hud_menu_width_degrees = read_float(L"hud", L"menu_width_degrees", c.hud_menu_width_degrees);
        c.hud_menu_aspect = read_float(L"hud", L"menu_aspect", c.hud_menu_aspect);
        c.hud_aspect = read_float(L"hud", L"aspect", c.hud_aspect);
        c.hud_world_locked = read_bool(L"hud", L"world_locked", c.hud_world_locked);
        c.hud_body_locked = read_bool(L"hud", L"body_locked", c.hud_body_locked);
        c.hud_lock_reticle = read_bool(L"hud", L"lock_reticle", c.hud_lock_reticle);
        c.hud_lock_reticle_height = read_float(L"hud", L"lock_reticle_height", c.hud_lock_reticle_height);
        c.hud_lock_reticle_scale = read_float(L"hud", L"lock_reticle_scale", c.hud_lock_reticle_scale);
        c.hud_screen_fades = read_int(L"hud", L"screen_fades", c.hud_screen_fades);
        c.hud_screen_flashes = read_int(L"hud", L"screen_flashes", c.hud_screen_flashes);
        c.hud_power_slots = read_int(L"hud", L"power_slots", c.hud_power_slots);
        c.hud_power_slots_width = read_float(L"hud", L"power_slots_width", c.hud_power_slots_width);
        c.hud_power_slots_glance = read_bool(L"hud", L"power_slots_glance", c.hud_power_slots_glance);
        c.overlay_vr_distance = read_float(L"overlay", L"vr_distance", c.overlay_vr_distance);
        c.overlay_vr_width_degrees = read_float(L"overlay", L"vr_width_degrees", c.overlay_vr_width_degrees);
        c.overlay_vr_yaw_degrees = read_float(L"overlay", L"vr_yaw_degrees", c.overlay_vr_yaw_degrees);
        c.overlay_vr_pitch_degrees = read_float(L"overlay", L"vr_pitch_degrees", c.overlay_vr_pitch_degrees);
        c.overlay_vr_open_hold = read_float(L"overlay", L"vr_open_hold", c.overlay_vr_open_hold);
        c.overlay_show_advanced = read_bool(L"overlay", L"show_advanced", c.overlay_show_advanced);
        c.pointer_enabled = read_bool(L"pointer", L"enabled", c.pointer_enabled);
        c.pointer_hand = read_choice(L"pointer", L"hand", kHandNames, 2, 1);    // unknown -> right
        ControlMap& m = c.controls;
        m.enabled = read_bool(L"controls", L"enabled", m.enabled);
        m.a = read_source(L"a", m.a);
        m.b = read_source(L"b", m.b);
        m.x = read_source(L"x", m.x);
        m.y = read_source(L"y", m.y);
        m.start = read_source(L"start", m.start);
        m.back = read_source(L"back", m.back);
        m.lb = read_source(L"lb", m.lb);
        m.rb = read_source(L"rb", m.rb);
        m.l3 = read_source(L"l3", m.l3);
        m.r3 = read_source(L"r3", m.r3);
        m.dpad_modifier = read_source(L"dpad_modifier", m.dpad_modifier);
        m.rumble = read_float(L"controls", L"rumble", m.rumble);
        m.god_toggle_hold = read_float(L"controls", L"god_toggle_hold", m.god_toggle_hold);
        m.first_person_in_cycle = read_bool(L"controls", L"first_person_in_cycle", m.first_person_in_cycle);
        m.sticks_menu = read_bool(L"controls", L"sticks_menu", m.sticks_menu);
        m.first_person_body = read_bool(L"controls", L"first_person_body", m.first_person_body);
        m.view_transition_seconds = read_float(L"controls", L"view_transition_seconds", m.view_transition_seconds);

        c.debug_hang_exit = read_float(L"debug", L"hang_exit_seconds", c.debug_hang_exit);
        c.debug_skip_fullscreen = read_bool(L"debug", L"skip_fullscreen_passes", c.debug_skip_fullscreen);
        c.debug_hot_reload = read_bool(L"debug", L"hot_reload", c.debug_hot_reload);
        c.debug_show_targets = read_bool(L"debug", L"show_targets", c.debug_show_targets);
        c.debug_control_pipe = read_bool(L"debug", L"control_pipe", c.debug_control_pipe);
        c.debug_astralathe_console = read_bool(L"debug", L"show_astralathe_console", c.debug_astralathe_console);
        c.debug_autosave = read_bool(L"debug", L"autosave", c.debug_autosave);
        c.debug_break_body = read_int(L"debug", L"break_body", c.debug_break_body);

        // Sensible ranges: a typo should not become a 100000 m HUD or a
        // negative window.
        limit_int("[window] width", c.window_width, 0, 16384);
        limit_int("[window] height", c.window_height, 0, 16384);
        limit_int("[graphics] msaa", c.msaa, 0, 16);
        limit_int("[graphics] max_frame_rate", c.max_frame_rate, -1000, 1000);
        limit_int("[graphics] vsync", c.vsync, -1, 1);
        if (c.video_memory_mb != 0)
            limit_int("[graphics] video_memory_mb", c.video_memory_mb, 256, 4096);
        limit_float("[vr] resolution_scale", c.resolution_scale, 0.1f, 3.0f, 1.0f);
        limit_float("[vr] world_scale", c.world_scale, 1.0f, 100000.0f, 100.0f);
        limit_float("[body] target_cone", c.target_cone, 0.0f, 45.0f, 15.0f);
        limit_float("[vr] clairvoyance_raz_scale", c.clairvoyance_raz_scale, 0.1f, 1.0f, 0.5f);
        limit_int("[theatre] mode", c.theatre_mode, 0, 2);
        limit_int("[theatre] style", c.theatre_style, 0, 1);
        limit_float("[theatre] depth", c.theatre_depth, 0.0f, 3.0f, 1.0f);
        limit_float("[theatre] distance", c.theatre_distance, 0.3f, 50.0f, 1.93f);
        limit_float("[theatre] width_degrees", c.theatre_width_degrees, 10.0f, 150.0f, 57.0f);
        limit_float("[theatre] aspect", c.theatre_aspect, 0.5f, 4.0f, 1.333f);
        limit_float("[camera] chase_radius_scale", c.chase_radius_scale, 0.1f, 3.0f, 0.756f);
        limit_float("[camera] start_menu_zoom", c.start_menu_zoom, 0.0f, 5.0f, 0.0f);
        limit_float("[camera] start_menu_near_limit", c.start_menu_near_limit, 0.0f, 10.0f, 2.0f);
        limit_float("[god] raz_height_cm", c.god_raz_height_cm, 1.0f, 125.0f, 15.0f);
        limit_float("[god] distance", c.god_distance, 0.05f, 5.0f, 0.6f);
        limit_float("[god] height", c.god_height, -1.0f, 5.0f, 0.35f);
        limit_float("[god] leash", c.god_leash, 0.0f, 3.0f, 0.35f);
        limit_float("[god] leash_height", c.god_leash_height, 0.0f, 2.0f, 0.1f);
        limit_float("[god] turn_speed", c.god_turn_speed, 0.0f, 360.0f, 90.0f);
        limit_float("[body] world_scale", c.body_scale, 0.5f, 3.0f, 2.01f);
        limit_float("[body] eye_height", c.body_eye_height, 50.0f, 220.0f, 176.0f);
        limit_float("[body] eye_forward", c.body_eye_forward, -20.0f, 50.0f, 16.0f);
        limit_float("[body] turn_deadzone", c.body_turn_deadzone, 0.0f, 90.0f, 10.0f);
        limit_float("[body] turn_seconds", c.body_turn_seconds, 0.0f, 2.0f, 0.15f);
        limit_int("[body] arms", c.body_arms, 0, 2);
        limit_float("[body] hand_scale", c.body_hand_scale, 0.4f, 2.0f, 1.28f);
        limit_float("[body] thumb_up", c.body_thumb_up, 0.0f, 1.0f, 0.5f);
        limit_float("[body] push_speed", c.push_speed, 0.3f, 6.0f, 3.5f);
        limit_float("[body] melee_strike_ms", c.melee_strike_ms, 0.0f, 300.0f, 80.0f);
        limit_float("[body] swat_speed", c.swat_speed, 0.3f, 6.0f, 4.2f);
        limit_float("[body] swat_cone", c.swat_cone, 5.0f, 90.0f, 50.0f);
        limit_float("[body] swat_palm_cone", c.swat_palm_cone, 10.0f, 180.0f, 60.0f);
        limit_float("[body] tap_distance", c.tap_distance, 0.08f, 0.30f, 0.20f);
        limit_float("[body] tap_hold_seconds", c.tap_hold_seconds, 0.5f, 5.0f, 0.5f);
        limit_float("[body] fire_reach", c.fire_reach, 0.30f, 0.80f, 0.50f);
        limit_float("[body] show_hands_scale", c.show_hands_scale, 0.2f, 1.0f, 0.48f);
        limit_int("[body] show_hands", c.show_hands, 0, 2);
        limit_float("[body] ghost_hands_opacity", c.ghost_hands_opacity, 0.05f, 1.0f, 0.25f);
        limit_float("[body] swat_cooldown", c.swat_cooldown, 0.0f, 3.0f, 0.5f);
        limit_float("[body] swat_press", c.swat_press, 0.02f, 1.0f, 0.12f);
        limit_int("[body] tk_aim_hand", c.tk_aim_hand, 0, 1);
        limit_float("[body] tk_aim_near", c.tk_aim_near, 0.0f, 0.5f, 0.15f);
        limit_float("[body] tk_aim_far", c.tk_aim_far, 0.1f, 1.0f, 0.55f);
        limit_float("[body] tk_aim_smooth", c.tk_aim_smooth, 0.0f, 0.5f, 0.05f);
        if (c.tk_aim_far < c.tk_aim_near + 0.05f)
            c.tk_aim_far = c.tk_aim_near + 0.05f;
        // 0 means "leave the game's own"; otherwise a real field of view.
        if (c.cull_fov_degrees != 0.0f)
            limit_float("[vr] cull_fov_degrees", c.cull_fov_degrees, 10.0f, 179.0f, 99.0f);
        if (c.lod_distance != 0.0f)
            limit_float("[vr] lod_distance", c.lod_distance, 1.0f, 50.0f, 0.0f);
        if (c.prop_distance != 0.0f)
            limit_float("[vr] prop_distance", c.prop_distance, 1.0f, 20.0f, 0.0f);
        limit_float("[hud] distance", c.hud_distance, 0.1f, 100.0f, 1.23f);
        limit_float("[hud] width_degrees", c.hud_width_degrees, 2.0f, 179.0f, 81.0f);
        limit_float("[hud] lock_reticle_height", c.hud_lock_reticle_height, -2.0f, 5.0f, 0.6f);
        limit_float("[hud] lock_reticle_scale", c.hud_lock_reticle_scale, 0.1f, 10.0f, 2.0f);
        limit_int("[hud] screen_fades", c.hud_screen_fades, 0, 2);
        limit_int("[hud] screen_flashes", c.hud_screen_flashes, 0, 2);
        limit_int("[hud] power_slots", c.hud_power_slots, 0, 2);
        limit_float("[hud] power_slots_width", c.hud_power_slots_width, 0.04f, 0.3f, 0.10f);
        limit_float("[hud] menu_distance", c.hud_menu_distance, 0.1f, 100.0f, 4.64f);
        limit_float("[hud] menu_width_degrees", c.hud_menu_width_degrees, 2.0f, 179.0f, 67.0f);
        // 0 means "the game's whole screen"; otherwise a real shape.
        if (c.hud_menu_aspect != 0.0f)
            limit_float("[hud] menu_aspect", c.hud_menu_aspect, 1.0f, 4.0f, 1.97f);
        if (c.hud_aspect != 0.0f)
            limit_float("[hud] aspect", c.hud_aspect, 1.0f, 4.0f, 1.65f);
        limit_float("[overlay] vr_distance", c.overlay_vr_distance, 0.3f, 5.0f, 1.0f);
        limit_float("[overlay] vr_width_degrees", c.overlay_vr_width_degrees, 10.0f, 120.0f, 38.0f);
        limit_float("[overlay] vr_yaw_degrees", c.overlay_vr_yaw_degrees, -90.0f, 90.0f, 15.0f);
        limit_float("[overlay] vr_pitch_degrees", c.overlay_vr_pitch_degrees, -60.0f, 60.0f, -10.0f);
        limit_float("[overlay] vr_open_hold", c.overlay_vr_open_hold, 0.0f, 3.0f, 0.6f);
        limit_float("[controls] rumble", m.rumble, 0.0f, 10.0f, 1.0f);
        limit_float("[controls] god_toggle_hold", m.god_toggle_hold, 0.0f, 3.0f, 0.4f);
        limit_float("[controls] view_transition_seconds", m.view_transition_seconds, 0.0f, 10.0f, 0.3f);
        limit_float("[debug] hang_exit_seconds", c.debug_hang_exit, 0.0f, 600.0f, 0.0f);
    }

    // settings_changes.h: once per file, the changes newer than its
    // [meta] settings_version, then the current number.
    void apply_setting_changes()
    {
        const int have = (int)GetPrivateProfileIntW(L"meta", L"settings_version", 0, g_path);
        if (have >= kSettingsVersion)
            return;
        for (const SettingChange& s : kSettingChanges)
        {
            if (s.version <= have)
                continue;
            wchar_t now[512]{};
            GetPrivateProfileStringW(s.section, s.key, L"\x01", now, _countof(now), g_path);
            if (now[0] == L'\x01')
                continue;   // not in the file: the new default is added as usual
            if (_wcsicmp(now, s.new_value) == 0)
                continue;
            if (s.old_value && _wcsicmp(now, s.old_value) != 0)
            {
                warn("settings update %d: kept your [%ls] %ls = %ls (the new default is %ls)",
                     s.version, s.section, s.key, now, s.new_value);
                continue;
            }
            WritePrivateProfileStringW(s.section, s.key, s.new_value, g_path);
            warn("settings update %d: [%ls] %ls = %ls (was %ls)", s.version, s.section, s.key,
                 s.new_value, now);
        }
        wchar_t text[16]{};
        swprintf_s(text, L"%d", kSettingsVersion);
        WritePrivateProfileStringW(L"meta", L"settings_version", text, g_path);
        WritePrivateProfileStringW(nullptr, nullptr, nullptr, g_path);  // flush
        warn("psyvr.ini settings_version %d -> %d", have, kSettingsVersion);
    }
    }   // namespace

    void load_config()
    {
        // PSYVR_INI: another settings file for this process only. The test
        // harness (tools\drive.ps1) starts the game with its own ini this
        // way, so the player's psyvr.ini (and their headset runtime) is never
        // replaced and nothing has to be put back if a test is not cleaned up.
        wchar_t from_env[MAX_PATH] = {};
        const DWORD env_len = GetEnvironmentVariableW(L"PSYVR_INI", from_env, MAX_PATH);
        if (env_len > 0 && env_len < MAX_PATH)
            wcscpy_s(g_path, from_env);
        else
            swprintf_s(g_path, L"%spsyvr.ini", exe_dir());

        // First run: write the whole commented file rather than letting the
        // missing keys be added one by one without their explanations.
        if (GetFileAttributesW(g_path) == INVALID_FILE_ATTRIBUTES)
        {
            HANDLE f = CreateFileW(g_path, GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
            if (f != INVALID_HANDLE_VALUE)
            {
                // Notepad-friendly line endings.
                char buffer[sizeof(kDefaultIni) * 2];
                size_t n = 0;
                for (size_t i = 0; kDefaultIni[i]; ++i)
                {
                    if (kDefaultIni[i] == 0x0A)
                        buffer[n++] = 0x0D;
                    buffer[n++] = kDefaultIni[i];
                }
                DWORD written = 0;
                WriteFile(f, buffer, (DWORD)n, &written, nullptr);
                CloseHandle(f);
                g_created_default = written == n;
            }
        }
        apply_setting_changes();
        read_all(g_config);
        g_saved = g_config;
    }

    namespace
    {
        bool g_reload_requested = false;
    }

    void config_save_setting(const wchar_t* section, const wchar_t* key,
                             const wchar_t* value)
    {
        if (!g_path[0])
            return;
        WritePrivateProfileStringW(section, key, value, g_path);
        WritePrivateProfileStringW(nullptr, nullptr, nullptr, g_path);  // flush
        g_reload_requested = true;
    }

    namespace
    {
        struct PresetKey
        {
            const wchar_t* key;
            const wchar_t* value[2];        // full body, hands only
        };
        const PresetKey kBodyPresetKeys[] = {
            { L"world_scale",   { L"1.5", L"2.01" } },
            { L"turn_deadzone", { L"46",  L"10" } },
            { L"eye_height",    { L"150", L"176" } },
            { L"hand_scale",    { L"1",   L"1.28" } },
            { L"follow_lean",   { L"0",   L"0" } },
            { L"arms",          { L"2",   L"1" } },
            { L"raz_height",    { L"1",   L"1" } },
        };
        const wchar_t* const kBodyPresetSection[2] = { L"body_full", L"body_hands" };

        // The preset in the file: it may be ahead of config() until the reload.
        BodyPreset body_preset_in_file()
        {
            return config_body_preset((int)GetPrivateProfileIntW(L"body", L"arms", g_config.body_arms, g_path));
        }
    }

    BodyPreset config_body_preset(int body_arms)
    {
        return body_arms == 1 ? BodyPresetHands : BodyPresetFull;
    }

    void config_select_body_preset(BodyPreset preset)
    {
        if (!g_path[0])
            return;
        const BodyPreset now = body_preset_in_file();
        if (preset != now)
        {
            for (const PresetKey& k : kBodyPresetKeys)
            {
                wchar_t text[64]{};
                GetPrivateProfileStringW(L"body", k.key, L"", text, _countof(text), g_path);
                if (text[0])
                    WritePrivateProfileStringW(kBodyPresetSection[now], k.key, text, g_path);
                GetPrivateProfileStringW(kBodyPresetSection[preset], k.key, k.value[preset], text,
                                         _countof(text), g_path);
                // The saved arms must still belong to this preset (a
                // hand-edited file could hold the other's).
                if (wcscmp(k.key, L"arms") == 0 && config_body_preset(_wtoi(text)) != preset)
                    wcscpy_s(text, k.value[preset]);
                WritePrivateProfileStringW(L"body", k.key, text, g_path);
            }
        }
        config_save_setting(L"controls", L"first_person_body", L"1");   // flushes, asks for the reload
    }

    void config_reset_body_preset()
    {
        if (!g_path[0])
            return;
        const BodyPreset now = body_preset_in_file();
        for (const PresetKey& k : kBodyPresetKeys)
            config_save_setting(L"body", k.key, k.value[now]);
    }


    GraphicsPreset config_graphics_preset(const Config& c)
    {
        if (c.lod_distance == 0.0f && c.prop_distance == 0.0f && c.full_detail && !c.detail_culling)
            return GraphicsQuality;
        if (c.lod_distance == 1.0f && c.prop_distance == 1.0f && !c.full_detail && c.detail_culling)
            return GraphicsPerformance;
        return GraphicsCustom;
    }

    void config_select_graphics_preset(GraphicsPreset preset)
    {
        if (preset != GraphicsQuality && preset != GraphicsPerformance)
            return;
        static const struct
        {
            const wchar_t* section;
            const wchar_t* key;
            const wchar_t* value[2];    // quality, performance
        } kKeys[] = {
            { L"vr", L"lod_distance", { L"0", L"1" } },
            { L"vr", L"prop_distance", { L"0", L"1" } },
            { L"vr", L"full_detail", { L"1", L"0" } },
            { L"vr", L"detail_culling", { L"0", L"1" } },
            // Fast fades and the screen effects stay as the game draws them
            // in both (Performance used to turn fast fades on and skip the
            // effects; fast fades is a debug aid now, 2026-12-08). The keys
            // are still written so a press undoes an older Performance
            // choice; changing them is the separate advanced toggles, and
            // the preset ignores them.
            { L"graphics", L"fast_fades", { L"0", L"0" } },
            { L"debug", L"skip_fullscreen_passes", { L"0", L"0" } },
        };
        for (const auto& k : kKeys)
            config_save_setting(k.section, k.key, k.value[preset]);
    }

    bool config_take_reload_request()
    {
        const bool r = g_reload_requested;
        g_reload_requested = false;
        return r;
    }

    void config_flush_warnings()
    {
        g_log_ready = true;
        if (g_created_default)
            log("config: psyvr.ini did not exist; wrote the commented defaults");
        for (unsigned i = 0; i < g_warning_count; ++i)
            log("config: %s", g_warnings[i]);
        g_warning_count = 0;
    }

    bool config_reload_live()
    {
        // Re-read everything into a copy, then take only what is safe to
        // change while the game runs. Device-level settings (stereo layout,
        // MSAA, window, backend, frame cap) stay as they were at start-up.
        Config n = g_config;
        read_all(n);
        g_saved = n;
        Config& c = g_config;
        unsigned changed = 0;

#define LIVE_INT(field)         if (c.field != n.field) { log("config: reload %s %d -> %d", #field, (int)c.field, (int)n.field); c.field = n.field; ++changed; }
#define LIVE_FLOAT(field)         if (c.field != n.field) { log("config: reload %s %g -> %g", #field, (double)c.field, (double)n.field); c.field = n.field; ++changed; }

        LIVE_INT(release_cursor_unfocused)
        LIVE_INT(recenter_vk)
        LIVE_INT(horizon_lock)
        LIVE_INT(sky_lock)
        LIVE_FLOAT(horizon_lock_gravity_hold)
        LIVE_FLOAT(clairvoyance_raz_scale)
        LIVE_INT(theatre_mode)
        LIVE_INT(theatre_style)
        LIVE_FLOAT(theatre_depth)
        LIVE_FLOAT(chase_radius_scale)
        LIVE_INT(zoom_input)
        LIVE_FLOAT(start_menu_zoom)
        LIVE_FLOAT(start_menu_near_limit)
        LIVE_INT(god_mode)
        LIVE_FLOAT(god_raz_height_cm)
        LIVE_FLOAT(god_distance)
        LIVE_FLOAT(god_height)
        LIVE_FLOAT(god_leash)
        LIVE_FLOAT(god_leash_height)
        LIVE_FLOAT(god_turn_speed)
        LIVE_INT(god_steer_camera)
        LIVE_INT(god_aim_with_head)
        LIVE_INT(god_pickup)
        LIVE_FLOAT(god_pickup_zone)
        LIVE_FLOAT(god_throw_scale)
        LIVE_FLOAT(god_ragdoll)
        LIVE_FLOAT(god_throw_spin)
        LIVE_INT(god_pickup_show_zone)
        LIVE_FLOAT(god_zone_gate_scale[0])
        LIVE_FLOAT(god_zone_gate_scale[1])
        LIVE_FLOAT(god_zone_gate_scale[2])
        LIVE_FLOAT(god_zone_gate_m[0])
        LIVE_FLOAT(god_zone_gate_m[1])
        LIVE_FLOAT(god_zone_gate_m[2])
        LIVE_INT(god_palm)
        LIVE_FLOAT(god_palm_tip_deg)
        LIVE_FLOAT(god_head_wiggle)
        LIVE_FLOAT(god_palm_lift_cm)
        LIVE_FLOAT(body_scale)
        LIVE_FLOAT(body_eye_height)
        LIVE_INT(body_raz_height)
        LIVE_INT(body_raise_head)
        LIVE_INT(body_hide_eye_glow)
        LIVE_FLOAT(body_eye_forward)
        LIVE_FLOAT(body_turn_deadzone)
        LIVE_FLOAT(body_turn_seconds)
        LIVE_INT(body_follow_lean)
        LIVE_INT(body_turn_raz)
        LIVE_INT(body_arms)
        LIVE_FLOAT(body_hand_scale)
        LIVE_INT(body_finger_curl)
        LIVE_FLOAT(body_thumb_up)
        LIVE_INT(body_hide_wrists)
        LIVE_INT(swat_melee)
        LIVE_INT(swat_left)
        LIVE_INT(push_melee)
        LIVE_FLOAT(push_speed)
        LIVE_INT(pound_melee)
        LIVE_INT(raise_float)
        LIVE_INT(levitate_push)
        LIVE_INT(tap_interact)
        LIVE_FLOAT(tap_distance)
        LIVE_INT(tap_clairvoyance)
        LIVE_FLOAT(tap_hold_seconds)
        LIVE_INT(fire_outstretch)
        LIVE_INT(shield_spread)
        LIVE_INT(blast_with_head)
        LIVE_INT(target_with_head)
        LIVE_FLOAT(target_cone)
        LIVE_INT(lock_follows_gaze)
        LIVE_INT(show_hands)
        LIVE_FLOAT(show_hands_scale)
        LIVE_FLOAT(ghost_hands_opacity)
        LIVE_FLOAT(fire_reach)
        LIVE_INT(melee_force_step)
        LIVE_FLOAT(melee_strike_ms)
        LIVE_FLOAT(swat_speed)
        LIVE_FLOAT(swat_cone)
        LIVE_FLOAT(swat_palm_cone)
        LIVE_FLOAT(swat_cooldown)
        LIVE_FLOAT(swat_press)
        LIVE_INT(tk_hand_aim)
        LIVE_INT(tk_aim_hand)
        LIVE_FLOAT(tk_aim_near)
        LIVE_FLOAT(tk_aim_far)
        LIVE_FLOAT(tk_aim_smooth)
        if (wcscmp(c.horizon_lock_off_levels, n.horizon_lock_off_levels) != 0)
        {
            log("config: reload horizon_lock_off_levels %ls -> %ls", c.horizon_lock_off_levels,
                n.horizon_lock_off_levels);
            wcscpy_s(c.horizon_lock_off_levels, n.horizon_lock_off_levels);
            ++changed;
        }
        if (wcscmp(c.horizon_lock_gravity_levels, n.horizon_lock_gravity_levels) != 0)
        {
            log("config: reload horizon_lock_gravity_levels %ls -> %ls", c.horizon_lock_gravity_levels,
                n.horizon_lock_gravity_levels);
            wcscpy_s(c.horizon_lock_gravity_levels, n.horizon_lock_gravity_levels);
            ++changed;
        }
        LIVE_FLOAT(theatre_distance)
        LIVE_FLOAT(theatre_width_degrees)
        LIVE_FLOAT(theatre_aspect)
        LIVE_INT(debug_skip_fullscreen)
        LIVE_INT(fast_fades)
        LIVE_INT(reduce_underwater)
        LIVE_INT(texture_pack_compat)
        LIVE_INT(loading_screens)
        LIVE_INT(live_popups)
        LIVE_FLOAT(world_scale)
        LIVE_FLOAT(cull_fov_degrees)
        LIVE_INT(detail_culling)
        LIVE_FLOAT(lod_distance)
        LIVE_FLOAT(prop_distance)
        LIVE_INT(full_detail)
        LIVE_INT(hud_enabled)
        LIVE_FLOAT(hud_distance)
        LIVE_FLOAT(hud_width_degrees)
        LIVE_FLOAT(hud_menu_distance)
        LIVE_FLOAT(hud_menu_width_degrees)
        LIVE_FLOAT(hud_menu_aspect)
        LIVE_FLOAT(hud_aspect)
        LIVE_INT(hud_world_locked)
        LIVE_INT(hud_body_locked)
        LIVE_INT(hud_lock_reticle)
        LIVE_FLOAT(hud_lock_reticle_height)
        LIVE_FLOAT(hud_lock_reticle_scale)
        LIVE_INT(hud_screen_fades)
        LIVE_INT(hud_screen_flashes)
        LIVE_INT(hud_power_slots)
        LIVE_FLOAT(hud_power_slots_width)
        LIVE_INT(hud_power_slots_glance)
        LIVE_FLOAT(overlay_vr_distance)
        LIVE_FLOAT(overlay_vr_width_degrees)
        LIVE_FLOAT(overlay_vr_yaw_degrees)
        LIVE_FLOAT(overlay_vr_pitch_degrees)
        LIVE_FLOAT(overlay_vr_open_hold)
        LIVE_INT(overlay_show_advanced)
        LIVE_INT(pointer_enabled)
        LIVE_INT(pointer_hand)
        LIVE_INT(game_brightness)
        LIVE_INT(debug_hot_reload)
        LIVE_INT(debug_show_targets)
        LIVE_INT(controls.enabled)
        LIVE_INT(controls.a)
        LIVE_INT(controls.b)
        LIVE_INT(controls.x)
        LIVE_INT(controls.y)
        LIVE_INT(controls.start)
        LIVE_INT(controls.back)
        LIVE_INT(controls.lb)
        LIVE_INT(controls.rb)
        LIVE_INT(controls.l3)
        LIVE_INT(controls.r3)
        LIVE_INT(controls.dpad_modifier)
        LIVE_FLOAT(controls.rumble)
        LIVE_FLOAT(controls.god_toggle_hold)
        LIVE_INT(controls.first_person_in_cycle)
        LIVE_INT(controls.sticks_menu)
        LIVE_INT(controls.first_person_body)
        LIVE_FLOAT(controls.view_transition_seconds)
        LIVE_INT(first_person_stays)
        LIVE_INT(camera_shake)
#undef LIVE_INT
#undef LIVE_FLOAT

        log("config: reloaded psyvr.ini, %u live setting%s changed", changed, changed == 1 ? "" : "s");
        return changed != 0;
    }
}
