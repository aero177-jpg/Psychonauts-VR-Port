// Offline checks of the settings loader: the commented file written on first
// run, the defaults it reads back, clamping of bad values, and the live
// reload keeping start-up-only settings. Works in the folder of the test
// executable (psyvr.ini there), never in the game's.

#include "../common/config.h"
#include "../common/log.h"
#include "../common/settings_changes.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <windows.h>

using namespace psyvr;

namespace
{
    int g_checks = 0, g_failed = 0;

    void check(bool ok, const char* what, int line)
    {
        ++g_checks;
        if (!ok)
        {
            ++g_failed;
            std::printf("FAIL  %s  (configtest.cpp:%d)\n", what, line);
        }
    }
#define CHECK(c) check((c), #c, __LINE__)

    std::wstring ini_path()
    {
        return std::wstring(exe_dir()) + L"psyvr.ini";
    }

    void write_ini(const char* text)
    {
        FILE* f = nullptr;
        _wfopen_s(&f, ini_path().c_str(), L"wb");
        if (f)
        {
            std::fwrite(text, 1, std::strlen(text), f);
            std::fclose(f);
        }
    }

    std::string read_ini()
    {
        std::string out;
        FILE* f = nullptr;
        _wfopen_s(&f, ini_path().c_str(), L"rb");
        if (!f)
            return out;
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
            out.append(buf, n);
        std::fclose(f);
        return out;
    }
}

int main()
{
    DeleteFileW(ini_path().c_str());

    // --- first run: a commented file, and the defaults -------------------
    load_config();
    const std::string created = read_ini();
    CHECK(!created.empty());
    CHECK(created.rfind("; psyvr.ini", 0) == 0);                 // starts with the header
    CHECK(created.find("\r\n") != std::string::npos);            // Notepad line endings
    CHECK(created.find("cull_fov_degrees = 99") != std::string::npos);
    CHECK(created.find("; live: game units per metre") != std::string::npos);


    // --- bad values are clamped, not trusted -----------------------------
    write_ini(
        "[window]\r\nwidth=-5\r\nheight=999999\r\n"
        "[graphics]\r\nmsaa=64\r\nmax_frame_rate=100000\r\nvsync=7\r\n"
        "[vr]\r\nworld_scale=0\r\ncull_fov_degrees=3\r\nrecenter_key=banana\r\n"
        "[hud]\r\ndistance=500\r\nwidth_degrees=0.5\r\n"
        "[controls]\r\na=nonsense\r\nrumble=99\r\ngod_toggle_hold=9\r\n");
    load_config();
    CHECK(config().window_width == 0);
    CHECK(config().window_height == 16384);
    CHECK(config().msaa == 16);
    CHECK(config().max_frame_rate == 1000);
    CHECK(config().vsync == 1);
    CHECK(config().world_scale == 1.0f);
    CHECK(config().cull_fov_degrees == 10.0f);
    CHECK(config().recenter_vk == 0x77);                         // unknown name: the default
    CHECK(config().hud_distance == 100.0f);
    CHECK(config().hud_width_degrees == 2.0f);
    CHECK(config().controls.a == SrcRightPrimary);               // unknown source: the default
    CHECK(config().controls.rumble == 10.0f);
    CHECK(config().controls.god_toggle_hold == 3.0f);

    // [vr] horizon_lock: off / auto / on, numbers too, old 1 = auto, live
    write_ini("[vr]\r\n");
    load_config();
    CHECK(config().horizon_lock == Config::HorizonAuto);
    CHECK(read_ini().find("horizon_lock=auto") != std::string::npos);
    write_ini("[vr]\r\nhorizon_lock=1\r\n");
    load_config();
    CHECK(config().horizon_lock == Config::HorizonAuto);
    write_ini("[vr]\r\nhorizon_lock=0\r\n");
    load_config();
    CHECK(config().horizon_lock == Config::HorizonOff);
    write_ini("[vr]\r\nhorizon_lock=ON\r\n");
    load_config();
    CHECK(config().horizon_lock == Config::HorizonOn);
    write_ini("[vr]\r\nhorizon_lock=sometimes\r\n");
    load_config();
    CHECK(config().horizon_lock == Config::HorizonAuto);
    write_ini("[vr]\r\nhorizon_lock=off\r\n");
    CHECK(config_reload_live());
    CHECK(config().horizon_lock == Config::HorizonOff);

    // [pointer] enabled / hand (left / right, numbers too), [graphics]
    // game_brightness: defaults on, right; all live
    write_ini("[pointer]\r\n[graphics]\r\n");
    load_config();
    CHECK(config().pointer_enabled);
    CHECK(config().pointer_hand == 1);
    CHECK(config().game_brightness);
    CHECK(read_ini().find("hand=right") != std::string::npos);
    write_ini("[pointer]\r\nhand=LEFT\r\n");
    load_config();
    CHECK(config().pointer_hand == 0);
    write_ini("[pointer]\r\nhand=both\r\n");
    load_config();
    CHECK(config().pointer_hand == 1);
    write_ini("[pointer]\r\nenabled=0\r\nhand=0\r\n[graphics]\r\ngame_brightness=0\r\n");
    CHECK(config_reload_live());
    CHECK(!config().pointer_enabled);
    CHECK(config().pointer_hand == 0);
    CHECK(!config().game_brightness);

    // [debug] hot_reload: default off, live
    write_ini("[debug]\r\n");
    load_config();
    CHECK(!config().debug_hot_reload);
    write_ini("[debug]\r\nhot_reload=1\r\n");
    CHECK(config_reload_live());
    CHECK(config().debug_hot_reload);

    // [debug] control_pipe: default off
    write_ini("[debug]\r\n");
    load_config();
    CHECK(!config().debug_control_pipe);
    write_ini("[debug]\r\ncontrol_pipe=1\r\n");
    load_config();
    CHECK(config().debug_control_pipe);

    // [debug] show_astralathe_console: default off (the console is hidden)
    write_ini("[debug]\r\n");
    load_config();
    CHECK(!config().debug_astralathe_console);
    write_ini("[debug]\r\nshow_astralathe_console=1\r\n");
    load_config();
    CHECK(config().debug_astralathe_console);

    // [debug] autosave: default on (the game's own); tests turn it off
    write_ini("[debug]\r\n");
    load_config();
    CHECK(config().debug_autosave);
    write_ini("[debug]\r\nautosave=0\r\n");
    load_config();
    CHECK(!config().debug_autosave);

    // cull_fov_degrees = 0 is meaningful (leave the game's own), not an error
    write_ini("[vr]\r\ncull_fov_degrees=0\r\n");
    load_config();
    CHECK(config().cull_fov_degrees == 0.0f);

    // [vr] detail_culling: off by default (everything drawn), 1 = the game's own
    write_ini("[vr]\r\n");
    load_config();
    CHECK(!config().detail_culling);
    write_ini("[vr]\r\ndetail_culling=1\r\n");
    load_config();
    CHECK(config().detail_culling);
    // [vr] lod_distance: 0 by default (always full), else 1 .. 50;
    // [vr] full_detail on by default.
    write_ini("[vr]\r\n");
    load_config();
    CHECK(config().lod_distance == 0.0f);
    CHECK(config().prop_distance == 0.0f);
    CHECK(config().full_detail);
    // [vr] prop_distance: 0 by default (never unloaded), else 1 .. 20.
    write_ini("[vr]\r\nlod_distance=4\r\nfull_detail=0\r\n");
    load_config();
    CHECK(config().lod_distance == 4.0f);
    CHECK(!config().full_detail);
    write_ini("[vr]\r\nlod_distance=0.5\r\nprop_distance=0\r\n");
    load_config();
    CHECK(config().lod_distance == 1.0f);
    CHECK(config().prop_distance == 0.0f);
    write_ini("[vr]\r\nprop_distance=40\r\n");
    load_config();
    CHECK(config().prop_distance == 20.0f);
    // The Quality / Performance buttons: the defaults are Quality, each
    // writes its keys, and any other mix is Custom. Fast fades and screen
    // effects stay as the game draws them in both, and changing them by hand
    // keeps the preset.
    CHECK(config_graphics_preset(Config{}) == GraphicsQuality);
    config_select_graphics_preset(GraphicsPerformance);
    load_config();
    CHECK(config_graphics_preset(config()) == GraphicsPerformance);
    CHECK(config().lod_distance == 1.0f && config().prop_distance == 1.0f);
    CHECK(!config().full_detail && config().detail_culling);
    CHECK(!config().fast_fades && !config().debug_skip_fullscreen);
    config_save_setting(L"debug", L"skip_fullscreen_passes", L"1");
    config_save_setting(L"graphics", L"fast_fades", L"1");
    load_config();
    CHECK(config_graphics_preset(config()) == GraphicsPerformance);
    config_save_setting(L"vr", L"prop_distance", L"3");
    load_config();
    CHECK(config_graphics_preset(config()) == GraphicsCustom);
    config_select_graphics_preset(GraphicsQuality);
    load_config();
    CHECK(config_graphics_preset(config()) == GraphicsQuality);
    write_ini("[vr]\r\n");
    load_config();
    // [graphics] fast_fades: off by default, 1 turns it on.
    CHECK(!config().fast_fades);
    write_ini("[graphics]\r\nfast_fades=1\r\n[meta]\r\nsettings_version=1\r\n");
    load_config();
    CHECK(config().fast_fades);
    // ...and a file from before the update has the old default turned off.
    write_ini("[graphics]\r\nfast_fades=1\r\n");
    load_config();
    CHECK(!config().fast_fades);
    // [graphics] reduce_underwater_effects: on by default, 0 turns it off.
    write_ini("[graphics]\r\n");
    load_config();
    CHECK(config().reduce_underwater);
    write_ini("[graphics]\r\nreduce_underwater_effects=0\r\n");
    load_config();
    CHECK(!config().reduce_underwater);
    // [vr] horizon_lock_gravity_hold: 50 degrees by default, clamped 0..180.
    write_ini("[vr]\r\n");
    load_config();
    CHECK(config().horizon_lock_gravity_hold == 50.0f);
    write_ini("[vr]\r\nhorizon_lock_gravity_hold=0\r\n");
    load_config();
    CHECK(config().horizon_lock_gravity_hold == 0.0f);
    write_ini("[vr]\r\nhorizon_lock_gravity_hold=500\r\n");
    load_config();
    CHECK(config().horizon_lock_gravity_hold == 180.0f);
    // [graphics] texture_pack_compat: on by default, 0 turns it off.
    write_ini("[graphics]\r\n");
    load_config();
    CHECK(config().texture_pack_compat);
    write_ini("[graphics]\r\ntexture_pack_compat=0\r\n");
    load_config();
    CHECK(!config().texture_pack_compat);
    // [vr] loading_screens: 2 (auto) by default, kept to 0..2.
    write_ini("[vr]\r\n");
    load_config();
    CHECK(config().loading_screens == 2);
    write_ini("[vr]\r\nloading_screens=5\r\n");
    load_config();
    CHECK(config().loading_screens == 2);
    write_ini("[vr]\r\nloading_screens=0\r\n");
    load_config();
    CHECK(config().loading_screens == 0);

    // [hud] menu screen: defaults, clamps, menu_aspect = 0 (whole screen) kept
    write_ini("[hud]\r\n");
    load_config();
    CHECK(config().hud_menu_distance == 4.64f);
    CHECK(config().hud_menu_width_degrees == 67.0f);
    CHECK(config().hud_menu_aspect == 1.97f);
    CHECK(config().hud_aspect == 1.65f);                         // gameplay HUD: the game's 4:3 layout
    write_ini("[hud]\r\nmenu_distance=500\r\nmenu_width_degrees=0.5\r\nmenu_aspect=99\r\n");
    load_config();
    CHECK(config().hud_menu_distance == 100.0f);
    CHECK(config().hud_menu_width_degrees == 2.0f);
    CHECK(config().hud_menu_aspect == 4.0f);
    write_ini("[hud]\r\nmenu_distance=0\r\nmenu_width_degrees=500\r\nmenu_aspect=0.5\r\n");
    load_config();
    CHECK(config().hud_menu_distance == 0.1f);
    CHECK(config().hud_menu_width_degrees == 179.0f);
    CHECK(config().hud_menu_aspect == 1.0f);                      // nonzero below the floor: clamped up
    write_ini("[hud]\r\nmenu_aspect=0\r\n");
    load_config();
    CHECK(config().hud_menu_aspect == 0.0f);                      // 0 is meaningful, not an error
    write_ini("[hud]\r\nmenu_distance=3\r\nmenu_width_degrees=60\r\nmenu_aspect=2\r\n");
    CHECK(config_reload_live());                                  // all three are live
    CHECK(config().hud_menu_distance == 3.0f);
    CHECK(config().hud_menu_width_degrees == 60.0f);
    CHECK(config().hud_menu_aspect == 2.0f);

    // [hud] body_locked: on by default, live
    write_ini("[hud]\r\n");
    load_config();
    CHECK(config().hud_body_locked);
    write_ini("[hud]\r\nbody_locked=0\r\n");
    CHECK(config_reload_live());
    CHECK(!config().hud_body_locked);

    // [body] presets: the defaults are Hands only; each keeps its own changes.
    write_ini("[body]\r\n[controls]\r\nfirst_person_body=0\r\n");
    load_config();
    CHECK(config_body_preset(config().body_arms) == BodyPresetHands);
    CHECK(config().body_scale == 2.01f && config().body_turn_deadzone == 10.0f);
    CHECK(config().body_eye_height == 176.0f && config().body_hand_scale == 1.28f);
    config_save_setting(L"body", L"eye_height", L"200");
    config_select_body_preset(BodyPresetFull);
    config_reload_live();
    CHECK(config().controls.first_person_body);
    CHECK(config().body_arms == 2 && !config().body_follow_lean);
    CHECK(config().body_raz_height);
    CHECK(config().body_scale == 1.5f && config().body_turn_deadzone == 46.0f);
    CHECK(config().body_eye_height == 150.0f && config().body_hand_scale == 1.0f);
    config_save_setting(L"body", L"eye_height", L"111");
    config_save_setting(L"body", L"arms", L"0");                  // IK arms off stays with Full body
    config_save_setting(L"body", L"raz_height", L"0");            // ...and so does Raz's height
    config_select_body_preset(BodyPresetHands);
    config_reload_live();
    CHECK(config().body_arms == 1 && config().body_eye_height == 200.0f);
    CHECK(config().body_raz_height);
    config_select_body_preset(BodyPresetHands);                   // again: nothing changes
    config_reload_live();
    CHECK(config().body_eye_height == 200.0f);
    config_reset_body_preset();
    config_reload_live();
    CHECK(config().body_arms == 1 && config().body_eye_height == 176.0f);
    config_select_body_preset(BodyPresetFull);
    config_reload_live();
    CHECK(config().body_arms == 0 && config().body_eye_height == 111.0f && !config().body_raz_height);
    config_reset_body_preset();
    config_reload_live();
    CHECK(config().body_arms == 2 && config().body_raz_height);

    // [body] follow_lean and the telekinesis hand aim: defaults, clamp, live
    write_ini("[body]\r\n");
    load_config();
    CHECK(!config().body_follow_lean);
    CHECK(config().body_turn_raz);
    CHECK(config().tk_hand_aim);
    CHECK(config().tk_aim_hand == 1);
    CHECK(config().tk_aim_near == 0.15f);
    CHECK(config().tk_aim_far == 0.55f);
    CHECK(config().tk_aim_smooth == 0.05f);
    write_ini("[body]\r\ntk_aim_far=5\r\ntk_aim_near=-1\r\ntk_aim_hand=7\r\ntk_aim_smooth=9\r\n");
    load_config();
    CHECK(config().tk_aim_far == 1.0f);
    CHECK(config().tk_aim_near == 0.0f);
    CHECK(config().tk_aim_hand == 1);
    CHECK(config().tk_aim_smooth == 0.5f);
    // The longest throw stays beyond the shortest.
    write_ini("[body]\r\ntk_aim_near=0.4\r\ntk_aim_far=0.2\r\n");
    load_config();
    CHECK(config().tk_aim_near == 0.4f);
    CHECK(config().tk_aim_far > 0.44f && config().tk_aim_far < 0.46f);
    write_ini("[body]\r\nfollow_lean=1\r\nturn_raz=0\r\ntk_hand_aim=0\r\ntk_aim_near=0.15\r\ntk_aim_far=0.4\r\ntk_aim_hand=0\r\n");
    CHECK(config_reload_live());
    CHECK(config().body_follow_lean);
    CHECK(!config().body_turn_raz);
    CHECK(!config().tk_hand_aim);
    CHECK(config().tk_aim_far == 0.4f);
    CHECK(config().tk_aim_hand == 0);

    // [hud] lock_reticle / lock_reticle_height: defaults, clamp, live
    write_ini("[hud]\r\n");
    load_config();
    CHECK(config().hud_lock_reticle);
    CHECK(config().hud_lock_reticle_height == 0.6f);
    CHECK(config().hud_lock_reticle_scale == 2.0f);
    write_ini("[hud]\r\nlock_reticle_height=9\r\nlock_reticle_scale=50\r\n");
    load_config();
    CHECK(config().hud_lock_reticle_height == 5.0f);
    CHECK(config().hud_lock_reticle_scale == 10.0f);
    write_ini("[hud]\r\nlock_reticle=0\r\nlock_reticle_height=1.2\r\nlock_reticle_scale=3\r\n");
    CHECK(config_reload_live());
    CHECK(!config().hud_lock_reticle);
    CHECK(config().hud_lock_reticle_height == 1.2f);
    CHECK(config().hud_lock_reticle_scale == 3.0f);

    // [hud] screen_fades / screen_flashes: defaults, clamp, live
    write_ini("[hud]\r\n");
    load_config();
    CHECK(config().hud_screen_fades == 1);
    CHECK(config().hud_screen_flashes == 2);
    write_ini("[hud]\r\nscreen_fades=7\r\nscreen_flashes=-1\r\n");
    load_config();
    CHECK(config().hud_screen_fades == 2);
    CHECK(config().hud_screen_flashes == 0);
    write_ini("[hud]\r\nscreen_fades=0\r\nscreen_flashes=1\r\n");
    CHECK(config_reload_live());
    CHECK(config().hud_screen_fades == 0);
    CHECK(config().hud_screen_flashes == 1);

    // [hud] power_slots: defaults, clamps, live
    write_ini("[hud]\r\n");
    load_config();
    CHECK(config().hud_power_slots == 2);
    CHECK(config().hud_power_slots_width == 0.10f);
    CHECK(config().hud_power_slots_glance);
    write_ini("[hud]\r\npower_slots=5\r\npower_slots_width=2\r\n");
    load_config();
    CHECK(config().hud_power_slots == 2);
    CHECK(config().hud_power_slots_width == 0.3f);
    write_ini("[hud]\r\npower_slots=1\r\npower_slots_width=0.08\r\npower_slots_glance=0\r\n");
    CHECK(config_reload_live());
    CHECK(config().hud_power_slots == 1);
    CHECK(config().hud_power_slots_width == 0.08f);
    CHECK(!config().hud_power_slots_glance);

    // Camera shake applies live. Resolution and MSAA wait for a restart:
    // config() keeps the running values, config_saved() the file's.
    write_ini("[camera]\r\ncamera_shake=0\r\n[vr]\r\nresolution_scale=1\r\n[graphics]\r\nmsaa=2\r\n");
    load_config();
    CHECK(!config().camera_shake);
    write_ini("[camera]\r\ncamera_shake=1\r\n[vr]\r\nresolution_scale=0.75\r\n[graphics]\r\nmsaa=4\r\n");
    CHECK(config_reload_live());
    CHECK(config().camera_shake);
    CHECK(config().resolution_scale == 1.0f && config().msaa == 2);
    CHECK(config_saved().resolution_scale == 0.75f && config_saved().msaa == 4);

    // [overlay] the settings panel in the headset: defaults, clamps, live
    write_ini("[overlay]\r\n");
    load_config();
    CHECK(config().overlay_vr_distance == 1.0f);
    CHECK(config().overlay_vr_width_degrees == 38.0f);
    CHECK(config().overlay_vr_yaw_degrees == 15.0f);
    CHECK(config().overlay_vr_pitch_degrees == -10.0f);
    CHECK(config().overlay_vr_open_hold == 0.6f);
    CHECK(config().controls.sticks_menu == true);
    write_ini("[overlay]\r\nvr_distance=50\r\nvr_width_degrees=500\r\nvr_yaw_degrees=500\r\nvr_pitch_degrees=500\r\nvr_open_hold=50\r\n");
    load_config();
    CHECK(config().overlay_vr_distance == 5.0f);
    CHECK(config().overlay_vr_width_degrees == 120.0f);
    CHECK(config().overlay_vr_yaw_degrees == 90.0f);
    CHECK(config().overlay_vr_pitch_degrees == 60.0f);
    CHECK(config().overlay_vr_open_hold == 3.0f);
    write_ini("[overlay]\r\nvr_distance=0\r\nvr_width_degrees=1\r\nvr_yaw_degrees=-500\r\nvr_pitch_degrees=-500\r\nvr_open_hold=-1\r\n");
    load_config();
    CHECK(config().overlay_vr_distance == 0.3f);
    CHECK(config().overlay_vr_width_degrees == 10.0f);
    CHECK(config().overlay_vr_yaw_degrees == -90.0f);
    CHECK(config().overlay_vr_pitch_degrees == -60.0f);
    CHECK(config().overlay_vr_open_hold == 0.0f);
    write_ini("[overlay]\r\nvr_distance=2.5\r\nvr_width_degrees=70\r\nvr_yaw_degrees=-30\r\nvr_pitch_degrees=15\r\nvr_open_hold=1.5\r\n[controls]\r\nsticks_menu=0\r\n");
    CHECK(config_reload_live());                                  // all are live
    CHECK(config().overlay_vr_distance == 2.5f);
    CHECK(config().overlay_vr_width_degrees == 70.0f);
    CHECK(config().overlay_vr_yaw_degrees == -30.0f);
    CHECK(config().overlay_vr_pitch_degrees == 15.0f);
    CHECK(config().overlay_vr_open_hold == 1.5f);
    CHECK(config().controls.sticks_menu == false);

    // --- live reload keeps start-up-only settings ------------------------
    write_ini("[graphics]\r\nmsaa=4\r\n[vr]\r\nworld_scale=100\r\ncull_fov_degrees=110\r\n");
    load_config();
    CHECK(config().msaa == 4);
    write_ini("[graphics]\r\nmsaa=2\r\n[vr]\r\nworld_scale=50\r\ncull_fov_degrees=110\r\n");
    CHECK(config_reload_live());
    CHECK(config().world_scale == 50.0f);                        // live: applied
    CHECK(config().msaa == 4);                                   // start-up only: kept

    // --- settings updates (settings_changes.h) ---------------------------
    {
        char want[64];
        std::snprintf(want, sizeof(want), "settings_version = %d\r\n", kSettingsVersion);
        CHECK(created.find(want) != std::string::npos);          // the sample is current
    }
    // An old file (no settings_version) with the old default: changed, once.
    write_ini("[vr]\r\nhorizon_lock_off_levels=STMU MM\r\n");
    load_config();
    CHECK(wcscmp(config().horizon_lock_off_levels, L"STMU SACU MM") == 0);
    CHECK(GetPrivateProfileIntW(L"meta", L"settings_version", 0, ini_path().c_str()) == kSettingsVersion);
    // The player's own value is kept.
    write_ini("[vr]\r\nhorizon_lock_off_levels=MM\r\n");
    load_config();
    CHECK(wcscmp(config().horizon_lock_off_levels, L"MM") == 0);
    // A file already at the current number is left alone.
    {
        char text[160];
        std::snprintf(text, sizeof(text),
                      "[vr]\r\nhorizon_lock_off_levels=STMU MM\r\n[meta]\r\nsettings_version=%d\r\n",
                      kSettingsVersion);
        write_ini(text);
    }
    load_config();
    CHECK(wcscmp(config().horizon_lock_off_levels, L"STMU MM") == 0);

    DeleteFileW(ini_path().c_str());
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
