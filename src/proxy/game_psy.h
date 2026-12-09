#pragma once
#include <cstdint>
#include <string>
// Everything that reads or writes Psychonauts.exe's own memory, kept in one
// place. Addresses are from the Steam build; each hook and code patch checks
// the original bytes before writing.

namespace psyvr
{
    // True when the host is the Steam Psychonauts.exe the addresses were taken
    // from (PE TimeDateStamp 0x568C5772), or another exe with the same code
    // (common/code_fingerprint.h; first called at Direct3DCreate9, before any
    // hook). Gates the calls into game functions that are not checked
    // themselves (Lua); the hooks check their own bytes.
    bool game_is_supported_build();

    // In VR, before the game creates its device: makes the game's own idea of
    // the screen size (DisplaySettings.ini beside the exe: ScreenWidth,
    // ScreenHeight, FullScreen) the VR back buffer. The game sizes its scene
    // render targets from it; at its default 800x600 the world was drawn into
    // an 800x600 target and only copied to the screen. Keeps other keys; the
    // first change keeps a copy as DisplaySettings.ini.psyvr-backup. The game
    // has read the file by then, so the size it read is also replaced in its
    // renderer (memory), before the device exists: right on this launch too.
    void game_sync_display_settings(unsigned width, unsigned height);

    // In VR, at a device Reset (the game's settings menu applies a
    // resolution): its renderer's screen size set back to the back buffer's,
    // so its targets and 2D layout are not built at the menu's size.
    void game_keep_renderer_size(unsigned width, unsigned height);

    // Optional, with Astralathe: at startup, before any level script loads,
    // writes the PsyVR Astralathe mod's Scripts/Dart_hooks.lua
    // (ModResource\PsyVR, put there by the installer) from psyvr.ini
    // [camera]: on every level start the player's onPostBeginLevel sets the
    // camera shake and cull field of view. The mod holds both every frame
    // anyway (hold_settings_frame), so without Astralathe nothing is lost;
    // skipped (logged) without the ModResource\PsyVR folder.
    void game_write_lua_mod(bool vr);

    // Once, after CreateDevice (main thread, before the game loop): code
    // patches, each checked against the exact original bytes first.
    void game_apply_patches();

    // The game's active camera (Lua GetCameraPosition / GetCameraOrientation,
    // 0x5690F0 / 0x569330, read the same place): *(*(0x78BC20) + 0x8C98),
    // world position at +0x08, orientation quaternion at +0x20. False if the
    // memory is not readable (no game object yet).
    bool game_camera_read(float pos[3], float quat[4]);

    // Lock-on (left trigger), from Raz's entity *(*(0x78BC20) + 0x818C): the
    // byte +0x184 is set while it is held, +0x80 is the target entity (kept
    // after letting go). True while held with a target: `pos` = the target's
    // position (its feet: *(target + 0x10) + 0x40, as Raz's) and `view` = the
    // active camera's world -> view matrix (+0x50, rows, row vectors), the
    // one this frame's 3D was drawn with. Game thread.
    bool game_lock_target(float pos[3], float view[4][4]);

    // The level now loaded, as the game names it (Lua GetCurrentLevelName,
    // 0x5B4DE0: the string at *(0x78BC20) + 0x989A). Empty when unknown.
    const char* game_level_name();

    // The player's controls are paused (Lua ControlsArePaused, 0x5BA210: the
    // counter at 0x78BB14 above 0): menus over gameplay, cutscenes.
    bool game_controls_paused();

    // Per frame, from the swap chain Present.
    void game_frame();

    // Theatre ([theatre] mode, psy_theatre.h): whether it shows for the frame
    // being drawn (decided at Present, for the next frame). Mode 1 counts a
    // cutscene when the camera the game draws with, *(game + 0x8C98), is the
    // script camera (type *(int*)camera == 1, kCAMERA_SCRIPT); rail (3) and
    // sphere (5) cameras are gameplay. Any thread.
    bool game_theatre_showing();
    // [body] show_hands = 2: the ghost hands (vr_hands.h) are drawn this
    // frame (a view other than first person in Raz's body, gameplay).
    bool game_ghost_hands_wanted();
    // The game is paused under a popup or a menu (bit 0 of game + 0x9036:
    // item and tutorial boxes, the pause notebook; not the item wheel).
    // With [vr] live_popups the world is still drawn then, but it counts as
    // a menu: the menu screen, the pointer, no hands or gestures.
    bool game_paused_popup();
    // How many times it has opened; a change places the window again.
    unsigned game_theatre_open_count();
    // While it shows: the eyes the stereo draws with (psy_theatre.h). False
    // when it does not show.
    struct TheatreEyes;
    bool game_theatre_eyes(TheatreEyes* out);
    // A loading screen is being drawn: the calling thread is not the one the
    // VR session submits from (the game's loader thread draws and presents
    // loading screens, docs/findings.md 2026-11-17). False before VR runs.
    bool game_loading_screen();
    // Clairvoyance is on: the view is another character's (game + 0x8463,
    // or + 0x8464 for a scripted cloud; docs/findings.md 2026-11-30).
    bool game_clairvoyance_active();
    // [debug] show_targets: the last target pick by the head (first person,
    // [body] target_with_head) and its candidates, in room metres (as
    // vr_head_in_room_metres), each at its point nearest the line of sight.
    // state: 0 dropped (outside the cone), 1 in the cone, 2 picked, 3 no
    // candidate was in the cone (the game's own choice). False when no head
    // pick happened in the last half second.
    const unsigned kTargetDebugMax = 32;
    struct TargetDebugRoom
    {
        unsigned count = 0;
        float cone_deg = 0.0f;
        float room[kTargetDebugMax][3] = {};
        unsigned char state[kTargetDebugMax] = {};
    };
    bool game_target_debug(TargetDebugRoom* out);
    // [god] pickup_show_zone: god mode pick-up's grab column in the room
    // (metres, as vr_head_in_room_metres): its bottom and top centres, the
    // room directions of the world's x and z (its rings lie in them), its
    // radius, and 0 idle, 1 a hand in it, 2 held. False when not shown.
    struct PickupZoneRoom
    {
        float bottom[3] = {};
        float top[3] = {};
        float axis_x[3] = {};
        float axis_z[3] = {};
        float radius = 0.0f;
        int state = 0;
        // The hands' contact points (room metres) and their kind: 0 a
        // hand's point not in use, 1 the one in use, 2 a palm's centre.
        static const unsigned kMaxPoints = 20;
        unsigned points = 0;
        float point[kMaxPoints][3] = {};
        unsigned char kind[kMaxPoints] = {};
    };
    bool game_pickup_zone(PickupZoneRoom* out);
    // God mode now: how tall Raz looks (cm), the world's scale (times
    // smaller than life) and the grab zone's radius (metres at his size).
    // False outside god mode.
    bool game_god_scale(float* raz_cm, float* scale, float* zone_m);
    // [vr] sky_lock: for a sky draw (drawn round the camera), a rotation of
    // game view space (D3D view, row vectors) applied before the eyes' own
    // view, so the sky is shown at its held heading (game_psy.cpp sky_frame).
    // False when the sky is drawn as everything else is.
    struct Mat4;
    bool game_sky_correction(Mat4* out);

    // Addresses of the game's stored XInput GetState / SetState function
    // pointers, for the VR pad hook (vr_pad.cpp): the exe's import slots for
    // xinput1_3, made writable. nullptr = not the expected exe, no hook.
    void* game_xinput_get_state_slot();
    void* game_xinput_set_state_slot();

    // Asks the game's Lua for this step of the melee combo ('a' right chop,
    // 'b' left chop, 'c' push) on the next melee press; 0 takes the request
    // back. False if it cannot (no Lua hook: needs Astralathe and the PsyVR
    // mod folder).
    bool game_melee_step(char step);
    // Control pipe: "melee a|b|c|d" does what that gesture does (d = both
    // hands pushed down: the ground pound, only with the Lua hook).
    std::string game_melee_command(const char* step);
    // Control pipe: Levitation without a button (levitate on|off|status).
    std::string game_levitate_command(const char* arg);
    // Control pipe: god mode's pick-up (pickup): held or not, Raz's feet and
    // the grab ball's centre (world), and that centre in the room (metres,
    // OpenXR axes as the pipe's `hand`: +z back) for a scripted hand.
    std::string game_pickup_status();
    // The pipe's lua <source>: runs the source in the game's Lua VM
    // (lua_dostring, at the frame boundary). For tests, e.g. giving Raz a
    // power in a level loaded without a save.
    std::string game_lua(const char* source);

    // Levels (the overlay's Levels section): jump from a loaded save to the
    // start of a world, keeping the save's progress (powers, rank, items and
    // story flags travel with Global.levelScript:loadNewLevel). Before a jump
    // the game's level-load autosave (always slot 0) is turned off until the
    // game restarts, so a jump never replaces a save; manual saves still work.
    struct LevelEntry
    {
        const char* code;   // loadNewLevel's level code (docs/LEVELS.md)
        const char* name;
    };
    const LevelEntry* game_levels(unsigned* count);
    // Why nothing can be done now (main menu, loading ...), or nullptr.
    const char* game_levels_blocked();
    // Any thread; done at the next game frame: 1 + index into game_levels()
    // = jump there, -1 = all powers, -2 = the global items (given again after
    // every later level load this session, as some exist only in the camp
    // and the asylum).
    void game_levels_request(int what);
    // The autosave has been turned off (by a jump or [debug] autosave = 0).
    bool game_autosave_off();
    // The pipe's `peek <where> <dwords>`, for research: `where` is a hex
    // address or raz / mesh (Raz's entity, his mesh instance) with an
    // optional +hex offset.
    std::string game_peek(const char* where, unsigned count);
    // The pipe's `poke <where> <hex dword>`, for research: writes one dword
    // (also into read-only data, e.g. a constant).
    std::string game_poke(const char* where, const char* hex_value);
}
