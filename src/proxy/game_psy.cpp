#include "game_psy.h"
#include "control.h"
#include "../common/config.h"
#include "../common/log.h"
#include "../common/code_fingerprint.h"
#include "../vr/vr_session.h"
#include "../vr/vr_pad.h"
#include "../vr/xr_runtime.h"
#include "../vr/vr_submit.h"
#include "overlay.h"
#include "../vr/hud.h"
#include "../vr/god_frame.h"
#include "../vr/god_pluck.h"
#include "../vr/vr_hands.h"
#include "../vr/psy_theatre.h"
#include "../vr/stereo.h"
#include "../vr/menu_pointer.h"
#include "logic_host.h"
#include "hook.h"
#include <intrin.h>
#include <xinput.h>
#include <cmath>
#include <cwctype>
#include <cstdlib>

#include <windows.h>
#include <psapi.h>
#include <cstring>
#include <cstdio>
#include <cstdarg>
#include <share.h>
#include <string>
#include <vector>

// Everything that touches Psychonauts.exe's memory. The addresses are from the
// Steam build (Psychonauts.exe, PE TimeDateStamp 0x568C5772); every hook and
// patch checks the original bytes before it writes, so another build is left
// alone rather than corrupted. Another copy whose code is the same (a DRM-free
// exe of the same compile) is recognised by common/code_fingerprint.h.

namespace psyvr
{
    namespace
    {
        int hex_digit(char c)
        {
            if (c >= '0' && c <= '9')
                return c - '0';
            if (c >= 'A' && c <= 'F')
                return c - 'A' + 10;
            return -1;
        }

        // Every fingerprint site holds the Steam build's bytes. Before any
        // hook of ours is written (game_check_build, at Direct3DCreate9).
        int fingerprint_matches_seh()
        {
            __try
            {
                int matched = 0;
                for (const CodeSite& site : kCodeFingerprint)
                {
                    const auto* p = reinterpret_cast<const unsigned char*>(static_cast<uintptr_t>(site.va));
                    bool same = true;
                    for (int i = 0; i < 16 && same; ++i)
                        same = p[i] == ((hex_digit(site.hex[2 * i]) << 4) | hex_digit(site.hex[2 * i + 1]));
                    matched += same ? 1 : 0;
                }
                return matched;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -1;
            }
        }

        unsigned exe_stamp_seh()
        {
            __try
            {
                const auto* base = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
                const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
                const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
                return nt->FileHeader.TimeDateStamp;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
        }
    }

    bool game_is_supported_build()
    {
        // 1 = the Steam build, 2 = the same code under another stamp.
        static int known = -1;
        if (known < 0)
        {
            const unsigned stamp = exe_stamp_seh();
            const int total = (int)(sizeof(kCodeFingerprint) / sizeof(kCodeFingerprint[0]));
            const int matched = fingerprint_matches_seh();
            known = stamp == 0x568C5772u ? 1 : matched == total ? 2 : 0;
            log("game: Psychonauts.exe build stamp 0x%08X, %d of %d code sites match the Steam build: %s", stamp,
                matched < 0 ? 0 : matched, total,
                known == 1 ? "the Steam build"
                : known == 2 ? "same code as the Steam build (another copy, e.g. DRM-free): supported"
                             : "a different build; game patches whose code differs are skipped");
        }
        return known > 0;
    }

    namespace
    {
        void god_install();     // god mode's chase camera hook, below
        void detail_install();  // screen-size detail culling correction, below
        void pointer_install(); // the menu pointer's mouse movement, below
        void movie_install();   // video playback, for the theatre, below
        void live_popups_install();
        void live_popups_frame();
        void body_install();    // the first-person body's entity update hook, at the end
        void swat_frame();      // the swat gesture (melee), at the end
        void float_frame();     // the raised hand holding the float button, at the end
        void lev_install();     // levitation without a button: its button check hook, at the end
        void lev_frame();       // levitation without a button: when to get off, at the end
        void pickup_lua_frame();    // god mode's pick-up: its Lua at the frame boundary, below
        void blast_room_to_world(const float r[3], float out[3]);   // a room point in the world, at the end
        void tap_frame();      // a hand tapping the headset: Y, at the end
        void clairvoyance_frame();  // the held tap's clairvoyance: its follow-up log, at the end
        int control_handler_id_seh();
        void fire_frame();      // the left arm held out: Firestarting, at the end
        void shield_frame();    // the hands swept apart: Shield, held while apart, at the end
        bool shield_gesture(unsigned n, float speed);   // the sweep seen (swat_frame): try to raise it
        bool gestures_allowed();    // gameplay in VR: not a menu, the theatre or the settings panel
        bool hands_allowed();       // the same, without god mode's pick-up's pause of gestures
        bool raz_locked_on_seh();
        bool lev_gesture(unsigned n, float speed);  // the push down on the ground, at the end
        bool raz_action_state_seh(char* buf, size_t size);
        bool in_air_state(const char* s);
        void tk_aim_frame();    // telekinesis aimed by hand: ends the aim when the claw lets go
        void tk_install();      // telekinesis aimed by hand: the aim stick hook, at the end
        void blast_install();   // a psi blast with no target aimed by the head, at the end
        void target_install();  // targets picked by where the head looks in first person, at the end
        void lock_follow_frame();   // a held lock-on moves to the target looked at, first person

        // First person in Raz's body ([controls] first_person_body): chosen in
        // the view switch (game thread, game_frame); while it is chosen the
        // chase camera stays in its normal mode (the game draws Raz) and
        // god_frame puts the eyes in his head (kGodViewBody). g_body_drawn:
        // the last chase update showed it, so his head is hidden.
        bool g_body_view = false;
        volatile LONG g_body_drawn = 0;
        // Set by the chase hook when it shows the view as one of ours
        // (chase_view >= 0), taken by Raz's update each frame. A level
        // script's camera of its own (Lair of the Lungfish's boss view: a
        // chase camera the hook does not drive, or one attached to an
        // entity) leaves it unset while the game draws with it.
        volatile LONG g_chase_ours = 0;

        // A melee gesture's aim (docs/findings.md 2026-12-03, "The ghost
        // arm's drift"): for kMeleeAimMs after a swat or push in first person,
        // target picks use the swing's direction (world, level) instead of
        // the gaze, and Raz is held facing the chosen target or that way, so
        // the ghost arm (which copies his position and orientation every
        // frame of its swing, and pitches and stretches to his target) goes
        // where the hands went. Game thread.
        struct MeleeAim
        {
            bool have = false;
            unsigned n = 0;
            ULONGLONG until = 0;
            float dir[3] = {};
        };
        MeleeAim g_melee_aim;
        const ULONGLONG kMeleeAimMs = 700;
        bool melee_aim_active()
        {
            return g_melee_aim.have && GetTickCount64() < g_melee_aim.until;
        }
        // At a gesture's trigger (start) and at each new peak of its speed:
        // the swing's direction from the head to the hand (room metres).
        void melee_aim_set(const Mat4& head, const float* hand, unsigned n, bool start);
        void melee_aim_hold_frame();    // Raz held facing the swing's way, from body_pose_frame
        // The body view with [body] turn_raz: the ground movement sees lock-on
        // held, with no target, so Raz strafes (fp_strafe_install, at the end).
        // g_fp_strafe_hits counts the frames that took that no-target turn.
        volatile unsigned char g_fp_strafe = 0;
        volatile LONG g_fp_strafe_hits = 0;

        // [camera] first_person_stays. The chase update (FUN_004DB540) clears
        // the first-person request (camera + 0x964 bit 1) whenever anything
        // happens on the pad (its local at esp + 0xD73: the sticks, the
        // action buttons, or a D-pad change at input + 0x6C), so the look is
        // left as soon as Raz moves. The jump over that clear at 0x4DBDFB
        // (je, 74) made unconditional (jmp, EB) keeps it until R3 again (or
        // the game's own exits: cutscenes, FUN_004CD9D0). It also lets R3 in
        // at all here: input + 0x6C is the D-pad's "changed to" (-1 = no
        // change), and only the keyboard path (FUN_004055D0) puts -1 back, so
        // with a pad it stays 0 and counts as activity on every frame
        // (docs/findings.md, 2026-11-16).
        bool g_fp_patch_ok = false;     // the bytes were the expected build's
        int g_fp_patch_state = -1;      // what is written now (1 = jmp)

        void first_person_patch_check()
        {
            static const unsigned char expect[] = { 0x0F, 0xB6, 0x94, 0x24, 0x73, 0x0D, 0x00, 0x00, 0x85, 0xD2, 0x74, 0x1D };
            const unsigned char* p = reinterpret_cast<const unsigned char*>(0x4DBDF1);
            MEMORY_BASIC_INFORMATION mbi{};
            g_fp_patch_ok = VirtualQuery(p, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT &&
                            memcmp(p, expect, sizeof(expect)) == 0;
            if (!g_fp_patch_ok)
                log("patch: first person stays skipped (code at 0x004DBDF1 is not the expected build)");
        }

        void first_person_patch_frame()
        {
            const int want = config().first_person_stays ? 1 : 0;
            if (!g_fp_patch_ok || want == g_fp_patch_state)
                return;
            unsigned char* p = reinterpret_cast<unsigned char*>(0x4DBDFB);
            DWORD old = 0;
            if (!VirtualProtect(p, 1, PAGE_EXECUTE_READWRITE, &old))
                return;
            *p = want ? 0xEB : 0x74;
            VirtualProtect(p, 1, old, &old);
            FlushInstructionCache(GetCurrentProcess(), p, 1);
            g_fp_patch_state = want;
            log("patch: first person stays %s (0x004DBDFB = %02X)", want ? "on" : "off", *p);
        }

        // Overwrites code after checking it is exactly what we expect.
        bool patch_code(uintptr_t at, const unsigned char* expect, size_t expect_len,
                        const unsigned char* write, size_t write_len, const char* what)
        {
            unsigned char* p = reinterpret_cast<unsigned char*>(at);
            MEMORY_BASIC_INFORMATION mbi{};
            if (!VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
                memcmp(p, expect, expect_len) != 0)
            {
                log("patch: %s skipped (code at 0x%08X is not the expected build)", what, (unsigned)at);
                return false;
            }
            DWORD old = 0;
            if (!VirtualProtect(p, write_len, PAGE_EXECUTE_READWRITE, &old))
                return false;
            memcpy(p, write, write_len);
            VirtualProtect(p, write_len, old, &old);
            FlushInstructionCache(GetCurrentProcess(), p, write_len);
            log("patch: %s applied at 0x%08X", what, (unsigned)at);
            return true;
        }
    }

    // The game has already read DisplaySettings.ini when Direct3DCreate9 runs:
    // FUN_0050B150 (GameApp init) reads it into the renderer (game + 0x194;
    // ScreenWidth +0x2C4, ScreenHeight +0x2C8, FullScreen byte +0x2D0), then
    // FUN_0067DC20 (renderer init) stores the renderer in 0x7914A8, calls
    // Direct3DCreate9 and only then creates the device and its targets from
    // those fields. So the size is corrected in memory here, for this launch;
    // the file write keeps the next one (and the game's own settings save,
    // FUN_00667900, which writes these fields back) in step. Written only if
    // the fields hold exactly what the file said (or the game's 800x600
    // defaults): anything else is another build.
    static bool set_renderer_size(unsigned old_w, unsigned old_h, unsigned width, unsigned height)
    {
        __try
        {
            const uintptr_t r = *reinterpret_cast<const uintptr_t*>(0x7914A8);
            if (!r)
                return false;
            unsigned* w = reinterpret_cast<unsigned*>(r + 0x2C4);
            unsigned* h = reinterpret_cast<unsigned*>(r + 0x2C8);
            if (*w != old_w || *h != old_h)
                return false;
            *w = width;
            *h = height;
            *reinterpret_cast<unsigned char*>(r + 0x2D0) = 0;     // windowed
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    // The game's settings menu (Apply) writes the chosen resolution into the
    // same renderer fields and Resets the device; its targets and 2D layout
    // are then built from those fields. The VR size is no display mode, so
    // the menu's list falls back to its first (320x200 seen, 2026-12-02) and
    // everything was drawn stretched from a tiny target until a restart.
    // Called from Reset in VR: the fields back to the back buffer's size.
    void game_keep_renderer_size(unsigned width, unsigned height)
    {
        unsigned old_w = 0, old_h = 0;
        bool set = false;
        __try
        {
            const uintptr_t r = *reinterpret_cast<const uintptr_t*>(0x7914A8);
            if (!r)
                return;
            unsigned* w = reinterpret_cast<unsigned*>(r + 0x2C4);
            unsigned* h = reinterpret_cast<unsigned*>(r + 0x2C8);
            old_w = *w;
            old_h = *h;
            // A screen size, or not the field this build has there.
            if (old_w == 0 || old_h == 0 || old_w > 16384 || old_h > 16384)
                return;
            if (old_w != width || old_h != height)
            {
                *w = width;
                *h = height;
                set = true;
            }
            *reinterpret_cast<unsigned char*>(r + 0x2D0) = 0;     // windowed
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return;
        }
        if (set)
            log("display: the game reset its device for %ux%u (its settings menu); its renderer kept at %ux%u",
                old_w, old_h, width, height);
    }

    void game_sync_display_settings(unsigned width, unsigned height)
    {
        if (!width || !height)
            return;
        wchar_t path[MAX_PATH]{}, backup[MAX_PATH]{};
        swprintf_s(path, L"%sDisplaySettings.ini", exe_dir());
        swprintf_s(backup, L"%sDisplaySettings.ini.psyvr-backup", exe_dir());

        // Read the file (ANSI, small) into lines.
        std::string text;
        if (FILE* f = _wfsopen(path, L"rbN", _SH_DENYNO))
        {
            char buf[4096];
            size_t n;
            while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
                text.append(buf, n);
            fclose(f);
        }
        const bool existed = !text.empty();
        std::vector<std::string> lines;
        for (size_t at = 0; at <= text.size();)
        {
            size_t end = text.find('\n', at);
            if (end == std::string::npos)
                end = text.size();
            std::string line = text.substr(at, end - at);
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (!(end == text.size() && line.empty()))
                lines.push_back(line);
            at = end + 1;
        }
        char w[32], h[32];
        sprintf_s(w, "ScreenWidth=%u", width);
        sprintf_s(h, "ScreenHeight=%u", height);
        const char* want[3] = { w, h, "FullScreen=false" };
        const char* keys[3] = { "ScreenWidth=", "ScreenHeight=", "FullScreen=" };
        bool found[3] = {}, changed = false;
        int global_at = -1;
        unsigned old_size[2] = { 800, 600 };    // the game's defaults (FUN_005196F0)
        for (size_t i = 0; i < lines.size(); ++i)
        {
            if (_stricmp(lines[i].c_str(), "[Global]") == 0)
                global_at = (int)i;
            for (int k = 0; k < 3; ++k)
                if (_strnicmp(lines[i].c_str(), keys[k], strlen(keys[k])) == 0)
                {
                    found[k] = true;
                    if (k < 2)
                        old_size[k] = (unsigned)strtoul(lines[i].c_str() + strlen(keys[k]), nullptr, 10);
                    if (lines[i] != want[k])
                    {
                        lines[i] = want[k];
                        changed = true;
                    }
                }
        }
        if (old_size[0] != width || old_size[1] != height)
        {
            if (set_renderer_size(old_size[0], old_size[1], width, height))
                log("display: the game read %ux%u from DisplaySettings.ini; its renderer set to %ux%u before the device",
                    old_size[0], old_size[1], width, height);
            else
                log("display: the game's renderer size not set (not %ux%u at 0x7914A8 + 0x2C4): %ux%u from the next launch",
                    old_size[0], old_size[1], width, height);
        }
        if (global_at < 0)
        {
            lines.insert(lines.begin(), "[Global]");
            global_at = 0;
            changed = true;
        }
        for (int k = 2; k >= 0; --k)
            if (!found[k])
            {
                lines.insert(lines.begin() + global_at + 1, want[k]);
                changed = true;
            }
        if (!changed)
        {
            log("display: DisplaySettings.ini already %ux%u windowed", width, height);
            return;
        }
        if (existed && GetFileAttributesW(backup) == INVALID_FILE_ATTRIBUTES)
            CopyFileW(path, backup, TRUE);
        if (!existed)
        {
            // uninstall.bat removes a DisplaySettings.ini only with this mark
            // (the mod made it); one it neither made nor backed up is the player's.
            wchar_t mark[MAX_PATH]{};
            swprintf_s(mark, L"%sDisplaySettings.ini.psyvr-created", exe_dir());
            if (FILE* m = _wfsopen(mark, L"wbN", _SH_DENYWR))
                fclose(m);
        }
        if (FILE* f = _wfsopen(path, L"wbN", _SH_DENYWR))
        {
            for (const std::string& line : lines)
            {
                fputs(line.c_str(), f);
                fputs("\r\n", f);
            }
            fclose(f);
            log("display: DisplaySettings.ini set to %ux%u windowed (the game sizes its render targets from it)",
                width, height);
        }
        else
            log("display: could not write DisplaySettings.ini");
    }

    namespace
    {
        bool g_lua_hook_written = false;    // Dart_hooks.lua (with the melee step hook) is in place

        // The game's one Lua 4.0 VM: *(game + 0x9A3C) (its script manager is
        // game + 0x9A34, the state at + 8). lua_pushstring 0x6AF7B0,
        // lua_setglobal 0x6AFBF0 (cdecl; docs/findings.md 2026-11-28).
        bool lua_set_global_string_seh(const char* name, const char* value)
        {
            typedef void(__cdecl * PushString)(void*, const char*);
            typedef void(__cdecl * SetGlobal)(void*, const char*);
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                void* L = game ? *reinterpret_cast<void* const*>(game + 0x9A3C) : nullptr;
                if (!L)
                    return false;
                if (value)
                    reinterpret_cast<PushString>(0x6AF7B0)(L, value);
                else
                    reinterpret_cast<void(__cdecl*)(void*)>(0x6AF5C0)(L);   // lua_pushnil
                reinterpret_cast<SetGlobal>(0x6AFBF0)(L, name);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // lua_dostring 0x6B0CA0 (cdecl (L, source); 0 = ran). Frame boundary only.
        bool lua_do_string_seh(const char* source)
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                void* L = game ? *reinterpret_cast<void* const*>(game + 0x9A3C) : nullptr;
                if (!L)
                    return false;
                return reinterpret_cast<int(__cdecl*)(void*, const char*)>(0x6B0CA0)(L, source) == 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // The melee timing log: gesture n happens now. The Lua hooks then log
        // their events in astralathe.log as ms since this moment (Lua's clock).
        bool melee_timing_mark(unsigned n)
        {
            if (!g_lua_hook_written || !game_is_supported_build())
                return false;
            // Also the fast wind-up's request (PSYVR_MELEE_FAST in
            // Dart_hooks.lua): the strike time and when it was asked for; an
            // earlier gesture's fast wind-up ends first.
            char source[320];
            sprintf_s(source,
                      "if PSYVR_MELEE_SLOW then PSYVR_MELEE_SLOW(\"next gesture\") end "
                      "PSYVR_GN = %u PSYVR_STRIKE_MS = %d "
                      "if PSYVR_NOW then PSYVR_GT = PSYVR_NOW() PSYVR_FAST_T = PSYVR_GT end",
                      n, (int)(config().melee_strike_ms + 0.5f));
            return lua_do_string_seh(source);
        }
    }

    bool game_melee_step(char step)
    {
        // Game thread: the frame boundary (the game presents from its main
        // loop), not inside a Lua call.
        if (!g_lua_hook_written || !game_is_supported_build() || (step && (step < 'a' || step > 'd')))
            return false;
        const char value[2] = { step, 0 };
        return lua_set_global_string_seh("PSYVR_FORCE_MELEE", step ? value : nullptr);
    }

    void game_write_lua_mod(bool vr)
    {
        wchar_t dir[MAX_PATH]{}, path[MAX_PATH]{};
        swprintf_s(dir, L"%sModResource\\PsyVR", exe_dir());
        if (GetFileAttributesW(dir) == INVALID_FILE_ATTRIBUTES)
        {
            log("camera: no ModResource\\PsyVR (Astralathe mod) -- [camera] settings not applied");
            return;
        }
        swprintf_s(path, L"%s\\Scripts", dir);
        CreateDirectoryW(path, nullptr);
        swprintf_s(path, L"%s\\Scripts\\Dart_hooks.lua", dir);
        const Config& c = config();
        char text[12288];
        sprintf_s(text,
            "-- Written by the Psychonauts VR mod (d3d9.dll) at startup from psyvr.ini\r\n"
            "-- [camera]; edits here are overwritten.\r\n"
            "PSYVR_ENABLED = %d\r\n"

            "PSYVR_CAMERA_SHAKE = %d\r\n"
            "PSYVR_CULL_FOV = %d\r\n"
            "\r\n"
            // Melee timing log (astralathe.log): PSYVR_GT is Lua's clock when
            // the mod saw gesture PSYVR_GN (melee_timing_mark); each event is
            // logged as ms since then, with Raz's animation completion and the
            // ghost arm's (DartMeleeHand_hooks.lua). Only within 2 s of a
            // gesture, unless `always`.
            "function PSYVR_NOW()\r\n"
            "\tif clock then\r\n"
            "\t\treturn clock() * 1000\r\n"
            "\tend\r\n"
            "\treturn nil\r\n"
            "end\r\n"
            "function PSYVR_MELEE_LOG(what, hand, always)\r\n"
            "\tlocal now = PSYVR_NOW()\r\n"
            "\tlocal dt = \"?\"\r\n"
            "\tif now and PSYVR_GT and now - PSYVR_GT <= 2000 then\r\n"
            "\t\tdt = tostring(floor(now - PSYVR_GT + 0.5))\r\n"
            "\telseif not always then\r\n"
            "\t\treturn\r\n"
            "\tend\r\n"
            "\tlocal arm = \"\"\r\n"
            "\tif hand then\r\n"
            "\t\tarm = \", arm anim \" .. tostring(GetAnimCompletion(hand))\r\n"
            "\tend\r\n"
            "\tGamePrint(\"psyvr: melee #\" .. tostring(PSYVR_GN) .. \" +\" .. dt .. \" ms \" .. what .. \", raz anim \" .. tostring(GetAnimCompletion(Global.player)) .. arm)\r\n"
            "end\r\n"
            // The fast wind-up ([body] melee_strike_ms; docs/findings.md
            // 2026-11-29): a gesture's attack strikes (the ghost arm's swoosh)
            // PSYVR_WINDUP ms after the gesture at normal speed (measured in
            // the headset). When the arm's attack animation starts within
            // 500 ms of a gesture (PSYVR_FAST_T), it and Raz's play
            // (windup - 15) / (strike - 15) times as fast (15 ms: the press
            // and the arm's first frame; at most 5 x) until the swoosh, so it
            // lands PSYVR_STRIKE_MS after the gesture. PSYVR_MELEE_SLOW puts
            // both back: at the swoosh, at the next gesture, or from the mod
            // 0.8 s after the gesture.
            "PSYVR_WINDUP = { melee1a = 220, melee1b = 152, melee1c = 282 }\r\n"
            "function PSYVR_MELEE_FAST(arm)\r\n"
            "\tlocal t = PSYVR_FAST_T\r\n"
            "\tPSYVR_FAST_T = nil\r\n"
            "\tlocal w = PSYVR_WINDUP[arm.sWhichAttack]\r\n"
            "\tlocal now = PSYVR_NOW()\r\n"
            "\tif not t or not w or not now or now - t > 500 or not PSYVR_STRIKE_MS or PSYVR_STRIKE_MS <= 0 then\r\n"
            "\t\treturn\r\n"
            "\tend\r\n"
            "\tlocal s = PSYVR_STRIKE_MS - 15\r\n"
            "\tif s < 10 then\r\n"
            "\t\ts = 10\r\n"
            "\tend\r\n"
            "\tlocal k = (w - 15) / s\r\n"
            "\tif k <= 1.05 then\r\n"
            "\t\treturn\r\n"
            "\tend\r\n"
            "\tif k > 5 then\r\n"
            "\t\tk = 5\r\n"
            "\tend\r\n"
            "\tSetAnimSpeedScale(arm, k)\r\n"
            "\tSetAnimSpeedScale(Global.player, k)\r\n"
            "\tPSYVR_FAST_ARM = arm\r\n"
            "\tPSYVR_MELEE_LOG(\"wind-up x\" .. tostring(floor(k * 100 + 0.5) / 100), arm)\r\n"
            "end\r\n"
            "function PSYVR_MELEE_SLOW(why)\r\n"
            "\tlocal arm = PSYVR_FAST_ARM\r\n"
            "\tif arm then\r\n"
            "\t\tPSYVR_FAST_ARM = nil\r\n"
            "\t\tSetAnimSpeedScale(arm, 1)\r\n"
            "\t\tSetAnimSpeedScale(Global.player, 1)\r\n"
            "\t\tPSYVR_MELEE_LOG(\"normal speed (\" .. why .. \")\", arm)\r\n"
            "\tend\r\n"
            "end\r\n"
            "\r\n"
            "function Dart_hooks(Ob)\r\n"
            "\tlocal onPostBeginLevel_original = Ob.onPostBeginLevel\r\n"
            "\tfunction Ob:onPostBeginLevel()\r\n"
            "\t\t%%onPostBeginLevel_original(self)\r\n"
            "\t\tPSYVR_EYE_FX(self)\r\n"
            "\t\tif PSYVR_ENABLED == 1 then\r\n"
            "\t\t\tif PSYVR_CAMERA_SHAKE == 0 then\r\n"
            "\t\t\t\tSetCameraShakeEnable(0)\r\n"
            "\t\t\tend\r\n"
            // The chase distance is scaled natively and live (game_zoom_frame).
            "\t\t\tif PSYVR_CULL_FOV > 0 then\r\n"
            "\t\t\t\tSetCameraFieldOfView(PSYVR_CULL_FOV)\r\n"
            "\t\t\tend\r\n"
            "\t\t\tGamePrint(\"psyvr: camera radius \" .. tostring(GetChaseCameraRadius()) .. \", shake \" .. PSYVR_CAMERA_SHAKE .. \", melee timing clock \" .. tostring(clock))\r\n"
            "\t\tend\r\n"
            "\tend\r\n"
            // Melee gestures (game_melee_step): PSYVR_FORCE_MELEE, set by the
            // mod just before it presses X, picks the combo step of that press
            // (docs/findings.md 2026-11-28, "Melee combo, read from the
            // bytecode"). Dart's stateMelee plays self.rCurAttack and then
            // queues the next step; getMeleeAnim(k) only looks up
            // animsTable.melee1a/b/c. onMeleePress: outside the Melee state it
            // sets rCurAttack = getMeleeAnim('A') and enters the state, so
            // that 'A' answers with the wanted step for this one call; inside
            // the combo window it plays rCurAttack (or buffers it while the
            // current chop is under 80 %), so rCurAttack is the wanted step.
            "\tlocal onMeleePress_original = Ob.onMeleePress\r\n"
            "\tif onMeleePress_original then\r\n"
            "\t\tfunction Ob:onMeleePress()\r\n"
            "\t\t\tlocal step = PSYVR_FORCE_MELEE\r\n"
            "\t\t\tPSYVR_FORCE_MELEE = nil\r\n"
            // A push down ("d"): X for a ground pound, only in the air. The
            // engine has already set the action state "Air Melee" when X
            // comes mid-jump; onMeleePress then starts the palm bomb (the
            // ghost arm's go("jump")). Elsewhere the press is dropped, since
            // X on the ground would start a chop.
            "\t\t\tif step == \"d\" then\r\n"
            "\t\t\t\tlocal st = self:getActionState()\r\n"
            "\t\t\t\tif st == \"Air Melee\" or st == \"Bubble Air Melee\" or (st and (strfind(st, \"Jump\") or strfind(st, \"Fall\"))) then\r\n"
            "\t\t\t\t\tPSYVR_MELEE_LOG(\"press, ground pound, state \" .. st, nil, 1)\r\n"
            "\t\t\t\t\treturn %%onMeleePress_original(self)\r\n"
            "\t\t\t\tend\r\n"
            "\t\t\t\tPSYVR_MELEE_LOG(\"press, ground pound dropped (not in the air), state \" .. tostring(st), nil, 1)\r\n"
            "\t\t\t\treturn\r\n"
            "\t\t\tend\r\n"
            "\t\t\tlocal want = nil\r\n"
            "\t\t\tif step == \"a\" or step == \"b\" or step == \"c\" then\r\n"
            "\t\t\t\twant = self:getMeleeAnim(step)\r\n"
            "\t\t\tend\r\n"
            "\t\t\tif not want then\r\n"
            "\t\t\t\treturn %%onMeleePress_original(self)\r\n"
            "\t\t\tend\r\n"
            // The log line names the melee animation playing at the press.
            "\t\t\tlocal playing = \"none\"\r\n"
            "\t\t\tfor k, n in { a = 1, b = 2, c = 3 } do\r\n"
            "\t\t\t\tlocal m = self:getMeleeAnim(k)\r\n"
            "\t\t\t\tif m and IsPlayingAnim(Global.player, m.fileName .. \".jan\") == 1 then\r\n"
            "\t\t\t\t\tplaying = m.fileName\r\n"
            "\t\t\t\tend\r\n"
            "\t\t\tend\r\n"
            "\t\t\tlocal state = self:getActionState()\r\n"
            "\t\t\tPSYVR_MELEE_LOG(\"press, step \" .. step .. \" (\" .. want.fileName .. \"), state \" .. tostring(state) .. \", playing \" .. playing, nil, 1)\r\n"
            "\t\t\tself.rCurAttack = want\r\n"
            "\t\t\tif state == \"Melee\" then\r\n"
            "\t\t\t\treturn %%onMeleePress_original(self)\r\n"
            "\t\t\tend\r\n"
            "\t\t\tlocal saved = rawget(self, \"getMeleeAnim\")\r\n"
            "\t\t\tlocal get = self.getMeleeAnim\r\n"
            "\t\t\trawset(self, \"getMeleeAnim\", function(s, k)\r\n"
            "\t\t\t\tif k == \"A\" or k == \"a\" then\r\n"
            "\t\t\t\t\treturn %%want\r\n"
            "\t\t\t\tend\r\n"
            "\t\t\t\treturn %%get(s, k)\r\n"
            "\t\t\tend)\r\n"
            "\t\t\t%%onMeleePress_original(self)\r\n"
            "\t\t\trawset(self, \"getMeleeAnim\", saved)\r\n"
            "\t\tend\r\n"
            "\tend\r\n"
            "end\r\n",
            vr ? 1 : 0, c.camera_shake ? 1 : 0,
            // The Lua field of view is twice the vertical angle in degrees
            // (104 = the 52 deg measured from the projection).
            c.cull_fov_degrees > 0.0f ? (int)(c.cull_fov_degrees * 2.0f + 0.5f) : 0);
        // The invisibility eye glow (docs/findings.md 2026-12-02): Raz's
        // rInvisibilityFX, an effect at his eyes that Dart's own
        // onFirstPersonCamera hides in the game's first-person look. In the
        // mod's first person in his body (game_frame: eye_fx_frame) it sits
        // in the player's face, so PSYVR_HIDE_EYES = 1 keeps it hidden: its
        // run and show are wrapped on the effect object, and a change hides
        // or shows it at once. Wrapped at onPostBeginLevel and on each change.
        static const char kEyeFx[] =
            "\r\n"
            "function PSYVR_EYE_FX(dart, on)\r\n"
            "\tif on then\r\n"
            "\t\tPSYVR_HIDE_EYES = on\r\n"
            "\tend\r\n"
            "\tdart = dart or Global.player\r\n"
            "\tif type(dart) ~= \"table\" then\r\n"
            "\t\treturn\r\n"
            "\tend\r\n"
            "\tlocal fx = dart.rInvisibilityFX\r\n"
            "\tif type(fx) ~= \"table\" then\r\n"
            "\t\treturn\r\n"
            "\tend\r\n"
            "\tif not rawget(fx, \"psyvr_wrapped\") then\r\n"
            "\t\trawset(fx, \"psyvr_wrapped\", 1)\r\n"
            "\t\tlocal run = fx.run\r\n"
            "\t\tlocal show = fx.show\r\n"
            "\t\tif run then\r\n"
            "\t\t\trawset(fx, \"run\", function(self, a, b, c, d)\r\n"
            "\t\t\t\tlocal r = %run(self, a, b, c, d)\r\n"
            "\t\t\t\tif PSYVR_HIDE_EYES == 1 then\r\n"
            "\t\t\t\t\tself:hide()\r\n"
            "\t\t\t\tend\r\n"
            "\t\t\t\treturn r\r\n"
            "\t\t\tend)\r\n"
            "\t\tend\r\n"
            "\t\tif show then\r\n"
            "\t\t\trawset(fx, \"show\", function(self, a, b, c, d)\r\n"
            "\t\t\t\tif PSYVR_HIDE_EYES == 1 then\r\n"
            "\t\t\t\t\treturn self:hide()\r\n"
            "\t\t\t\tend\r\n"
            "\t\t\t\treturn %show(self, a, b, c, d)\r\n"
            "\t\t\tend)\r\n"
            "\t\tend\r\n"
            "\tend\r\n"
            "\tif on == 1 then\r\n"
            "\t\tfx:hide()\r\n"
            "\telseif on == 0 and not dart.bFirstPersonMode then\r\n"
            "\t\tfx:show()\r\n"
            "\tend\r\n"
            "end\r\n";
        if (FILE* f = _wfsopen(path, L"wbN", _SH_DENYWR))
        {
            fputs(text, f);
            fputs(kEyeFx, f);
            fclose(f);
            g_lua_hook_written = true;
            log("camera: PsyVR mod hook written (shake %s, cull fov %.0f deg%s)",
                c.camera_shake ? "on" : "off", c.cull_fov_degrees, vr ? "" : "; VR off, so not applied");
        }
        // The ghost arm (Scripts\global\props\DartMeleeHand.lua): its attack
        // starts with go(attack); its arm animation's events call
        // onCreateSwishFX, onPlaySound (the swing sound) and onMeleeSphere;
        // hitEntity when it hits. Each is logged for the melee timing log.
        swprintf_s(path, L"%s\\Scripts\\global", dir);
        CreateDirectoryW(path, nullptr);
        swprintf_s(path, L"%s\\Scripts\\global\\props", dir);
        CreateDirectoryW(path, nullptr);
        swprintf_s(path, L"%s\\Scripts\\global\\props\\DartMeleeHand_hooks.lua", dir);
        static const char kHandHooks[] =
            "-- Written by the Psychonauts VR mod (d3d9.dll) at startup: the melee\r\n"
            "-- timing log (PSYVR_MELEE_LOG, in Dart_hooks.lua); edits here are overwritten.\r\n"
            "function PSYVR_MELEE_WRAP(Ob, name)\r\n"
            "\tlocal f = Ob[name]\r\n"
            "\tif not f then\r\n"
            "\t\treturn\r\n"
            "\tend\r\n"
            "\tlocal n = name\r\n"
            "\tOb[name] = function(self, a, b, c, d, e, g)\r\n"
            "\t\tif PSYVR_MELEE_LOG then\r\n"
            // The arm's target (it pitches and stretches to it): its name.
            "\t\t\tlocal tn = \" target none\"\r\n"
            "\t\t\tif type(self.target) == \"table\" then\r\n"
            "\t\t\t\ttn = \" target \" .. tostring(self.target.Name)\r\n"
            "\t\t\tend\r\n"
            "\t\t\tPSYVR_MELEE_LOG(\"arm \" .. %n .. \" \" .. tostring(a) .. tn, self)\r\n"
            "\t\tend\r\n"
            "\t\tlocal r = %f(self, a, b, c, d, e, g)\r\n"
            // The swoosh is the strike: a fast wind-up ends there.
            "\t\tif %n == \"onCreateSwishFX\" and PSYVR_FAST_ARM == self and PSYVR_MELEE_SLOW then\r\n"
            "\t\t\tPSYVR_MELEE_SLOW(\"strike\")\r\n"
            "\t\tend\r\n"
            "\t\treturn r\r\n"
            "\tend\r\n"
            "end\r\n"
            "\r\n"
            "function DartMeleeHand_hooks(Ob)\r\n"
            // statePunch starts the attack's arm animation with setAnim (after
            // go set sWhichAttack): the fast wind-up starts there.
            "\tlocal setAnim_original = Ob.setAnim\r\n"
            "\tif setAnim_original then\r\n"
            "\t\tfunction Ob:setAnim(a, b, c, d, e)\r\n"
            "\t\t\tlocal r = %setAnim_original(self, a, b, c, d, e)\r\n"
            "\t\t\tif PSYVR_FAST_T and PSYVR_MELEE_FAST then\r\n"
            "\t\t\t\tPSYVR_MELEE_FAST(self)\r\n"
            "\t\t\tend\r\n"
            "\t\t\treturn r\r\n"
            "\t\tend\r\n"
            "\tend\r\n"
            "\tPSYVR_MELEE_WRAP(Ob, \"go\")\r\n"
            "\tPSYVR_MELEE_WRAP(Ob, \"onCreateSwishFX\")\r\n"
            "\tPSYVR_MELEE_WRAP(Ob, \"onPlaySound\")\r\n"
            "\tPSYVR_MELEE_WRAP(Ob, \"onMeleeSphere\")\r\n"
            "\tPSYVR_MELEE_WRAP(Ob, \"hitEntity\")\r\n"
            "end\r\n";
        if (FILE* f = _wfsopen(path, L"wbN", _SH_DENYWR))
        {
            fputs(kHandHooks, f);
            fclose(f);
        }
    }

    namespace
    {
        // Levels (below game_lua).
        bool autosave_turn_off(const char* why);
        void levels_frame();
    }

    namespace
    {
        // For reports from players: the DLLs in the game that are not
        // Windows' own (overlays, injectors and other mods patch the game's
        // code too), the user folder shown as %USERPROFILE%.
        void log_foreign_modules()
        {
            log("build: %s %s", __DATE__, __TIME__);
            HMODULE mods[512];
            DWORD bytes = 0;
            if (!K32EnumProcessModules(GetCurrentProcess(), mods, sizeof(mods), &bytes))
                return;
            wchar_t windir[MAX_PATH]{}, profile[MAX_PATH]{};
            GetWindowsDirectoryW(windir, MAX_PATH);
            GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH);
            const size_t wlen = wcslen(windir), plen = wcslen(profile);
            const unsigned n = bytes / sizeof(HMODULE);
            unsigned shown = 0;
            for (unsigned i = 0; i < n && i < 512; ++i)
            {
                wchar_t path[MAX_PATH]{};
                if (!GetModuleFileNameW(mods[i], path, MAX_PATH))
                    continue;
                if (wlen && _wcsnicmp(path, windir, wlen) == 0)
                    continue;
                if (plen && _wcsnicmp(path, profile, plen) == 0)
                    log("modules: %%USERPROFILE%%%S", path + plen);
                else
                    log("modules: %S", path);
                ++shown;
            }
            log("modules: %u loaded, %u of them not from Windows (listed)", n, shown);
        }
    }

    void game_apply_patches()
    {
        log_foreign_modules();
        // [debug] autosave = 0 (test runs): the level-load autosave writes
        // the profile's slot 0, and tests use the player's profile.
        if (!config().debug_autosave)
            autosave_turn_off("[debug] autosave = 0");
        // 0x465440 "is the game window in front": GetForegroundWindow() ==
        // the game window. The pause-on-focus-loss and input checks call it;
        // with the VR runtime's window (or the headset) in front the game
        // paused itself. Made to answer "yes" (ThirteenAG's widescreen fix
        // finds it by pattern 55 8B EC FF 15 ? ? ? ? 33 C9; the Steam build has
        // no ASLR, so the address is fixed and the bytes are checked).
        if (!config().pause_when_unfocused)
        {
            static const unsigned char expect[] = { 0x55, 0x8B, 0xEC, 0xFF, 0x15, 0x04, 0x04, 0x70, 0x00, 0x33, 0xC9 };
            static const unsigned char write[] = { 0xB0, 0x01, 0xC3 };     // mov al, 1; ret
            patch_code(0x465440, expect, sizeof(expect), write, sizeof(write), "never pause when unfocused");
        }
        god_install();
        detail_install();
        body_install();
        tk_install();
        blast_install();
        target_install();
        lev_install();
        if (vr_ready())
        {
            pointer_install();
            movie_install();
            live_popups_install();
        }
        first_person_patch_check();
    }

    bool game_camera_read(float pos[3], float quat[4])
    {
        __try
        {
            const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
            if (!game)
                return false;
            const uintptr_t cam = *reinterpret_cast<const uintptr_t*>(game + 0x8C98);
            if (!cam)
                return false;
            memcpy(pos, reinterpret_cast<const void*>(cam + 0x08), 12);
            memcpy(quat, reinterpret_cast<const void*>(cam + 0x20), 16);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    const char* game_level_name()
    {
        static char name[32];
        name[0] = 0;
        __try
        {
            const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
            if (!game)
                return name;
            const char* s = reinterpret_cast<const char*>(game + 0x989A);
            size_t i = 0;
            for (; i < sizeof(name) - 1 && s[i] >= 0x20 && s[i] < 0x7F; ++i)
                name[i] = s[i];
            name[s[i] == 0 ? i : 0] = 0;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            name[0] = 0;
        }
        return name;
    }

    bool game_controls_paused()
    {
        __try
        {
            return *reinterpret_cast<const volatile int*>(0x78BB14) > 0;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    namespace
    {
        // The level now loaded is named in `list` (config: names or the start
        // of names, separated by spaces or commas; any case).
        bool level_in_list(const wchar_t* list, const char* level)
        {
            if (!level[0])
                return false;
            for (const wchar_t* p = list; *p;)
            {
                while (*p == L' ' || *p == L',' || *p == L'	')
                    ++p;
                size_t n = 0;
                while (p[n] && p[n] != L' ' && p[n] != L',' && p[n] != L'	')
                    ++n;
                if (n)
                {
                    size_t i = 0;
                    while (i < n && level[i] && towupper(p[i]) == towupper((wchar_t)(unsigned char)level[i]))
                        ++i;
                    if (i == n)
                        return true;
                }
                p += n;
            }
            return false;
        }

        bool in_start_menu()
        {
            return _stricmp(game_level_name(), "STMU") == 0;
        }

        // Theatre (psy_theatre.h). Set at Present for the next frame, read
        // by the chase update and the draws.
        volatile LONG g_theatre_showing = 0;
        volatile LONG g_theatre_opens = 0;
        // The game's own field of view (Lua units: 2 x the vertical angle),
        // as hold_settings_frame last saw it.
        float g_theatre_game_fov_lua = 104.0f;
        // The window style culls this much wider (in tan) than the game's
        // shot: leaning and turning look past its edges.
        const float kTheatreWindowCull = 1.6f;

        // The type of the camera the game draws with, *(int*)camera (2 =
        // chase), or -1 when there is none (no game object, loading).
        int active_camera_type()
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const uintptr_t cam = game ? *reinterpret_cast<const uintptr_t*>(game + 0x8C98) : 0;
                return cam ? *reinterpret_cast<const int*>(cam) : -1;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -1;
            }
        }

        // A change has to last this many frames, so a camera that is active
        // for a frame or two (a level start, a snap) does not flash the
        // window open and shut.
        const unsigned kTheatreSettleFrames = 3;
        // A loading screen (docs/findings.md 2026-11-24): the game's loader
        // thread presents it, not the main thread. The theatre opens on its
        // first frame (no settling: the loading screen otherwise filled the
        // view for the few frames before the script camera opened it) and
        // stays open while it lasts, whatever the camera (the chase camera
        // came back up to 0.6 s before the loader thread stopped), and this
        // many of the main thread's frames after.
        const unsigned kTheatreAfterLoadingFrames = 5;

        // A prerendered video (Bink, WorkResource\Cutscenes\Prerendered):
        // FUN_00488D30 (thiscall on GameApp, 7 stack arguments, returns a
        // bool) opens the file, decodes and presents every frame in its own
        // loop, and returns when it ends or is skipped (callers 0x4895D6,
        // 0x489679; Astralathe's MoviesHook at 0x4891EF is inside it). While
        // it runs, the theatre shows whatever [theatre] mode says.
        volatile LONG g_movie_playing = 0;
        typedef bool(__thiscall* PFN_PlayMovie)(void* self, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD, DWORD);
        PFN_PlayMovie g_play_movie = nullptr;

        bool __fastcall play_movie_detour(void* self, void* /*edx*/, DWORD a1, DWORD a2, DWORD a3, DWORD a4,
                                          DWORD a5, DWORD a6, DWORD a7)
        {
            InterlockedIncrement(&g_movie_playing);
            log("theatre: a video starts");
            const bool r = g_play_movie(self, a1, a2, a3, a4, a5, a6, a7);
            InterlockedDecrement(&g_movie_playing);
            log("theatre: the video ended");
            return r;
        }

        // A rel32 operand written at `at`, for code that will run at `runs_at`
        // (the same place unless the bytes are built elsewhere first).
        void put_rel32(unsigned char* at, uintptr_t to, uintptr_t runs_at = 0)
        {
            const uintptr_t from = (runs_at ? runs_at : (uintptr_t)at) + 4;
            const int32_t rel = (int32_t)(to - from);
            memcpy(at, &rel, 4);
        }

        // Videos at the headset's rate (docs/findings.md 2026-12-03). The
        // movie loop (0x489056) asks BinkWait (import 0x700434) first; while
        // the next video frame is not due it only pumps messages (0x48926B)
        // and asks again, so it presents once per video frame and the headset
        // got 30 fps. Now the wait branch (0x489074) goes to a cave that, once
        // a frame has been shown (FrameNum, bink + 0x0C, past 1), redraws it:
        // into the loop's draw at 0x48914E (begin scene, the movie quad, the
        // 2D, end scene, Present), skipping the clock update before it, so the
        // per-frame callback at 0x48919B gets a step of 0. After the Present
        // (0x489233) a redraw goes back to the wait path instead of the
        // last-frame test and BinkNextFrame. The Present waits on the headset
        // (xrWaitFrame), which paces the loop. Same idea as the Underworld VR
        // mod's install_movie_pacing.
        void movie_pacing_install()
        {
            static bool done = false;
            if (done)
                return;
            done = true;
            unsigned char* cave = (unsigned char*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE,
                                                               PAGE_EXECUTE_READWRITE);
            if (!cave)
                return;
            unsigned char* flag = cave + 60;
            *flag = 0;
            const uintptr_t kWaitPath = 0x48926B, kRedraw = 0x48914E, kFrameTest = 0x489239;

            unsigned char* w = cave;                     // the wait branch lands here
            *w++ = 0x8B; *w++ = 0x45; *w++ = 0xF4;       // mov eax, [ebp-0Ch]   (the Bink)
            *w++ = 0x83; *w++ = 0x78; *w++ = 0x0C; *w++ = 0x01; // cmp dword [eax+0Ch], 1
            *w++ = 0x0F; *w++ = 0x86; put_rel32(w, kWaitPath); w += 4; // jbe: nothing shown yet
            *w++ = 0xC6; *w++ = 0x05; memcpy(w, &flag, 4); w += 4; *w++ = 0x01; // mov byte [flag], 1
            *w++ = 0xE9; put_rel32(w, kRedraw); w += 4;
            unsigned char* end = w;                      // after the Present
            *w++ = 0x80; *w++ = 0x3D; memcpy(w, &flag, 4); w += 4; *w++ = 0x00; // cmp byte [flag], 0
            *w++ = 0x75; *w++ = 0x0B;                    // jne redrawn
            *w++ = 0x8B; *w++ = 0x45; *w++ = 0xF4;       // mov eax, [ebp-0Ch]   (the bytes replaced)
            *w++ = 0x8B; *w++ = 0x4D; *w++ = 0xF4;       // mov ecx, [ebp-0Ch]
            *w++ = 0xE9; put_rel32(w, kFrameTest); w += 4;
            *w++ = 0xC6; *w++ = 0x05; memcpy(w, &flag, 4); w += 4; *w++ = 0x00; // redrawn: mov byte [flag], 0
            *w++ = 0xE9; put_rel32(w, kWaitPath); w += 4;
            FlushInstructionCache(GetCurrentProcess(), cave, 64);
            log("patch: video redraw code at %p (after Present at %p)", cave, end);

            // The end first: on its own it changes nothing (the flag is 0).
            static const unsigned char kEndExpect[] = { 0x8B, 0x45, 0xF4, 0x8B, 0x4D, 0xF4 };
            unsigned char end_jmp[6] = { 0xE9, 0, 0, 0, 0, 0x90 };
            put_rel32(end_jmp + 1, (uintptr_t)end, 0x489233 + 1);
            if (!patch_code(0x489233, kEndExpect, sizeof(kEndExpect), end_jmp, sizeof(end_jmp),
                            "video redraw (after Present)"))
                return;
            static const unsigned char kWaitExpect[] = { 0x0F, 0x85, 0xF1, 0x01, 0x00, 0x00 }; // jnz 0x48926B
            unsigned char wait_jnz[6] = { 0x0F, 0x85, 0, 0, 0, 0 };
            put_rel32(wait_jnz + 2, (uintptr_t)cave, 0x489074 + 2);
            patch_code(0x489074, kWaitExpect, sizeof(kWaitExpect), wait_jnz, sizeof(wait_jnz),
                       "videos at the headset's rate (redraw while BinkWait waits)");
        }

        // [vr] live_popups (docs/findings.md 2026-12-05). Under a popup the
        // per-frame init (FUN_004FBDA0) sets bit 0 of game + 0x9036 and runs
        // the paused update (vtable + 0x10, FUN_004FB420), which skips the
        // cull; the render (FUN_004FEDA0) then sees the bit and calls the
        // paused render (vtable + 0x18, FUN_004FECD0: a flat copy of the last
        // frame and the 2D). Two changes, both off while the flag is 0:
        // the render reads the bit as clear, so the world is drawn; and the
        // clear of the mesh-fragment lists (FUN_00446330, thiscall, no stack
        // arguments) is skipped while the bit is set, so the draw lists the
        // last full update made are kept (at 0x4FB92D in the paused update,
        // and at 0x4FB2E0 in FUN_004FB2D0, which the level load calls too).
        unsigned char* g_live_popups_flag = nullptr;

        void live_popups_install()
        {
            static bool done = false;
            if (done)
                return;
            done = true;
            unsigned char* cave = (unsigned char*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE,
                                                               PAGE_EXECUTE_READWRITE);
            if (!cave)
                return;
            unsigned char* flag = cave + 60;
            *flag = 0;
            const uintptr_t kClearLists = 0x446330, kGame = 0x78BC20;

            // The clear, skipped while the flag is on and the game is paused.
            unsigned char* w = cave;
            unsigned char* skip_clear = w;
            *w++ = 0x80; *w++ = 0x3D; memcpy(w, &flag, 4); w += 4; *w++ = 0x00; // cmp byte [flag], 0
            *w++ = 0x74; *w++ = 0x16;                    // je go
            *w++ = 0x50;                                 // push eax
            *w++ = 0xA1; memcpy(w, &kGame, 4); w += 4;   // mov eax, [0x78BC20]
            *w++ = 0x85; *w++ = 0xC0;                    // test eax, eax
            *w++ = 0x74; *w++ = 0x0B;                    // je popgo
            *w++ = 0xF6; *w++ = 0x80; *w++ = 0x36; *w++ = 0x90; *w++ = 0x00; *w++ = 0x00; *w++ = 0x01; // test byte [eax+0x9036], 1
            *w++ = 0x58;                                 // pop eax
            *w++ = 0x74; *w++ = 0x02;                    // jz go
            *w++ = 0xC3;                                 // ret (paused: keep the lists)
            *w++ = 0x58;                                 // popgo: pop eax
            *w++ = 0xE9; put_rel32(w, kClearLists); w += 4; // go: jmp 0x446330

            // The render's read of the pause bit, bit 0 dropped while on.
            w = cave + 40;
            unsigned char* read_bit = w;
            *w++ = 0x8A; *w++ = 0x88; *w++ = 0x36; *w++ = 0x90; *w++ = 0x00; *w++ = 0x00; // mov cl, [eax+0x9036]
            *w++ = 0x80; *w++ = 0x3D; memcpy(w, &flag, 4); w += 4; *w++ = 0x00; // cmp byte [flag], 0
            *w++ = 0x74; *w++ = 0x03;                    // je +3
            *w++ = 0x80; *w++ = 0xE1; *w++ = 0xFE;       // and cl, 0xFE
            *w++ = 0xC3;                                 // ret
            FlushInstructionCache(GetCurrentProcess(), cave, 64);

            static const unsigned char kReadExpect[] = { 0x8A, 0x88, 0x36, 0x90, 0x00, 0x00 };
            unsigned char read_call[6] = { 0xE8, 0, 0, 0, 0, 0x90 };
            put_rel32(read_call + 1, (uintptr_t)read_bit, 0x4FEDB7 + 1);
            static const unsigned char kClear1Expect[] = { 0xE8, 0x4B, 0xB0, 0xF4, 0xFF };
            static const unsigned char kClear2Expect[] = { 0xE8, 0xFE, 0xA9, 0xF4, 0xFF };
            unsigned char clear1[5] = { 0xE8 }, clear2[5] = { 0xE8 };
            put_rel32(clear1 + 1, (uintptr_t)skip_clear, 0x4FB2E0 + 1);
            put_rel32(clear2 + 1, (uintptr_t)skip_clear, 0x4FB92D + 1);
            // All three or none: check them all before writing any.
            if (memcmp((void*)0x4FEDB7, kReadExpect, 6) || memcmp((void*)0x4FB2E0, kClear1Expect, 5) ||
                memcmp((void*)0x4FB92D, kClear2Expect, 5))
            {
                log("patch: world behind popups skipped (not the expected build)");
                return;
            }
            patch_code(0x4FB2E0, kClear1Expect, 5, clear1, 5, "world behind popups (keep draw lists, 1)");
            patch_code(0x4FB92D, kClear2Expect, 5, clear2, 5, "world behind popups (keep draw lists, 2)");
            patch_code(0x4FEDB7, kReadExpect, 6, read_call, 6, "world behind popups (render)");
            g_live_popups_flag = flag;

            // Effects (water, particles, auras: docs/findings.md 2026-12-06).
            // Their per-frame lists are not the fragment lists: the paused
            // update FUN_004FB420 empties them too (FUN_004FB2D0's pools at
            // 0x4FB461, the glare flags, then the five entity lists at
            // game + 0x8FA4..0x9004, 0x4FB45B..0x4FB523), and bumps the frame
            // stamp (game + 0x190, written at 0x4FB876) that the entity draws
            // compare with the stamp the cull gave each one. While on, jump
            // over that block, and keep the stamp. Except the two 2D sprite
            // pools (game + 0x1A4, FUN_0047D930; + 0x1A8, FUN_0047F320),
            // still emptied first (docs/findings.md 2026-12-08): the pause
            // notebook's map page draws every active sprite of + 0x1A4 into
            // its own target before the paused update's later clear
            // (0x4FB91C), so with the pool kept it drew the last frame's
            // whole menu, the map page itself included, nested in the map.
            unsigned char* fx = (unsigned char*)VirtualAlloc(nullptr, 128, MEM_COMMIT | MEM_RESERVE,
                                                             PAGE_EXECUTE_READWRITE);
            if (!fx)
                return;
            w = fx;
            unsigned char* keep_lists = w;
            *w++ = 0x80; *w++ = 0x3D; memcpy(w, &flag, 4); w += 4; *w++ = 0x00; // cmp byte [flag], 0
            *w++ = 0x74; *w++ = 0x27;                    // je orig (39 bytes on)
            *w++ = 0x8B; *w++ = 0x85; *w++ = 0x20; *w++ = 0xFF; *w++ = 0xFF; *w++ = 0xFF; // mov eax, [ebp-0xE0] (game)
            *w++ = 0x8B; *w++ = 0x88; *w++ = 0xA4; *w++ = 0x01; *w++ = 0x00; *w++ = 0x00; // mov ecx, [eax+0x1A4]
            *w++ = 0xE8; put_rel32(w, 0x47D930); w += 4; // call FUN_0047D930 (empty the sprite pool)
            *w++ = 0x8B; *w++ = 0x85; *w++ = 0x20; *w++ = 0xFF; *w++ = 0xFF; *w++ = 0xFF; // mov eax, [ebp-0xE0]
            *w++ = 0x8B; *w++ = 0x88; *w++ = 0xA8; *w++ = 0x01; *w++ = 0x00; *w++ = 0x00; // mov ecx, [eax+0x1A8]
            *w++ = 0xE8; put_rel32(w, 0x47F320); w += 4; // call FUN_0047F320 (the second sprite batch)
            *w++ = 0xE9; put_rel32(w, 0x4FB524); w += 4; // jmp past the clears (push 0x13)
            *w++ = 0x8B; *w++ = 0x8D; *w++ = 0x20; *w++ = 0xFF; *w++ = 0xFF; *w++ = 0xFF; // orig: mov ecx, [ebp-0xE0]
            *w++ = 0xE9; put_rel32(w, 0x4FB461); w += 4;
            w = fx + 64;
            unsigned char* keep_stamp = w;
            *w++ = 0x80; *w++ = 0x3D; memcpy(w, &flag, 4); w += 4; *w++ = 0x00; // cmp byte [flag], 0
            *w++ = 0x75; *w++ = 0x06;                    // jne done
            *w++ = 0x89; *w++ = 0x90; *w++ = 0x90; *w++ = 0x01; *w++ = 0x00; *w++ = 0x00; // mov [eax+0x190], edx
            *w++ = 0xC3;                                 // done: ret
            FlushInstructionCache(GetCurrentProcess(), fx, 128);

            static const unsigned char kListsExpect[] = { 0x8B, 0x8D, 0x20, 0xFF, 0xFF, 0xFF };
            static const unsigned char kStampExpect[] = { 0x89, 0x90, 0x90, 0x01, 0x00, 0x00 };
            static const unsigned char kAfterExpect[] = { 0x6A, 0x13 };
            unsigned char lists_jmp[6] = { 0xE9, 0, 0, 0, 0, 0x90 };
            put_rel32(lists_jmp + 1, (uintptr_t)keep_lists, 0x4FB45B + 1);
            unsigned char stamp_call[6] = { 0xE8, 0, 0, 0, 0, 0x90 };
            put_rel32(stamp_call + 1, (uintptr_t)keep_stamp, 0x4FB876 + 1);
            if (memcmp((void*)0x4FB45B, kListsExpect, 6) || memcmp((void*)0x4FB876, kStampExpect, 6) ||
                memcmp((void*)0x4FB524, kAfterExpect, 2))
            {
                log("patch: effects behind popups skipped (not the expected build)");
                return;
            }
            patch_code(0x4FB876, kStampExpect, 6, stamp_call, 6, "effects behind popups (frame stamp)");
            patch_code(0x4FB45B, kListsExpect, 6, lists_jmp, 6, "effects behind popups (keep effect lists)");
        }

        void live_popups_frame()
        {
            if (!g_live_popups_flag)
                return;
            *g_live_popups_flag = config().live_popups ? 1 : 0;
            // A paused frame starting or ending, for the log (tests read it).
            static int last = 0;
            int paused = 0;
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                paused = game ? (*reinterpret_cast<const unsigned char*>(game + 0x9036) & 1) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            if (paused != last)
            {
                static unsigned told = 0;
                if (told++ < 200)
                    log("popups: game %s%s", paused ? "paused (a popup or menu)" : "running again",
                        paused ? (config().live_popups ? ": the world stays drawn" : ": the game's frozen copy") : "");
                last = paused;
            }
        }

        void movie_install()
        {
            // push ebp; mov ebp, esp; sub esp, 0xBC
            static const unsigned char kPlayMovieBytes[] = { 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0xBC, 0x00, 0x00, 0x00 };
            if (!g_play_movie)
                hook_install(reinterpret_cast<void*>(0x488D30), reinterpret_cast<void*>(&play_movie_detour),
                             reinterpret_cast<void**>(&g_play_movie), kPlayMovieBytes, sizeof(kPlayMovieBytes),
                             "video playback for the theatre");
            movie_pacing_install();
        }

        void theatre_frame()
        {
            const Config& c = config();
            const int type = active_camera_type();
            {
                static int last = -2;
                static unsigned told = 0;
                if (type != last && told < 200)
                {
                    ++told;
                    log("theatre: the game's camera is now type %d%s (controls %s, level %s)", type,
                        type == 0 ? " (fly)" : type == 1 ? " (script)" : type == 2 ? " (chase)" : type == 3 ? " (rail)"
                        : type == 5 ? " (sphere)" : "", game_controls_paused() ? "paused" : "free",
                        game_level_name()[0] ? game_level_name() : "(none)");
                }
                last = type;
            }
            // The game's camera types (Lua constants, registered at 0x6FE9xx):
            // kCAMERA_FLY 0, SCRIPT 1, CHASE 2, RAIL 3, SPHERE 5. Rail and
            // sphere cameras play in gameplay areas; a cutscene is SCRIPT.
            const bool cutscene = type == 1;
            const bool loader = vr_submit_ready() && GetCurrentThreadId() != vr_submit_thread();
            static unsigned loading_hold = 0;
            // The hold ends at once on the main thread's first frame with a
            // 3D scene: that is gameplay, and the theatre showed its first
            // frames shrunk onto the screen for ~0.1 s (the hold, then the
            // settle).
            bool load_over = false;
            if (loader)
                loading_hold = kTheatreAfterLoadingFrames;
            else if (loading_hold)
            {
                if (stereo_last_frame_had_scene())
                {
                    log("theatre: the main thread drew a 3D scene %u frame(s) after the load",
                        kTheatreAfterLoadingFrames + 1 - loading_hold);
                    loading_hold = 0;
                    load_over = true;
                }
                else
                    --loading_hold;
            }
            // Loading screens and videos are flat pictures: always on the
            // theatre's screen, whatever the mode (mode 0 left them filling
            // the view).
            const bool loading = loading_hold != 0;
            const bool movie = g_movie_playing != 0;
            const bool want = vr_ready() && stereo_active() &&
                              (loading || movie || theatre_wanted(c.theatre_mode, cutscene, in_start_menu()));
            // Turning it on or off in the settings is immediate.
            static int last_mode = -1;
            const bool mode_changed = last_mode != c.theatre_mode;
            last_mode = c.theatre_mode;
            static unsigned pending = 0;
            const bool now = g_theatre_showing != 0;
            if (want == now)
            {
                pending = 0;
                return;
            }
            if (!mode_changed && !load_over && !(want && (loader || movie)) && ++pending < kTheatreSettleFrames)
                return;
            pending = 0;
            if (want)
                InterlockedIncrement(&g_theatre_opens);
            InterlockedExchange(&g_theatre_showing, want ? 1 : 0);
            log("theatre: %s (mode %d, camera type %d, level %s%s)", want ? "open" : "closed", c.theatre_mode, type,
                game_level_name()[0] ? game_level_name() : "(none)",
                loading ? ", loading screen" : movie ? ", video" : "");
        }
    }

    bool game_loading_screen()
    {
        return vr_submit_ready() && GetCurrentThreadId() != vr_submit_thread();
    }

    bool game_theatre_showing()
    {
        return g_theatre_showing != 0;
    }

    unsigned game_theatre_open_count()
    {
        return (unsigned)g_theatre_opens;
    }

    bool game_theatre_eyes(TheatreEyes* out)
    {
        if (!out || !g_theatre_showing)
            return false;
        float l[3], r[3];
        if (!vr_eye_offset_metres(0, l) || !vr_eye_offset_metres(1, r))
            return false;
        const Config& c = config();
        const TheatreWindowSize w = theatre_window_size(c.theatre_distance, c.theatre_width_degrees, c.theatre_aspect);
        if (c.theatre_style == kTheatreWindow)
        {
            // Each eye in the anchor's frame (the window moved `distance`
            // back along its normal), translation in game units.
            Mat4 window, head, room_to_anchor;
            if (!hud_theatre_window(&window) || !vr_head_in_room_metres(&head))
                return false;
            Mat4 anchor = window;
            for (int k = 0; k < 3; ++k)
                anchor.m[3][k] -= w.distance * window.m[2][k];
            if (!invert(anchor, &room_to_anchor))
                return false;
            TheatreEyes t{};
            t.style = kTheatreWindow;
            t.aspect = c.theatre_aspect;
            const float* off[2] = { l, r };
            for (int e = 0; e < 2; ++e)
            {
                Mat4 m = translation(off[e][0], off[e][1], off[e][2]) * head * room_to_anchor;
                for (int k = 0; k < 3; ++k)
                    m.m[3][k] *= c.world_scale;
                t.eye_to_view[e] = m;
            }
            // The game's own vertical view (Lua units: 2 x the angle).
            const float game_sy = 1.0f / tanf(g_theatre_game_fov_lua * 3.14159265f / 720.0f);
            t.fit_s = theatre_fit_scale(w.half_h, w.distance, game_sy);
            *out = t;
            return true;
        }
        // Only the eyes' separation: half of it each side of the camera.
        const float half = 0.5f * (r[0] - l[0]);
        const float x[2] = { -half, half };
        *out = theatre_eyes(x, c.world_scale, c.theatre_depth, w.half_w, c.theatre_aspect);
        return true;
    }

    namespace
    {
        // Rotation matrix (column-vector convention) of a unit quaternion x, y, z, w.
        void quat_to_matrix(const float q[4], float m[3][3])
        {
            const float x = q[0], y = q[1], z = q[2], w = q[3];
            m[0][0] = 1 - 2 * (y * y + z * z); m[0][1] = 2 * (x * y - z * w);     m[0][2] = 2 * (x * z + y * w);
            m[1][0] = 2 * (x * y + z * w);     m[1][1] = 1 - 2 * (x * x + z * z); m[1][2] = 2 * (y * z - x * w);
            m[2][0] = 2 * (x * z - y * w);     m[2][1] = 2 * (y * z + x * w);     m[2][2] = 1 - 2 * (x * x + y * y);
        }

        // Horizon lock (docs/findings.md): the camera quaternion is camera ->
        // world, right-handed, looking down -Z, +Y up (checked against Lua's
        // GetCameraOrientation: yaw about Y times pitch about X). The leveled
        // camera keeps only its yaw. In the D3D view space the stereo works in
        // (z forward: S = diag(1, 1, -1) from camera space) the correction is
        // S * R_yaw^T * R * S, applied to view-space row vectors as its transpose.
        // Horizon lock applies now. Not while the theatre shows: it shows
        // the game's own framing. [vr] horizon_lock_off_levels: levels that
        // play better with the game's own camera (the start menu, Sasha's Shooting
        // Gallery, the Milkman Conspiracy).
        // A level of horizon_lock_off_levels under "auto".
        bool in_lock_off_level()
        {
            return config().horizon_lock == Config::HorizonAuto &&
                   level_in_list(config().horizon_lock_off_levels, game_level_name());
        }

        // [vr] horizon_lock_gravity_levels under "auto": the lock stays,
        // levelled against Raz's own gravity (the seats' frame,
        // GodSeatState::grav) instead of world up. Wins over the off list.
        bool in_lock_gravity_level()
        {
            return config().horizon_lock == Config::HorizonAuto &&
                   level_in_list(config().horizon_lock_gravity_levels, game_level_name());
        }

        bool horizon_lock_gravity_mode()
        {
            return !game_theatre_showing() && in_lock_gravity_level();
        }

        bool horizon_lock_applies()
        {
            const int mode = config().horizon_lock;
            return !(mode == Config::HorizonOff || game_theatre_showing() ||
                     (in_lock_off_level() && !in_lock_gravity_level()));
        }

        // The view's up is Raz's, not world up: horizon lock off, or levelled
        // against his gravity (GodFrameIn::gravity, the sky lock).
        bool view_follows_gravity()
        {
            return !horizon_lock_applies() || horizon_lock_gravity_mode();
        }

        // The seats' frame (GodSeatState::grav) as of the last chase update:
        // update_horizon_lock levels in it.
        float g_lock_grav[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
        // Set by a chase update that placed the seats since the last
        // update_horizon_lock (g_lock_grav is current).
        bool g_lock_grav_fresh = false;

        bool read_raz_up(float out[3]);

        // Without a chase update (a level's start, its intro cutscene, a
        // scripted camera, a load) the seats' frame is stale: identity at a
        // level's start, so the Milkman Conspiracy, where Raz's up is
        // (0, 0, 1), was levelled against world up and rolled 90 degrees
        // until the chase camera took over. Then the frame goes straight to
        // Raz's up by the shortest turn, as update_gravity does on a cut.
        void lock_grav_from_raz()
        {
            float t[3];
            if (!read_raz_up(t))
                return;
            const float n = sqrtf(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
            if (!(n > 0.5f && n < 1.5f))
                return;
            for (float& c : t)
                c /= n;
            float(*g)[3] = g_lock_grav;
            const float u[3] = { g[0][1], g[1][1], g[2][1] };
            const float c = fminf(fmaxf(u[0] * t[0] + u[1] * t[1] + u[2] * t[2], -1.0f), 1.0f);
            const float a = acosf(c);
            if (a < 1e-4f)
                return;
            float axis[3] = { u[1] * t[2] - u[2] * t[1], u[2] * t[0] - u[0] * t[2], u[0] * t[1] - u[1] * t[0] };
            float al = sqrtf(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
            if (al < 1e-6f)
            {
                axis[0] = g[0][0];      // straight opposite: about the frame's X
                axis[1] = g[1][0];
                axis[2] = g[2][0];
                al = 1.0f;
            }
            const float x = axis[0] / al, y = axis[1] / al, z = axis[2] / al;
            const float ca = cosf(a), sa = sinf(a), v = 1.0f - ca;
            const float d[3][3] = { { ca + x * x * v, x * y * v - z * sa, x * z * v + y * sa },
                                    { y * x * v + z * sa, ca + y * y * v, y * z * v - x * sa },
                                    { z * x * v - y * sa, z * y * v + x * sa, ca + z * z * v } };
            float o[3][3];
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    o[i][j] = d[i][0] * g[0][j] + d[i][1] * g[1][j] + d[i][2] * g[2][j];
            memcpy(g_lock_grav, o, sizeof(o));
        }

        bool read_raz(float out[3]);

        // Debug: while gravlog.flag exists beside the game, one CSV line a
        // frame into psyvr_gravlog.csv: Raz's up and position, the lock's
        // frame up, the game camera's up, whether a chase update placed the
        // frame. For tuning the gravity-levelled lock (Milkman Conspiracy).
        void gravity_trace(bool fresh, const float q[4], bool have_q)
        {
            static FILE* f = nullptr;
            static unsigned frame = 0, checked = 0;
            static bool on = false;
            ++frame;
            if (frame - checked >= 30 || checked == 0)
            {
                checked = frame;
                wchar_t path[MAX_PATH];
                swprintf_s(path, L"%sgravlog.flag", exe_dir());
                on = GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
                if (!on && f)
                {
                    fclose(f);
                    f = nullptr;
                    log("gravlog: stopped");
                }
            }
            if (!on)
                return;
            if (!f)
            {
                wchar_t path[MAX_PATH];
                swprintf_s(path, L"%spsyvr_gravlog.csv", exe_dir());
                f = _wfsopen(path, L"a", _SH_DENYWR);
                if (!f)
                    return;
                fprintf(f, "ms,frame,level,fresh,lock,grav_mode,raz_up_x,raz_up_y,raz_up_z,frame_up_x,frame_up_y,"
                           "frame_up_z,cam_up_x,cam_up_y,cam_up_z,raz_x,raz_y,raz_z\n");
                log("gravlog: started");
            }
            float up[3] = { 0, 0, 0 }, raz[3] = { 0, 0, 0 }, cu[3] = { 0, 0, 0 };
            read_raz_up(up);
            read_raz(raz);
            if (have_q)
            {
                float m[3][3];
                quat_to_matrix(q, m);
                cu[0] = m[0][1];
                cu[1] = m[1][1];
                cu[2] = m[2][1];
            }
            fprintf(f, "%llu,%u,%s,%d,%d,%d,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.1f,%.1f,%.1f\n",
                    GetTickCount64(), frame, game_level_name(), fresh ? 1 : 0, horizon_lock_applies() ? 1 : 0,
                    horizon_lock_gravity_mode() ? 1 : 0, up[0], up[1], up[2], g_lock_grav[0][1], g_lock_grav[1][1],
                    g_lock_grav[2][1], cu[0], cu[1], cu[2], raz[0], raz[1], raz[2]);
            if ((frame & 63) == 0)
                fflush(f);
        }

        void update_horizon_lock_inner(bool fresh, float pos[3], float q[4], bool& have_q);

        void update_horizon_lock()
        {
            const bool fresh = g_lock_grav_fresh;
            g_lock_grav_fresh = false;
            float pos[3], q[4];
            bool have_q = false;
            update_horizon_lock_inner(fresh, pos, q, have_q);
            gravity_trace(fresh, q, have_q);
        }

        void update_horizon_lock_inner(bool fresh, float pos[3], float q[4], bool& have_q)
        {
            if (!horizon_lock_applies() || !game_camera_read(pos, q))
            {
                vr_set_view_correction(Mat4::identity());
                return;
            }
            have_q = true;
            if (!fresh && horizon_lock_gravity_mode())
                lock_grav_from_raz();
            const float len = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
            if (!(len > 0.5f && len < 1.5f))
            {
                vr_set_view_correction(Mat4::identity());
                return;
            }
            for (int k = 0; k < 4; ++k)
                q[k] /= len;
            float rw[3][3];
            quat_to_matrix(q, rw);
            // In the seats' frame (identity but under horizon_lock_gravity_levels):
            // r = G^T R, levelled there; the correction R_lev^T R is then
            // R_yaw^T r, the same expression.
            float r[3][3];
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    r[i][j] = g_lock_grav[0][i] * rw[0][j] + g_lock_grav[1][i] * rw[1][j] +
                              g_lock_grav[2][i] * rw[2][j];
            // Forward = R * (0, 0, -1); yaw so that R_yaw * (0, 0, -1) = (-sin, 0, -cos).
            const float fx = -r[0][2], fz = -r[2][2];
            if (fx * fx + fz * fz < 1e-6f)
                return;     // looking straight up or down: keep last frame's
            const float yaw = atan2f(-fx, -fz);
            const float cy = cosf(yaw), sy = sinf(yaw);
            const float ry[3][3] = { { cy, 0, sy }, { 0, 1, 0 }, { -sy, 0, cy } };
            // rel = R_yaw^T * R (column convention): the pitch/roll left over.
            float rel[3][3];
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    rel[i][j] = ry[0][i] * r[0][j] + ry[1][i] * r[1][j] + ry[2][i] * r[2][j];
            // S rel S, then transposed for row vectors.
            Mat4 corr = Mat4::identity();
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                {
                    const float sign = ((i == 2) != (j == 2)) ? -1.0f : 1.0f;
                    corr.m[j][i] = sign * rel[i][j];
                }
            vr_set_view_correction(corr);
        }
    }

    namespace
    {
        // Live camera zoom. The chase camera's distance (Lua Get/SetChaseCameraRadius,
        // 0x56D560 / 0x56D480 -> 0x4E3940) is the float at camera + 0x968; the setter
        // also keeps an easing offset at + 0x974. Each frame the field is set to the
        // game's own value x the zoom; when the game sets a new value itself (camera
        // volumes, scripts) that becomes the base, so the two never fight.
        // Input: hold D-pad up / down on the Xbox pad (the game does not use them),
        // or the VR D-pad ([controls] dpad_modifier) when the controllers are
        // the game's pad, else the VR right stick up / down; overlay closed.
        // Also, outside god mode, the right stick clicked in and pushed right
        // (closer) / left (farther), as the Underworld mod's classic view
        // (vr_pad.h VrRightStick; its y is the height, god_frame.cpp).
        typedef DWORD(WINAPI* PFN_XInputGetState)(DWORD, XINPUT_STATE*);

        XINPUT_GAMEPAD xinput_pad()
        {
            static PFN_XInputGetState get = nullptr;
            static bool tried = false;
            if (!tried)
            {
                tried = true;
                const wchar_t* names[] = { L"xinput1_3.dll", L"xinput1_4.dll", L"xinput9_1_0.dll" };
                for (const wchar_t* n : names)
                    if (HMODULE m = GetModuleHandleW(n))
                        if ((get = (PFN_XInputGetState)GetProcAddress(m, "XInputGetState")) != nullptr)
                            break;
                if (!get)
                    if (HMODULE m = LoadLibraryW(L"xinput1_3.dll"))
                        get = (PFN_XInputGetState)GetProcAddress(m, "XInputGetState");
            }
            // One pad a call, the connected one found by a slow scan every 2 s:
            // XInputGetState on an empty slot is slow.
            static DWORD pad = 0;
            static ULONGLONG next_scan = 0;
            XINPUT_GAMEPAD b{};
            if (!get)
                return b;
            XINPUT_STATE s{};
            if (get(pad, &s) == ERROR_SUCCESS)
                return s.Gamepad;
            const ULONGLONG now = GetTickCount64();
            if (now >= next_scan)
            {
                next_scan = now + 2000;
                for (DWORD i = 0; i < 4; ++i)
                    if (i != pad && get(i, &s) == ERROR_SUCCESS)
                    {
                        pad = i;
                        b = s.Gamepad;
                        break;
                    }
            }
            return b;
        }

        void zoom_frame()
        {
            static LARGE_INTEGER freq{}, last{};
            if (!freq.QuadPart)
                QueryPerformanceFrequency(&freq);
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            float dt = last.QuadPart ? float(double(now.QuadPart - last.QuadPart) / double(freq.QuadPart)) : 0.0f;
            last = now;
            if (dt > 0.1f)
                dt = 0.1f;

            static float zoom = -1.0f, config_seen = -1.0f;
            const float configured = config().chase_radius_scale;
            if (configured != config_seen)      // first frame, or changed in the overlay / ini
            {
                config_seen = configured;
                zoom = configured;
            }

            float dir = 0.0f;   // +1 = farther
            // Only in play: the game's menus (the pause notebook, the start
            // menu) are driven with the same D-pad, and zoomed the camera.
            if (config().zoom_input && !hud_showing_menu() && !in_start_menu())
            {
                WORD b = xinput_pad().wButtons;
                // The VR controllers as the game's pad: their D-pad
                // (dpad_modifier + a left stick slide), and the right stick
                // is the game's camera, not the zoom.
                const bool vr_pad = vr_pad_drives_game();
                XINPUT_GAMEPAD vp{};
                if (vr_pad && !overlay_open() && vr_pad_menu_state(&vp))
                    b |= vp.wButtons;
                if (b & XINPUT_GAMEPAD_DPAD_UP)
                    dir -= 1.0f;
                if (b & XINPUT_GAMEPAD_DPAD_DOWN)
                    dir += 1.0f;
                VrRightStick rs;
                if (vr_pad && !config().god_mode && !overlay_open() && vr_pad_right_stick(&rs) && rs.clicked)
                {
                    const float x = fabsf(rs.x) < 0.2f ? 0.0f : (rs.x - (rs.x > 0.0f ? 0.2f : -0.2f)) / 0.8f;
                    dir -= fminf(fmaxf(x, -1.0f), 1.0f);
                }
                float rx = 0.0f, ry = 0.0f;
                if (!vr_pad && vr_ready() && !overlay_open() && xr_input_active())
                {
                    xr_input_stick(1, &rx, &ry);
                    if (fabsf(ry) > 0.5f && fabsf(ry) > fabsf(rx))
                        dir -= ry > 0.0f ? 1.0f : -1.0f;
                }
            }
            static bool zooming = false;
            if (dir != 0.0f)
            {
                zoom *= expf(dir * 0.9f * dt);      // ~2.5x a second
                zoom = fminf(fmaxf(zoom, 0.15f), 3.0f);
                zooming = true;
            }
            else if (zooming)
            {
                zooming = false;
                wchar_t text[32];
                swprintf_s(text, L"%.3f", zoom);
                config_save_setting(L"camera", L"chase_radius_scale", text);
                config_seen = zoom;     // the reload brings back what we already have
                log("camera: zoom x%.2f saved", zoom);
            }

            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                if (!game)
                    return;
                const uintptr_t cam = *reinterpret_cast<const uintptr_t*>(game + 0x8C98);
                if (!cam)
                    return;
                float* radius = reinterpret_cast<float*>(cam + 0x968);
                static uintptr_t last_cam = 0;
                static float base = 0.0f, written = -1.0f;
                const float r = *radius;
                if (cam != last_cam || fabsf(r - written) > 0.01f)
                {
                    // A new camera, or the game set its own distance.
                    // While zooming, that is suspect: zooming out was seen to
                    // jump and stutter (SteamVR over Steam Link, 2026-12-02,
                    // not yet known on other runtimes), zooming in not. If the
                    // game clamps or pulls in the distance we wrote, taking
                    // its value as the new base and multiplying by the zoom
                    // again would compound. Logged to find out.
                    static unsigned told = 0;
                    if (cam == last_cam && dir != 0.0f && told < 40)
                    {
                        ++told;
                        log("camera: the game changed the distance while zooming: wrote %.1f, read %.1f "
                            "(zoom x%.2f, base %.1f -> %.1f)", written, r, zoom, base, r);
                    }
                    last_cam = cam;
                    base = r;
                }
                if (!(base > 1.0f && base < 100000.0f))
                    return;
                // Not in the start menu: once Raz walks on the brain its camera
                // is a chase camera too, and the play zoom pushed it far out
                // (user 2026-11-16); the start menu has its own zoom.
                const float want = in_start_menu() ? base : base * zoom;
                if (fabsf(want - r) > 0.01f)
                    *radius = want;
                written = want;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }
    }

    namespace
    {
        // [camera] start_menu_zoom, live in the start menu: the right stick
        // (the pad's, or the VR right stick with the overlay closed) up =
        // nearer, down = farther; saved when let go. The D-pad stays the
        // menu's.
        void start_menu_zoom_frame()
        {
            static LARGE_INTEGER freq{}, last{};
            if (!freq.QuadPart)
                QueryPerformanceFrequency(&freq);
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            float dt = last.QuadPart ? float(double(now.QuadPart - last.QuadPart) / double(freq.QuadPart)) : 0.0f;
            last = now;
            if (dt > 0.1f)
                dt = 0.1f;

            static float zoom = 0.0f;
            static bool zooming = false;
            float dir = 0.0f;   // +1 = nearer
            if (config().zoom_input && in_start_menu())
            {
                const XINPUT_GAMEPAD p = xinput_pad();
                if (abs(p.sThumbRY) > 16000 && abs(p.sThumbRY) > abs(p.sThumbRX))
                    dir += p.sThumbRY > 0 ? 1.0f : -1.0f;
                float rx = 0.0f, ry = 0.0f;
                if (dir == 0.0f && vr_ready() && !overlay_open() && xr_input_active())
                {
                    xr_input_stick(1, &rx, &ry);
                    if (fabsf(ry) > 0.5f && fabsf(ry) > fabsf(rx))
                        dir += ry > 0.0f ? 1.0f : -1.0f;
                }
            }
            if (dir != 0.0f)
            {
                if (!zooming)
                    zoom = config().start_menu_zoom;
                zooming = true;
                zoom = fminf(fmaxf(zoom + dir * 1.0f * dt, 0.0f), 5.0f);     // 1 m a second
                // Seen at once: the view follows the stick, the file the release.
                vr_set_view_forward(zoom * config().world_scale);
            }
            else if (zooming)
            {
                zooming = false;
                wchar_t text[32];
                swprintf_s(text, L"%.2f", zoom);
                config_save_setting(L"camera", L"start_menu_zoom", text);
                log("camera: start menu zoom %.2f m saved", zoom);
            }
            const bool menu_scene = in_start_menu() && !game_theatre_showing();
            if (!zooming)
                vr_set_view_forward(menu_scene ? config().start_menu_zoom * config().world_scale : 0.0f);
            // Not with the god seat: its eyes are placed without the forward move.
            vr_set_near_limit(menu_scene && !config().god_mode
                                  ? config().start_menu_near_limit * config().world_scale : 0.0f);
        }
    }

    namespace
    {
        // Settings the game itself changes as you go (zones, cutscenes, camera
        // scripts), held every frame rather than only at level start:
        //  * camera shake: the byte SetCameraShakeEnable (0x56A7C0) writes,
        //    0x788EA0 (1 = on);
        //  * the culling field of view: camera + 0x30 (GetCameraFieldOfView ->
        //    0x4CDF20), in Lua units (2 x the vertical angle); raised to
        //    [vr] cull_fov_degrees when the game's own is narrower. The stereo
        //    draws with the headset's view either way, so this only changes
        //    what the game draws. Not while the theatre shows: it draws with
        //    the game's own projection, so the game's own value goes back;
        //  * detail culling: game + 0xA7 = [vr] detail_culling.
        // The mesh LOD distance multiplier the patched LOD picker reads (lod_install):
        // 1 / [vr] lod_distance in VR (0 = always the full mesh), 1 otherwise.
        volatile float g_lod_distance_mul = 1.0f;
        // The prop streaming radius multiplier, squared (stream_update_detour):
        // [vr] prop_distance squared in VR (0 = never unloaded), 1 otherwise.
        volatile float g_prop_radius_mul2 = 1.0f;

        void hold_settings_frame()
        {
            const Config& c = config();
            g_lod_distance_mul = !vr_ready() ? 1.0f : c.lod_distance > 0.0f ? 1.0f / c.lod_distance : 0.0f;
            g_prop_radius_mul2 = !vr_ready() ? 1.0f : c.prop_distance * c.prop_distance;
            if (!vr_ready())
                return;
            __try
            {
                if (!c.camera_shake)
                    *reinterpret_cast<volatile unsigned char*>(0x788EA0) = 0;
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                if (!game)
                    return;
                // DetailCulling (game + 0xA7; the debug flag table at 0x5728xx,
                // flag id 0x7B + 0x2C): 1 fades out small far things by their
                // size on screen (0x43EA73). Held, since the game sets it.
                *reinterpret_cast<volatile unsigned char*>(game + 0xA7) = c.detail_culling ? 1 : 0;
                // [vr] full_detail: the detail switch of the camera the
                // entity / render-item prepare reads (**(game + 0x1CC) +
                // 0x15C; 0 on cutscene cameras): 0 = every detail level 1, no
                // distance / size fade, no 2400-unit animation gate. Put back
                // to 1 only on the camera we cleared.
                {
                    static uintptr_t cleared = 0;
                    const uintptr_t list = *reinterpret_cast<const uintptr_t*>(game + 0x1CC);
                    const uintptr_t dcam = list ? *reinterpret_cast<const uintptr_t*>(list) : 0;
                    if (dcam && c.full_detail)
                    {
                        volatile unsigned char* sw = reinterpret_cast<volatile unsigned char*>(dcam + 0x15C);
                        if (*sw)
                        {
                            *sw = 0;
                            cleared = dcam;
                        }
                    }
                    else if (cleared)
                    {
                        if (dcam == cleared)
                            *reinterpret_cast<volatile unsigned char*>(dcam + 0x15C) = 1;
                        cleared = 0;
                    }
                }
                const uintptr_t cam = *reinterpret_cast<const uintptr_t*>(game + 0x8C98);
                if (!cam)
                    return;
                float* fov = reinterpret_cast<float*>(cam + 0x30);
                const float want = c.cull_fov_degrees * 2.0f;
                // The game's own value: the last one narrower than ours. Ours
                // (also written by the Lua hook at level start) and god
                // mode's (+0x30, god_frame.cpp) are never narrower.
                // The theatre window's (wider than the game's own) is ours too.
                static uintptr_t own_cam = 0;
                static float own = 0.0f, theatre_written = 0.0f;
                if (cam != own_cam)
                {
                    own_cam = cam;
                    own = theatre_written = 0.0f;
                }
                if (c.cull_fov_degrees <= 0.0f)
                    return;
                if (*fov > 1.0f && *fov < want - 0.5f && fabsf(*fov - theatre_written) > 0.01f)
                    own = *fov;
                // Unknown: the chase camera's usual 52 degrees, Lua 104.
                g_theatre_game_fov_lua = own > 1.0f ? own : 104.0f;
                if (game_theatre_showing())
                {
                    // The screen: the game's own. The window: wider by
                    // kTheatreWindowCull (in tan), since leaning and turning
                    // look past the game's shot; never past ours.
                    float target = g_theatre_game_fov_lua;
                    if (c.theatre_style == kTheatreWindow)
                    {
                        const float k = 3.14159265f / 720.0f;   // Lua units -> half angle, radians
                        target = fminf(atanf(tanf(target * k) * kTheatreWindowCull) / k, want);
                    }
                    *fov = target;
                    theatre_written = target;
                    return;
                }
                theatre_written = 0.0f;
                if (*fov > 1.0f && *fov < want)
                    *fov = want;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }
    }

    namespace
    {
        // God mode ([god], src/vr/god_seat.h, docs/findings.md). The chase
        // camera's update FUN_004DB540 (thiscall: camera, input, dt) is
        // called by the camera update FUN_004CAEF0 when the camera's type
        // (*(int*)camera) is 2, chase. After it, 4CAEF0 turns the camera to
        // look from its position (+0x08) at its target (FUN_004D1800) and
        // builds its matrices from +0x08 / +0x20, which the game culls and
        // draws with. So the seat goes into +0x08 right after the chase
        // update: the game's own view, culling included, is then the seat's,
        // looking at Raz. The game's own position is put back before its
        // next chase update, so its spring, wall collision and orbit never
        // see the seat. Script cameras (cutscenes) and the other types never
        // run the chase update: those frames are the game's own, life size.
        typedef void(__fastcall* PFN_ChaseUpdate)(char* camera, void* edx, void* input, float dt);
        PFN_ChaseUpdate g_chase_update = nullptr;

        // The seat's running state: here, so it outlives a reload of the
        // logic that updates it (god_frame.h).
        GodSeatState g_seat;

        // The logic's writes into the camera (god_frame.h: the seat at +0x08,
        // with [god] aim_with_head the gaze at +0x20 and the cull field of
        // view at +0x30), applied right after the chase update. The bytes
        // they replaced go back, last first, before the camera's next chase
        // update, so its spring, wall collision and orbit never see them.
        char* g_written_camera = nullptr;
        GodFrameOut g_out;
        unsigned char g_saved[kGodMaxWrites][sizeof(GodWrite::bytes)];
        unsigned g_saved_count = 0;

        // This frame's seat for the draws (god_seat_source); `ran` is set by
        // a chase update that placed it and cleared at Present.
        SRWLOCK g_god_lock = SRWLOCK_INIT;
        struct GodShared
        {
            bool ran = false;
            char* camera = nullptr;
            float pos[3] = {};
            float rot[3][3] = {};
            float scale = 1.0f;
        };
        GodShared g_god;
        // The last chase update's seat, kept for frames paused under a popup
        // ([vr] live_popups): the game runs no chase update then but still
        // draws the world, and first person fell back to the chase camera
        // behind Raz. The pause bit is set at the start of the frame after
        // the last Present, so the seat is read back at draw time.
        GodShared g_god_last;
        const void* active_camera();

        // g_god, or under such a pause the last seat while the same camera
        // draws. Callers hold g_god_lock (shared is enough).
        GodShared god_current_locked()
        {
            if (g_god.ran || !g_god_last.ran || !config().live_popups || !game_paused_popup() ||
                g_god_last.camera != active_camera())
                return g_god;
            return g_god_last;
        }

        bool read_vec3(uintptr_t at, float out[3])
        {
            __try
            {
                memcpy(out, reinterpret_cast<const void*>(at), 12);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
        }

        // Raz's position: the player entity *(game + 0x818C), its body at
        // entity + 0x10, the position at body + 0x40 (what Lua GetPosition,
        // 0x5C1A40 -> 0x5C0C70, reads).
        bool read_raz(float out[3])
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const uintptr_t raz = game ? *reinterpret_cast<const uintptr_t*>(game + 0x818C) : 0;
                const uintptr_t body = raz ? *reinterpret_cast<const uintptr_t*>(raz + 0x10) : 0;
                return body && read_vec3(body + 0x40, out);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Raz's forward: the third row of his body matrix (body + 0x10, rows
        // of four floats: right, up, forward), as Psy-Where reads it.
        bool read_raz_forward(float out[3])
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const uintptr_t raz = game ? *reinterpret_cast<const uintptr_t*>(game + 0x818C) : 0;
                const uintptr_t body = raz ? *reinterpret_cast<const uintptr_t*>(raz + 0x10) : 0;
                return body && read_vec3(body + 0x30, out);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Raz's up: the second row of his body matrix. Off world up where a
        // level has its own gravity (he stands on walls).
        bool read_raz_up(float out[3])
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const uintptr_t raz = game ? *reinterpret_cast<const uintptr_t*>(game + 0x818C) : 0;
                const uintptr_t body = raz ? *reinterpret_cast<const uintptr_t*>(raz + 0x10) : 0;
                return body && read_vec3(body + 0x20, out);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // View reset (a tap of the right stick click, vr_pad.h): pending
        // until this time, taken by the next chase update in the normal
        // chase (not the first-person look, which the tap leaves first).
        ULONGLONG g_view_reset_until = 0;
        // The same tap, for the held gravity ([vr] horizon_lock_gravity_hold,
        // GodFrameIn::regrav): taken by the next god frame in any view,
        // the first-person look too.
        ULONGLONG g_regrav_until = 0;

        // The chase camera's orbit (docs/findings.md 2026-11-16, "View
        // reset"): Lua SetChaseCameraAzimuth -> FUN_004E3990 (thiscall:
        // camera, azimuth in degrees) turns it, moving the camera at once;
        // the azimuth is the heading from the camera to its target,
        // atan2(x, z) of the look. The right stick's orbit up / down is the
        // offset +0x9F0 (degrees) on the altitude +0x96C (the game's 14).
        typedef void(__fastcall* PFN_SetAzimuth)(char* camera, void* edx, float degrees);

        // The chase camera behind Raz, at its own height. False if Raz's
        // facing could not be read.
        bool chase_reset(char* camera, float raz_fwd[3])
        {
            if (!read_raz_forward(raz_fwd))
                return false;
            const float h = sqrtf(raz_fwd[0] * raz_fwd[0] + raz_fwd[2] * raz_fwd[2]);
            if (!(h > 1e-3f))
                return false;
            const float az = atan2f(raz_fwd[0], raz_fwd[2]) * 57.29578f;
            __try
            {
                reinterpret_cast<PFN_SetAzimuth>(0x4E3990)(camera, nullptr, az);
                *reinterpret_cast<float*>(camera + 0x9F0) = 0.0f;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            log("view reset: chase camera behind Raz (azimuth %.1f deg), orbit height back to the game's", az);
            return true;
        }

        // game_psy.h: game_lock_target. Addresses: docs/findings.md
        // (2026-11-15, "The lock target, found"; FUN_0053B200).
        bool read_lock_target(float pos[3], float view[4][4])
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const uintptr_t raz = game ? *reinterpret_cast<const uintptr_t*>(game + 0x818C) : 0;
                if (!raz || *reinterpret_cast<const unsigned char*>(raz + 0x184) == 0)
                    return false;
                const uintptr_t target = *reinterpret_cast<const uintptr_t*>(raz + 0x80);
                if (!target || target == raz)
                    return false;
                const uintptr_t body = *reinterpret_cast<const uintptr_t*>(target + 0x10);
                if (!body || !read_vec3(body + 0x40, pos))
                    return false;
                const uintptr_t camera = *reinterpret_cast<const uintptr_t*>(game + 0x8C98);
                if (!camera)
                    return false;
                memcpy(view, reinterpret_cast<const void*>(camera + 0x50), 64);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c)
                    if (!std::isfinite(view[r][c]))
                        return false;
            return fabsf(view[3][3] - 1.0f) < 1e-3f;
        }

        // The game camera's world -> view matrix (row-vector; camera + 0x50,
        // as read_lock_target reads it), for the camera the game draws with.
        bool game_camera_view_seh(float view[4][4])
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const char* camera = game ? *reinterpret_cast<char* const*>(game + 0x8C98) : nullptr;
                if (!camera)
                    return false;
                memcpy(view, camera + 0x50, 64);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c)
                    if (!std::isfinite(view[r][c]))
                        return false;
            return fabsf(view[3][3] - 1.0f) < 1e-3f;
        }

        bool read_camera_rot(const char* camera, float rot[3][3])
        {
            float q[4];
            __try
            {
                memcpy(q, camera + 0x20, 16);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            const float len = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
            if (!(len > 0.5f && len < 1.5f))
                return false;
            for (float& c : q)
                c /= len;
            god_quat_to_rot(q, rot);
            return true;
        }

        // The camera is glued to another entity (Lua AttachCameraToEntity,
        // 0x56AFA0 -> 0x4CE3D0: entity at +0x210, offset +0x214, rotation
        // +0x220). After the per-type update the camera update FUN_004CAEF0
        // (0x4CB80E) puts the camera on that entity's transform, unless
        // the camera is the active chase camera with +0xA08 bit 0 set. The
        // chase update still orbits Raz, but its result is replaced. The
        // Lair of the Lungfish boss shows the lungfish's view this way
        // (type 2, sub-mode 0), so it has to count as a scripted camera,
        // not one of ours. docs/findings.md 2026-12-08.
        bool camera_attached_seh(const char* cam)
        {
            __try
            {
                const uintptr_t e = *reinterpret_cast<const uintptr_t*>(cam + 0x210);
                if (!e || !*reinterpret_cast<const uintptr_t*>(e + 0x10))
                    return false;
                return !(*reinterpret_cast<const int*>(cam) == 2 && (*reinterpret_cast<const unsigned char*>(cam + 0xA08) & 1));
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void log_camera_attached(const char* cam, bool attached)
        {
            static int told = -1;
            const int was = told;
            if (told == (attached ? 1 : 0))
                return;
            told = attached ? 1 : 0;
            unsigned e = 0;
            __try
            {
                e = *reinterpret_cast<const unsigned*>(cam + 0x210);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            if (attached)
                log("camera: attached to entity %08X by the level script (a scripted view): the game's camera is "
                    "shown, first person and god mode wait", e);
            else if (was >= 0)
                log("camera: no longer attached to an entity");
        }

        // The view this chase camera is shown with now (god_frame.h GodView),
        // or -1 = none of ours (not in VR, the theatre showing (the game's
        // own camera, as classic), the start menu, or not
        // the camera the game draws with). God mode and the level seat
        // (classic view under horizon lock) only in the normal chase
        // (sub-mode +0x908: 0); the first-person look (2) and the others are
        // plain. *first_person: sub-mode 2.
        int chase_view(const char* camera, bool* first_person)
        {
            *first_person = false;
            const Config& c = config();
            if (!vr_ready() || game_theatre_showing() || in_start_menu())
                return -1;
            int sub = -1;
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                if (!game || *reinterpret_cast<char* const*>(game + 0x8C98) != camera)
                    return -1;
                sub = *reinterpret_cast<const int*>(camera + 0x908);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -1;
            }
            const bool attached = camera_attached_seh(camera);
            log_camera_attached(camera, attached);
            if (attached)
                return -1;
            *first_person = sub == 2;
            if (sub != 0)
                return kGodViewPlain;
            if (g_body_view && c.controls.first_person_body)
                return kGodViewBody;
            return c.god_mode ? kGodViewGod : horizon_lock_applies() ? kGodViewLevel : kGodViewPlain;
        }

        // The active camera is the chase camera in its first-person look.
        bool in_first_person()
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const char* cam = game ? *reinterpret_cast<char* const*>(game + 0x8C98) : nullptr;
                return cam && *reinterpret_cast<const int*>(cam) == 2 && *reinterpret_cast<const int*>(cam + 0x908) == 2;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Puts back what the logic's writes replaced; true if the position
        // (+0x08) was among them.
        bool undo_writes(char* camera)
        {
            bool moved = false;
            for (unsigned i = g_saved_count; i-- > 0;)
            {
                const GodWrite& w = g_out.writes[i];
                __try
                {
                    memcpy(camera + w.offset, g_saved[i], w.size);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
                moved = moved || (w.offset < 0x14 && w.offset + w.size > 0x08);
            }
            return moved;
        }

        // Applies the logic's writes, keeping what they replace; stops at the
        // first that fails (nothing after it is undone either).
        void apply_writes(char* camera)
        {
            g_saved_count = 0;
            for (unsigned i = 0; i < g_out.write_count && i < kGodMaxWrites; ++i)
            {
                const GodWrite& w = g_out.writes[i];
                if (w.size == 0 || w.size > sizeof(w.bytes) || w.offset + w.size > kGodWriteSpan)
                    break;
                __try
                {
                    memcpy(g_saved[i], camera + w.offset, w.size);
                    memcpy(camera + w.offset, w.bytes, w.size);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    break;
                }
                g_saved_count = i + 1;
            }
            g_written_camera = g_saved_count ? camera : nullptr;
        }

        // --- God mode pick-up ([god] pickup, experimental, 2026-12-08) -----
        // Grip near Raz's head (a ball pickup_zone metres at his size round a
        // point kPickHeadUnits above his feet) to pick him up; he really
        // moves: each frame after the chase update his position (body +
        // 0x40) is put under the hand as it was at the grab, his velocity
        // (+ 0x68) zeroed and his gravity flag (+ 0x54 bit 8, Lua
        // PHYSICS_APPLYGRAVITY) cleared. Let go to drop him (gravity back,
        // the game drops him), or let go while the hand moves to throw him
        // (god_pluck's release velocity, at the shown scale, handed to the
        // game: ground states cleared, SetVelocity; the game flies and
        // lands him). Simulator, 2026-12-08: a hold by the gravity flag
        // keeps his height exactly, a velocity set while airborne arcs and
        // lands normally, on the ground it needs PHYSICSSTATE_ONGROUND and
        // ONWALKABLEGROUND cleared first, and drops of 20 m do him no harm.
        // God_pluck's maths is z-up, the game y-up: a quarter turn about x
        // between them (pick_to_z / pick_from_z).
        //
        // After the user's first headset test (2026-12-08):
        //  * his arms and legs hang as a ragdoll (god_pluck's limb pendulums,
        //    held and thrown; pick_limbs_apply_seh after his update); the body
        //    itself stays upright (no swing yet);
        //  * let go, he flies and falls at the shown scale: the game's
        //    gravity (2700 units/s^2) is about a third of real gravity at the
        //    table's scale, so the flight adds the rest and keeps a throw's
        //    sideways speed (the game damps it), until he lands (+ 0x94 bit
        //    0, PHYSICSSTATE_ONGROUND) or hits a wall;
        //  * the seat's leash keeps to the grab point until he lands, then
        //    eases to him (no jump after a long throw);
        //  * a hand in the zone or holding him has its whole controller kept
        //    from the game (vr_pad_claim_hand; the menu button still pauses).
        PluckState g_pick;
        bool g_pick_held = false;           // we hold him (the per-frame writes run)
        // On a palm: his feet in the hand's frame (rows of its world turn,
        // about the grip's origin), set as he gets on.
        float g_palm_local[3] = {};
        bool g_palm_glued = false;
        // Let go (dropped or thrown) and not landed yet.
        bool g_pick_air = false;
        float g_pick_air_time = 0.0f;
        bool g_pick_air_ready = false;      // the release's Lua has run (pickup_lua_frame)
        bool g_pick_keep_h = false;         // a throw's sideways speed is kept (no wall hit yet)
        float g_pick_h[2] = {};             // ... that speed (x, z), units / s
        float g_pick_gravity = 0.0f;        // the flight's gravity, units / s^2 (the shown scale's)
        float g_pick_anchor[3] = {};        // the seat's leash keeps to this while held and flying
        // Landed: the leash eases from the anchor to him.
        bool g_pick_following = false;
        float g_pick_follow[3] = {};
        // The Lua for the frame boundary (pickup_lua_frame): 1 picked up,
        // 2 dropped, 3 thrown (the flags; then 4, its velocity g_pick_vel,
        // game units / s, a frame later).
        volatile LONG g_pick_lua = 0;
        float g_pick_vel[3] = {};
        const float kPickHeadUnits = 110.0f;    // his head's middle above his feet (head 95, top 143)
        const float kPickRazUnits = 125.0f;     // his height
        const float kGameGravity = 2700.0f;     // GetPhysicsConstant(PHYSICS_GRAVITY), units / s^2
        const float kPickMaxAir = 10.0f;        // seconds: then he counts as landed whatever the state

        // For Raz's next update (pick_limbs_apply_seh): each limb's turn
        // (0/1 his left / right arm, 2/3 legs) and the knees', god_pluck's
        // (z-up world), each hanging in the world (under his turned body).
        // body: his whole drawn body turned by `rot` (y-up world) about the
        // point he was grabbed by, `pivot_off` from his feet (y-up world):
        // held, the holding hand's turn since the grab (a doll in the hand,
        // as Legend and Underworld); thrown, that turn and then the tumble;
        // eased back upright after a landing or a drop.
        struct PickDraw
        {
            bool on = false;
            Mat4 limb[4];
            Mat4 knee[2];
            bool body = false;
            Mat4 rot;
            float pivot_off[3] = {};
            // His head's sway (god_pluck's z-up tilt terms), about neckJA_1.
            bool head = false;
            Mat4 head_rot;
            Mat4 frame = Mat4::identity();  // the gravity frame (g_pick_g)
        };
        PickDraw g_pick_draw;
        // The head's sway ([god] head_wiggle; user 2026-12-09, as Lara's in
        // Underworld): a damped spring, not limp, pushed by the acceleration
        // of whatever carries him (the holding hand, or the palm), level
        // only. Tilt terms as god_pluck's: (tx, ty) z-up, radians.
        float g_head_tilt[2] = {}, g_head_vel[2] = {};
        float g_head_last[3] = {}, g_head_last_v[2] = {}, g_head_acc[2] = {};
        bool g_head_have = false;
        Mat4 g_pick_hand0 = Mat4::identity();   // the holding hand's world turn at the grab (rows: its axes)
        Mat4 g_pick_rot = Mat4::identity();     // his drawn turn, last frame (y-up world)
        float g_pick_rot_w = 0.0f;              // its weight: 1 held / flying, back to 0 after
        Mat4 g_pick_release_rot = Mat4::identity();  // the hand's turn at a throw
        Mat4 g_pick_tilt0 = Mat4::identity();   // god_pluck's body turn at a throw (z-up): the tumble is relative to it
        float g_pick_pivot_off[3] = {};         // the grab point less his feet (y-up world)
        // Which of each hand's points (vr_hand_grip_points) is its grab
        // point: the one nearest his zone, kept while that hand holds him.
        int g_pick_point[2] = { 8, 8 };
        const float kPickColumnHeight = 1.3f;   // metres at his size: the grab column (he is 1.25 m)
        const float kPickHandMargin = 0.02f;    // real metres added round the column (the hand's skin)
        // Hand gestures are off while he is held and until this time after a
        // let-go (the hand that held him up reads as a raised-hand float).
        ULONGLONG g_pick_gestures_at = 0;
        const ULONGLONG kPickGestureMs = 2000;
        // The hand that let him go keeps its controller from the game for
        // kPickLetGoMs, and on while its trigger is still held (up to
        // kPickLetGoMaxMs): a grip held with grip and trigger fired the
        // trigger (a psi blast) just after a throw (user 2026-12-09).
        int g_pick_let_go_hand = -1;
        int g_pick_holder = -1;             // the hand holding him, kept past pluck_step's release
        ULONGLONG g_pick_let_go_at = 0;
        const ULONGLONG kPickLetGoMs = 500, kPickLetGoMaxMs = 2000;
        // The grab ball this frame (world, units) for [god] pickup_show_zone
        // (game_pickup_zone, read at Present).
        struct PickZone
        {
            bool valid = false;
            float base[3] = {};             // the column's bottom centre (world)
            float height = 0.0f;            // units, along `up`
            float up[3] = { 0.0f, 1.0f, 0.0f };     // the gravity frame's (world)
            float right[3] = { 1.0f, 0.0f, 0.0f };
            float fwd[3] = { 0.0f, 0.0f, 1.0f };
            float radius = 0.0f;
            int state = 0;
            unsigned points = 0;
            float point[PickupZoneRoom::kMaxPoints][3] = {};    // room metres
            unsigned char kind[PickupZoneRoom::kMaxPoints] = {};
            float raz_cm = 0.0f, scale = 0.0f, zone_m = 0.0f;
        };
        PickZone g_pick_zone;
        // His action state when the flight began (pickup_frame): a change to
        // anything not in the air ends the tumble.
        char g_pick_air_state[64] = {};

        // The pick-up's gravity frame (user 2026-12-09): world up, or Raz's
        // own up where the view follows his gravity (view_follows_gravity:
        // the Milkman Conspiracy, the levels without horizon lock such as
        // Sasha's shooting gallery), as the camera's levelling. Rows: right,
        // up, forward (world), about g_pick_o. Taken afresh each frame while
        // nothing is going on, kept while he is held, on a palm or flying
        // (a frame turning under god_pluck's state would read as motion).
        Mat4 g_pick_g = Mat4::identity();
        float g_pick_o[3] = {};

        // A world point (y-up) into god_pluck's z-up frame, and back; the
        // _dir ones for directions and velocities (no origin).
        void pick_dir_to_z(const float g[3], float p[3])
        {
            float l[3];
            for (int r = 0; r < 3; ++r)
                l[r] = g[0] * g_pick_g.m[r][0] + g[1] * g_pick_g.m[r][1] + g[2] * g_pick_g.m[r][2];
            p[0] = l[0]; p[1] = -l[2]; p[2] = l[1];
        }

        void pick_dir_from_z(const float p[3], float g[3])
        {
            const float l[3] = { p[0], p[2], -p[1] };
            for (int k = 0; k < 3; ++k)
                g[k] = l[0] * g_pick_g.m[0][k] + l[1] * g_pick_g.m[1][k] + l[2] * g_pick_g.m[2][k];
        }

        void pick_to_z(const float g[3], float p[3])
        {
            const float d[3] = { g[0] - g_pick_o[0], g[1] - g_pick_o[1], g[2] - g_pick_o[2] };
            pick_dir_to_z(d, p);
        }

        void pick_from_z(const float p[3], float g[3])
        {
            pick_dir_from_z(p, g);
            for (int k = 0; k < 3; ++k)
                g[k] += g_pick_o[k];
        }

        uintptr_t raz_body_seh()
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const uintptr_t raz = game ? *reinterpret_cast<const uintptr_t*>(game + 0x818C) : 0;
                return raz ? *reinterpret_cast<const uintptr_t*>(raz + 0x10) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
        }

        // Held: his feet at `feet`, no velocity, no gravity.
        bool pick_hold_seh(const float feet[3])
        {
            const uintptr_t body = raz_body_seh();
            if (!body)
                return false;
            __try
            {
                float* pos = reinterpret_cast<float*>(body + 0x40);
                float* vel = reinterpret_cast<float*>(body + 0x68);
                for (int k = 0; k < 3; ++k)
                {
                    pos[k] = feet[k];
                    vel[k] = 0.0f;
                }
                // NOPHYSICS on, gravity off: his step does not run, so he
                // keeps the ground state he was picked up in (and his
                // standing animation); gravity off alone put him in Fall.
                *reinterpret_cast<unsigned*>(body + 0x54) =
                    (*reinterpret_cast<unsigned*>(body + 0x54) | 4u) & ~8u;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Flying or falling after a release: the rest of the shown scale's
        // gravity, and a throw's sideways speed kept until something stops
        // it. *landed: on the ground (state bit 0). False if unreadable.
        bool pick_flight_seh(float dt, bool* landed)
        {
            const uintptr_t body = raz_body_seh();
            if (!body)
                return false;
            __try
            {
                const unsigned state = *reinterpret_cast<const unsigned*>(body + 0x94);
                *landed = (state & 1u) != 0;
                if (*landed || !g_pick_air_ready)
                    return true;
                // Floating down (levitation's float, PHYSICSSTATE_PSIFLOAT =
                // bit 14, or on the ball, control handler 3): the game's slow
                // fall and its steering, not ours (user 2026-12-08).
                if ((state & (1u << 14)) || control_handler_id_seh() == 3)
                {
                    g_pick_keep_h = false;
                    return true;
                }
                float* vel = reinterpret_cast<float*>(body + 0x68);
                // Along the gravity frame's up (Raz's own in the gravity levels).
                const float* u = g_pick_g.m[1];
                if (g_pick_gravity > kGameGravity)
                    for (int k = 0; k < 3; ++k)
                        vel[k] -= u[k] * (g_pick_gravity - kGameGravity) * dt;
                if (g_pick_keep_h)
                {
                    // The throw's speed square to up (g_pick_h: along the
                    // frame's right and forward) kept until something stops it.
                    const float* r = g_pick_g.m[0];
                    const float* f = g_pick_g.m[2];
                    const float vr = vel[0] * r[0] + vel[1] * r[1] + vel[2] * r[2];
                    const float vf = vel[0] * f[0] + vel[1] * f[1] + vel[2] * f[2];
                    const float hh = g_pick_h[0] * g_pick_h[0] + g_pick_h[1] * g_pick_h[1];
                    const float dot = vr * g_pick_h[0] + vf * g_pick_h[1];
                    if (hh > 1.0f && dot > 0.5f * hh)
                        for (int k = 0; k < 3; ++k)
                            vel[k] += (g_pick_h[0] - vr) * r[k] + (g_pick_h[1] - vf) * f[k];
                    else
                        g_pick_keep_h = false;  // a wall (or the game) stopped it
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Let go (at the end of god mode too): the game has him again.
        void pick_let_go(const char* why, bool thrown, float gravity)
        {
            if (!g_pick_held)
                return;
            g_pick_let_go_hand = g_pick_holder;
            g_pick_let_go_at = GetTickCount64();
            g_pick_held = false;
            g_pick_gestures_at = GetTickCount64() + kPickGestureMs;
            g_pick_air_state[0] = 0;
            g_pick_air = true;
            g_pick_air_time = 0.0f;
            g_pick_air_ready = false;
            g_pick_keep_h = thrown;
            // The throw's speed square to up, along the frame's right and forward.
            {
                const float* r = g_pick_g.m[0];
                const float* f = g_pick_g.m[2];
                g_pick_h[0] = thrown ? g_pick_vel[0] * r[0] + g_pick_vel[1] * r[1] + g_pick_vel[2] * r[2] : 0.0f;
                g_pick_h[1] = thrown ? g_pick_vel[0] * f[0] + g_pick_vel[1] * f[1] + g_pick_vel[2] * f[2] : 0.0f;
            }
            g_pick_gravity = gravity;
            InterlockedExchange(&g_pick_lua, thrown ? 3 : 2);
            if (thrown)
                log("pickup: thrown (%s), velocity %.0f %.0f %.0f units/s, gravity %.0f", why, g_pick_vel[0],
                    g_pick_vel[1], g_pick_vel[2], gravity);
            else
                log("pickup: dropped (%s)", why);
        }

        // Landed (or given up on): the leash eases to him from the anchor.
        void pick_landed(const char* why, bool follow)
        {
            if (!g_pick_air)
                return;
            g_pick_air = false;
            g_pick_following = follow;
            memcpy(g_pick_follow, g_pick_anchor, sizeof(g_pick_follow));
            if (g_pick.flying)
                pluck_land(g_pick);
            log("pickup: landed (%s) after %.2f s", why, g_pick_air_time);
        }

        void pickup_lua_frame()
        {
            const LONG what = InterlockedExchange(&g_pick_lua, 0);
            if (!what)
                return;
            char source[384];
            // Picked up: physics off (PHYSICS_NOPHYSICS) and gravity off. His
            // step then does not run and he keeps his ground state and his
            // standing animation; gravity off alone, his step cleared the
            // ground state and he fell into Fall: a pained face, head hung,
            // arms flung out (user 2026-12-08; simulator, scripted).
            // A throw: the flags back first, the velocity on the NEXT frame
            // (the simulator: SetVelocity in the same call as the flags'
            // restore was lost, he just dropped).
            if (what == 1)
                sprintf_s(source, "SetPhysicsFlag(Global.player,PHYSICS_NOPHYSICS,1) "
                                  "SetPhysicsFlag(Global.player,PHYSICS_APPLYGRAVITY,0)");
            else if (what == 2)
                sprintf_s(source, "SetPhysicsFlag(Global.player,PHYSICS_NOPHYSICS,0) "
                                  "SetPhysicsFlag(Global.player,PHYSICS_APPLYGRAVITY,1) "
                                  "SetPhysicsState(Global.player,PHYSICSSTATE_ONGROUND,0) "
                                  "SetPhysicsState(Global.player,PHYSICSSTATE_ONWALKABLEGROUND,0) "
                                  "SetVelocity(Global.player,0,0,0)");
            else if (what == 3)
                sprintf_s(source, "SetPhysicsFlag(Global.player,PHYSICS_NOPHYSICS,0) "
                                  "SetPhysicsFlag(Global.player,PHYSICS_APPLYGRAVITY,1) "
                                  "SetPhysicsState(Global.player,PHYSICSSTATE_ONGROUND,0) "
                                  "SetPhysicsState(Global.player,PHYSICSSTATE_ONWALKABLEGROUND,0)");
            else
                sprintf_s(source, "SetPhysicsState(Global.player,PHYSICSSTATE_ONGROUND,0) "
                                  "SetPhysicsState(Global.player,PHYSICSSTATE_ONWALKABLEGROUND,0) "
                                  "SetVelocity(Global.player,%.1f,%.1f,%.1f)",
                          g_pick_vel[0], g_pick_vel[1], g_pick_vel[2]);
            if (!lua_do_string_seh(source))
                log("pickup: the Lua call failed (astralathe.log has the message)");
            if (what == 3)
                InterlockedCompareExchange(&g_pick_lua, 4, 0);  // the velocity next frame
            else if (what != 1)
                g_pick_air_ready = true;
        }

        // God mode's leash point this frame (the chase update, before the
        // seat logic): the anchor while he is held or flying, then easing
        // to him once he has landed.
        void pick_leash(float raz[3], float dt)
        {
            if (g_pick_held || g_pick_air)
            {
                memcpy(raz, g_pick_anchor, 12);
                return;
            }
            if (!g_pick_following)
                return;
            const float f = dt > 0.0f ? 1.0f - expf(-dt / 0.3f) : 0.0f;
            float d2 = 0.0f;
            for (int k = 0; k < 3; ++k)
            {
                g_pick_follow[k] += (raz[k] - g_pick_follow[k]) * f;
                const float d = raz[k] - g_pick_follow[k];
                d2 += d * d;
            }
            if (d2 < 4.0f)
                g_pick_following = false;
            memcpy(raz, g_pick_follow, 12);
        }

        void pick_off(const char* why)
        {
            pick_let_go(why, false, 0.0f);
            pick_landed(why, false);
            g_pick_following = false;
            pluck_reset(g_pick);
            g_pick_zone.valid = false;
            g_palm_glued = false;
            g_pick_draw.on = false;
            g_pick_draw.body = false;
            g_pick_draw.head = false;
            g_pick_rot_w = 0.0f;
            g_head_tilt[0] = g_head_tilt[1] = g_head_vel[0] = g_head_vel[1] = 0.0f;
            g_head_have = false;
            vr_pad_claim_hand(0, false);
            vr_pad_claim_hand(1, false);
        }

        // A hand's world turn (rows: its axes in the world, y-up), from its
        // room pose through the seat (as blast_room_to_world).
        Mat4 pick_hand_world(const Mat4& hand)
        {
            Mat4 w = Mat4::identity();
            for (int r = 0; r < 3; ++r)
            {
                const float v[3] = { hand.m[r][0], hand.m[r][1], -hand.m[r][2] };
                for (int i = 0; i < 3; ++i)
                    w.m[r][i] = g_out.rot[i][0] * v[0] + g_out.rot[i][1] * v[1] + g_out.rot[i][2] * v[2];
            }
            return w;
        }

        Mat4 pick_transpose3(const Mat4& m)
        {
            Mat4 t = Mat4::identity();
            for (int r = 0; r < 3; ++r)
                for (int k = 0; k < 3; ++k)
                    t.m[r][k] = m.m[k][r];
            return t;
        }

        // z-up (god_pluck) turn -> y-up world turn: Q R Q^T (Q: pick_to_z).
        Mat4 pick_rot_from_z(const Mat4& rz)
        {
            Mat4 q = Mat4::identity();
            q.m[1][1] = 0.0f; q.m[1][2] = 1.0f;
            q.m[2][1] = -1.0f; q.m[2][2] = 0.0f;
            return pick_transpose3(g_pick_g) * (q * rz * pick_transpose3(q)) * g_pick_g;
        }

        // The frame from an up (unit): right = world x (or z) made square
        // to it, forward = right x up.
        Mat4 pick_frame_from_up(const float up[3])
        {
            float r[3] = { 1.0f, 0.0f, 0.0f };
            if (fabsf(up[0]) > 0.9f)
            {
                r[0] = 0.0f;
                r[2] = 1.0f;
            }
            const float d = r[0] * up[0] + r[1] * up[1] + r[2] * up[2];
            for (int k = 0; k < 3; ++k)
                r[k] -= d * up[k];
            const float n = sqrtf(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
            for (int k = 0; k < 3; ++k)
                r[k] /= n;
            const float f[3] = { r[1] * up[2] - r[2] * up[1], r[2] * up[0] - r[0] * up[2],
                                 r[0] * up[1] - r[1] * up[0] };
            Mat4 g = Mat4::identity();
            for (int k = 0; k < 3; ++k)
            {
                g.m[0][k] = r[k];
                g.m[1][k] = up[k];
                g.m[2][k] = f[k];
            }
            return g;
        }

        // The grab zone at this world scale: the gates set in the God mode
        // tab (by log scale, held past the ends), else [god] pickup_zone.
        float pick_zone_for_scale(const Config& c, float scale)
        {
            float s[3], m[3];
            int n = 0;
            for (int i = 0; i < 3; ++i)
                if (c.god_zone_gate_scale[i] > 0.0f && c.god_zone_gate_m[i] > 0.0f)
                {
                    s[n] = logf(c.god_zone_gate_scale[i]);
                    m[n] = c.god_zone_gate_m[i];
                    ++n;
                }
            if (n == 0)
                return c.god_pickup_zone;
            for (int i = 0; i < n; ++i)
                for (int j = i + 1; j < n; ++j)
                    if (s[j] < s[i])
                    {
                        float t = s[i]; s[i] = s[j]; s[j] = t;
                        t = m[i]; m[i] = m[j]; m[j] = t;
                    }
            const float x = logf(scale > 0.0f ? scale : 1.0f);
            if (x <= s[0])
                return m[0];
            if (x >= s[n - 1])
                return m[n - 1];
            for (int i = 0; i + 1 < n; ++i)
                if (x <= s[i + 1])
                {
                    const float span = s[i + 1] - s[i];
                    const float t = span > 1e-6f ? (x - s[i]) / span : 1.0f;
                    return m[i] + (m[i + 1] - m[i]) * t;
                }
            return m[n - 1];
        }

        // Once per chase update. `active`: god mode's seat (g_out) is this
        // frame's and the pick-up is on.
        void pickup_frame(bool active, float real_dt)
        {
            const Config& c = config();
            if (!active || !c.god_pickup || !g_out.seat)
            {
                pick_off(!c.god_pickup ? "pick-up turned off" : "left god mode");
                return;
            }
            const float metre = c.world_scale > 1.0f ? c.world_scale : 100.0f;
            PluckParams p;
            p.metre = metre;
            p.table = metre * (g_out.scale > 0.0f ? g_out.scale : 1.0f);
            // The zone (user 2026-12-08): a column round his whole body, as
            // Legend's, sized to him ([god] pickup_zone its radius, metres at
            // his size) with only a skin's margin for the hand, since any
            // part of the hand counts (below). Scaled up and close, a hand
            // has to touch him before its controller is taken.
            p.head_only = false;
            // The zone at his size: the gates by world scale (debug buttons,
            // user 2026-12-09), else [god] pickup_zone.
            p.column_radius = fminf(fmaxf(pick_zone_for_scale(c, g_out.scale), 0.05f), 5.0f);
            p.palm_enabled = c.god_palm;
            // Tipped off past [god] palm_tip_deg from level (user 2026-12-09:
            // god_pluck's 72 degrees let him stand on a nearly upright hand).
            // Getting on needs a palm a little flatter than that.
            {
                const float tip = fminf(fmaxf(c.god_palm_tip_deg, 10.0f), 80.0f) * 0.01745329f;
                p.palm_off_dot = cosf(tip);
                p.palm_on_dot = cosf(0.8f * tip);
                p.palm_release_dot = p.palm_on_dot;
            }
            p.column_height = kPickColumnHeight;
            p.column_margin = kPickHandMargin;
            p.settle_seconds = 0.1f;
            p.throw_enabled = true;
            p.throw_scale = fminf(fmaxf(c.god_throw_scale, 0.0f), 3.0f);
            p.throw_max_time = kPickMaxAir;
            p.throw_spin = fminf(fmaxf(c.god_throw_spin, 0.0f), 3.0f);

            PluckInput in;
            in.dt = real_dt;
            float feet[3], up[3] = { 0.0f, 1.0f, 0.0f }, fwd[3] = { 0.0f, 0.0f, 1.0f };
            if (!read_raz(feet))
            {
                pick_off("no Raz");
                return;
            }
            read_raz_up(up);
            // The gravity frame, kept while anything is going on.
            if (!g_pick_held && !g_pick_air && !g_pick.flying && g_pick.palm < 0 && g_pick.hand < 0)
            {
                float u[3] = { 0.0f, 1.0f, 0.0f };
                if (view_follows_gravity())
                {
                    const float n = sqrtf(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
                    if (n > 1e-3f)
                        for (int k = 0; k < 3; ++k)
                            u[k] = up[k] / n;
                }
                g_pick_g = pick_frame_from_up(u);
                memcpy(g_pick_o, feet, sizeof(g_pick_o));
            }
            pick_to_z(feet, in.root);
            // His facing and his right, level (the knees bend backward, the
            // legs spread to his sides).
            if (read_raz_forward(fwd))
            {
                float fz[3];
                pick_dir_to_z(fwd, fz);
                const float n = sqrtf(fz[0] * fz[0] + fz[1] * fz[1]);
                if (n > 1e-3f)
                {
                    in.facing[0] = fz[0] / n;
                    in.facing[1] = fz[1] / n;
                    // z-up: right = facing turned clockwise seen from above.
                    in.right[0] = in.facing[1];
                    in.right[1] = -in.facing[0];
                }
            }
            in.apparent_height = kPickRazUnits / p.table;
            float zr, zb, zt;
            pluck_zone(p, in.root, &zr, &zb, &zt);
            // Each hand: of the points across the hand model (fingertips,
            // thumb, knuckles, palm, wrist), the one deepest in (or nearest)
            // his column is the hand's point, so any part of the hand that
            // touches him counts (before, only the controller's grip point
            // did, and the hand is huge next to him). A holding hand keeps
            // the point it grabbed with.
            Mat4 hand_w[2];
            float hand_o[2][3] = {};        // each grip's origin (world)
            bool hand_ok[2] = {};
            PickZone zone_pts;
            bool claim_in[2] = {};
            // The controller is kept from the game while a hand point is in
            // the column from his waist up (user 2026-12-09: an open palm
            // under his feet was blocked).
            const float waist = in.root[2] + 0.5f * kPickRazUnits;
            for (int h = 0; h < 2; ++h)
            {
                Mat4 hand;
                if (!vr_hand_in_room_metres(h, &hand))
                    continue;
                hand_ok[h] = true;
                hand_w[h] = pick_hand_world(hand);
                blast_room_to_world(hand.m[3], hand_o[h]);
                // The palm (an open hand: god_pluck takes no gripping hand as
                // a platform): its centre and normal, grip space -> room ->
                // world -> z-up.
                if (p.palm_enabled)
                {
                    float pc[3], pn[3];
                    vr_hand_grip_palm(h, pc, pn);
                    const float gc[3] = { pc[0], pc[1], -pc[2] }, gn[3] = { pn[0], pn[1], -pn[2] };
                    float rc[3], rn[3], wc[3], wn[3];
                    for (int k = 0; k < 3; ++k)
                    {
                        rc[k] = gc[0] * hand.m[0][k] + gc[1] * hand.m[1][k] + gc[2] * hand.m[2][k] + hand.m[3][k];
                        rn[k] = gn[0] * hand.m[0][k] + gn[1] * hand.m[1][k] + gn[2] * hand.m[2][k];
                    }
                    blast_room_to_world(rc, wc);
                    if (zone_pts.points < PickupZoneRoom::kMaxPoints)
                    {
                        memcpy(zone_pts.point[zone_pts.points], rc, sizeof(rc));
                        zone_pts.kind[zone_pts.points++] = 2;
                    }
                    const float vn[3] = { rn[0], rn[1], -rn[2] };
                    for (int i = 0; i < 3; ++i)
                        wn[i] = g_out.rot[i][0] * vn[0] + g_out.rot[i][1] * vn[1] + g_out.rot[i][2] * vn[2];
                    const float l = sqrtf(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
                    if (l > 1e-4f)
                    {
                        for (int k = 0; k < 3; ++k)
                            wn[k] /= l;
                        pick_to_z(wc, in.palm_centre[h]);
                        pick_dir_to_z(wn, in.palm_normal[h]);
                        in.palm_valid[h] = true;
                    }
                }
                float grip_pts[kHandGripPoints][3];
                const int n = vr_hand_grip_points(h, grip_pts);
                float best_z[3] = {};
                float best = 1e30f;
                int best_i = -1;
                for (int i = 0; i < n; ++i)
                {
                    if (g_pick.hand == h && i != g_pick_point[h])
                        continue;
                    // Grip space (OpenXR) -> room (z flipped, as the pose) -> world -> z-up.
                    const float g[3] = { grip_pts[i][0], grip_pts[i][1], -grip_pts[i][2] };
                    float room[3], w[3], z[3];
                    for (int k = 0; k < 3; ++k)
                        room[k] = g[0] * hand.m[0][k] + g[1] * hand.m[1][k] + g[2] * hand.m[2][k] + hand.m[3][k];
                    blast_room_to_world(room, w);
                    pick_to_z(w, z);
                    const float dx = z[0] - in.root[0], dy = z[1] - in.root[1];
                    const float across = sqrtf(dx * dx + dy * dy);
                    if (across <= zr && z[2] >= waist && z[2] <= zt)
                        claim_in[h] = true;
                    if (zone_pts.points < PickupZoneRoom::kMaxPoints)
                    {
                        memcpy(zone_pts.point[zone_pts.points], room, sizeof(room));
                        zone_pts.kind[zone_pts.points++] = 0;
                    }
                    const float outside = fmaxf(zb - z[2], 0.0f) + fmaxf(z[2] - zt, 0.0f);
                    const float score = across + 4.0f * outside;
                    if (score < best)
                    {
                        best = score;
                        best_i = i;
                        memcpy(best_z, z, sizeof(best_z));
                    }
                }
                if (best_i < 0)
                    continue;
                // The point in use, lit (the hand's points were added in order).
                {
                    const int first = (int)zone_pts.points - n;
                    if (g_pick.hand != h && first + best_i >= 0)
                        zone_pts.kind[first + best_i] = 1;
                    else if (g_pick.hand == h && zone_pts.points > 0)
                        zone_pts.kind[zone_pts.points - 1] = 1;
                }
                g_pick_point[h] = best_i;
                memcpy(in.point[h], best_z, sizeof(best_z));
                in.point_valid[h] = true;
                in.grip[h] = xr_input_squeeze(h) > 0.6f;
            }

            if (g_pick.hand >= 0)
                g_pick_holder = g_pick.hand;
            PluckEvents ev;
            pluck_step(g_pick, p, in, &ev);
            if (ev.picked_up)
                g_pick_holder = ev.hand;
            {
                PickZone z = zone_pts;
                z.valid = true;
                z.scale = g_out.scale > 0.0f ? g_out.scale : 1.0f;
                z.raz_cm = kPickRazUnits / z.scale;
                z.zone_m = p.column_radius;
                float base_z[3] = { in.root[0], in.root[1], zb };
                pick_from_z(base_z, z.base);
                z.height = zt - zb;
                for (int k = 0; k < 3; ++k)
                {
                    z.right[k] = g_pick_g.m[0][k];
                    z.up[k] = g_pick_g.m[1][k];
                    z.fwd[k] = g_pick_g.m[2][k];
                }
                z.radius = zr;
                z.state = g_pick_held ? 2 : (g_pick.inside[0] || g_pick.inside[1]) ? 1 : 0;
                g_pick_zone = z;
            }
            const float gravity = p.throw_gravity * p.table;
            if (ev.picked_up)
            {
                // Caught again before the seat caught up: it stays where it is.
                if (g_pick_air || g_pick_following)
                {
                    if (g_pick_following)
                        memcpy(g_pick_anchor, g_pick_follow, sizeof(g_pick_anchor));
                    g_pick_air = false;
                    g_pick_following = false;
                }
                else
                    memcpy(g_pick_anchor, feet, sizeof(feet));
                g_pick_held = true;
                g_palm_glued = false;
                // A doll in the hand: his drawn turn follows the hand's from
                // here, about the grab point. Caught mid-tumble, the turn he
                // has now is kept and the hand turns him on from it.
                const Mat4 have = g_pick_rot_w > 0.0f ? rotation_fraction(g_pick_rot, g_pick_rot_w) : Mat4::identity();
                if (ev.hand >= 0 && hand_ok[ev.hand])
                    g_pick_hand0 = pick_transpose3(have) * hand_w[ev.hand];
                InterlockedExchange(&g_pick_lua, 1);
                log("pickup: picked up by the %s hand (its point %d)", ev.hand == 0 ? "left" : "right",
                    ev.hand >= 0 ? g_pick_point[ev.hand] : -1);
            }
            // The grab point less his feet (y-up): the pivot of his drawn turn.
            if (g_pick_held && g_pick.hand >= 0)
            {
                float off_z[3];
                for (int k = 0; k < 3; ++k)
                    off_z[k] = -g_pick.grab_offset[k];
                pick_dir_from_z(off_z, g_pick_pivot_off);
            }
            // The palm (god_pluck, [god] palm): he gets on when let go over
            // an upturned open palm (released and on_palm together) or when
            // one comes up under his feet (on_palm alone: he is taken as if
            // held); while on it he is held there, standing (his physics
            // off, so his own standing animation); turned over (off_palm)
            // he is let go where he stood.
            if (ev.on_palm)
            {
                if (!g_pick_held)
                {
                    if (g_pick_air || g_pick_following)
                    {
                        if (g_pick_following)
                            memcpy(g_pick_anchor, g_pick_follow, sizeof(g_pick_anchor));
                        g_pick_air = false;
                        g_pick_following = false;
                    }
                    else
                        memcpy(g_pick_anchor, feet, sizeof(feet));
                    g_pick_held = true;
                    InterlockedExchange(&g_pick_lua, 1);
                }
                g_pick_holder = ev.palm_hand;
                // He turns with the palm from here, about his feet (user
                // 2026-12-09); too steep and god_pluck tips him off.
                const Mat4 have = g_pick_rot_w > 0.0f ? rotation_fraction(g_pick_rot, g_pick_rot_w) : Mat4::identity();
                if (ev.palm_hand >= 0 && hand_ok[ev.palm_hand])
                    g_pick_hand0 = pick_transpose3(have) * hand_w[ev.palm_hand];
                g_pick_pivot_off[0] = g_pick_pivot_off[1] = g_pick_pivot_off[2] = 0.0f;
                // Glued (user 2026-12-09: following the palm's centre in the
                // world and its turn apart, he slid out of step): his feet
                // where god_pluck stood him, kept in the hand's own frame.
                if (ev.palm_hand >= 0 && hand_ok[ev.palm_hand])
                {
                    // Lifted off the palm's centre along its normal ([god]
                    // palm_lift_cm, real: the hand's skin), so his feet stand
                    // on the palm rather than in it (user 2026-12-09).
                    float at[3];
                    pick_from_z(g_pick.target, at);
                    {
                        float nz[3], nw[3];
                        memcpy(nz, in.palm_normal[ev.palm_hand], sizeof(nz));
                        pick_dir_from_z(nz, nw);
                        const float lift = fminf(fmaxf(c.god_palm_lift_cm, 0.0f), 6.0f) * 0.01f * p.table;
                        for (int k = 0; k < 3; ++k)
                            at[k] += nw[k] * lift;
                    }
                    const Mat4& w = hand_w[ev.palm_hand];
                    for (int r = 0; r < 3; ++r)
                        g_palm_local[r] = (at[0] - hand_o[ev.palm_hand][0]) * w.m[r][0] +
                                          (at[1] - hand_o[ev.palm_hand][1]) * w.m[r][1] +
                                          (at[2] - hand_o[ev.palm_hand][2]) * w.m[r][2];
                    g_palm_glued = true;
                }
                log("pickup: on the %s palm", ev.palm_hand == 0 ? "left" : "right");
            }
            if (ev.thrown && g_pick_held)
            {
                pick_dir_from_z(g_pick.fly.vel, g_pick_vel);
                g_pick_release_rot = g_pick_rot;
                g_pick_tilt0 = g_pick.body_rotation;
                pick_let_go("let go moving", true, gravity);
            }
            else if (ev.released && g_pick_held && !ev.on_palm && g_pick.palm < 0)
                pick_let_go("let go", false, gravity);
            if (ev.off_palm && g_pick_held && g_pick.hand < 0)
            {
                // Dropped from where he stood on it (glued: already there).
                if (!g_palm_glued)
                {
                    float g[3];
                    pick_from_z(ev.target, g);
                    pick_hold_seh(g);
                }
                g_palm_glued = false;
                pick_let_go("off the palm", false, gravity);
            }

            if (g_pick_held && g_pick.hand >= 0)
            {
                // His feet under the hand as at the grab.
                float pz[3], g[3];
                for (int k = 0; k < 3; ++k)
                    pz[k] = g_pick.hang[k] + g_pick.grab_offset[k];
                pick_from_z(pz, g);
                if (!pick_hold_seh(g))
                    pick_let_go("his body is gone", false, gravity);
            }
            else if (g_pick_held && g_pick.palm >= 0)
            {
                // Standing on the palm: his feet glued to the hand (its frame),
                // else where god_pluck has them.
                float g[3];
                const int ph = g_pick.palm;
                if (g_palm_glued && hand_ok[ph])
                {
                    for (int k = 0; k < 3; ++k)
                        g[k] = hand_o[ph][k] + g_palm_local[0] * hand_w[ph].m[0][k] +
                               g_palm_local[1] * hand_w[ph].m[1][k] + g_palm_local[2] * hand_w[ph].m[2][k];
                }
                else
                    pick_from_z(g_pick.target, g);
                if (!pick_hold_seh(g))
                    pick_let_go("his body is gone", false, gravity);
            }
            else if (g_pick_held)
                pick_let_go("no hand or palm", false, gravity);
            else if (g_pick_air)
            {
                g_pick_air_time += real_dt;
                // Anything he does on his own ends the flight and its tumble at
                // once, upright (user 2026-12-08: landing on a tightrope or
                // starting the float kept him turned): another control
                // handler (rope, pole, ball, ...), the float, or his action
                // state changing to one not in the air.
                char st[64] = {};
                const int handler = control_handler_id_seh();
                const bool st_ok = raz_action_state_seh(st, sizeof(st));
                if (st_ok && g_pick_air_ready && g_pick_air_time > 0.1f && !g_pick_air_state[0])
                {
                    strcpy_s(g_pick_air_state, st);
                    log("pickup: in the air as %s", st);
                }
                const char* action = nullptr;
                if (g_pick_air_ready && g_pick_air_time > 0.1f)
                {
                    if (handler > 0)
                        action = "another control handler";
                    else if (st_ok && strstr(st, "Float"))
                        action = "the float";
                    else if (st_ok && g_pick_air_state[0] && strcmp(st, g_pick_air_state) != 0 && !in_air_state(st))
                        action = "an action";
                }
                bool landed = false;
                if (action)
                {
                    log("pickup: %s (state %s, handler %d): the tumble ends", action, st_ok ? st : "?", handler);
                    g_pick_rot_w = 0.0f;
                    pick_landed(action, true);
                }
                else if (!pick_flight_seh(real_dt, &landed))
                    pick_landed("his body is gone", true);
                else if (landed && g_pick_air_ready && g_pick_air_time > 0.1f)
                    pick_landed("on the ground", true);
                else if (g_pick_air_time > kPickMaxAir)
                    pick_landed("time out", true);
                else if (g_pick.flying)
                {
                    // The module's flight follows him (its limbs swing from it).
                    float centre[3], cz[3];
                    for (int k = 0; k < 3; ++k)
                        centre[k] = feet[k] + g_pick_g.m[1][k] * (0.5f * kPickRazUnits);
                    pick_to_z(centre, cz);
                    pluck_fly_move(g_pick, cz);
                }
            }

            g_pick_draw.on = (g_pick_held && g_pick.hand >= 0) || (g_pick_air && g_pick.flying);
            if (g_pick_draw.on)
            {
                for (int l = 0; l < 4; ++l)
                    g_pick_draw.limb[l] = g_pick.limb_rotation[l];
                for (int k = 0; k < 2; ++k)
                    g_pick_draw.knee[k] = g_pick.knee_rotation[k];
            }
            // His drawn turn. Held: the hand's turn since the grab. Thrown:
            // that, then god_pluck's tumble since the release (a turn in the
            // world: tilt0^T * tilt). After a landing or a drop it eases back
            // upright over 0.25 s; an action of his own ends it at once.
            const int holder = g_pick.hand;
            if (g_pick_held && holder >= 0 && hand_ok[holder])
            {
                g_pick_rot = pick_transpose3(g_pick_hand0) * hand_w[holder];
                g_pick_rot_w = 1.0f;
            }
            else if (g_pick_held && g_pick.palm >= 0 && hand_ok[g_pick.palm])
            {
                g_pick_rot = pick_transpose3(g_pick_hand0) * hand_w[g_pick.palm];
                g_pick_rot_w = 1.0f;
            }
            else if (g_pick_air && g_pick.flying)
            {
                g_pick_rot = g_pick_release_rot *
                             pick_rot_from_z(pick_transpose3(g_pick_tilt0) * g_pick.body_rotation);
                g_pick_rot_w = 1.0f;
            }
            else if (g_pick_rot_w > 0.0f)
                g_pick_rot_w = fmaxf(g_pick_rot_w - real_dt / 0.25f, 0.0f);
            g_pick_draw.body = g_pick_rot_w > 0.0f;
            if (g_pick_draw.body)
            {
                g_pick_draw.rot = rotation_fraction(g_pick_rot, g_pick_rot_w);
                memcpy(g_pick_draw.pivot_off, g_pick_pivot_off, sizeof(g_pick_pivot_off));
            }
            // The head's sway: driven by what carries him (z-up, units ->
            // real metres at the table's scale), a spring of about 1.8 Hz,
            // damping ratio about 0.45, at most 0.4 rad.
            {
                const float* carrier = nullptr;
                if (g_pick_held && g_pick.hand >= 0 && in.point_valid[g_pick.hand])
                    carrier = in.point[g_pick.hand];
                else if (g_pick_held && g_pick.palm >= 0 && in.palm_valid[g_pick.palm])
                    carrier = in.palm_centre[g_pick.palm];
                const float dt = real_dt;
                const float gain = 3.6f * fminf(fmaxf(c.god_head_wiggle, 0.0f), 5.0f);
                if (dt > 0.0f && dt < 0.1f)
                {
                    float drive[2] = {};
                    if (carrier && g_head_have)
                    {
                        for (int k = 0; k < 2; ++k)
                        {
                            const float v = (carrier[k] - g_head_last[k]) / dt / p.table;
                            const float a = (v - g_head_last_v[k]) / dt;
                            g_head_acc[k] += (a - g_head_acc[k]) * (dt / (dt + 0.03f));
                            g_head_last_v[k] = v;
                            drive[k] = fminf(fmaxf(g_head_acc[k], -40.0f), 40.0f);
                        }
                    }
                    else
                        g_head_last_v[0] = g_head_last_v[1] = g_head_acc[0] = g_head_acc[1] = 0.0f;
                    const float k_spring = 130.0f, damp = 10.0f;
                    for (int k = 0; k < 2; ++k)
                    {
                        g_head_vel[k] += (-k_spring * g_head_tilt[k] - damp * g_head_vel[k] + gain * drive[k]) * dt;
                        g_head_tilt[k] = fminf(fmaxf(g_head_tilt[k] + g_head_vel[k] * dt, -0.6f), 0.6f);
                    }
                }
                g_head_have = carrier != nullptr;
                if (carrier)
                    memcpy(g_head_last, carrier, sizeof(g_head_last));
                const float rv[3] = { g_head_tilt[1], -g_head_tilt[0], 0.0f };
                g_pick_draw.head = fabsf(g_head_tilt[0]) + fabsf(g_head_tilt[1]) > 1e-3f;
                if (g_pick_draw.head)
                    g_pick_draw.head_rot = rotation_from_vector(rv);
            }

            g_pick_draw.frame = g_pick_g;
            const ULONGLONG since = GetTickCount64() - g_pick_let_go_at;
            for (int h = 0; h < 2; ++h)
            {
                const bool let_go = h == g_pick_let_go_hand &&
                                    (since < kPickLetGoMs || (since < kPickLetGoMaxMs && xr_input_trigger(h) > 0.2f));
                vr_pad_claim_hand(h, !game_paused_popup() &&
                                         (g_pick.hand == h || g_pick.palm == h || claim_in[h] || let_go));
            }
        }

        void __fastcall chase_update_detour(char* camera, void* edx, void* input, float dt)
        {
            if (g_written_camera == camera && undo_writes(camera))
            {
                // The game's own position is also the "previous position"
                // 4CAEF0 copied to +0x14 before calling us.
                __try
                {
                    memcpy(camera + 0x14, camera + 0x08, 12);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }
            g_written_camera = nullptr;
            g_saved_count = 0;
            g_chase_update(camera, edx, input, dt);

            // Wall-clock seconds between calls, for the view glide.
            static LARGE_INTEGER freq{}, last{};
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            if (!freq.QuadPart)
                QueryPerformanceFrequency(&freq);
            const float real_dt = last.QuadPart ? (float)(now.QuadPart - last.QuadPart) / (float)freq.QuadPart : 0.0f;
            last = now;

            GodFrameIn in{};
            bool first_person = false;
            const int view = chase_view(camera, &first_person);
            // The theatre shows the game's own camera (chase_view -1): turned
            // there too, without a glide.
            bool normal_chase = false;
            if (view < 0 && game_theatre_showing())
            {
                __try
                {
                    const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                    normal_chase = game && *reinterpret_cast<char* const*>(game + 0x8C98) == camera &&
                                   *reinterpret_cast<const int*>(camera + 0x908) == 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }
            if (((view >= 0 && !first_person) || normal_chase) && g_view_reset_until &&
                GetTickCount64() < g_view_reset_until)
            {
                g_view_reset_until = 0;
                in.reset = true;
                // God mode's seat turns in the logic; the game's own camera
                // too, so the classic view is behind Raz when it comes back.
                in.raz_fwd_ok = chase_reset(camera, in.raz_fwd);
            }
            if (view >= 0 && g_regrav_until)
            {
                in.regrav = GetTickCount64() < g_regrav_until;
                g_regrav_until = 0;
            }
            InterlockedExchange(&g_body_drawn, view == kGodViewBody ? 1 : 0);
            if (view >= 0)
                InterlockedExchange(&g_chase_ours, 1);
            if (view == kGodViewBody)
                in.raz_fwd_ok = read_raz_forward(in.raz_fwd);
            if (view < 0 || ((view == kGodViewGod || view == kGodViewBody) && !read_raz(in.raz)) ||
                !read_camera_rot(camera, in.cam_rot) ||
                !read_vec3((uintptr_t)camera + 0x08, in.cam_pos))
            {
                // Not ours (a cutscene, a scripted camera): the next view
                // starts with a cut, as the game's own does.
                pickup_frame(false, 0.0f);
                g_seat.have = false;
                g_seat.view_kind = -1;
                g_seat.glide = 1.0f;
                return;
            }
            in.camera = camera;
            in.view = view;
            in.first_person = first_person;
            in.lock = horizon_lock_applies();
            in.raz_up_ok = read_raz_up(in.raz_up);
            in.gravity = view_follows_gravity();
            in.real_dt = real_dt;
            in.dt_ms = dt;
            VrRightStick rs;
            in.pad_ok = !overlay_open() && vr_pad_right_stick(&rs);
            in.stick_x = rs.x;
            in.stick_y = rs.y;
            in.stick_clicked = rs.clicked;
            in.stick_settling = rs.settling;
            static unsigned recentres = 0;
            in.relatch = vr_recenter_count() != recentres;
            recentres = vr_recenter_count();
            in.head_ok = vr_head_in_room_metres(&in.head);
            in.fov_ok = vr_eye_fov_extent(&in.fov_up, &in.fov_down, &in.fov_side);
            // The pick-up: the seat's leash keeps to where he was picked up
            // while he is held or flying, then eases to where he landed.
            if (view == kGodViewGod)
                pick_leash(in.raz, real_dt);
            if (!logic_god_frame(in, g_seat, g_out))
            {
                pickup_frame(false, 0.0f);
                g_seat.have = false;
                g_seat.view_kind = -1;
                g_seat.glide = 1.0f;
                return;
            }
            memcpy(g_lock_grav, g_seat.grav, sizeof(g_lock_grav));
            g_lock_grav_fresh = true;
            apply_writes(camera);
            pickup_frame(view == kGodViewGod, real_dt);
            // A plain view on its own leaves the draws to the game camera.
            if (!g_out.seat)
                return;
            GodShared s;
            s.ran = true;
            s.camera = camera;
            memcpy(s.pos, g_out.pos, sizeof(s.pos));
            memcpy(s.rot, g_out.rot, sizeof(s.rot));
            s.scale = g_out.scale;
            AcquireSRWLockExclusive(&g_god_lock);
            g_god = s;
            ReleaseSRWLockExclusive(&g_god_lock);
        }

        // vr_set_view_seat's source, at draw time: the seat against the camera
        // as the game draws with it now.
        bool god_seat_source(Mat4* seat_to_view, float* scale)
        {
            AcquireSRWLockShared(&g_god_lock);
            const GodShared s = god_current_locked();
            ReleaseSRWLockShared(&g_god_lock);
            float cam_pos[3], cam_rot[3][3];
            if (!s.ran || !read_vec3((uintptr_t)s.camera + 0x08, cam_pos) || !read_camera_rot(s.camera, cam_rot))
                return false;
            if (!logic_god_seat_to_view(s.pos, s.rot, cam_pos, cam_rot, seat_to_view))
                return false;
            *scale = s.scale;
            return true;
        }

        void god_install()
        {
            // push ebp; mov ebp, esp; and esp, -16
            static const unsigned char kChaseUpdateBytes[] = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0 };
            if (!g_chase_update &&
                hook_install(reinterpret_cast<void*>(0x4DB540), reinterpret_cast<void*>(&chase_update_detour),
                             reinterpret_cast<void**>(&g_chase_update), kChaseUpdateBytes,
                             sizeof(kChaseUpdateBytes), "chase camera update (god mode)"))
                vr_set_view_seat(&god_seat_source);
        }

        // The camera the game draws with, *(game + 0x8C98), or null.
        const void* active_camera()
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                return game ? *reinterpret_cast<void* const*>(game + 0x8C98) : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return nullptr;
            }
        }

        // At Present: the next frame's draws use the seat only if its chase
        // update places it again. Under a popup with [vr] live_popups the
        // game runs no chase update but still draws the world: the last seat
        // is kept while the same camera draws (first person stayed in Raz's
        // head instead of falling back to the chase camera behind him).
        void god_present()
        {
            const bool paused = config().live_popups && game_paused_popup();
            AcquireSRWLockExclusive(&g_god_lock);
            bool was = g_god.ran;
            if (g_god.ran)
                g_god_last = g_god;
            else if (paused && g_god_last.ran)
                was = true;                 // held (god_current_locked)
            else
                g_god_last.ran = false;
            g_god.ran = false;
            ReleaseSRWLockExclusive(&g_god_lock);
            static bool last = false;
            if (last && !was && !g_seat.have)
                log("god: seat off (not the gameplay chase camera, or god mode / horizon lock off)");
            last = was;
        }

        // Detail culling (docs/findings.md, 2026-11-16). FUN_004D03B0 (thiscall:
        // camera, box) is an object's size on screen in pixels: its box through
        // the camera's view-projection (+0x150) times half the width / height
        // (+0x40 / +0x44). Objects past 8000 units fade out between 400 and 10
        // pixels of it (entities at 0x43E8EC; render items at 0x448F8B with
        // their own range; both via FUN_0050E470, the largest size over the
        // cameras), so the wide cull field of view we give the game in VR
        // (+0x30) also shrank them below that: distant tree tops vanished in
        // the middle of the view and came back towards its edges, where the
        // depth is smaller. The size is scaled back to what the chase camera's
        // own field of view gives (52 deg vertical, Lua 104).
        typedef float(__fastcall* PFN_ScreenSize)(char* camera, void* edx, const void* box);
        PFN_ScreenSize g_screen_size = nullptr;
        constexpr float kDetailRefFovLua = 104.0f;

        float __fastcall screen_size_detour(char* camera, void* edx, const void* box)
        {
            const float size = g_screen_size(camera, edx, box);
            if (!vr_ready())
                return size;
            float fov = 0.0f;
            __try
            {
                fov = *reinterpret_cast<const float*>(camera + 0x30);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return size;
            }
            // Lua units: 2 x the vertical angle in degrees, so half of it in
            // radians is fov * pi / 720.
            if (!(fov > kDetailRefFovLua && fov < 350.0f))
                return size;
            const float k = 3.14159265f / 720.0f;
            return size * tanf(fov * k) / tanf(kDetailRefFovLua * k);
        }

        // The menu pointer (menu_pointer.h). FUN_00405450 (cdecl: float* dx,
        // float* dy) hands out this frame's mouse movement (0x782F04 /
        // 0x782F08). The menu cursor update (FUN_005351A0, PCGameApp) calls it
        // at 0x535213, adds it to the cursor at GameApp + 0x9E58 / + 0x9E5C
        // (640 x 480 menu units), clamps it, and on a change stores it and
        // tells the UI menu (0x6530C0), whose widgets highlight the row under
        // it. While the pointer is on the menu screen, that call is answered
        // with the move from the cursor to where the pointer is, so the game
        // does the rest as for a mouse. The other caller (0x533895) is left
        // alone.
        // The trigger is the left mouse button. The same cursor update first
        // runs the input update (0x403660, call at 0x5351BE): it clears the
        // pressed / released bits of every key (0x405590), then polls the
        // keyboard and the mouse, whose events go through 0x405470 (cdecl:
        // int code, bool down; state byte 0x782130 + code: 1 held, 2 pressed,
        // 4 released). A button event sent from here, after that, lasts the
        // frame as a real click does. 0x102 = the left button (the confirm,
        // 0x405DB0(0), tests it). Through the mouse a list (Load, Save) takes
        // the row under the cursor; pad A took the pad's selected row.
        // But a click on a Load / Save row only selects it (the pages'
        // activate, 0x674B00 / 0x6764A0: a hovered row and the left button
        // -> selection = hover; otherwise the selected row is loaded or
        // saved). So there the row under the pointer becomes the selection
        // as the pointer reaches it (A then takes it too), and the trigger is
        // Enter (0x1C, also the confirm), which loads or saves it.
        typedef void(__cdecl* PFN_MouseDelta)(float* dx, float* dy);
        PFN_MouseDelta g_mouse_delta = nullptr;
        void* const kCursorUpdateReturn = reinterpret_cast<void*>(0x535218);
        typedef void(__cdecl* PFN_KeyEvent)(int code, bool down);
        const PFN_KeyEvent kKeyEvent = reinterpret_cast<PFN_KeyEvent>(0x405470);
        const int kMouseLeft = 0x102;
        const int kKeyEnter = 0x1C;
        bool g_pointer_button = false;      // what we last told the game
        int g_pointer_code = kMouseLeft;    // and with which key

        // The Load or Save page's row under the game's cursor, if that page
        // drew the row last frame. The UI menu (*(GameApp + 0x8C64)) keeps
        // the hot regions of the last draws (+ 0x7C bytes, 32 each, at
        // + 0x84; a region: rect, int* hover (+ 0x10), its index (+ 0x14));
        // a page left open in the background draws none, so its stale hover
        // is not taken. The pages (UI menu + 0x1D0 -> + 0x160 Load, vtable
        // 0x71BE44, + 0x164 Save, 0x71BF44): selection + 0xF0, hover
        // + 0x114; rows below Load + 0x134, below Save + 0x23C - 1.
        bool list_row_hovered(uintptr_t game, uintptr_t* page_out, int* row_out)
        {
            const uintptr_t ui = *reinterpret_cast<const uintptr_t*>(game + 0x8C64);
            if (!ui)
                return false;
            // A yes / no dialog is open (its count, as the cursor update
            // 0x5351A0 reads it): it takes the click, not the list.
            const uintptr_t dialogs = *reinterpret_cast<const uintptr_t*>(game + 0x88D8);
            if (dialogs)
            {
                const uintptr_t d = *reinterpret_cast<const uintptr_t*>(dialogs + 4);
                if (d && *reinterpret_cast<const int*>(d + 0x10) > 0)
                    return false;
            }
            const uintptr_t pages = *reinterpret_cast<const uintptr_t*>(ui + 0x1D0);
            if (!pages)
                return false;
            const struct { int slot; uintptr_t vtable; int rows_at; int rows_less; } kPages[] = {
                { 0x160, 0x71BE44, 0x134, 0 },
                { 0x164, 0x71BF44, 0x23C, 1 },
            };
            for (const auto& k : kPages)
            {
                const uintptr_t page = *reinterpret_cast<const uintptr_t*>(pages + k.slot);
                if (!page || *reinterpret_cast<const uintptr_t*>(page) != k.vtable)
                    continue;
                const int hover = *reinterpret_cast<const int*>(page + 0x114);
                const int rows = *reinterpret_cast<const int*>(page + k.rows_at) - k.rows_less;
                if (hover < 0 || hover >= rows)
                    continue;
                const unsigned regions = *reinterpret_cast<const unsigned*>(ui + 0x7C) >> 5;
                const uintptr_t data = *reinterpret_cast<const uintptr_t*>(ui + 0x84);
                if (!data || regions > 4096)
                    continue;
                for (unsigned i = 0; i < regions; ++i)
                {
                    const uintptr_t r = data + i * 32;
                    if (*reinterpret_cast<const uintptr_t*>(r + 0x10) == page + 0x114 &&
                        *reinterpret_cast<const int*>(r + 0x14) == hover)
                    {
                        *page_out = page;
                        *row_out = hover;
                        return true;
                    }
                }
            }
            return false;
        }
        uintptr_t g_synced_page = 0;        // the row last made the selection
        int g_synced_row = -1;

        void __cdecl mouse_delta_detour(float* dx, float* dy)
        {
            g_mouse_delta(dx, dy);
            if (_ReturnAddress() != kCursorUpdateReturn || !dx || !dy)
                return;
            float tx = 0.0f, ty = 0.0f;
            const bool on_menu = pointer_game_target(&tx, &ty);
            const bool button = pointer_mouse_down();
            __try
            {
                // The menu cursor is drawn only while byte 0x782F01 (the
                // DirectInput mouse acquired, FUN_00403B80) is set. The mouse
                // is acquired EXCLUSIVE|FOREGROUND, so once the window loses
                // the desktop's focus (WM_ACTIVATE 0, or input lost) the
                // game's own retries fail until the window is clicked, never
                // in a headset: the cursor was gone for the rest of the
                // session while the pointer still picked rows (user
                // 2026-12-09; Ghidra). On a menu: the game's own acquire
                // first, then the flag set if that failed (the real mouse's
                // deltas stop meanwhile; the pointer drives the menu).
                // Off the menu a flag we set goes back to 0, so the game's own
                // per-frame retry can really acquire it again.
                static bool forced = false;
                volatile unsigned char* acquired = reinterpret_cast<volatile unsigned char*>(0x782F01);
                if (forced && !on_menu)
                {
                    forced = false;
                    *acquired = 0;
                }
                if (on_menu && game_is_supported_build())
                {
                    if (!*acquired)
                    {
                        reinterpret_cast<void(__cdecl*)(int)>(0x403B80)(1);
                        const bool own = *acquired != 0;
                        if (!own)
                        {
                            *acquired = 1;
                            forced = true;
                        }
                        static unsigned told = 0;
                        if (told++ < 20)
                            log("pointer: the game had let go of the mouse (its cursor hidden): %s",
                                own ? "acquired again" : "its cursor flag set");
                    }
                }
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                uintptr_t page = 0;
                int row = -1;
                const bool on_row = game && (on_menu || button) && list_row_hovered(game, &page, &row);
                // The row under the pointer is the selection: once as it
                // gets there (the stick can move it on), and at a press.
                if (on_row && (page != g_synced_page || row != g_synced_row ||
                               (button && !g_pointer_button)))
                {
                    *reinterpret_cast<int*>(page + 0xF0) = row;
                    static unsigned told = 0;
                    if ((page != g_synced_page || row != g_synced_row) && told++ < 40)
                        log("pointer: list row %d is the selection", row);
                }
                if (on_row)
                {
                    g_synced_page = page;
                    g_synced_row = row;
                }
                else if (on_menu)
                    g_synced_row = -1;
                if (button != g_pointer_button)
                {
                    if (button)
                        g_pointer_code = on_row ? kKeyEnter : kMouseLeft;
                    g_pointer_button = button;
                    kKeyEvent(g_pointer_code, button);
                }
                if (!on_menu || !game)
                    return;
                const float* cursor = reinterpret_cast<const float*>(game + 0x9E58);
                *dx = tx - cursor[0];
                *dy = ty - cursor[1];
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        void pointer_install()
        {
            // push ebp; mov ebp, esp; mov eax, [ebp + 8]
            static const unsigned char kMouseDeltaBytes[] = { 0x55, 0x8B, 0xEC, 0x8B, 0x45, 0x08 };
            if (!g_mouse_delta)
                hook_install(reinterpret_cast<void*>(0x405450), reinterpret_cast<void*>(&mouse_delta_detour),
                             reinterpret_cast<void**>(&g_mouse_delta), kMouseDeltaBytes, sizeof(kMouseDeltaBytes),
                             "mouse movement for the menu pointer");
        }

        // Mesh LOD distance ([vr] lod_distance; docs/findings.md 2026-12-02).
        // FUN_00437A70 (thiscall: mesh instance, camera slot) picks a mesh's
        // LOD: the distance from the camera to the instance's box (+ a debug
        // bias, *(game + 0x8C94) + 0x14, when that pointer is set; null in
        // play), then the first level k (1 = full) whose threshold in the
        // mesh's table (mesh + 0x7C, count at + 0x79) is not below it; Raz's
        // are 1000 and 2000 units. The bias block (0x437B13 .. 0x437B49) is
        // replaced by distance *= g_lod_distance_mul (set in hold_settings_frame).

        void lod_install()
        {
            static bool done = false;
            if (done)
                return;
            done = true;
            // mov edx,[0x78BC20]; mov eax,[edx+0x8C94]; mov [ebp-0x3C],eax;
            // cmp dword [ebp-0x3C],0; jz 0x437B49
            static const unsigned char kExpect[] = {
                0x8B, 0x15, 0x20, 0xBC, 0x78, 0x00, 0x8B, 0x82, 0x94, 0x8C, 0x00, 0x00,
                0x89, 0x45, 0xC4, 0x83, 0x7D, 0xC4, 0x00, 0x74, 0x21 };
            const uintptr_t mul = reinterpret_cast<uintptr_t>(&g_lod_distance_mul);
            const unsigned char write[] = {
                0xD9, 0x45, 0xF8,                                   // fld  dword [ebp-8]
                0xD8, 0x0D, (unsigned char)mul, (unsigned char)(mul >> 8),
                (unsigned char)(mul >> 16), (unsigned char)(mul >> 24), // fmul dword [mul]
                0xD9, 0x5D, 0xF8,                                   // fstp dword [ebp-8]
                0xEB, 0x28 };                                       // jmp  0x437B49
            patch_code(0x437B13, kExpect, sizeof(kExpect), write, sizeof(write), "mesh LOD distance");
        }

        // Prop streaming ([vr] prop_distance; docs/findings.md 2026-12-02).
        // FUN_004273D0 (thiscall: manager *(game + 0x1DC), float dt; one
        // caller, 0x4FD34A) streams a level's props (0x34-byte records: count
        // at [0] >> 5, array at +8; position +8, entity +4, squared distance
        // +0x28, state +0x30, 3 = loaded) by their distance from camera 0:
        // loaded within sqrt(+0x44), faded out (entity + 0xF8) from 0.85 of
        // sqrt(+0x48) to it, then unloaded; 5200 units on the lake shore.
        // Both radii are scaled for the call and put back after it (the
        // function only reads them).
        typedef void(__fastcall* PFN_StreamUpdate)(char* mgr, void* edx, float dt);
        PFN_StreamUpdate g_stream_update = nullptr;

        void __fastcall stream_update_detour(char* mgr, void* edx, float dt)
        {
            const float k2 = g_prop_radius_mul2;
            if (k2 == 1.0f || !mgr)
            {
                g_stream_update(mgr, edx, dt);
                return;
            }
            float* radii = reinterpret_cast<float*>(mgr + 0x44);
            const float load = radii[0], fade = radii[1];
            constexpr float kNever = 1.0e12f;   // (10 km)^2
            radii[0] = k2 > 0.0f ? load * k2 : kNever;
            radii[1] = k2 > 0.0f ? fade * k2 : kNever;
            g_stream_update(mgr, edx, dt);
            radii[0] = load;
            radii[1] = fade;
        }

        // Full-screen masks that a level script lays over the view: on a
        // flat screen they frame the shot, in VR they float in front of the
        // eyes. The Lair of the Lungfish boss's view (Lungfish.lua, state 1
        // of its point-of-view function) does
        // self.camMask = AddSpriteHandle("textures/leveltextures/ll_lungfishlair/ll_lungfish_view.dds", 60, -10, 0.5, 1.4, 0.95)
        // and RemoveSprite(self.camMask) on leaving it. AddSpriteHandle's
        // wrapper 0x5A7E50 (cdecl, lua_State*; real native 0x5A7EB0) adds a
        // 0x58-byte record to the sprite list (manager *(game + 0x8C7C),
        // list node {next, prev, record}, tail at manager + 0x14); the HUD's
        // sprite pass FUN_00558B80 skips a record whose texture (+0x00) is
        // 0, and RemoveSprite does not read it. So the new record's texture
        // is cleared in VR. The texture object has no name: it is matched
        // by the Lua string argument (lua_tostring 0x6AF410).
        // docs/findings.md 2026-12-08.
        using PFN_LuaNative = int(__cdecl*)(void* L);
        PFN_LuaNative g_add_sprite_handle = nullptr;
        using PFN_LuaToString = const char*(__cdecl*)(void* L, int index);

        bool hidden_mask_name(const char* s)
        {
            static const char* const kMasks[] = { "ll_lungfish_view" };
            char low[260];
            size_t i = 0;
            for (; s[i] && i + 1 < sizeof(low); ++i)
                low[i] = (char)((s[i] >= 'A' && s[i] <= 'Z') ? s[i] - 'A' + 'a' : s[i]);
            low[i] = 0;
            for (const char* m : kMasks)
                if (strstr(low, m))
                    return true;
            return false;
        }

        uintptr_t sprite_list_tail_seh()
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const uintptr_t mgr = game ? *reinterpret_cast<const uintptr_t*>(game + 0x8C7C) : 0;
                return mgr ? *reinterpret_cast<const uintptr_t*>(mgr + 0x14) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
        }

        bool mask_requested_seh(void* L, char* name, size_t name_size)
        {
            __try
            {
                const char* s = reinterpret_cast<PFN_LuaToString>(0x6AF410)(L, 1);
                if (!s || !hidden_mask_name(s))
                    return false;
                strncpy_s(name, name_size, s, _TRUNCATE);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool hide_sprite_seh(uintptr_t node, unsigned* id)
        {
            __try
            {
                const uintptr_t rec = *reinterpret_cast<const uintptr_t*>(node + 8);
                if (!rec)
                    return false;
                *id = *reinterpret_cast<const unsigned*>(rec + 4);
                *reinterpret_cast<uintptr_t*>(rec) = 0;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        int __cdecl add_sprite_handle_detour(void* L)
        {
            char name[160] = {};
            const bool mask = vr_ready() && mask_requested_seh(L, name, sizeof(name));
            const uintptr_t before = mask ? sprite_list_tail_seh() : 0;
            const int r = g_add_sprite_handle(L);
            if (mask)
            {
                const uintptr_t after = sprite_list_tail_seh();
                unsigned id = 0;
                if (after && after != before && hide_sprite_seh(after, &id))
                    log("hud: the level's screen mask %s (sprite %u) hidden: it would float in front of the eyes",
                        name, id);
                else
                    log("hud: the level's screen mask %s: its sprite was not found, left as it is", name);
            }
            return r;
        }

        void detail_install()
        {
            lod_install();
            // push ebp; mov ebp, esp; sub esp, 8
            static const unsigned char kAddSpriteHandleBytes[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08 };
            if (!g_add_sprite_handle)
                hook_install(reinterpret_cast<void*>(0x5A7E50), reinterpret_cast<void*>(&add_sprite_handle_detour),
                             reinterpret_cast<void**>(&g_add_sprite_handle), kAddSpriteHandleBytes,
                             sizeof(kAddSpriteHandleBytes), "AddSpriteHandle (level screen masks)");
            // push ebp; mov ebp, esp; sub esp, 0xC0
            static const unsigned char kStreamBytes[] = { 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0xC0, 0x00, 0x00, 0x00 };
            if (!g_stream_update)
                hook_install(reinterpret_cast<void*>(0x4273D0), reinterpret_cast<void*>(&stream_update_detour),
                             reinterpret_cast<void**>(&g_stream_update), kStreamBytes, sizeof(kStreamBytes),
                             "prop streaming distance");
            // push ebp; mov ebp, esp; sub esp, 0x44
            static const unsigned char kScreenSizeBytes[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x44 };
            if (!g_screen_size)
                hook_install(reinterpret_cast<void*>(0x4D03B0), reinterpret_cast<void*>(&screen_size_detour),
                             reinterpret_cast<void**>(&g_screen_size), kScreenSizeBytes, sizeof(kScreenSizeBytes),
                             "screen size for detail culling");
        }

        // [vr] sky_lock (docs/findings.md 2026-11-30). In levels with their
        // own gravity (horizon lock off) the sky is fixed in the world, drawn
        // round the camera (stereo.cpp's sky rule), and turns in the eyes only
        // because the camera rolls and tips with Raz. Held: the sky gets its
        // own frame (g_sky_rot, camera -> world as the game's), which takes
        // each frame only the turn of the view's frame about its own up (stick
        // turns, the camera swinging round), not its pitch or roll. It starts
        // equal to the view (no jump) and starts again so on a cut. The view's
        // frame ("anchor") is god mode's / the body view's seat while one is
        // drawn, else the game camera.
        SRWLOCK g_sky_lock = SRWLOCK_INIT;
        bool g_sky_on = false;
        float g_sky_rot[3][3] = {};
        float g_sky_prev[3][3] = {};        // last frame's anchor
        const float kSkyCutCos = 0.866f;    // a turn of more than 30 deg in a frame: a cut

        // The anchor (the frame the eyes are seated in) and the game camera
        // the draws use, now.
        bool sky_anchor(float anchor[3][3], float cam[3][3])
        {
            AcquireSRWLockShared(&g_god_lock);
            const GodShared s = god_current_locked();
            ReleaseSRWLockShared(&g_god_lock);
            if (s.ran)
            {
                memcpy(anchor, s.rot, sizeof(s.rot));
                return read_camera_rot(s.camera, cam);
            }
            const char* camera = nullptr;
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                camera = game ? *reinterpret_cast<char* const*>(game + 0x8C98) : nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
            if (!camera || !read_camera_rot(camera, cam))
                return false;
            memcpy(anchor, cam, sizeof(float) * 9);
            return true;
        }

        void m3_orthonormalize(float g[3][3])
        {
            float y[3] = { g[0][1], g[1][1], g[2][1] }, z[3] = { g[0][2], g[1][2], g[2][2] };
            float n = sqrtf(y[0] * y[0] + y[1] * y[1] + y[2] * y[2]);
            if (!(n > 1e-6f))
                return;
            for (float& v : y)
                v /= n;
            const float d = z[0] * y[0] + z[1] * y[1] + z[2] * y[2];
            for (int k = 0; k < 3; ++k)
                z[k] -= d * y[k];
            n = sqrtf(z[0] * z[0] + z[1] * z[1] + z[2] * z[2]);
            if (!(n > 1e-6f))
                return;
            for (float& v : z)
                v /= n;
            const float x[3] = { y[1] * z[2] - y[2] * z[1], y[2] * z[0] - y[0] * z[2], y[0] * z[1] - y[1] * z[0] };
            for (int k = 0; k < 3; ++k)
            {
                g[k][0] = x[k];
                g[k][1] = y[k];
                g[k][2] = z[k];
            }
        }

        // At Present, for the frame just drawn (before god_present clears
        // its seat).
        void sky_frame()
        {
            float anchor[3][3], cam[3][3];
            const bool want = vr_ready() && config().sky_lock && view_follows_gravity() &&
                              !game_theatre_showing() && sky_anchor(anchor, cam);
            static char level[32] = "";
            const bool new_level = strcmp(level, game_level_name()) != 0;
            if (new_level)
                strcpy_s(level, game_level_name());
            AcquireSRWLockExclusive(&g_sky_lock);
            if (!want)
            {
                if (g_sky_on)
                    log("sky: follows the camera again");
                g_sky_on = false;
                ReleaseSRWLockExclusive(&g_sky_lock);
                return;
            }
            // The anchor's turn since last frame, in last frame's anchor axes.
            float d[3][3];
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    d[i][j] = g_sky_prev[0][i] * anchor[0][j] + g_sky_prev[1][i] * anchor[1][j] +
                              g_sky_prev[2][i] * anchor[2][j];
            const float cos_turn = 0.5f * (d[0][0] + d[1][1] + d[2][2] - 1.0f);
            if (!g_sky_on || new_level || cos_turn < kSkyCutCos)
            {
                log("sky: held (%s)", !g_sky_on ? "the view follows Raz's gravity" : new_level ? "new level" : "a cut");
                memcpy(g_sky_rot, anchor, sizeof(g_sky_rot));
                g_sky_on = true;
            }
            else
            {
                // Only the turn about the anchor's up: where it takes the
                // back axis (column 2), seen from above.
                const float fx = d[0][2], fz = d[2][2];
                if (fx * fx + fz * fz > 1e-6f)
                {
                    const float a = atan2f(fx, fz);
                    const float c = cosf(a), s = sinf(a);
                    const float ry[3][3] = { { c, 0, s }, { 0, 1, 0 }, { -s, 0, c } };
                    float r[3][3];
                    for (int i = 0; i < 3; ++i)
                        for (int j = 0; j < 3; ++j)
                            r[i][j] = g_sky_rot[i][0] * ry[0][j] + g_sky_rot[i][1] * ry[1][j] +
                                      g_sky_rot[i][2] * ry[2][j];
                    memcpy(g_sky_rot, r, sizeof(r));
                    m3_orthonormalize(g_sky_rot);
                }
            }
            memcpy(g_sky_prev, anchor, sizeof(g_sky_prev));
            ReleaseSRWLockExclusive(&g_sky_lock);
        }
    }

    bool game_sky_correction(Mat4* out)
    {
        AcquireSRWLockShared(&g_sky_lock);
        const bool on = g_sky_on;
        float sky[3][3];
        memcpy(sky, g_sky_rot, sizeof(sky));
        ReleaseSRWLockShared(&g_sky_lock);
        float anchor[3][3], cam[3][3];
        if (!on || !out || !sky_anchor(anchor, cam))
            return false;
        // Game view v = S cam^T w (S = diag(1, 1, -1)); the eyes take v as
        // seen from the anchor. For the sky they get it as seen from the
        // held frame instead: v' = S cam^T anchor sky^T cam S v, which as a
        // row-vector matrix is its transpose, S M S with
        // M = cam^T sky anchor^T cam.
        float a[3][3], b[3][3], m[3][3];
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
            {
                a[i][j] = cam[0][i] * sky[0][j] + cam[1][i] * sky[1][j] + cam[2][i] * sky[2][j];    // cam^T sky
                b[i][j] = anchor[0][i] * cam[0][j] + anchor[1][i] * cam[1][j] + anchor[2][i] * cam[2][j]; // anchor^T cam
            }
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                m[i][j] = a[i][0] * b[0][j] + a[i][1] * b[1][j] + a[i][2] * b[2][j];
        static const float kS[3] = { 1.0f, 1.0f, -1.0f };
        *out = Mat4::identity();
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                out->m[i][j] = kS[i] * kS[j] * m[i][j];
        return true;
    }

    void game_frame()
    {
        sky_frame();
        live_popups_frame();
        god_present();
        // [camera] start_menu_zoom: nearer the start menu's 3D scene.
        start_menu_zoom_frame();
        {
            static char last[32] = "";
            const char* level = game_level_name();
            if (strcmp(level, last) != 0)
            {
                strcpy_s(last, level);
                log("game: level %s", level[0] ? level : "(none)");
            }
        }
        theatre_frame();
        update_horizon_lock();
        // The invisibility eye glow is hidden while the eyes are in Raz's
        // head (PSYVR_EYE_FX in Dart_hooks.lua). Sent on a change; the
        // global outlives level loads, where the hook wraps the new effect.
        if (g_lua_hook_written && game_is_supported_build())
        {
            static int sent = -1;
            const int want = g_body_drawn && config().body_hide_eye_glow ? 1 : 0;
            if (want != sent)
            {
                char source[96];
                sprintf_s(source, "if PSYVR_EYE_FX then PSYVR_EYE_FX(nil, %d) end", want);
                if (lua_do_string_seh(source))
                {
                    sent = want;
                    log("body: invisibility eye glow %s", want ? "hidden (eyes in Raz's head)" : "shown");
                }
            }
        }
        // A hold of the right stick click switches the view (vr_pad.h):
        // classic -> god mode -> first person ([controls]
        // first_person_in_cycle) -> classic. The first-person look is the
        // game's own, entered and left with a short R3 as a tap does; the
        // eyes glide between them (god_frame.cpp).
        first_person_patch_frame();
        // Leaving first person for classic also resets the view (as a tap
        // does): the chase camera was left where it was while first person
        // showed (in the body Raz turns with the head under it), so classic
        // would come back from there instead of behind Raz.
        auto reset_after_first_person = [] {
            g_view_reset_until = GetTickCount64() + 1500;
        };
        if (g_body_view && !config().controls.first_person_body)
        {
            g_body_view = false;
            reset_after_first_person();
            log("view: first person in Raz's body turned off -> classic, behind Raz");
        }
        if (vr_pad_take_god_toggle())
        {
            const Config& c = config();
            if (g_body_view)
            {
                g_body_view = false;
                if (c.god_mode)
                    config_save_setting(L"god", L"enabled", L"0");
                reset_after_first_person();
                log("view: first person (body) -> classic, behind Raz (right stick held)");
            }
            else if (in_first_person())
            {
                vr_pad_press_r3();
                if (c.god_mode)
                    config_save_setting(L"god", L"enabled", L"0");
                reset_after_first_person();
                log("view: first person -> classic, behind Raz (right stick held)");
            }
            else if (c.god_mode)
            {
                config_save_setting(L"god", L"enabled", L"0");
                if (c.controls.first_person_in_cycle && c.controls.first_person_body)
                {
                    g_body_view = true;
                    log("view: god mode -> first person in Raz's body (right stick held)");
                }
                else if (c.controls.first_person_in_cycle)
                {
                    vr_pad_press_r3();
                    log("view: god mode -> first person (right stick held)");
                }
                else
                    log("view: god mode -> classic (right stick held)");
            }
            else
            {
                config_save_setting(L"god", L"enabled", L"1");
                log("view: classic -> god mode (right stick held)");
            }
        }
        // A tap of the right stick click: the view reset (chase_reset, the
        // next chase update takes it), in whatever view this is: only a hold
        // switches views (it used to leave first person first). In the body
        // view the eyes face where Raz does (god_frame.cpp body_seat); in
        // the game's first-person look only the held gravity is taken again
        // (g_regrav_until), as the chase camera is not the one drawn.
        if (vr_pad_take_view_reset())
        {
            g_view_reset_until = GetTickCount64() + 1500;
            g_regrav_until = g_view_reset_until;
            log("view: reset asked for (right stick tapped%s)",
                g_body_view ? ", first person (body)" : in_first_person() ? ", first-person look" : "");
        }
        swat_frame();
        float_frame();
        lev_frame();
        pickup_lua_frame();
        tap_frame();
        clairvoyance_frame();
        fire_frame();
        shield_frame();
        tk_aim_frame();
        lock_follow_frame();
        zoom_frame();
        hold_settings_frame();
        // The VR controllers as the game's pad 0 (vr_pad.h).
        vr_pad_frame();
        vr_keyboard_frame();
        // [camera] changed in the overlay: rewrite the Lua hook (it is read again
        // at every level load).
        {
            static float cull = -1.0f;
            static int shake = -1;
            const Config& c = config();
            if (cull >= 0.0f && (cull != c.cull_fov_degrees || shake != (int)c.camera_shake))
                game_write_lua_mod(vr_ready());
            cull = c.cull_fov_degrees;
            shake = (int)c.camera_shake;
        }
        // The overlay's Levels section (jumps, powers, items).
        if (!game_loading_screen())
            levels_frame();
        // Runs a queued game command of the control pipe (control.h).
        control_game_update();
    }

    namespace
    {
        // The game imports XInputGetState / XInputSetState from xinput1_3 by
        // ordinal (2, 3) and calls them only through two thunks,
        // jmp [0x700414] at 0x6ECD8A and jmp [0x700418] at 0x6ECD90. The
        // import slots are in .rdata, so they are made writable once.
        void* xinput_slot(uintptr_t slot)
        {
            static int ok = -1;
            if (ok < 0)
            {
                __try
                {
                    const unsigned char get[6] = { 0xFF, 0x25, 0x14, 0x04, 0x70, 0x00 };
                    const unsigned char set[6] = { 0xFF, 0x25, 0x18, 0x04, 0x70, 0x00 };
                    ok = memcmp(reinterpret_cast<const void*>(0x6ECD8A), get, 6) == 0 &&
                         memcmp(reinterpret_cast<const void*>(0x6ECD90), set, 6) == 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                    ok = 0;
                }
                DWORD old = 0;
                if (ok && !VirtualProtect(reinterpret_cast<void*>(0x700414), 8, PAGE_READWRITE, &old))
                    ok = 0;
                if (!ok)
                    log("pad: the game's XInput thunks are not where expected; the VR controllers drive only the overlay");
            }
            return ok ? reinterpret_cast<void*>(slot) : nullptr;
        }
    }

    void* game_xinput_get_state_slot()
    {
        return xinput_slot(0x700414);
    }

    void* game_xinput_set_state_slot()
    {
        return xinput_slot(0x700418);
    }

    bool game_lock_target(float pos[3], float view[4][4])
    {
        return read_lock_target(pos, view);
    }

    // --- Raz's skeleton (docs/findings.md, 2026-11-27 "Raz's skeleton") -----
    //
    // The player entity *(game + 0x818C) is an EMeshEntity: its mesh instance
    // (ETriggerA8) at + 0xA8 (through its + 0x08 link only when it has no
    // skeletons of its own). The mesh's joints at + 0x54 (count = dword >> 5, data
    // + 0x5C): one EJoint per skeleton, + 0x00 its info (name at + 0x00),
    // + 0x08 the root bone, + 0x14 the skeleton's scale. A bone (0xB0 bytes,
    // one array per skeleton, parents first): + 0x00 skeleton-space matrix,
    // + 0x40 skinning matrix, + 0x80 local quaternion, + 0x90 local scale,
    // + 0x9C local offset, + 0xA8 ESkeleton*, + 0xAC index, + 0xAE next
    // sibling (0xFF none), + 0xAF flags (0x04 has children: the next bone is
    // the first; 0x10 / 0x20 / 0x40 no-draw / skip / children). ESkeleton:
    // + 0x00 -> its data (bone count at + 0x08), + 0x04 bone infos (0x60
    // bytes: + 0x40 rest position, + 0x5C name), + 0x10 the bones.
    namespace
    {
        uintptr_t raz_mesh_seh(uintptr_t* raz_out)
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const uintptr_t raz = game ? *reinterpret_cast<const uintptr_t*>(game + 0x818C) : 0;
                if (raz_out)
                    *raz_out = raz;
                uintptr_t mesh = raz ? *reinterpret_cast<const uintptr_t*>(raz + 0xA8) : 0;
                if (mesh <= 1)
                    return 0;
                // His own instance is the one animated and drawn, also when it
                // links to another: in the late game (Thorney Towers) his
                // level instance links to the main menu's, which nothing
                // animates, and editing that one left first person with his
                // whole body and no arms. The link only when his has no skeleton.
                if ((*reinterpret_cast<const unsigned*>(mesh + 0x54) >> 5) == 0)
                {
                    const uintptr_t link = *reinterpret_cast<const uintptr_t*>(mesh + 0x08);
                    if (link != 0 && link != (uintptr_t)-1)
                        mesh = link;
                }
                return mesh;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
        }

        std::string sfmt(const char* f, ...)
        {
            char buf[512];
            va_list ap;
            va_start(ap, f);
            vsnprintf(buf, sizeof(buf), f, ap);
            va_end(ap);
            return buf;
        }
    }

    // --- First-person body (research stage) ---------------------------------
    //
    // The entity update FUN_0043D300 (thiscall: entity, float dt) runs an
    // entity's animation and, last, its head look-at (0x4436F0), which
    // rebuilds the head's subtree. When it returns for Raz, his bones are
    // final for the frame; edits made then are what the frame draws, and the
    // next update starts again from the animation.
    namespace
    {
        typedef void(__fastcall* PFN_EntityUpdate)(char* entity, void* edx, float dt);
        PFN_EntityUpdate g_entity_update = nullptr;

        // Which bones of Raz's mesh the head hide collapses: neckJA_1's
        // subtree in the body skeleton (neck and head: from inside the head
        // the neck filled the view looking down) and every bone of the hat skeleton
        // (hatRoot_1: goggles, hair). Rebuilt when the mesh changes.
        struct BodyCache
        {
            uintptr_t mesh = 0;
            int body_j = -1;            // which of the mesh's skeletons is the body
            int hat_j = -1, pack_j = -1;
            uintptr_t body_bones = 0;   // the body skeleton's bone array
            unsigned body_count = 0;
            int neck = -1;              // neckRoot_1 (top of the spine): where they collapse to
            bool hide[256] = {};
            uintptr_t hat_bones = 0;
            unsigned hat_count = 0;
            uintptr_t pack_bones = 0;   // the pack skeleton (PackRootJ_1): moves with the body
            unsigned pack_count = 0;
            // The arms (body_ik.h), per side (0 left, 1 right): armJA, armJB,
            // wristJA, handJA, indexJA, pinkyJA; -1 if missing; and
            // shoulderJA. cls: which move a bone takes, 1 + side * 4 +
            // (0 upper arm, 1 forearm, 2 hand, 3 shoulder); 0 none.
            int arm[2][6] = { { -1, -1, -1, -1, -1, -1 }, { -1, -1, -1, -1, -1, -1 } };
            int shoulder[2] = { -1, -1 };
            unsigned char cls[256] = {};
            // The fingers' bending joints, per side: index, ring, pinky (B, C,
            // D), thumb (B, C, -1); each joint's bones are it and the rest of
            // its chain up to the finger's End bone (finger_end).
            int finger[2][4][3] = {};
            int finger_end[2][4] = {};
            // Bones under a wrist (cls hand) that are not handJA or under it:
            // the wrist segment, a stick out of the glove in hands only.
            bool wrist_only[256] = {};
        };
        BodyCache g_body;

        const char* const kShoulderBones[2] = { "shoulderJALf_1", "shoulderJARt_1" };
        const char* const kArmBones[2][6] = {
            { "armJALf_1", "armJBLf_1", "wristJALf_1", "handJALf_2", "indexJALf_2", "pinkyJALf_2" },
            { "armJARt_1", "armJBRt_1", "wristJARt_1", "handJARt_2", "indexJARt_2", "pinkyJARt_2" },
        };

        // indexJBRt_2 and so on: finger f's joint j (B, C, D; 3 = its End).
        void finger_name_match(BodyCache& c, const char* n, int i)
        {
            static const char* const kFinger[4] = { "index", "ring", "pinky", "thumb" };
            static const char* const kSide[2] = { "Lf", "Rt" };
            static const char kJoint[3] = { 'B', 'C', 'D' };
            char want[32];
            for (int s = 0; s < 2; ++s)
                for (int f = 0; f < 4; ++f)
                    for (int j = 0; j < 4; ++j)
                    {
                        if (j == 3)
                            sprintf_s(want, "%sJEnd%s_2", kFinger[f], kSide[s]);
                        else
                            sprintf_s(want, "%sJ%c%s_2", kFinger[f], kJoint[j], kSide[s]);
                        if (_stricmp(n, want) != 0)
                            continue;
                        if (j == 3)
                            c.finger_end[s][f] = i;
                        else if (!(f == 3 && j == 2))
                            c.finger[s][f][j] = i;
                    }
        }

        const char* bone_name_seh(uintptr_t skel, unsigned i)
        {
            const uintptr_t infos = *reinterpret_cast<const uintptr_t*>(skel + 0x04);
            return *reinterpret_cast<const char* const*>(infos + i * 0x60 + 0x5C);
        }

        // Every skeleton on a mesh instance, into the log (diagnostics: a
        // player's camp drew a whole Raz none of our bone edits reached).
        void log_skeletons_seh(uintptr_t mesh, const char* what)
        {
            __try
            {
                const unsigned nj = *reinterpret_cast<const unsigned*>(mesh + 0x54) >> 5;
                const uintptr_t* jdata = *reinterpret_cast<const uintptr_t* const*>(mesh + 0x5C);
                log("body: %s %08X: %u skeletons (link + 0x08 %08X)", what, (unsigned)mesh, nj,
                    *reinterpret_cast<const unsigned*>(mesh + 0x08));
                for (unsigned j = 0; j < nj && j < 8 && jdata; ++j)
                {
                    const uintptr_t root = *reinterpret_cast<const uintptr_t*>(jdata[j] + 0x08);
                    if (!root)
                    {
                        log("body:   %u: no root", j);
                        continue;
                    }
                    const uintptr_t skel = *reinterpret_cast<const uintptr_t*>(root + 0xA8);
                    const uintptr_t data = *reinterpret_cast<const uintptr_t*>(skel + 0x00);
                    const uintptr_t bones = *reinterpret_cast<const uintptr_t*>(skel + 0x10);
                    const unsigned count = *reinterpret_cast<const unsigned*>(data + 0x08);
                    bool neck = false;
                    for (unsigned i = 0; i < count && i < 256; ++i)
                        neck = neck || _stricmp(bone_name_seh(skel, i), "neckJA_1") == 0;
                    log("body:   %u: root %.40s, %u bones at %08X%s", j, count ? bone_name_seh(skel, 0) : "?", count,
                        (unsigned)bones, neck ? ", has neckJA_1" : "");
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                log("body: %s %08X: unreadable", what, (unsigned)mesh);
            }
        }

        bool body_cache_seh(uintptr_t mesh)
        {
            __try
            {
                BodyCache c;
                c.mesh = mesh;
                for (int s = 0; s < 2; ++s)
                    for (int f = 0; f < 4; ++f)
                    {
                        c.finger_end[s][f] = -1;
                        for (int j = 0; j < 3; ++j)
                            c.finger[s][f][j] = -1;
                    }
                const unsigned nj = *reinterpret_cast<const unsigned*>(mesh + 0x54) >> 5;
                const uintptr_t* jdata = *reinterpret_cast<const uintptr_t* const*>(mesh + 0x5C);
                for (unsigned j = 0; j < nj && j < 8 && jdata; ++j)
                {
                    const uintptr_t root = *reinterpret_cast<const uintptr_t*>(jdata[j] + 0x08);
                    if (!root)
                        continue;
                    const uintptr_t skel = *reinterpret_cast<const uintptr_t*>(root + 0xA8);
                    const uintptr_t data = *reinterpret_cast<const uintptr_t*>(skel + 0x00);
                    const uintptr_t bones = *reinterpret_cast<const uintptr_t*>(skel + 0x10);
                    const unsigned count = *reinterpret_cast<const unsigned*>(data + 0x08);
                    if (count == 0 || count > 256)
                        continue;
                    const char* root_name = bone_name_seh(skel, 0);
                    if (_stricmp(root_name, "hatRoot_1") == 0)
                    {
                        c.hat_j = (int)j;
                        c.hat_bones = bones;
                        c.hat_count = count;
                        continue;
                    }
                    if (_stricmp(root_name, "PackRootJ_1") == 0)
                    {
                        c.pack_j = (int)j;
                        c.pack_bones = bones;
                        c.pack_count = count;
                        continue;
                    }
                    int head = -1, neck = -1;
                    for (unsigned i = 0; i < count; ++i)
                    {
                        const char* n = bone_name_seh(skel, i);
                        if (_stricmp(n, "neckJA_1") == 0)
                            head = (int)i;
                        else if (_stricmp(n, "neckRoot_1") == 0)
                            neck = (int)i;
                        for (int s = 0; s < 2; ++s)
                            for (int k = 0; k < 6; ++k)
                                if (_stricmp(n, kArmBones[s][k]) == 0)
                                    c.arm[s][k] = (int)i;
                        for (int s = 0; s < 2; ++s)
                            if (_stricmp(n, kShoulderBones[s]) == 0)
                                c.shoulder[s] = (int)i;
                        finger_name_match(c, n, (int)i);
                    }
                    if (head < 0 || neck < 0 || config().debug_break_body == 2)
                        continue;
                    // Parents from the tree links, then the head's subtree.
                    int parent[256];
                    for (unsigned i = 0; i < count; ++i)
                        parent[i] = -1;
                    for (unsigned i = 0; i + 1 < count; ++i)
                    {
                        if (!(*reinterpret_cast<const unsigned char*>(bones + i * 0xB0 + 0xAF) & 0x04))
                            continue;
                        unsigned ch = i + 1;
                        for (unsigned guard = 0; ch < count && guard < 256; ++guard)
                        {
                            parent[ch] = (int)i;
                            const unsigned char next = *reinterpret_cast<const unsigned char*>(bones + ch * 0xB0 + 0xAE);
                            if (next == 0xFF)
                                break;
                            ch = next;
                        }
                    }
                    for (unsigned i = 0; i < count; ++i)
                        for (int p = (int)i, guard = 0; p >= 0 && guard < 256; p = parent[p], ++guard)
                            if (p == head)
                            {
                                c.hide[i] = true;
                                break;
                            }
                    // Each bone's arm move: the nearest of wrist, elbow, upper
                    // arm, shoulder up its parent chain.
                    for (unsigned i = 0; i < count; ++i)
                        for (int p = (int)i, guard = 0; p >= 0 && guard < 256 && !c.cls[i]; p = parent[p], ++guard)
                            for (int s = 0; s < 2; ++s)
                            {
                                for (int k = 2; k >= 0; --k)
                                    if (p == c.arm[s][k])
                                        c.cls[i] = (unsigned char)(1 + s * 4 + k);
                                if (p == c.shoulder[s])
                                    c.cls[i] = (unsigned char)(1 + s * 4 + 3);
                            }
                    for (unsigned i = 0; i < count; ++i)
                    {
                        if (!c.cls[i] || (c.cls[i] - 1) % 4 != 2)
                            continue;
                        const int s = (c.cls[i] - 1) / 4;
                        bool under_hand = false;
                        for (int p = (int)i, guard = 0; p >= 0 && guard < 256; p = parent[p], ++guard)
                            if (p == c.arm[s][3])
                            {
                                under_hand = true;
                                break;
                            }
                        c.wrist_only[i] = !under_hand;
                    }
                    c.body_j = (int)j;
                    c.body_bones = bones;
                    c.body_count = count;
                    c.neck = neck;
                }
                if (!c.body_bones)
                    return false;
                g_body = c;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Skeleton j's bone array now (0 if none).
        uintptr_t skel_bones_now(uintptr_t mesh, int j)
        {
            if (j < 0)
                return 0;
            const unsigned nj = *reinterpret_cast<const unsigned*>(mesh + 0x54) >> 5;
            const uintptr_t* jdata = *reinterpret_cast<const uintptr_t* const*>(mesh + 0x5C);
            if (!jdata || (unsigned)j >= nj)
                return 0;
            const uintptr_t root = *reinterpret_cast<const uintptr_t*>(jdata[j] + 0x08);
            if (!root)
                return 0;
            const uintptr_t skel = *reinterpret_cast<const uintptr_t*>(root + 0xA8);
            return skel ? *reinterpret_cast<const uintptr_t*>(skel + 0x10) : 0;
        }

        // Whether the cache still describes Raz's mesh. The mesh object can
        // outlive a level load (a player's log: one address from the menu
        // on), while his skeletons are made anew: a cache kept by the mesh
        // address alone hid and moved bones nobody drew (in the camp: head
        // shown, arms still, and every check of those stale bones passed).
        bool body_cache_current_seh(uintptr_t mesh)
        {
            const BodyCache& c = g_body;
            if (c.mesh != mesh || !c.body_bones)
                return false;
            __try
            {
                return skel_bones_now(mesh, c.body_j) == c.body_bones &&
                       skel_bones_now(mesh, c.hat_j) == c.hat_bones &&
                       skel_bones_now(mesh, c.pack_j) == c.pack_bones;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // A skinning matrix (+ 0x40, rows, row vectors) that takes every
        // vertex to the point p.
        void collapse_to(uintptr_t bone, const float p[3])
        {
            float* m = reinterpret_cast<float*>(bone + 0x40);
            for (int k = 0; k < 12; ++k)
                m[k] = 0.0f;
            m[12] = p[0];
            m[13] = p[1];
            m[14] = p[2];
            m[15] = 1.0f;
        }

        void body_hide_head_seh()
        {
            __try
            {
                const BodyCache& c = g_body;
                float p[3];
                memcpy(p, reinterpret_cast<const void*>(c.body_bones + c.neck * 0xB0 + 0x30), 12);
                for (unsigned i = 0; i < c.body_count; ++i)
                    if (c.hide[i])
                        collapse_to(c.body_bones + i * 0xB0, p);
                for (unsigned i = 0; i < c.hat_count; ++i)
                    collapse_to(c.hat_bones + i * 0xB0, p);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        // The arms' bones and Raz's world matrix into `in` (the controllers
        // and the seat are added by the caller). False if unreadable.
        bool body_arms_read_seh(BodyArmsIn* in)
        {
            __try
            {
                const BodyCache& c = g_body;
                uintptr_t raz = 0;
                raz_mesh_seh(&raz);
                const uintptr_t body = raz ? *reinterpret_cast<const uintptr_t*>(raz + 0x10) : 0;
                if (!body)
                    return false;
                memcpy(in->raz_world.m, reinterpret_cast<const void*>(body + 0x10), 64);
                for (int s = 0; s < 2; ++s)
                {
                    BodyArmIn& a = in->arm[s];
                    a.ok = true;
                    for (int k = 0; k < 6; ++k)
                        a.ok = a.ok && c.arm[s][k] >= 0;
                    if (!a.ok)
                        continue;
                    const uintptr_t b = c.body_bones;
                    a.shoulder_ok = c.shoulder[s] >= 0;
                    if (a.shoulder_ok)
                        memcpy(a.shoulder.m, reinterpret_cast<const void*>(b + c.shoulder[s] * 0xB0), 64);
                    memcpy(a.upper.m, reinterpret_cast<const void*>(b + c.arm[s][0] * 0xB0), 64);
                    memcpy(a.fore.m, reinterpret_cast<const void*>(b + c.arm[s][1] * 0xB0), 64);
                    memcpy(a.wrist.m, reinterpret_cast<const void*>(b + c.arm[s][2] * 0xB0), 64);
                    memcpy(a.hand_pos, reinterpret_cast<const void*>(b + c.arm[s][3] * 0xB0 + 0x30), 12);
                    memcpy(a.index_pos, reinterpret_cast<const void*>(b + c.arm[s][4] * 0xB0 + 0x30), 12);
                    memcpy(a.pinky_pos, reinterpret_cast<const void*>(b + c.arm[s][5] * 0xB0 + 0x30), 12);
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // m = m * d, 4x4 row vectors, in place.
        void mat_mul_into(float* m, const Mat4& d)
        {
            float r[16];
            for (int i = 0; i < 4; ++i)
                for (int j = 0; j < 4; ++j)
                    r[i * 4 + j] = m[i * 4 + 0] * d.m[0][j] + m[i * 4 + 1] * d.m[1][j] +
                                   m[i * 4 + 2] * d.m[2][j] + m[i * 4 + 3] * d.m[3][j];
            memcpy(m, r, sizeof(r));
        }

        // Each arm bone's matrices (+ 0x00 skeleton space, + 0x40 skinning)
        // moved by its arm's answer, for this frame.
        void body_arms_apply_seh(const BodyArmsOut& out)
        {
            __try
            {
                const BodyCache& c = g_body;
                for (unsigned i = 0; i < c.body_count; ++i)
                {
                    if (!c.cls[i])
                        continue;
                    const int s = (c.cls[i] - 1) / 4, k = (c.cls[i] - 1) % 4;
                    if (!out.arm[s].ok || (out.arm[s].fold && k == 3))
                        continue;
                    if (out.arm[s].fold && k < 2)
                    {
                        collapse_to(c.body_bones + i * 0xB0, k == 0 ? out.arm[s].upper_point : out.arm[s].fore_point);
                        continue;
                    }
                    const Mat4& d = k == 0 ? out.arm[s].upper : k == 1 ? out.arm[s].fore
                                    : k == 2 ? out.arm[s].hand : out.arm[s].shoulder;
                    float* bone = reinterpret_cast<float*>(c.body_bones + i * 0xB0);
                    mat_mul_into(bone, d);
                    mat_mul_into(bone + 16, d);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        // Hands only: everything of his but the tracked hands folded to the
        // top of his spine (the arms are folded into their wrists already, so
        // blended vertices lie on a line between two fold points and draw
        // nothing). An arm without a tracked hand is folded away whole.
        // With hide_wrists the wrist segment (wristJA to handJA) is folded
        // into the hand bone too, so only the glove shows.
        void body_hide_all_but_hands_seh(const BodyArmsOut& out, bool hide_wrists)
        {
            __try
            {
                const BodyCache& c = g_body;
                float p[3];
                memcpy(p, reinterpret_cast<const void*>(c.body_bones + c.neck * 0xB0 + 0x30), 12);
                for (unsigned i = 0; i < c.body_count; ++i)
                {
                    const int s = c.cls[i] ? (c.cls[i] - 1) / 4 : -1;
                    const int k = c.cls[i] ? (c.cls[i] - 1) % 4 : -1;
                    if (s < 0 || k == 3 || !out.arm[s].ok)
                        collapse_to(c.body_bones + i * 0xB0, p);
                    else if (hide_wrists && k == 2 && c.wrist_only[i] && c.arm[s][3] >= 0)
                    {
                        float h[3];
                        memcpy(h, reinterpret_cast<const void*>(c.body_bones + c.arm[s][3] * 0xB0 + 0x30), 12);
                        collapse_to(c.body_bones + i * 0xB0, h);
                    }
                }
                for (unsigned i = 0; i < c.pack_count; ++i)
                    collapse_to(c.pack_bones + i * 0xB0, p);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        // His head's subtree (neckJA_1 down: head, pupils, head end) moved up
        // by dy units in skeleton space (y up), in + 0x00 only: the bone
        // positions the game asks for (the psi blast's start, joint world
        // positions), not what is drawn (+ 0x40, folded away in hands only).
        // Nothing builds up: the bones are put back before his next update
        // (body_restore_seh), whether or not the animation rebuilds them.
        void body_raise_head_seh(float dy)
        {
            if (!(dy > 0.5f || dy < -0.5f))
                return;
            __try
            {
                const BodyCache& c = g_body;
                for (unsigned i = 0; i < c.body_count; ++i)
                    if (c.hide[i])
                        reinterpret_cast<float*>(c.body_bones + i * 0xB0)[13] += dy;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        // The fingers curled (a hand following its controller): each bending
        // joint turns, with the rest of its finger, about its own z axis (the
        // axis the animation bends them about) through the joint. The index
        // follows the trigger, the others the grip, the thumb the larger, or
        // bends back ([body] thumb_up) when it is off the controller.
        const float kCurlDeg[4][3] = {
            { 70.0f, 80.0f, 60.0f },        // index B, C, D
            { 70.0f, 80.0f, 60.0f },        // ring
            { 70.0f, 80.0f, 60.0f },        // pinky
            { 35.0f, 45.0f, 0.0f },         // thumb B, C
        };

        void body_fingers_curl_seh(int s)
        {
            float trig = 0.0f, grip = 0.0f, thumb = 0.0f;
            if (vr_ready() && xr_input_active())
            {
                trig = xr_input_trigger(s);
                grip = xr_input_squeeze(s);
                thumb = fmaxf(trig, grip);
                // A thumb off the controller (where the controller can tell:
                // Touch, Index) straightens past its rest: a thumbs up.
                const XrControllerKind kind = xr_input_controller(s);
                if ((kind == XrControllerTouch || kind == XrControllerIndex) && !xr_input_button(s, XrTouchThumb))
                    thumb = -config().body_thumb_up;
            }
            if (trig <= 0.001f && grip <= 0.001f && fabsf(thumb) <= 0.001f)
                return;
            __try
            {
                const BodyCache& c = g_body;
                for (int f = 0; f < 4; ++f)
                {
                    const int end = c.finger_end[s][f];
                    const float amount = f == 0 ? trig : f == 3 ? thumb : grip;
                    if (end < 0 || fabsf(amount) <= 0.001f)
                        continue;
                    for (int j = 0; j < 3; ++j)
                    {
                        const int b = c.finger[s][f][j];
                        if (b < 0 || b > end || kCurlDeg[f][j] == 0.0f)
                            continue;
                        const float* m = reinterpret_cast<const float*>(c.body_bones + b * 0xB0);
                        const float axis[3] = { m[8], m[9], m[10] };
                        const float l = sqrtf(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
                        if (!(l > 1e-5f))
                            continue;
                        const float a = amount * kCurlDeg[f][j] * 0.01745329f / l;
                        const float rv[3] = { axis[0] * a, axis[1] * a, axis[2] * a };
                        const Mat4 turn = translation(-m[12], -m[13], -m[14]) * rotation_from_vector(rv) *
                                          translation(m[12], m[13], m[14]);
                        // The chain's bones are consecutive: b .. end.
                        for (int k = b; k <= end; ++k)
                        {
                            float* bone = reinterpret_cast<float*>(c.body_bones + k * 0xB0);
                            mat_mul_into(bone, turn);
                            mat_mul_into(bone + 16, turn);
                        }
                    }
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        // The drawn body under the head (body_ik.h body_pose): every bone of
        // the body and pack skeletons moved, + 0x00 and + 0x40.
        void body_move_apply_seh(const Mat4& move)
        {
            __try
            {
                const BodyCache& c = g_body;
                for (unsigned i = 0; i < c.body_count; ++i)
                {
                    float* bone = reinterpret_cast<float*>(c.body_bones + i * 0xB0);
                    mat_mul_into(bone, move);
                    mat_mul_into(bone + 16, move);
                }
                for (unsigned i = 0; i < c.pack_count; ++i)
                {
                    float* bone = reinterpret_cast<float*>(c.pack_bones + i * 0xB0);
                    mat_mul_into(bone, move);
                    mat_mul_into(bone + 16, move);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        bool raz_world_seh(Mat4* out)
        {
            __try
            {
                uintptr_t raz = 0;
                raz_mesh_seh(&raz);
                const uintptr_t body = raz ? *reinterpret_cast<const uintptr_t*>(raz + 0x10) : 0;
                if (!body)
                    return false;
                memcpy(out->m, reinterpret_cast<const void*>(body + 0x10), 64);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // [body] turn_raz: Raz's facing (his body matrix's rotation rows,
        // body + 0x10, as Psy-Teleport writes them) turned by `rot` (row
        // vectors), while he stands still (or strafes on the ground in the
        // body view, fp_strafe_install) and nothing else aims him: not
        // locked on (entity + 0x184), not holding with telekinesis.
        bool tk_claw_seh(int* state, unsigned* held);   // below, with the telekinesis aim

        bool raz_turn_allowed_seh(float dt)
        {
            static float last[3] = {};
            static bool have = false;
            float p[3];
            if (!read_raz(p))
            {
                have = false;
                return false;
            }
            const float dx = p[0] - last[0], dz = p[2] - last[2];
            const bool had = have;
            memcpy(last, p, sizeof(last));
            have = true;
            // Still: under 0.3 m/s (30 units) level. Or walking on the ground
            // in the body view, where the game no longer turns him (the
            // strafe's no-target turn ran since the last frame).
            static LONG seen_hits = 0;
            const LONG hits = g_fp_strafe_hits;
            const bool strafing = g_fp_strafe && hits != seen_hits;
            seen_hits = hits;
            if (!had || !(dt > 0.0f) || (!strafing && sqrtf(dx * dx + dz * dz) > 30.0f * dt))
                return false;
            int state = 0;
            unsigned held = 0;
            if (tk_claw_seh(&state, &held) && (state == 3 || state == 4 || state == 6))
                return false;
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const uintptr_t raz = game ? *reinterpret_cast<const uintptr_t*>(game + 0x818C) : 0;
                return raz && *reinterpret_cast<const unsigned char*>(raz + 0x184) == 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void raz_turn_seh(const Mat4& rot)
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const uintptr_t raz = game ? *reinterpret_cast<const uintptr_t*>(game + 0x818C) : 0;
                const uintptr_t body = raz ? *reinterpret_cast<const uintptr_t*>(raz + 0x10) : 0;
                if (!body)
                    return;
                float* m = reinterpret_cast<float*>(body + 0x10);
                for (int i = 0; i < 3; ++i)
                {
                    float r[3];
                    for (int j = 0; j < 3; ++j)
                        r[j] = m[i * 4 + 0] * rot.m[0][j] + m[i * 4 + 1] * rot.m[1][j] + m[i * 4 + 2] * rot.m[2][j];
                    memcpy(m + i * 4, r, sizeof(r));
                }
                // His mesh instance's rotation (+ 0xB0, three 16-byte rows),
                // which the game copies from these rows only when it turns
                // him itself (walking). Melee and the unaimed blast go by it,
                // so without the copy they kept the way he last walked
                // (docs/findings.md, 2026-12-03).
                const uintptr_t mesh = raz_mesh_seh(nullptr);
                if (mesh)
                {
                    float* a = reinterpret_cast<float*>(mesh + 0xB0);
                    for (int i = 0; i < 3; ++i)
                        memcpy(a + i * 4, m + i * 4, 3 * sizeof(float));
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        void body_pose_frame(bool restart)
        {
            static LARGE_INTEGER freq{}, last{};
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            if (!freq.QuadPart)
                QueryPerformanceFrequency(&freq);
            const float dt = last.QuadPart ? (float)(now.QuadPart - last.QuadPart) / (float)freq.QuadPart : 0.0f;
            last = now;
            BodyPoseIn in{};
            BodyPoseOut out{};
            if (!g_out.seat || !raz_world_seh(&in.raz_world))
                return;
            memcpy(in.seat_pos, g_out.pos, sizeof(in.seat_pos));
            memcpy(in.seat_rot, g_out.rot, sizeof(in.seat_rot));
            in.seat_scale = g_out.scale;
            in.units_per_metre = config().world_scale;
            in.head_ok = vr_head_in_room_metres(&in.head_room);
            in.restart = restart;
            in.dt = dt > 0.0f && dt < 0.25f ? dt : 0.0f;
            memcpy(in.grav, g_seat.grav, sizeof(in.grav));
            if (!logic_body_pose(in, out) || !out.ok)
                return;
            body_move_apply_seh(out.move);
            // A swing's aim holds his facing instead of the head.
            if (g_fp_strafe && melee_aim_active())
            {
                melee_aim_hold_frame();
                return;
            }
            // Raz himself turned to the drawn body's heading (the game draws
            // that next frame, when body_pose's turn is then about 0).
            const bool allowed = config().body_turn_raz && raz_turn_allowed_seh(in.dt);
            static bool turning = false;
            if (allowed && fabsf(out.turn) > 0.002f)
            {
                // About Raz's own up, so the turn can never tip him over.
                // About the seats' frame's up it did where the two differed
                // (the frame eases after his gravity; the Milkman
                // Conspiracy's house, 2026-12-08): each turn tilted him
                // further, the view in his head lurched and he ended up
                // 120 degrees off his gravity until classic view.
                const float* g0 = in.grav[0];
                float up[3] = { g0[1], in.grav[1][1], in.grav[2][1] };
                float ru[3];
                if (read_raz_up(ru))
                {
                    const float n = sqrtf(ru[0] * ru[0] + ru[1] * ru[1] + ru[2] * ru[2]);
                    if (n > 0.5f && n < 1.5f)
                        for (int k = 0; k < 3; ++k)
                            up[k] = ru[k] / n;
                }
                const float rv[3] = { up[0] * out.turn, up[1] * out.turn, up[2] * out.turn };
                raz_turn_seh(rotation_from_vector(rv));
                if (!turning && fabsf(out.turn) > 0.02f)
                    log("body: Raz turns with the head (%.0f deg this frame)", out.turn * 57.29578f);
                turning = true;
            }
            else
                turning = false;
        }

        // --- The world matrix Raz is drawn with
        // The fragment draw (0x44A170) does not draw with his entity matrix
        // (entity + 0x10, + 0x10, what the arms' answer is worked out with)
        // but with his mesh instance's (item + 0x14), cached at its + 0xF0 by
        // FUN_00438390 (fastcall, ecx = the instance, returns the cache) from
        // the instance's own position and rotation, which follow the entity a
        // step later. While he moves or turns the two differ, so hands placed
        // with the entity matrix trailed the controllers (most with the stick
        // in the classic view, user 2026-11-30). The pose is worked out with,
        // or corrected to, the matrix the draw uses. docs/findings.md.
        typedef float*(__fastcall* PFN_NodeWorld)(uintptr_t node);

        // Raz's body fragment (not the hat's or the pack's): its mesh instance
        // is his + 0xA8 (or what that links to).
        bool raz_body_item_seh(const char* item)
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const uintptr_t raz = game ? *reinterpret_cast<const uintptr_t*>(game + 0x818C) : 0;
                if (!raz)
                    return false;
                const uintptr_t inst = *reinterpret_cast<const uintptr_t*>(item + 0x14);
                return inst > 1 && (inst == *reinterpret_cast<const uintptr_t*>(raz + 0xA8) || inst == raz_mesh_seh(nullptr));
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // The world matrix the draw of `item` uses (the same call it makes).
        bool item_world_seh(const char* item, Mat4* out)
        {
            __try
            {
                const uintptr_t inst = *reinterpret_cast<const uintptr_t*>(item + 0x14);
                if (inst <= 1)
                    return false;
                const float* m = reinterpret_cast<PFN_NodeWorld>(0x438390)(inst);
                if (!m)
                    return false;
                memcpy(out->m, m, 64);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Use the draw's matrix `draw` for one worked out with `entity` only
        // if they are close (the same rotation scale, under 3 m apart): a
        // guard against a reading that is not what was thought.
        bool draw_world_plausible(const Mat4& entity, const Mat4& draw)
        {
            for (int i = 0; i < 3; ++i)
            {
                const float le = sqrtf(entity.m[i][0] * entity.m[i][0] + entity.m[i][1] * entity.m[i][1] +
                                       entity.m[i][2] * entity.m[i][2]);
                const float ld = sqrtf(draw.m[i][0] * draw.m[i][0] + draw.m[i][1] * draw.m[i][1] +
                                       draw.m[i][2] * draw.m[i][2]);
                if (!(le > 1e-4f) || !(fabsf(ld / le - 1.0f) < 0.05f))
                    return false;
            }
            const float dx = draw.m[3][0] - entity.m[3][0], dy = draw.m[3][1] - entity.m[3][1],
                        dz = draw.m[3][2] - entity.m[3][2];
            return dx * dx + dy * dy + dz * dz < 300.0f * 300.0f && fabsf(draw.m[3][3] - 1.0f) < 1e-3f;
        }

        // Body view: the arms were worked out in his update with the entity
        // matrix; before his first fragment of the frame is drawn they are
        // moved by entity * inverse(draw), so they land on the controllers
        // in the matrix the draw uses.
        //
        // The seat, too: his update runs before the chase camera's, so the
        // arms (and the drawn body under the head) were placed with the
        // previous frame's seat (g_out), while the eyes are drawn with this
        // frame's. While he moves they trailed the eyes by one frame's
        // movement: a constant offset with even frames (Virtual Desktop), a
        // jitter with uneven ones (SteamVR over Steam Link: 10 / 20 ms
        // frames; walking, strafing, jumping; user 2026-12-02). At the draw
        // they are moved, rigidly, from the update's seat to the current one.
        struct BodyArmsFix
        {
            bool pending = false;       // the arms were worked out with `entity`
            Mat4 entity;
            bool seat_pending = false;  // the body view placed his bones with this seat
            float seat_pos[3] = {};
            float seat_rot[3][3] = {};
            float seat_scale = 1.0f;
        };
        BodyArmsFix g_body_fix;

        // Called in his update, in the body view, after the bones were placed.
        void body_seat_keep()
        {
            g_body_fix.seat_pending = g_out.seat;
            memcpy(g_body_fix.seat_pos, g_out.pos, sizeof(g_body_fix.seat_pos));
            memcpy(g_body_fix.seat_rot, g_out.rot, sizeof(g_body_fix.seat_rot));
            g_body_fix.seat_scale = g_out.scale > 0.0f ? g_out.scale : 1.0f;
        }

        // World (row vectors): a point placed against the kept seat, to where
        // the current seat puts it. The seats map v (seat space) to
        // pos + rot * v * scale, so w' = pos' + k A (w - pos), A = rot' rot^T,
        // k = scale' / scale. False (nothing to do) if the seat is gone or
        // jumped (a cut, a view change: over 2 m).
        bool body_seat_lag(Mat4* out, float* moved)
        {
            *moved = 0.0f;
            if (!g_out.seat)
                return false;
            const float* p0 = g_body_fix.seat_pos;
            const float* p1 = g_out.pos;
            const float d[3] = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] };
            *moved = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            if (!(*moved < 200.0f))
                return false;
            const float k = (g_out.scale > 0.0f ? g_out.scale : 1.0f) / g_body_fix.seat_scale;
            float a[3][3];
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    a[i][j] = k * (g_out.rot[i][0] * g_body_fix.seat_rot[j][0] +
                                   g_out.rot[i][1] * g_body_fix.seat_rot[j][1] +
                                   g_out.rot[i][2] * g_body_fix.seat_rot[j][2]);
            Mat4 w = Mat4::identity();
            for (int i = 0; i < 3; ++i)
            {
                for (int j = 0; j < 3; ++j)
                    w.m[i][j] = a[j][i];
                w.m[3][i] = p1[i] - (a[i][0] * p0[0] + a[i][1] * p0[1] + a[i][2] * p0[2]);
            }
            *out = w;
            return true;
        }

        // The skinning matrices (+ 0x40) moved: the arm bones by `arm`, the
        // rest of the body and the pack by `rest` (when `move_rest`).
        void body_arms_fix_seh(const Mat4& arm, const Mat4& rest, bool move_rest)
        {
            __try
            {
                const BodyCache& c = g_body;
                for (unsigned i = 0; i < c.body_count; ++i)
                    if (c.cls[i] || move_rest)
                        mat_mul_into(reinterpret_cast<float*>(c.body_bones + i * 0xB0 + 0x40),
                                     c.cls[i] ? arm : rest);
                if (move_rest)
                    for (unsigned i = 0; i < c.pack_count; ++i)
                        mat_mul_into(reinterpret_cast<float*>(c.pack_bones + i * 0xB0 + 0x40), rest);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        void body_arms_fix(const char* item)
        {
            if (!(g_body_fix.pending || g_body_fix.seat_pending) || !raz_body_item_seh(item))
                return;
            const bool arms = g_body_fix.pending;
            const bool seat = g_body_fix.seat_pending;
            g_body_fix.pending = false;
            g_body_fix.seat_pending = false;
            Mat4 draw, inv;
            if (!item_world_seh(item, &draw) || !invert(draw, &inv))
                return;
            Mat4 lag = Mat4::identity();
            float moved = 0.0f;
            const bool lagged = seat && body_seat_lag(&lag, &moved);
            const bool arms_ok = arms && draw_world_plausible(g_body_fix.entity, draw);
            if (!lagged && !arms_ok)
                return;
            const Mat4 rest = draw * lag * inv;
            body_arms_fix_seh(arms_ok ? g_body_fix.entity * lag * inv : rest, rest, lagged);

            // How far the seat moved between his update and the draw (game
            // units), for headset logs: about 0 standing, one frame of his
            // movement while he moves.
            static unsigned frames = 0, reports = 0;
            static float sum = 0.0f, worst = 0.0f;
            if (seat)
            {
                ++frames;
                sum += moved;
                worst = fmaxf(worst, moved);
                if (frames >= 600)
                {
                    if (reports++ < 20 && worst > 0.01f)
                        log("body: the eyes moved %.2f units a frame on average (most %.2f) between Raz's "
                            "update and his draw; his hands and body moved with them", sum / frames, worst);
                    frames = 0;
                    sum = worst = 0.0f;
                }
            }
        }

        // The arms to the controllers (body_ik.h), in the body view.
        // --- Diagnostics: a first-person body that fails on a player's machine
        // (docs/findings.md 2026-12-04, head drawn and arms still). Counted
        // per step and logged every 10 s while the body view is on: Raz's
        // updates, the arms' inputs and result, and at the first draw of his
        // body after each update whether the head is still folded away and
        // the right hand still where the arms put it (or the game redid them
        // between his update and the draw).
        struct BodyDiag
        {
            unsigned updates = 0, view_updates = 0, cache_fail = 0, cam_other = 0;
            int cam_mode = -1;
            unsigned arms_calls = 0, no_seat = 0, no_read = 0, hand_ok[2] = {}, logic_fail = 0, applied = 0;
            unsigned checks = 0, head_folded = 0, hand_kept = 0;
            unsigned solved[2] = {}, rereads = 0, restores = 0, left = 0, raz_frags = 0, own_frags = 0, other_frags = 0;
            bool head_pending = false, hand_pending = false;
            float hand_written[16] = {};
            ULONGLONG since = 0;
            unsigned reports = 0;
        };
        BodyDiag g_diag;

        int chase_camera_mode_seh()
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const char* cam = game ? *reinterpret_cast<char* const*>(game + 0x8C98) : nullptr;
                if (!cam)
                    return -1;
                return *reinterpret_cast<const int*>(cam) == 2 ? *reinterpret_cast<const int*>(cam + 0x908) : 100;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -2;
            }
        }

        void body_diag_hand_saved_seh()
        {
            __try
            {
                const BodyCache& c = g_body;
                g_diag.hand_pending = false;
                if (c.arm[1][3] < 0)
                    return;
                memcpy(g_diag.hand_written, reinterpret_cast<const void*>(c.body_bones + c.arm[1][3] * 0xB0 + 0x40), 64);
                g_diag.hand_pending = true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        // At his body's draw, before body_arms_fix moves anything.
        void body_diag_draw_seh()
        {
            if (!g_diag.head_pending && !g_diag.hand_pending)
                return;
            __try
            {
                const BodyCache& c = g_body;
                ++g_diag.checks;
                if (g_diag.head_pending)
                    for (unsigned i = 0; i < c.body_count; ++i)
                        if (c.hide[i])
                        {
                            const float* m = reinterpret_cast<const float*>(c.body_bones + i * 0xB0 + 0x40);
                            bool folded = true;
                            for (int k = 0; k < 12; ++k)
                                folded = folded && m[k] == 0.0f;
                            g_diag.head_folded += folded ? 1 : 0;
                            break;
                        }
                if (g_diag.hand_pending && c.arm[1][3] >= 0)
                    g_diag.hand_kept += memcmp(g_diag.hand_written,
                                               reinterpret_cast<const void*>(c.body_bones + c.arm[1][3] * 0xB0 + 0x40),
                                               64) == 0 ? 1 : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            g_diag.head_pending = false;
            g_diag.hand_pending = false;
        }

        // The body skeleton's bone array as the game has it now (0 if none).
        uintptr_t live_body_bones_seh()
        {
            __try
            {
                return g_body.mesh ? skel_bones_now(g_body.mesh, g_body.body_j) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return 0;
            }
        }

        // From Raz's update: every 10 s while the body view is chosen
        // (every 60 s after the first 30 reports).
        void body_diag_report()
        {
            const ULONGLONG now = GetTickCount64();
            if (!g_diag.since)
                g_diag.since = now;
            if (now - g_diag.since < (g_diag.reports < 30 ? 10000u : 60000u))
                return;
            if (g_body_view || g_body_drawn || g_diag.view_updates)
            {
                ++g_diag.reports;
                const Config& cfg = config();
                log("body diag: %.0f s: Raz updates %u, in the body view %u (view chosen %d, eyes in body %d, "
                    "camera mode %d, %u updates with another camera), skeleton not found %u; arms (mode %d) "
                    "%u: no seat %u, unread %u, hands tracked L %u R %u, logic failed %u, applied %u; "
                    "draws checked %u: head folded %u, right hand as placed %u; arms solved L %u R %u; "
                    "skeleton %08X (game's now %08X, mesh %08X), read again %u; bones checked %u, not rebuilt by the game (put back) %u; his fragments drawn %u: from his own instance (not the one edited) %u, from another %u",
                    (now - g_diag.since) / 1000.0, g_diag.updates, g_diag.view_updates, g_body_view ? 1 : 0,
                    g_body_drawn ? 1 : 0, g_diag.cam_mode, g_diag.cam_other, g_diag.cache_fail, cfg.body_arms,
                    g_diag.arms_calls, g_diag.no_seat, g_diag.no_read, g_diag.hand_ok[0], g_diag.hand_ok[1],
                    g_diag.logic_fail, g_diag.applied, g_diag.checks, g_diag.head_folded, g_diag.hand_kept,
                    g_diag.solved[0], g_diag.solved[1], (unsigned)g_body.body_bones, (unsigned)live_body_bones_seh(),
                    (unsigned)g_body.mesh, g_diag.rereads, g_diag.restores, g_diag.left, g_diag.raz_frags, g_diag.own_frags, g_diag.other_frags);
            }
            const unsigned reports = g_diag.reports;
            g_diag = BodyDiag();
            g_diag.since = now;
            g_diag.reports = reports;
        }

        void body_arms_frame()
        {
            static BodyArmsIn in;
            static BodyArmsOut out;
            memset(&in, 0, sizeof(in));
            ++g_diag.arms_calls;
            g_diag.no_seat += g_out.seat ? 0 : 1;
            if (!g_out.seat || !body_arms_read_seh(&in))
            {
                g_diag.no_read += g_out.seat ? 1 : 0;
                return;
            }
            memcpy(in.seat_pos, g_out.pos, sizeof(in.seat_pos));
            memcpy(in.seat_rot, g_out.rot, sizeof(in.seat_rot));
            in.seat_scale = g_out.scale;
            in.units_per_metre = config().world_scale;
            in.mode = config().body_arms;
            in.hand_scale = config().body_hand_scale;
            // [body] raz_height lowers the world scale by kRazEyeHeight / eye_height
            // (god_frame.cpp); the gloves shrink by as much, so they look
            // the same size as at eye_height.
            if (config().body_raz_height && config().body_eye_height > 1.0f)
                in.hand_scale *= kRazEyeHeight / config().body_eye_height;
            for (int s = 0; s < 2; ++s)
            {
                in.arm[s].hand_ok = vr_hand_in_room_metres(s, &in.arm[s].hand_room);
                g_diag.hand_ok[s] += in.arm[s].hand_ok ? 1 : 0;
            }
            if (!logic_body_arms(in, out))
            {
                ++g_diag.logic_fail;
                return;
            }
            body_arms_apply_seh(out);
            ++g_diag.applied;
            for (int s = 0; s < 2; ++s)
                g_diag.solved[s] += out.arm[s].ok ? 1 : 0;
            g_body_fix.entity = in.raz_world;
            g_body_fix.pending = true;
            if (config().body_finger_curl)
                for (int s = 0; s < 2; ++s)
                    if (out.arm[s].ok)
                        body_fingers_curl_seh(s);
            if (in.mode == 1)
            {
                body_hide_all_but_hands_seh(out, config().body_hide_wrists);
                // [body] raise_head: with the eyes above his own (eye_height,
                // not raz_height), his hidden head goes up to them, so what
                // the game puts at his head (the psi blast starts at
                // HeadJA_1's world position) starts where you are.
                const Config& cfg = config();
                if (cfg.body_raise_head && !cfg.body_raz_height)
                    body_raise_head_seh(cfg.body_eye_height - kRazEyeHeight);
            }
            body_diag_hand_saved_seh();
        }

        // The camera the game draws with is the chase camera (type 2) in its
        // normal mode (+0x908 = 0): not a cutscene's or the first-person look.
        bool chase_camera_normal_seh()
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const char* cam = game ? *reinterpret_cast<char* const*>(game + 0x8C98) : nullptr;
                return cam && *reinterpret_cast<const int*>(cam) == 2 && *reinterpret_cast<const int*>(cam + 0x908) == 0 &&
                       !camera_attached_seh(cam);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // --- Raz's hands at the controllers in the other views ([body] show_hands)
        // As the Legend mod does it: the hands-only body, drawn a second time.
        // At his first fragment drawn in a frame (not in his update: the
        // chase camera moves after it, so the classic view's hands trailed the
        // camera by a frame, user 2026-11-30) the hands-only pose is worked
        // out on his real bones with the current view's seat (g_out: the game camera in
        // the classic view, scale 1; god mode's seat and scale), every bone
        // but the hands folded away; the skinning matrices (+0x40, the only
        // part the palette reads) are kept and his real bones put back. The
        // game draws a mesh fragment at once with FUN_0044A170 (fastcall,
        // ecx = render item), building the skinning palette (FUN_00524950,
        // c96+) from the bones' +0x40 each time. So after each of Raz's
        // fragments in the main pass (game + 0x228 == 0, + 0x22C == -1) the
        // kept matrices are swapped in, the fragment drawn again and his own
        // put back. Shadows go another way (0x446F40), so the copies cast
        // none. docs/findings.md 2026-11-30.
        const unsigned kGhostMaxBones = 512;
        struct GhostHands
        {
            bool allowed = false;       // set in his update: wanted this frame (not the body view)
            bool ready = false;
            unsigned stamp = 0;         // game + 0x190 (the frame) it was worked out in
            unsigned count = 0;
            uintptr_t bone[kGhostMaxBones] = {};
            float mat[kGhostMaxBones][16] = {};
        };
        GhostHands g_ghost;
        typedef void(__fastcall* PFN_ItemDraw)(char* item);
        PFN_ItemDraw g_item_draw = nullptr;

        void ghost_collect_bones()
        {
            const BodyCache& c = g_body;
            g_ghost.count = 0;
            const uintptr_t arrays[3] = { c.body_bones, c.hat_bones, c.pack_bones };
            const unsigned counts[3] = { c.body_count, c.hat_count, c.pack_count };
            for (int a = 0; a < 3; ++a)
                for (unsigned i = 0; arrays[a] && i < counts[a] && g_ghost.count < kGhostMaxBones; ++i)
                    g_ghost.bone[g_ghost.count++] = arrays[a] + i * 0xB0;
        }

        // At his first body fragment of the frame `stamp` (`item`): the
        // hands-only matrices for it, worked out with the world matrix that
        // fragment is drawn with, or none (off, no hands, not gameplay).
        void ghost_hands_update(unsigned stamp, const char* item)
        {
            static unsigned char saved[kGhostMaxBones][0xB0];
            const Config& cfg = config();
            g_ghost.ready = false;
            g_ghost.stamp = stamp;      // tried for this frame, whatever comes of it
            if (cfg.show_hands != 1 || !g_ghost.allowed || !g_item_draw || !hands_allowed())
                return;
            static BodyArmsIn in;
            static BodyArmsOut out;
            memset(&in, 0, sizeof(in));
            if (!body_arms_read_seh(&in))
                return;
            Mat4 draw;
            if (item_world_seh(item, &draw) && draw_world_plausible(in.raz_world, draw))
                in.raz_world = draw;
            ghost_collect_bones();
            __try
            {
                for (unsigned i = 0; i < g_ghost.count; ++i)
                    memcpy(saved[i], reinterpret_cast<const void*>(g_ghost.bone[i]), 0xB0);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return;
            }
            memcpy(in.seat_pos, g_out.pos, sizeof(in.seat_pos));
            memcpy(in.seat_rot, g_out.rot, sizeof(in.seat_rot));
            in.seat_scale = g_out.scale > 0.0f ? g_out.scale : 1.0f;
            in.units_per_metre = cfg.world_scale;
            in.mode = 1;
            in.hand_scale = cfg.body_hand_scale * cfg.show_hands_scale * in.seat_scale;
            bool any = false;
            for (int s = 0; s < 2; ++s)
            {
                in.arm[s].hand_ok = vr_hand_in_room_metres(s, &in.arm[s].hand_room);
                any = any || in.arm[s].hand_ok;
            }
            if (any && logic_body_arms(in, out))
            {
                body_arms_apply_seh(out);
                if (cfg.body_finger_curl)
                    for (int s = 0; s < 2; ++s)
                        if (out.arm[s].ok)
                            body_fingers_curl_seh(s);
                body_hide_all_but_hands_seh(out, cfg.body_hide_wrists);
                body_hide_head_seh();       // the hat too (and what the head hide folds)
                __try
                {
                    for (unsigned i = 0; i < g_ghost.count; ++i)
                        memcpy(g_ghost.mat[i], reinterpret_cast<const void*>(g_ghost.bone[i] + 0x40), 64);
                    g_ghost.ready = true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }
            __try
            {
                for (unsigned i = 0; i < g_ghost.count; ++i)
                    memcpy(reinterpret_cast<void*>(g_ghost.bone[i]), saved[i], 0xB0);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                g_ghost.ready = false;
            }
        }

        // Raz's fragment in the main pass; *stamp = the frame.
        bool ghost_item_wanted_seh(const char* item, unsigned* stamp)
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const uintptr_t raz = game ? *reinterpret_cast<const uintptr_t*>(game + 0x818C) : 0;
                if (!raz)
                    return false;
                const bool his = *reinterpret_cast<const uintptr_t*>(item + 0x18) == raz ||
                                 *reinterpret_cast<const uintptr_t*>(item + 0x14) ==
                                     *reinterpret_cast<const uintptr_t*>(raz + 0xA8);
                if (!his)
                    return false;
                *stamp = *reinterpret_cast<const unsigned*>(game + 0x190);
                return *reinterpret_cast<const int*>(game + 0x228) == 0 &&
                       *reinterpret_cast<const int*>(game + 0x22C) == -1;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool ghost_swap_seh(float (*keep)[16], bool in)
        {
            __try
            {
                for (unsigned i = 0; i < g_ghost.count; ++i)
                {
                    float* m = reinterpret_cast<float*>(g_ghost.bone[i] + 0x40);
                    if (in)
                    {
                        memcpy(keep[i], m, 64);
                        memcpy(m, g_ghost.mat[i], 64);
                    }
                    else
                        memcpy(m, keep[i], 64);
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Diagnostics: Raz's main-pass fragments (item + 0x18 == Raz), and
        // those drawn from a mesh instance whose bones we do not edit.
        void raz_draw_diag_seh(const char* item)
        {
            uintptr_t other = 0;
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const uintptr_t raz = game ? *reinterpret_cast<const uintptr_t*>(game + 0x818C) : 0;
                if (!raz || *reinterpret_cast<const uintptr_t*>(item + 0x18) != raz ||
                    *reinterpret_cast<const int*>(game + 0x228) != 0)
                    return;
                ++g_diag.raz_frags;
                const uintptr_t inst = *reinterpret_cast<const uintptr_t*>(item + 0x14);
                if (inst == g_body.mesh)
                    return;
                // His own instance when we edit the one it links to (+ 0x08):
                // the drawn bones would then not be the ones we edit.
                if (inst == *reinterpret_cast<const uintptr_t*>(raz + 0xA8))
                {
                    ++g_diag.own_frags;
                    static uintptr_t own_told[4] = {};
                    static unsigned own_n = 0;
                    for (unsigned i = 0; i < own_n; ++i)
                        if (own_told[i] == inst)
                            return;
                    if (own_n < 4)
                    {
                        own_told[own_n++] = inst;
                        log("body: Raz drawn from his instance %08X (+ 0x08 %08X) while the edited mesh is %08X "
                            "(cached skeleton %08X)",
                            (unsigned)inst, *reinterpret_cast<const unsigned*>(inst + 0x08), (unsigned)g_body.mesh,
                            (unsigned)g_body.body_bones);
                        other = inst;
                    }
                    else
                        return;
                }
                else
                {
                    ++g_diag.other_frags;
                    other = inst;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return;
            }
            static uintptr_t told[6] = {};
            static unsigned n = 0;
            for (unsigned i = 0; i < n; ++i)
                if (told[i] == other)
                    return;
            if (n < 6 && other > 1)
            {
                told[n++] = other;
                log_skeletons_seh(other, "a fragment of Raz drawn from instance");
            }
        }

        void __fastcall item_draw_detour(char* item)
        {
            // [vr] live_popups: in first person his arms would hang frozen in
            // front of the eyes under a popup; leave his body out until play
            // resumes (the hat and pack stay, outside the view anyway).
            if (g_body_drawn && config().live_popups && raz_body_item_seh(item) && game_paused_popup())
                return;
            if (g_body_drawn)
                raz_draw_diag_seh(item);
            if ((g_diag.head_pending || g_diag.hand_pending) && raz_body_item_seh(item))
                body_diag_draw_seh();
            body_arms_fix(item);
            g_item_draw(item);
            unsigned stamp = 0;
            if (!g_ghost.allowed || !ghost_item_wanted_seh(item, &stamp))
                return;
            if (stamp != g_ghost.stamp)
            {
                if (!raz_body_item_seh(item))
                    return;     // the hat's or the pack's: wait for his body's
                ghost_hands_update(stamp, item);
            }
            if (!g_ghost.ready)
                return;
            static float keep[kGhostMaxBones][16];
            if (!ghost_swap_seh(keep, true))
                return;
            g_item_draw(item);
            ghost_swap_seh(keep, false);
        }

        // Raz's bones (+ 0x00 and + 0x40 of each) as his update left them,
        // put back before his next update if the game has not rebuilt them
        // since. Our writes assumed the animation rebuilds every bone each
        // frame (in the simulator it does, between his draw and his next
        // update); a player's camp did not: the hands-only hand matrix,
        // scaled, compounded until his hand bones met at one point within a
        // few frames, arms dead from then on.
        struct BoneSnapshot
        {
            const char* entity = nullptr;
            uintptr_t at[3] = {};
            unsigned count[3] = {};
            unsigned char data[3][256][0x80];
            unsigned char ours[0x80] = {};  // the right hand bone after our writes
            int hand = -1;
            bool held = false;
            // [debug] break_body 3 / 4: the body bones as we left them.
            unsigned char left[256][0x80];
            bool left_held = false;
        };
        BoneSnapshot g_snap;

        void body_snapshot_seh(const char* entity)
        {
            g_snap.held = false;
            __try
            {
                const BodyCache& c = g_body;
                const uintptr_t at[3] = { c.body_bones, c.hat_bones, c.pack_bones };
                const unsigned count[3] = { c.body_count, c.hat_count, c.pack_count };
                for (int a = 0; a < 3; ++a)
                {
                    g_snap.at[a] = at[a];
                    g_snap.count[a] = at[a] && count[a] <= 256 ? count[a] : 0;
                    for (unsigned i = 0; i < g_snap.count[a]; ++i)
                        memcpy(g_snap.data[a][i], reinterpret_cast<const void*>(at[a] + i * 0xB0), 0x80);
                }
                g_snap.entity = entity;
                g_snap.hand = c.arm[1][3];
                g_snap.held = true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        // After our writes: the right hand bone, to tell at the restore
        // whether the game rebuilt it.
        void body_snapshot_ours_seh()
        {
            __try
            {
                if (g_snap.held && g_snap.hand >= 0)
                    memcpy(g_snap.ours, reinterpret_cast<const void*>(g_snap.at[0] + g_snap.hand * 0xB0), 0x80);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        void body_restore_seh()
        {
            g_snap.held = false;
            __try
            {
                // Only into the skeleton it came from (a level load makes new ones).
                uintptr_t raz = 0;
                const uintptr_t mesh = raz_mesh_seh(&raz);
                if (reinterpret_cast<const char*>(raz) != g_snap.entity || !body_cache_current_seh(mesh) ||
                    g_body.body_bones != g_snap.at[0])
                    return;
                // The right hand bone still as we wrote it: the game did not
                // rebuild his bones. Rebuilt, they are left alone (putting
                // back last frame's pose over a new one would freeze him).
                ++g_diag.restores;
                if (g_snap.hand < 0 ||
                    memcmp(g_snap.ours, reinterpret_cast<const void*>(g_snap.at[0] + g_snap.hand * 0xB0), 0x80) != 0)
                    return;
                ++g_diag.left;
                for (int a = 0; a < 3; ++a)
                    for (unsigned i = 0; i < g_snap.count[a]; ++i)
                        memcpy(reinterpret_cast<void*>(g_snap.at[a] + i * 0xB0), g_snap.data[a][i], 0x80);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        // The body skeleton's bones (+ 0x00 and + 0x40) to `buf`, or back from it.
        bool body_bones_copy_seh(unsigned char (*buf)[0x80], bool back)
        {
            __try
            {
                const BodyCache& c = g_body;
                for (unsigned i = 0; i < c.body_count; ++i)
                {
                    void* bone = reinterpret_cast<void*>(c.body_bones + i * 0xB0);
                    if (back)
                        memcpy(bone, buf[i], 0x80);
                    else
                        memcpy(buf[i], bone, 0x80);
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // God mode pick-up's ragdoll (pickup_frame, g_pick_draw): his limbs'
        // bones, found by name when his body skeleton changes. Each limb
        // (0/1 his left / right arm from armJA, 2/3 his legs from legJA) is
        // first turned so it hangs straight down from its joint (the
        // animation's own bends kept), then by god_pluck's limb turn; each
        // shin then turns about its knee. In model space: his body matrix
        // (+ 0x10, rows) takes it to the world.
        struct PickBones
        {
            uintptr_t bones = 0;
            int root[4] = { -1, -1, -1, -1 };
            int end[4] = { -1, -1, -1, -1 };    // the wrist / foot: the limb's line
            int knee[2] = { -1, -1 };
            int hips = -1;                      // hipsJA_1: what a tumble turns about
            int neck = -1;                      // neckJA_1: what the head sways about
            bool under[4][256] = {};
            bool shin[2][256] = {};
        };
        PickBones g_pick_bones;

        bool pick_bones_seh()
        {
            const BodyCache& c = g_body;
            if (!c.body_bones || c.body_count == 0 || c.body_count > 256)
                return false;
            if (g_pick_bones.bones == c.body_bones)
                return g_pick_bones.root[0] >= 0;
            __try
            {
                PickBones b;
                b.bones = c.body_bones;
                const uintptr_t skel = *reinterpret_cast<const uintptr_t*>(c.body_bones + 0xA8);
                static const char* const kRoot[4] = { "armJALf_1", "armJARt_1", "legJALf_1", "legJARt_1" };
                static const char* const kEnd[4] = { "wristJALf_1", "wristJARt_1", "footJALf_1", "footJARt_1" };
                static const char* const kKnee[2] = { "legJBLf_1", "legJBRt_1" };
                const unsigned n = c.body_count;
                for (unsigned i = 0; i < n; ++i)
                {
                    const char* name = bone_name_seh(skel, i);
                    for (int l = 0; l < 4; ++l)
                    {
                        if (_stricmp(name, kRoot[l]) == 0)
                            b.root[l] = (int)i;
                        if (_stricmp(name, kEnd[l]) == 0)
                            b.end[l] = (int)i;
                    }
                    for (int k = 0; k < 2; ++k)
                        if (_stricmp(name, kKnee[k]) == 0)
                            b.knee[k] = (int)i;
                    if (_stricmp(name, "hipsJA_1") == 0)
                        b.hips = (int)i;
                    if (_stricmp(name, "neckJA_1") == 0)
                        b.neck = (int)i;
                }
                int parent[256];
                for (unsigned i = 0; i < n; ++i)
                    parent[i] = -1;
                for (unsigned i = 0; i + 1 < n; ++i)
                {
                    if (!(*reinterpret_cast<const unsigned char*>(c.body_bones + i * 0xB0 + 0xAF) & 0x04))
                        continue;
                    unsigned ch = i + 1;
                    for (unsigned guard = 0; ch < n && guard < 256; ++guard)
                    {
                        parent[ch] = (int)i;
                        const unsigned char next = *reinterpret_cast<const unsigned char*>(c.body_bones + ch * 0xB0 + 0xAE);
                        if (next == 0xFF)
                            break;
                        ch = next;
                    }
                }
                for (unsigned i = 0; i < n; ++i)
                    for (int p = (int)i, guard = 0; p >= 0 && guard < 256; p = parent[p], ++guard)
                    {
                        for (int l = 0; l < 4; ++l)
                            if (p == b.root[l])
                                b.under[l][i] = true;
                        for (int k = 0; k < 2; ++k)
                            if (p == b.knee[k])
                                b.shin[k][i] = true;
                    }
                bool ok = true;
                for (int l = 0; l < 4; ++l)
                    ok = ok && b.root[l] >= 0 && b.end[l] >= 0;
                if (!ok)
                    b.root[0] = -1;
                g_pick_bones = b;
                log("pickup: limb bones %s (arms %d %d, legs %d %d, knees %d %d)", ok ? "found" : "MISSING",
                    b.root[0], b.root[1], b.root[2], b.root[3], b.knee[0], b.knee[1]);
                return ok;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void pick_bone_pos(unsigned i, float out[3])
        {
            memcpy(out, reinterpret_cast<const void*>(g_body.body_bones + i * 0xB0 + 0x30), 12);
        }

        // Both matrices of bone i (+ 0x00 skeleton space, + 0x40 skinning) times x.
        void pick_bone_move(unsigned i, const Mat4& x)
        {
            const uintptr_t bone = g_body.body_bones + i * 0xB0;
            mat_mul_into(reinterpret_cast<float*>(bone + 0x00), x);
            mat_mul_into(reinterpret_cast<float*>(bone + 0x40), x);
        }

        Mat4 pick_about(const Mat4& r, const float p[3])
        {
            return translation(-p[0], -p[1], -p[2]) * r * translation(p[0], p[1], p[2]);
        }

        void pick_limbs_apply_seh()
        {
            if ((!g_pick_draw.on && !g_pick_draw.body && !g_pick_draw.head) || !pick_bones_seh())
                return;
            const uintptr_t body = raz_body_seh();
            if (!body)
                return;
            __try
            {
                // His frame, rows normalised (B), and the quarter turn from
                // the game's y-up to god_pluck's z-up (Q: pick_to_z).
                Mat4 b = Mat4::identity();
                for (int r = 0; r < 3; ++r)
                {
                    const float* row = reinterpret_cast<const float*>(body + 0x10 + r * 16);
                    const float n = sqrtf(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);
                    if (!(n > 1e-4f))
                        return;
                    for (int k = 0; k < 3; ++k)
                        b.m[r][k] = row[k] / n;
                }
                Mat4 bt = Mat4::identity(), q = Mat4::identity(), qt;
                for (int r = 0; r < 3; ++r)
                    for (int k = 0; k < 3; ++k)
                        bt.m[r][k] = b.m[k][r];
                q.m[1][1] = 0.0f; q.m[1][2] = 1.0f;
                q.m[2][1] = -1.0f; q.m[2][2] = 0.0f;
                qt = q;
                qt.m[1][2] = -1.0f;
                qt.m[2][1] = 1.0f;
                // Model -> world -> the gravity frame -> z-up, and back.
                Mat4 gt = Mat4::identity();
                for (int r = 0; r < 3; ++r)
                    for (int k = 0; k < 3; ++k)
                        gt.m[r][k] = g_pick_draw.frame.m[k][r];
                const Mat4 to_model_pre = b * gt * q, to_model_post = qt * g_pick_draw.frame * bt;
                // His drawn turn in model space (S) and its inverse: the limbs
                // are posed before it, so what should hang in the world is
                // worked out turned back by it (S^T), and comes out right.
                Mat4 sm = Mat4::identity(), smt = Mat4::identity();
                if (g_pick_draw.body)
                {
                    sm = b * g_pick_draw.rot * bt;
                    for (int r = 0; r < 3; ++r)
                        for (int k = 0; k < 3; ++k)
                            smt.m[r][k] = sm.m[k][r];
                }
                // The frame's down in his model space (v_model = v_world *
                // B^T), then turned back by S.
                const float* fu = g_pick_draw.frame.m[1];
                float down_w[3];
                for (int k = 0; k < 3; ++k)
                    down_w[k] = -(fu[0] * b.m[k][0] + fu[1] * b.m[k][1] + fu[2] * b.m[k][2]);
                float down[3];
                for (int k = 0; k < 3; ++k)
                    down[k] = down_w[0] * smt.m[0][k] + down_w[1] * smt.m[1][k] + down_w[2] * smt.m[2][k];
                const PickBones& pb = g_pick_bones;
                const unsigned n = g_body.body_count;
                // [god] ragdoll: how far toward limp (0 his animation, 1 the
                // limb hanging straight down and swinging fully); legs hang
                // halfway further (user 2026-12-08: fully limp arms dropped
                // straight down at the shoulder, too strong).
                const float loose = fminf(fmaxf(config().god_ragdoll, 0.0f), 1.0f);
                const float loose_leg = loose + (1.0f - loose) * 0.5f;
                for (int l = 0; l < 4 && g_pick_draw.on; ++l)
                {
                    const float f = l < 2 ? loose : loose_leg;
                    if (f <= 0.0f)
                        continue;
                    float j[3], e[3], d[3];
                    pick_bone_pos((unsigned)pb.root[l], j);
                    pick_bone_pos((unsigned)pb.end[l], e);
                    for (int k = 0; k < 3; ++k)
                        d[k] = e[k] - j[k];
                    const Mat4 turn = rotation_fraction(
                        rotation_between(d, down) * (sm * (to_model_pre * g_pick_draw.limb[l] * to_model_post) * smt),
                        f);
                    const Mat4 x = pick_about(turn, j);
                    for (unsigned i = 0; i < n; ++i)
                        if (pb.under[l][i])
                            pick_bone_move(i, x);
                    if (l < 2 || pb.knee[l - 2] < 0)
                        continue;
                    float kp[3];
                    pick_bone_pos((unsigned)pb.knee[l - 2], kp);
                    const Mat4 xk = pick_about(
                        rotation_fraction(sm * (to_model_pre * g_pick_draw.knee[l - 2] * to_model_post) * smt, f), kp);
                    for (unsigned i = 0; i < n; ++i)
                        if (pb.shin[l - 2][i])
                            pick_bone_move(i, xk);
                }
                // The head's sway: the neck's subtree (the bones the body
                // view hides, from neckJA_1) and the hat, about neckJA_1, in
                // the world's terms as the limbs.
                if (g_pick_draw.head && pb.neck >= 0)
                {
                    float np[3];
                    pick_bone_pos((unsigned)pb.neck, np);
                    const Mat4 xh = pick_about(sm * (to_model_pre * g_pick_draw.head_rot * to_model_post) * smt, np);
                    const BodyCache& hc = g_body;
                    for (unsigned i = 0; i < n; ++i)
                        if (hc.hide[i])
                            pick_bone_move(i, xh);
                    for (unsigned i = 0; i < hc.hat_count; ++i)
                    {
                        mat_mul_into(reinterpret_cast<float*>(hc.hat_bones + i * 0xB0 + 0x00), xh);
                        mat_mul_into(reinterpret_cast<float*>(hc.hat_bones + i * 0xB0 + 0x40), xh);
                    }
                }
                // His drawn turn: every bone of the body, the hat and the
                // pack (one model space) about the grab point (its offset
                // from his feet into model space through his body matrix,
                // scale included).
                Mat4 m3 = Mat4::identity(), m3i;
                for (int r = 0; r < 3; ++r)
                    for (int k = 0; k < 3; ++k)
                        m3.m[r][k] = reinterpret_cast<const float*>(body + 0x10 + r * 16)[k];
                if (g_pick_draw.body && invert(m3, &m3i))
                {
                    const float* o = g_pick_draw.pivot_off;
                    float hp[3];
                    for (int k = 0; k < 3; ++k)
                        hp[k] = o[0] * m3i.m[0][k] + o[1] * m3i.m[1][k] + o[2] * m3i.m[2][k];
                    const Mat4 x = pick_about(sm, hp);
                    for (unsigned i = 0; i < n; ++i)
                        pick_bone_move(i, x);
                    const BodyCache& c = g_body;
                    for (unsigned i = 0; i < c.hat_count; ++i)
                    {
                        mat_mul_into(reinterpret_cast<float*>(c.hat_bones + i * 0xB0 + 0x00), x);
                        mat_mul_into(reinterpret_cast<float*>(c.hat_bones + i * 0xB0 + 0x40), x);
                    }
                    for (unsigned i = 0; i < c.pack_count; ++i)
                    {
                        mat_mul_into(reinterpret_cast<float*>(c.pack_bones + i * 0xB0 + 0x00), x);
                        mat_mul_into(reinterpret_cast<float*>(c.pack_bones + i * 0xB0 + 0x40), x);
                    }
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        void __fastcall entity_update_detour(char* entity, void* edx, float dt)
        {
            const int brk = config().debug_break_body;
            if (g_snap.held && entity == g_snap.entity)
            {
                // [debug] break_body 3 / 4: the game did not rebuild his bones
                // since our writes (in the simulator it does, between his
                // draw and his next update): they get back what we left.
                if (brk >= 3 && g_snap.left_held && g_body.body_bones == g_snap.at[0])
                    body_bones_copy_seh(g_snap.left, true);
                g_snap.left_held = false;
                if (brk == 4)
                    g_snap.held = false;
                else
                    body_restore_seh();
            }
            g_entity_update(entity, edx, dt);
            uintptr_t raz = 0;
            const uintptr_t mesh = raz_mesh_seh(&raz);
            if (!mesh || reinterpret_cast<uintptr_t>(entity) != raz)
                return;
            static uintptr_t seen = 0;
            if (seen != mesh)
            {
                seen = mesh;
                log("body: the entity update hook sees Raz (mesh %08X)", (unsigned)mesh);
            }
            ++g_diag.updates;
            body_diag_report();
            const bool stale = g_body.mesh == mesh && !body_cache_current_seh(mesh);
            const uintptr_t stale_bones = g_body.body_bones;
            g_diag.rereads += stale ? 1 : 0;
            if ((g_body.mesh != mesh || stale) && body_cache_seh(mesh) && stale)
                log("body: Raz's skeleton was made anew (bones %08X -> %08X, mesh %08X kept): read again",
                    (unsigned)stale_bones, (unsigned)g_body.body_bones, (unsigned)mesh);
            if (g_body.mesh != mesh || !body_cache_current_seh(mesh))
            {
                // Nothing may touch the old bones (the ghost hands read them too).
                g_body.mesh = 0;
                g_body.body_bones = g_body.hat_bones = g_body.pack_bones = 0;
                g_body.body_count = g_body.hat_count = g_body.pack_count = 0;
                ++g_diag.cache_fail;
                // Once per mesh: without this a model mod's Raz failed with no
                // trace (eyes in his head, head drawn, arms still).
                static uintptr_t told = 0;
                if (told != mesh)
                {
                    told = mesh;
                    log("body: Raz's skeleton (mesh %08X) has no neckJA_1 / neckRoot_1 bones: first person in "
                        "his body cannot hide his head or move his arms (a mod replacing Raz's model?)%s",
                        (unsigned)mesh, config().debug_break_body == 2 ? " [debug] break_body = 2" : "");
                }
                return;
            }
            static uintptr_t skel_logged = 0;
            if (skel_logged != g_body.body_bones)
            {
                skel_logged = g_body.body_bones;
                log("body: skeletons read (body %08X, %u bones; hat %u, pack %u bones)", (unsigned)g_body.body_bones,
                    g_body.body_count, g_body.hat_count, g_body.pack_count);
                log_skeletons_seh(mesh, "Raz's mesh");
                uintptr_t own = 0;
                __try
                {
                    own = *reinterpret_cast<const uintptr_t*>(raz + 0xA8);
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
                if (own > 1 && own != mesh)
                    log_skeletons_seh(own, "his own instance (+ 0xA8)");
            }
            const bool body_view = g_body_drawn && chase_camera_normal_seh();
            if (g_body_drawn)
            {
                g_diag.cam_mode = chase_camera_mode_seh();
                g_diag.cam_other += body_view ? 0 : 1;
            }
            g_diag.view_updates += body_view ? 1 : 0;
            g_fp_strafe = body_view && config().body_turn_raz ? 1 : 0;
            static bool was_body_view = false;
            if (body_view)
            {
                body_snapshot_seh(entity);
                body_pose_frame(!was_body_view);
                if (config().body_arms)
                    body_arms_frame();
                body_seat_keep();
                body_snapshot_ours_seh();
                if (config().debug_break_body >= 3 && g_body.body_count <= 256)
                    g_snap.left_held = body_bones_copy_seh(g_snap.left, false);
            }
            else
                g_body_fix.seat_pending = false;
            was_body_view = body_view;
            // God mode's pick-up: his limbs as a ragdoll (put back before his
            // next update like the body view's edits).
            if (!body_view && (g_pick_draw.on || g_pick_draw.body || g_pick_draw.head))
            {
                body_snapshot_seh(entity);
                pick_limbs_apply_seh();
                body_snapshot_ours_seh();
            }
            if (body_view)
            {
                body_hide_head_seh();
                g_diag.head_pending = true;
            }
            // Not in a cutscene or a scripted dialog shot either (the script
            // camera, or the game's controls paused): the gloves (or the
            // ghost hands) floated in front of Raz there, still following
            // the controllers (user 2026-12-08). Nor while a level's own
            // camera shows the view (the chase hook has not shown one of ours
            // for 10 of Raz's updates in a row, so not a long frame: the
            // Lair of the Lungfish's boss view, user 2026-12-08).
            static unsigned not_ours = 0;
            not_ours = InterlockedExchange(&g_chase_ours, 0) ? 0 : not_ours + 1;
            const bool level_camera = not_ours >= 10;
            const bool scripted = active_camera_type() == 1 || game_controls_paused() || level_camera;
            {
                static int last_scripted = -1;
                if (int(scripted) != last_scripted)
                    log("hands: %s (camera type %d, controls %s%s)", scripted ? "hidden for a scripted shot" : "shown again",
                        active_camera_type(), game_controls_paused() ? "paused" : "free",
                        level_camera ? ", not the mod's view" : "");
                last_scripted = scripted;
            }
            g_ghost.allowed = !body_view && !scripted;
            if (body_view || scripted)
                g_ghost.ready = false;
        }

        // --- First person: Raz strafes instead of turning round
        // Walking him with the stick turns him to the way he goes, so in the
        // body view a step back turned him round under the eyes, and a swat
        // or aim had to wait for him to turn back. Held lock-on with no target
        // already does what is wanted: he keeps his facing and strafes or
        // backs off. The ground movement reads the lock byte (Raz + 0x184) in
        // three places, each `mov r8, [r32 + 0x184]` (6 bytes), and the turn
        // to the target reads it at Raz + 0x80:
        //   0x53C095 (FUN_0053C080, turn-in-place and 180 animations: skipped
        //            while locked), 0x53C621 (FUN_0053C560, the run blend:
        //            the strafe and back-off set while locked), 0x53DF15
        //            (FUN_0053DE80, the facing: turned to the target while
        //            locked, left as it is with no target, else to the stick),
        //   0x53E1F6 (the target in that turn),
        //   0x5B6CC7 (FUN_005B6CB0, Lua IsRazZLocked(): Dart's
        //            autoOrientToMeleeTarget turns him at each attack to the
        //            stick's camera-relative way, then to the entity best
        //            lined up with it, unless locked: a swat while backing
        //            went backwards or sideways).
        // Each becomes a call to a stub that adds g_fp_strafe to the byte,
        // and the target read gives 0 when only g_fp_strafe locks. The other
        // readers (the dodge cartwheel at 0x539E9A, a power check at 0x53ADE0,
        // targeting, the float) still see the real button. g_fp_strafe: the
        // body view with [body] turn_raz (Raz then faces the head; body_pose_frame
        // turns him while he moves too, as long as g_fp_strafe_hits counts;
        // both are declared at the top).

        __declspec(naked) void fp_strafe_cl_eax()
        {
            __asm {
                mov cl, byte ptr [eax + 0x184]
                or cl, byte ptr [g_fp_strafe]
                ret
            }
        }

        __declspec(naked) void fp_strafe_al_edx()
        {
            __asm {
                mov al, byte ptr [edx + 0x184]
                or al, byte ptr [g_fp_strafe]
                ret
            }
        }

        __declspec(naked) void fp_strafe_dl_ecx()
        {
            __asm {
                mov dl, byte ptr [ecx + 0x184]
                or dl, byte ptr [g_fp_strafe]
                ret
            }
        }

        // edx = Raz (FUN_004E5D90): eax = his target, 0 unless really locked.
        __declspec(naked) void fp_strafe_target()
        {
            __asm {
                mov eax, dword ptr [edx + 0x80]
                cmp byte ptr [edx + 0x184], 0
                jne done
                cmp byte ptr [g_fp_strafe], 0
                je done
                xor eax, eax
                lock inc dword ptr [g_fp_strafe_hits]
            done:
                ret
            }
        }

        void fp_strafe_install()
        {
            struct Site
            {
                uintptr_t at;
                unsigned char expect[6];
                void (*stub)();
                const char* what;
            };
            static const Site sites[] = {
                { 0x53C095, { 0x8A, 0x91, 0x84, 0x01, 0x00, 0x00 }, &fp_strafe_dl_ecx, "first-person strafe: turn animations" },
                { 0x53C621, { 0x8A, 0x88, 0x84, 0x01, 0x00, 0x00 }, &fp_strafe_cl_eax, "first-person strafe: run blend" },
                { 0x53DF15, { 0x8A, 0x88, 0x84, 0x01, 0x00, 0x00 }, &fp_strafe_cl_eax, "first-person strafe: facing" },
                { 0x53E1F6, { 0x8B, 0x82, 0x80, 0x00, 0x00, 0x00 }, &fp_strafe_target, "first-person strafe: no target" },
                { 0x5B6CC7, { 0x8A, 0x82, 0x84, 0x01, 0x00, 0x00 }, &fp_strafe_al_edx, "first-person strafe: melee aim (Lua IsRazZLocked)" },
            };
            // All or none: the facing without the target stub would turn Raz
            // to a stale target.
            for (const Site& s : sites)
            {
                MEMORY_BASIC_INFORMATION mbi{};
                if (!VirtualQuery(reinterpret_cast<void*>(s.at), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT ||
                    memcmp(reinterpret_cast<void*>(s.at), s.expect, 6) != 0)
                {
                    log("patch: first-person strafe skipped (code at 0x%08X is not the expected build)", (unsigned)s.at);
                    return;
                }
            }
            for (const Site& s : sites)
            {
                unsigned char call[6] = { 0xE8, 0, 0, 0, 0, 0x90 };    // call stub; nop
                const int32_t rel = (int32_t)(reinterpret_cast<uintptr_t>(s.stub) - (s.at + 5));
                memcpy(call + 1, &rel, 4);
                patch_code(s.at, s.expect, 6, call, 6, s.what);
            }
        }

        void body_install()
        {
            fp_strafe_install();
            // push ebp; mov ebp, esp; sub esp, 0x50
            static const unsigned char kEntityUpdateBytes[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x50 };
            if (config().debug_break_body == 1)
                log("hook: entity update (first-person body) NOT installed -- [debug] break_body = 1");
            else if (!g_entity_update)
                hook_install(reinterpret_cast<void*>(0x43D300), reinterpret_cast<void*>(&entity_update_detour),
                             reinterpret_cast<void**>(&g_entity_update), kEntityUpdateBytes,
                             sizeof(kEntityUpdateBytes), "entity update (first-person body)");
            // push ebp; mov ebp, esp; sub esp, 0x1CC (9 bytes, no relative branch)
            static const unsigned char kItemDrawBytes[] = { 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0xCC, 0x01, 0x00, 0x00 };
            if (!g_item_draw)
                hook_install(reinterpret_cast<void*>(0x44A170), reinterpret_cast<void*>(&item_draw_detour),
                             reinterpret_cast<void**>(&g_item_draw), kItemDrawBytes, sizeof(kItemDrawBytes),
                             "mesh fragment draw (hands in the other views)", true);
        }
    }

    bool game_ghost_hands_wanted()
    {
        // As Raz's gloves: not the body view (his update clears `allowed`),
        // not the theatre or the start menu. The settings panel leaves them
        // shown, so their opacity can be set while looking at them.
        return config().show_hands == 2 && g_ghost.allowed && vr_ready() && !game_theatre_showing() &&
               !in_start_menu() && !game_paused_popup();
    }

    bool game_paused_popup()
    {
        __try
        {
            const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
            return game && (*reinterpret_cast<const unsigned char*>(game + 0x9036) & 1) != 0;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            return false;
        }
    }

    namespace
    {
        bool peek_seh(uintptr_t addr, unsigned* out, unsigned count)
        {
            __try
            {
                memcpy(out, reinterpret_cast<const void*>(addr), count * 4);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool poke_seh(uintptr_t addr, unsigned v)
        {
            __try
            {
                *reinterpret_cast<volatile unsigned*>(addr) = v;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // An address: hex, or `raz` / `mesh` (Raz's entity, his mesh
        // instance) plus a hex offset (`raz+6c`).
        uintptr_t resolve_address(const char* s)
        {
            uintptr_t raz = 0;
            uintptr_t base = 0;
            const char* rest = s;
            if (_strnicmp(s, "raz", 3) == 0)
            {
                raz_mesh_seh(&raz);
                base = raz;
                rest = s + 3;
            }
            else if (_strnicmp(s, "mesh", 4) == 0)
            {
                base = raz_mesh_seh(&raz);
                rest = s + 4;
            }
            else if (_strnicmp(s, "cam", 3) == 0)
            {
                // The camera the entity / render-item prepare reads
                // (**(game + 0x1CC); docs/findings.md, detail / LOD).
                unsigned v = 0;
                if (peek_seh(0x78BC20, &v, 1) && v && peek_seh(v + 0x1CC, &v, 1) && v && peek_seh(v, &v, 1))
                    base = v;
                rest = s + 3;
            }
            if (base && !*rest)
                return base;
            if (base && *rest == '+')
                return base + strtoul(rest + 1, nullptr, 16);
            return base ? 0 : strtoul(s, nullptr, 16);
        }
    }

    std::string game_peek(const char* where, unsigned count)
    {
        const uintptr_t addr = resolve_address(where);
        if (!addr || count == 0 || count > 1024)
            return "error usage: peek <hex address | raz[+off] | mesh[+off]> <dwords, 1..1024>";
        static unsigned buf[1024];
        if (!peek_seh(addr, buf, count))
            return "error unreadable";
        std::string r = sfmt("ok %08X", (unsigned)addr);
        for (unsigned i = 0; i < count; ++i)
        {
            if (i % 4 == 0)
                r += sfmt("\n+%03X", i * 4);
            float f;
            memcpy(&f, &buf[i], 4);
            r += sfmt("  %08X %11.4g", buf[i], f);
        }
        return r;
    }

    std::string game_poke(const char* where, const char* hex_value)
    {
        const uintptr_t addr = resolve_address(where);
        if (!addr || !hex_value)
            return "error usage: poke <hex address | raz[+off] | mesh[+off] | cam[+off]> <hex dword>";
        const unsigned v = (unsigned)strtoul(hex_value, nullptr, 16);
        DWORD old = 0;
        if (!VirtualProtect(reinterpret_cast<void*>(addr), 4, PAGE_EXECUTE_READWRITE, &old))
            return "error protect";
        const bool ok = poke_seh(addr, v);
        VirtualProtect(reinterpret_cast<void*>(addr), 4, old, &old);
        return ok ? sfmt("ok %08X = %08X", (unsigned)addr, v) : "error unwritable";
    }

    // --- Melee gestures: swats and a push press X (melee) --------------------
    // Right hand swung inward: the combo's first step (right chop); left hand
    // swung inward: the second (left chop); both hands pushed forward: the
    // third (two-hand push, Crane.jan); both hands pushed down, in the air
    // only: X for the ground pound (step 'd'). Which step plays is the game's Lua
    // (Dart's stateMelee plays self.rCurAttack and queues the next one);
    // melee_force_step asks it for the gesture's step (game_melee_step and
    // the onMeleePress wrap in Dart_hooks.lua).
    namespace
    {
        unsigned g_melee_count = 0;         // gestures that have pressed something (the log's #n)
        ULONGLONG g_melee_clear_at = 0;     // when a forced step not taken is taken back
        ULONGLONG g_melee_slow_at = 0;      // when a fast wind-up is ended at the latest

        // Gesture n: marks the timing log's moment, forces the step (when on)
        // and presses X; true if the step was set.
        bool melee_press(char step, unsigned n)
        {
            const Config& c = config();
            // A ground pound ('d') is pressed only with the Lua hook in place,
            // which lets it through only in the air (Dart_hooks.lua): on the
            // ground X would start a chop.
            if (step == 'd' && !game_melee_step('d'))
                return false;
            if (melee_timing_mark(n))
                g_melee_slow_at = GetTickCount64() + 800;
            const bool forced = step == 'd' || (c.melee_force_step && game_melee_step(step));
            if (forced)
                g_melee_clear_at = GetTickCount64() + (ULONGLONG)(c.swat_press * 1000.0f) + 400;
            vr_pad_press_buttons(XINPUT_GAMEPAD_X, (unsigned)(c.swat_press * 1000.0f));
            return forced;
        }

        // The time step (seconds) between the poses held now and those the
        // caller saw last (`last`: its own, starts at 0), from the poses'
        // display times rather than the game frame's clock: where frames come
        // unevenly (SteamVR over Steam Link, 10 / 20 ms) the two differ, and
        // a speed measured against the frame's clock swung by half from frame
        // to frame (swats fired at 2.4 m/s with swat_speed 3.2, user log
        // 2026-12-02). 0 = the same poses again (a game frame without a new
        // headset frame): nothing new to measure. -1 = no step to measure
        // with (first call, no poses, or over 0.1 s: start again).
        float pose_step(double* last)
        {
            const double t = vr_pose_time();
            const double prev = *last;
            *last = t;
            if (!(t > 0.0) || !(prev > 0.0))
                return -1.0f;
            const double d = t - prev;
            if (d == 0.0)
                return 0.0f;
            return d > 0.0 && d < 0.1 ? (float)d : -1.0f;
        }

        struct HandTrack
        {
            float last[3] = {};
            float vel[3] = {};
            float raw = 0.0f;       // this frame's unsmoothed speed (m/s)
            bool have = false;
            void reset()
            {
                have = false;
                raw = 0.0f;
                vel[0] = vel[1] = vel[2] = 0.0f;
            }
            void update(const float p[3], float dt)
            {
                raw = 0.0f;
                if (have)
                {
                    float s2 = 0.0f;
                    for (int k = 0; k < 3; ++k)
                    {
                        const float v = (p[k] - last[k]) / dt;
                        s2 += v * v;
                        vel[k] += (v - vel[k]) * 0.6f;
                    }
                    raw = sqrtf(s2);
                }
                memcpy(last, p, sizeof(last));
                have = true;
            }
        };

        // A velocity's speed along a level direction (dx, dz) and its angle
        // from it (degrees).
        void along_level(const float v[3], float dx, float dz, float* speed, float* angle)
        {
            const float s = v[0] * dx + v[2] * dz;
            const float n = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            *speed = s;
            *angle = n > 1e-3f ? acosf(fminf(fmaxf(s / n, -1.0f), 1.0f)) * 57.29578f : 90.0f;
        }

        void swat_frame()
        {
            static HandTrack hands[2];
            static LARGE_INTEGER freq{};
            static ULONGLONG ready_at = 0;
            const Config& c = config();
            // A forced step the game did not take (X was ignored: Raz busy,
            // in a menu) must not carry over to the player's own X press.
            if (g_melee_clear_at && GetTickCount64() >= g_melee_clear_at)
            {
                g_melee_clear_at = 0;
                game_melee_step(0);
            }
            // A fast wind-up normally ends at the strike (the ghost arm's
            // swoosh); if that never came (the attack was cut short), here.
            if (g_melee_slow_at && GetTickCount64() >= g_melee_slow_at)
            {
                g_melee_slow_at = 0;
                lua_do_string_seh("if PSYVR_MELEE_SLOW then PSYVR_MELEE_SLOW(\"timeout\") end");
            }
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            if (!freq.QuadPart)
                QueryPerformanceFrequency(&freq);
            // The poses' own time step (pose_step), not the frame's.
            static double pose_t = 0.0;
            const float dt = pose_step(&pose_t);
            if (dt == 0.0f)
                return;             // the same poses as last time: speeds unchanged
            Mat4 hand[2], head;
            bool tracked[2] = {};
            const bool on = (c.swat_melee || c.swat_left || c.push_melee || c.pound_melee || c.levitate_push ||
                             c.shield_spread) &&
                            gestures_allowed() &&
                            vr_head_in_room_metres(&head);
            for (int s = 0; s < 2; ++s)
                tracked[s] = on && vr_hand_in_room_metres(s, &hand[s]);
            const bool active = tracked[0] || tracked[1];  // gameplay and a hand is tracked
            if (!active || !(dt > 0.0f && dt < 0.1f))
            {
                hands[0].reset();
                hands[1].reset();
                return;
            }
            // Room metres: x right, y up, z forward (left-handed). Each
            // hand's velocity, lightly smoothed (two or three frames).
            for (int s = 0; s < 2; ++s)
                if (tracked[s])
                    hands[s].update(hand[s].m[3], dt);
                else
                    hands[s].reset();
            // The head's level forward (fx, fz); its left is (-fz, fx).
            float fx = head.m[2][0], fz = head.m[2][2];
            const float fl = sqrtf(fx * fx + fz * fz);
            if (fl < 1e-4f)
                return;
            fx /= fl;
            fz /= fl;
            float r_in = 0, r_ang = 90, l_in = 0, l_ang = 90, rp = 0, rp_ang = 90, lp = 0, lp_ang = 90;
            float r_out = 0, r_out_ang = 90, l_out = 0, l_out_ang = 90;
            if (hands[1].have)
            {
                along_level(hands[1].vel, -fz, fx, &r_in, &r_ang);     // right hand toward the left
                along_level(hands[1].vel, fx, fz, &rp, &rp_ang);
                along_level(hands[1].vel, fz, -fx, &r_out, &r_out_ang); // right hand out to the right
            }
            if (hands[0].have)
            {
                along_level(hands[0].vel, fz, -fx, &l_in, &l_ang);     // left hand toward the right
                along_level(hands[0].vel, fx, fz, &lp, &lp_ang);
                along_level(hands[0].vel, -fz, fx, &l_out, &l_out_ang); // left hand out to the left
            }
            // A swat counts only with the palm turned inward (within
            // swat_palm_cone of the swat's direction), so a push or a push
            // down (palms forward / down) is not taken for one. OpenXR's grip
            // +X is the palm's normal, out of the left palm and into the right
            // one; row 0 of the room matrix is that axis.
            auto palm_angle = [&](int s, float dx, float dz) {
                const float* x = hand[s].m[0];
                const float n = sqrtf(x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
                const float d = n > 1e-4f ? (s ? -1.0f : 1.0f) * (x[0] * dx + x[2] * dz) / n : -1.0f;
                return acosf(fminf(fmaxf(d, -1.0f), 1.0f)) * 57.29578f;
            };
            const float r_palm = hands[1].have ? palm_angle(1, -fz, fx) : 180.0f;
            const float l_palm = hands[0].have ? palm_angle(0, fz, -fx) : 180.0f;
            // A push: both hands forward, their average counts (the slower
            // must reach half of push_speed: see below). Waiting for the
            // slower hand (the minimum) fired 1-2 frames later.
            const bool both = hands[0].have && hands[1].have;
            const float push = both ? 0.5f * (rp + lp) : 0.0f;
            const float push_ang = fmaxf(rp_ang, lp_ang);
            // A ground pound: both hands pushed down (y is up), the same way.
            float down[2] = {}, down_ang[2] = { 90.0f, 90.0f };
            for (int s = 0; s < 2; ++s)
                if (hands[s].have)
                {
                    const float* v = hands[s].vel;
                    const float n = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                    down[s] = -v[1];
                    down_ang[s] = n > 1e-3f ? acosf(fminf(fmaxf(down[s] / n, -1.0f), 1.0f)) * 57.29578f : 90.0f;
                }
            const float pound = both ? 0.5f * (down[0] + down[1]) : 0.0f;
            const float pound_ang = fmaxf(down_ang[0], down_ang[1]);
            // Melee timing log: each gesture's speed (0 right swat, 1 left
            // swat, 2 push) since it last rose past kOnset (the motion's
            // start), and after a trigger its peak and its end.
            const float kOnset = 0.5f;
            const float meas[4] = { r_in, l_in, push, pound };
            static double onset[4] = { -1.0, -1.0, -1.0, -1.0 };
            static struct { int k = -1; unsigned n = 0; double t = 0, peak_t = 0; float peak = 0; } follow;
            const double tms = (double)now.QuadPart * 1000.0 / (double)freq.QuadPart;
            for (int k = 0; k < 4; ++k)
                if (meas[k] <= kOnset)
                    onset[k] = -1.0;
                else if (onset[k] < 0.0)
                    onset[k] = tms;
            if (follow.k >= 0)
            {
                const float v = meas[follow.k];
                if (v > follow.peak)
                {
                    follow.peak = v;
                    follow.peak_t = tms;
                    // The swing's aim from where the hand is at its fastest.
                    if (follow.k <= 2)
                    {
                        float p[3];
                        bool ok = true;
                        if (follow.k == 2)
                        {
                            ok = tracked[0] && tracked[1];
                            for (int i = 0; i < 3 && ok; ++i)
                                p[i] = 0.5f * (hand[0].m[3][i] + hand[1].m[3][i]);
                        }
                        else
                        {
                            const int s = follow.k == 0 ? 1 : 0;
                            ok = tracked[s];
                            if (ok)
                                memcpy(p, hand[s].m[3], sizeof(p));
                        }
                        if (ok)
                            melee_aim_set(head, p, follow.n, false);
                    }
                }
                if (v <= kOnset || tms - follow.t > 800.0)
                {
                    log("body: melee #%u motion: peak %.2f m/s %+.0f ms from the trigger, %s %+.0f ms", follow.n,
                        follow.peak, follow.peak_t - follow.t, v <= kOnset ? "ended (under 0.5 m/s)" : "still moving at",
                        tms - follow.t);
                    follow.k = -1;
                }
            }
            // Earlier triggers (headset logs 2026-11-29: the speed climbs
            // from 0.5 m/s past the threshold in 3-7 frames): a speed already
            // past 60 % of its threshold counts when kAhead more seconds at
            // its current rise would pass it. kAhead is the frame those logs
            // had (Virtual Desktop, about 10 ms); it was one frame, which at
            // 30 fps (SteamVR over Steam Link, user log 2026-12-02) looked
            // 33 ms ahead and fired swats that peaked under swat_speed.
            const float kAhead = 0.010f;
            static float prev[4] = {};
            float ahead[4];
            for (int k = 0; k < 4; ++k)
            {
                ahead[k] = meas[k] + fmaxf(0.0f, meas[k] - prev[k]) * (kAhead / dt);
                prev[k] = meas[k];
            }
            // The early rule from 85 % of the threshold, not 60 %: from 60 %
            // it fired most swats under swat_speed (Virtual Desktop, 10 ms
            // frames, swat_speed 3.2, user log 2026-12-02: 9 of 12 early
            // swats triggered at 2.1-2.6 m/s, 5 of them never rose past
            // 3.0), so "Low" felt like the default. A swing still speeding
            // up past 85 % is nearly always one that crosses.
            const float kEarly = 0.85f;
            auto passes = [&](int k, float threshold) {
                return meas[k] > threshold || (meas[k] > kEarly * threshold && ahead[k] > threshold);
            };
            // A tracking jump (a controller's pose leaping in one frame: two
            // pushes at 17.7 m/s in those logs) is not a gesture: none counts
            // for 150 ms after an unsmoothed speed over kJump.
            const float kJump = 20.0f;
            static double jump_until = 0.0;
            for (int s = 0; s < 2; ++s)
                if (hands[s].raw > kJump)
                {
                    if (tms >= jump_until)
                        log("body: melee: %s controller jumped (%.1f m/s), no gesture for 150 ms",
                            s ? "right" : "left", hands[s].raw);
                    jump_until = tms + 150.0;
                }
            const ULONGLONG t = GetTickCount64();
            if (t < ready_at || tms < jump_until)
                return;
            // The shield: both hands swept apart, out to the sides, judged
            // as a push is (their average past push_speed, the slower past
            // half of it, within swat_cone of straight out). Not a melee
            // step; shield_frame holds it.
            const float spread = both ? 0.5f * (r_out + l_out) : 0.0f;
            if (c.shield_spread && both && spread > c.push_speed && fminf(r_out, l_out) > 0.5f * c.push_speed &&
                fmaxf(r_out_ang, l_out_ang) <= c.swat_cone)
            {
                const unsigned sn = ++g_melee_count;
                ready_at = t + (ULONGLONG)(c.swat_cooldown * 1000.0f);
                log("body: #%u hands swept apart %.2f m/s (left %.2f, right %.2f)", sn, spread, l_out, r_out);
                shield_gesture(sn, spread);
                return;
            }
            char step = 0;
            float speed = 0.0f;
            const char* what = "";
            int buzz = 1;
            if (c.push_melee && both && passes(2, c.push_speed) && fminf(rp, lp) > 0.5f * c.push_speed &&
                push_ang <= c.swat_cone)
            {
                step = 'c';
                speed = push;
                what = "push";
                buzz = 2;
            }
            else if (c.swat_melee && hands[1].have && passes(0, c.swat_speed) && r_ang <= c.swat_cone &&
                     r_palm <= c.swat_palm_cone)
            {
                step = 'a';
                speed = r_in;
                what = "right swat";
            }
            else if (c.swat_left && hands[0].have && passes(1, c.swat_speed) && l_ang <= c.swat_cone &&
                     l_palm <= c.swat_palm_cone)
            {
                step = 'b';
                speed = l_in;
                what = "left swat";
                buzz = 0;
            }
            else if ((c.pound_melee || c.levitate_push) && both && passes(3, c.push_speed) &&
                     fminf(down[0], down[1]) > 0.5f * c.push_speed && pound_ang <= c.swat_cone)
            {
                step = 'd';
                speed = pound;
                what = "push down (ground pound)";
                buzz = 2;
            }
            if (!step)
            {
                // A swat the palm turned away (at most one line per 0.5 s, 40 in all).
                static ULONGLONG told = 0;
                static unsigned lines = 0;
                const bool r_swat = c.swat_melee && hands[1].have && meas[0] > c.swat_speed && r_ang <= c.swat_cone;
                const bool l_swat = c.swat_left && hands[0].have && meas[1] > c.swat_speed && l_ang <= c.swat_cone;
                if (lines < 40 && (r_swat || l_swat) && t - told > 500)
                {
                    told = t;
                    ++lines;
                    log("body: melee: %s swat %.2f m/s not taken: palm %.0f deg from inward (swat_palm_cone %.0f)%s",
                        r_swat ? "right" : "left", r_swat ? r_in : l_in, r_swat ? r_palm : l_palm, c.swat_palm_cone,
                        lines == 40 ? " (further ones not logged)" : "");
                }
                return;
            }
            const unsigned n = ++g_melee_count;
            ready_at = t + (ULONGLONG)(c.swat_cooldown * 1000.0f);
            // The motion's peak is logged for every gesture (the "motion:"
            // line), Levitation's push down too: the speeds the presets are
            // set from (overlay.cpp, Sensitivity).
            follow.k = step - 'a';
            follow.n = n;
            follow.t = tms;
            follow.peak = speed;
            follow.peak_t = tms;
            // The push down on the ground: Levitation (lev_gesture); in the
            // air, the ground pound below.
            if (step == 'd' && lev_gesture(n, speed))
                return;
            if (step == 'd' && !c.pound_melee)
                return;
            if (step <= 'c')
            {
                float p[3];
                for (int i = 0; i < 3; ++i)
                    p[i] = 0.5f * (hand[0].m[3][i] + hand[1].m[3][i]);
                melee_aim_set(head, step == 'c' ? p : nullptr, n, true);
            }
            const bool forced = melee_press(step, n);
            if (step == 'd' && !forced)
            {
                log("body: melee #%u push down %.2f m/s: not pressed (needs Astralathe's Lua hook)", n, speed);
                return;
            }
            const int k = step - 'a';
            char hands_text[48] = "";
            if (step >= 'c')
                snprintf(hands_text, sizeof(hands_text), " (left %.2f, right %.2f)", step == 'c' ? lp : down[0],
                         step == 'c' ? rp : down[1]);
            else
                snprintf(hands_text, sizeof(hands_text), " (palm %.0f deg from inward)", step == 'a' ? r_palm : l_palm);
            const bool early = speed <= (step >= 'c' ? c.push_speed : c.swat_speed);
            log("body: melee #%u %s %.2f m/s%s%s -> X (melee%s%c); motion began %.0f ms before, frame %.1f ms", n,
                what, speed, early ? " (early: still rising)" : "", hands_text, forced ? ", step " : "",
                forced ? step : ' ', onset[k] >= 0.0 ? tms - onset[k] : 0.0, dt * 1000.0f);
            if (vr_ready())
            {
                if (buzz != 0)
                    xr_input_haptic(1, 0.05f, 0.0f, 0.5f);
                if (buzz != 1)
                    xr_input_haptic(0, 0.05f, 0.0f, 0.5f);
            }
        }

        // Raz's action state ("Stand", "Jump", "Psi Float", ...): what the
        // scripts' getActionState() returns. ELookTrigger::GetActionState
        // 0x440AC0 (thiscall, index -1 = the current one; reads + 0xAC and
        // + 0xB0) on the player entity *(game + 0x818C). Copied into `buf`;
        // false if there is none or it is not plain text.
        bool raz_action_state_seh(char* buf, size_t size)
        {
            buf[0] = 0;
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const uintptr_t raz = game ? *reinterpret_cast<const uintptr_t*>(game + 0x818C) : 0;
                if (!raz)
                    return false;
                typedef const char*(__thiscall * GetActionState)(uintptr_t, int);
                const char* s = reinterpret_cast<GetActionState>(0x440AC0)(raz, -1);
                if (!s)
                    return false;
                size_t i = 0;
                for (; i + 1 < size && s[i]; ++i)
                {
                    if (s[i] < 0x20 || s[i] > 0x7E)
                    {
                        buf[0] = 0;
                        return false;
                    }
                    buf[i] = s[i];
                }
                buf[i] = 0;
                return i > 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                buf[0] = 0;
                return false;
            }
        }

        // In the air: the states the scripts treat as airborne ("Jump",
        // "Fall", "Air Melee", ...) and the float itself ("Psi Float").
        bool in_air_state(const char* s)
        {
            return strstr(s, "Jump") || strstr(s, "Fall") || strstr(s, "Air") || strstr(s, "Float");
        }

        // The raised-hand float ([body] raise_float): the right hand above the
        // head (kUp metres over the headset to start, kDown to keep) holds the
        // left trigger, the game's LockOn/Float action (the profile's default
        // binding, Joy5), while Raz is in the air. On the ground the trigger
        // is lock-on, so it is never held there.
        void float_frame()
        {
            static bool raised = false, holding = false, told_ground = false;
            const float kUp = 0.10f, kDown = 0.03f;
            const Config& c = config();
            Mat4 hand, head;
            const bool tracked = c.raise_float && gestures_allowed() && vr_head_in_room_metres(&head) &&
                                 vr_hand_in_room_metres(1, &hand);
            const float above = tracked ? hand.m[3][1] - head.m[3][1] : -1.0f;
            raised = tracked && above > (raised ? kDown : kUp);
            char state[48] = "";
            const bool air = raised && raz_action_state_seh(state, sizeof(state)) && in_air_state(state);
            if (air != holding)
            {
                holding = air;
                if (air)
                {
                    log("body: float: right hand up %.2f m, Raz \"%s\" -> holding the left trigger", above, state);
                    if (vr_ready())
                        xr_input_haptic(1, 0.03f, 0.0f, 0.3f);      // a tiny buzz: floating
                }
                else
                    log("body: float: let go (%s)", raised ? "Raz not in the air" : "hand lowered");
            }
            if (raised && !air && !holding)
            {
                if (!told_ground)
                    log("body: float: right hand up, but Raz is \"%s\" (not in the air): nothing held",
                        state[0] ? state : "?");
                told_ground = true;
            }
            else if (!raised)
                told_ground = false;
            vr_pad_hold_left_trigger(holding);
        }

        // --- Tap the headset: Y (left), clairvoyance (right, held) -----------
        // The tap itself cannot be felt, so its position stands in: a
        // controller's grip (the palm) coming quickly toward the headset and
        // ending within tap_distance of it, at about head height (within kLevel
        // up or down: a hand above the head is the raised-hand float). The
        // left hand presses Y for 0.12 s ([body] tap_interact); the right hand
        // kept there tap_hold_seconds toggles clairvoyance ([body]
        // tap_clairvoyance; taken away sooner, nothing). One hand, one action,
        // since 2026-11-30 (both doing both overlapped). Each buzzes that hand.
        // The hand must go back past tap_distance + kRearm before it taps
        // again; 0.6 s cooldown. Any view, not while the settings panel is open.
        void clairvoyance_toggle(int hand);
        bool clairvoyance_active_seh();
        bool raz_locked_on_seh();

        void tap_frame()
        {
            static bool armed[2] = { true, true };
            static ULONGLONG held_since[2] = {};     // a waiting tap (locked on)
            static float last_d[2] = { -1.0f, -1.0f }, closing[2] = {};
            static ULONGLONG ready_at = 0;
            const Config& c = config();
            // The poses' own time step (pose_step), not the frame's.
            static double pose_t = 0.0;
            const float dt = pose_step(&pose_t);
            if (dt == 0.0f)
                return;             // the same poses as last time: nothing moved
            Mat4 head;
            if (!(c.tap_interact || c.tap_clairvoyance) || !vr_ready() || overlay_open() || !vr_head_in_room_metres(&head) ||
                !(dt > 0.0f && dt < 0.1f))
            {
                last_d[0] = last_d[1] = -1.0f;
                held_since[0] = held_since[1] = 0;
                return;
            }
            const float kLevel = 0.12f, kRearm = 0.08f, kClosing = 0.4f;
            const ULONGLONG t = GetTickCount64();
            for (int s = 0; s < 2; ++s)
            {
                Mat4 hand;
                if (!vr_hand_in_room_metres(s, &hand))
                {
                    last_d[s] = -1.0f;
                    held_since[s] = 0;
                    continue;
                }
                float v[3];
                for (int k = 0; k < 3; ++k)
                    v[k] = hand.m[3][k] - head.m[3][k];
                const float d = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                // How fast the hand closes in (m/s), lightly smoothed.
                if (last_d[s] >= 0.0f)
                    closing[s] += ((last_d[s] - d) / dt - closing[s]) * 0.5f;
                else
                    closing[s] = 0.0f;
                last_d[s] = d;
                if (held_since[s])
                {
                    if (d > c.tap_distance + kRearm)
                    {
                        if (held_since[s] != 1)
                            log("body: tap: right hand taken away after %.1f s, short of the %.1f s hold: nothing",
                                (t - held_since[s]) / 1000.0, c.tap_hold_seconds);
                        held_since[s] = 0;
                    }
                    else if (held_since[s] != 1 && t - held_since[s] >= (ULONGLONG)(c.tap_hold_seconds * 1000.0f))
                    {
                        held_since[s] = 1;          // done: no Y when the hand goes
                        clairvoyance_toggle(s);
                    }
                }
                if (d > c.tap_distance + kRearm)
                    armed[s] = true;
                if (!armed[s] || d > c.tap_distance || fabsf(v[1]) > kLevel || !(s ? c.tap_clairvoyance : c.tap_interact))
                    continue;
                armed[s] = false;
                if (closing[s] < kClosing || t < ready_at)
                    continue;           // drifted in slowly (resting near the face), or too soon
                ready_at = t + 600;
                xr_input_haptic(s, 0.04f, 0.0f, 0.4f);
                if (s == 1)
                {
                    held_since[s] = t;
                    log("body: tap: right hand at the headset (%.2f m, %+.2f m up, closing %.1f m/s): clairvoyance "
                        "if held %.1f s (%s)",
                        d, v[1], closing[s], c.tap_hold_seconds,
                        clairvoyance_active_seh() ? "on now: ends it" : raz_locked_on_seh() ? "has a target" : "no target");
                    continue;
                }
                vr_pad_press_buttons(XINPUT_GAMEPAD_Y, 120);
                log("body: tap: left hand at the headset (%.2f m, %+.2f m up, closing %.1f m/s) -> Y", d, v[1],
                    closing[s]);
            }
        }

        // --- Clairvoyance without a button (a held headset tap) -------------
        // Clairvoyance is power 4 (the power name table 0x77F1E0). A slot
        // press does not start it at once: FUN_004E8580 -> FUN_004C4B10(slot,
        // code) only checks it (FUN_004C23E0: a held item or the lock-on
        // target with an onClairvoyance script function or a live
        // "ClairvoyanceTarget") and records it in the bubble handler B =
        // *(game + 0x823C) at + 0x278; then FUN_004E80E0(0, 1) (thiscall on
        // the current handler *(game + 0x8238)) enters control handler 1 (the
        // bubble), whose update (FUN_004BF850) starts the recorded power on
        // the next frame (FUN_004C2520, if DAT_0077F240[4] says it is
        // learned). The same here, without a slot. Active: game + 0x8463 (a
        // target's camera) or + 0x8464 (a scripted cloud). It is ended by
        // Lua InterruptPowers(1) here (not verified), or by the game's own
        // cancel. docs/findings.md 2026-11-30.
        ULONGLONG g_cv_watch_until = 0;

        bool clairvoyance_active_seh()
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                return game && (*reinterpret_cast<const unsigned char*>(game + 0x8463) ||
                                *reinterpret_cast<const unsigned char*>(game + 0x8464));
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // Raz has a target: entity + 0x80, what the game's own power checks
        // read (FUN_004C4B10, FUN_004C23E0, FUN_004C1B10). Not the hard
        // lock-on flag (+ 0x184): requiring it refused every headset try
        // (2026-11-30 logs, no lock-on held), and the game does not need it.
        bool raz_locked_on_seh()
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const uintptr_t raz = game ? *reinterpret_cast<const uintptr_t*>(game + 0x818C) : 0;
                return raz && *reinterpret_cast<const uintptr_t*>(raz + 0x80);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // 0 = started (the game starts it next frame), else why not.
        const char* clairvoyance_start_seh()
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                if (!game)
                    return "no game";
                char* b = *reinterpret_cast<char* const*>(game + 0x823C);
                char* h = *reinterpret_cast<char* const*>(game + 0x8238);
                if (!b || !h)
                    return "no control handlers";
                if (!*reinterpret_cast<const unsigned char*>(0x77F240 + 4))
                    return "not learned";
                const int state = *reinterpret_cast<const int*>(b + 0x240);
                if (state != 0 && state != 3)
                    return "the power wheel is busy";
                if (!reinterpret_cast<char(__fastcall*)(char*, void*)>(0x4C23E0)(b, nullptr))
                    return "the target has no clairvoyance";
                *reinterpret_cast<int*>(b + 0x278) = 4;
                *reinterpret_cast<unsigned char*>(b + 0x276) = 0;
                typedef char(__fastcall * PFN_Enter)(char*, void*, int, int);
                if (!reinterpret_cast<PFN_Enter>(0x4E80E0)(h, nullptr, 0, 1))
                {
                    *reinterpret_cast<int*>(b + 0x278) = -1;
                    return "the game refused the power now";
                }
                return nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return "exception";
            }
        }

        // The held tap: clairvoyance on (locked on, Raz standing as usual)
        // or off (already in it).
        void clairvoyance_toggle(int hand)
        {
            if (!game_is_supported_build())
                return;
            if (clairvoyance_active_seh())
            {
                lua_do_string_seh("InterruptPowers(1)");
                log("clairvoyance: held tap (%s hand) -> off (InterruptPowers)", hand ? "right" : "left");
                g_cv_watch_until = GetTickCount64() + 1000;
            }
            else
            {
                const int id = control_handler_id_seh();
                const char* why = id != 0 ? "Raz is busy (not his normal controls)"
                                  : !raz_locked_on_seh() ? "no target (look at one, or lock on)"
                                                         : clairvoyance_start_seh();
                if (why)
                {
                    log("clairvoyance: held tap (%s hand), not started: %s (control handler %d)", hand ? "right" : "left",
                        why, id);
                    return;
                }
                log("clairvoyance: held tap (%s hand) -> started like a power button press", hand ? "right" : "left");
                g_cv_watch_until = GetTickCount64() + 1000;
            }
            if (vr_ready())
                xr_input_haptic(hand, 0.03f, 0.0f, 0.3f);
        }

        // One line a second after a start or stop: what the game made of it.
        void clairvoyance_frame()
        {
            if (g_cv_watch_until && GetTickCount64() >= g_cv_watch_until)
            {
                g_cv_watch_until = 0;
                log("clairvoyance: a second later: control handler %d, active %d", control_handler_id_seh(),
                    clairvoyance_active_seh() ? 1 : 0);
            }
        }

        // Gestures act in every camera view since 2026-11-30 (Raz does the
        // move either way), but only in gameplay in VR: not the start menu,
        // the theatre (cutscenes, videos) or with the settings panel open.
        bool hands_allowed()
        {
            return vr_ready() && !overlay_open() && !game_theatre_showing() && !in_start_menu() &&
                   !game_paused_popup();
        }

        // ... and not while god mode's pick-up holds Raz or just let him go
        // (hands_allowed alone: Raz's gloves at the controllers, which
        // vanished while he was held, user 2026-12-08).
        bool gestures_allowed()
        {
            return hands_allowed() && !g_pick_held && GetTickCount64() >= g_pick_gestures_at;
        }

        // --- Firestarting without a button: the left arm held out ----------
        // Firestarting is power 3, a hold (docs/findings.md 2026-11-30). A
        // slot press records it (B + 0x278 = 3, B + 0x280 = the slot's input
        // code to watch) and FUN_004E80E0(0, 1) enters the bubble handler,
        // whose update starts it (FUN_004C1B10: B + 0x240 = 4, charging, on
        // the lock-on target). While charging, case 4 (0x4C114F) reads the
        // held byte input + 0x10 + *(B + 0x280), input = game + 0x8294: above
        // 0x20 it goes on ("FireBurn" each frame; the ignition itself is the
        // scripts'), else it stops (B + 0x240 = 3). The binding code
        // (FUN_004055D0) never writes code 10, so the mod watches code 10 and
        // holds its byte, game + 0x82AE, at 0xFF while the arm is out.
        bool g_fire_holding = false;
        ULONGLONG g_fire_since = 0;

        void fire_hold_byte_seh(bool held)
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                if (game)
                    *reinterpret_cast<unsigned char*>(game + 0x82AE) = held ? 0xFF : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
        }

        int fire_state_seh()
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const char* b = game ? *reinterpret_cast<char* const*>(game + 0x823C) : nullptr;
                return b ? *reinterpret_cast<const int*>(b + 0x240) : -1;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -1;
            }
        }

        // 0 = started (charging from the next frame), else why not.
        const char* fire_start_seh()
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                if (!game)
                    return "no game";
                char* b = *reinterpret_cast<char* const*>(game + 0x823C);
                char* h = *reinterpret_cast<char* const*>(game + 0x8238);
                if (!b || !h)
                    return "no control handlers";
                if (!*reinterpret_cast<const unsigned char*>(0x77F240 + 3))
                    return "not learned";
                if (*reinterpret_cast<const unsigned char*>(0x787920 + 3))
                    return "turned off here";
                const int state = *reinterpret_cast<const int*>(b + 0x240);
                if (state != 0 && state != 3)
                    return "the power wheel is busy";
                // The cooldown (FUN_004C1F30, thiscall, ret 0x14): al = 0 while cooling down.
                typedef char(__fastcall * PFN_Cool)(char*, void*, int, const char*, const char*, const char*, int);
                if (!reinterpret_cast<PFN_Cool>(0x4C1F30)(b, nullptr, 3, nullptr, "FirestartingCoolDown",
                                                         "lastFirestartingActivation", 0))
                    return "cooling down";
                *reinterpret_cast<int*>(b + 0x278) = 3;
                *reinterpret_cast<unsigned char*>(b + 0x276) = 0;
                *reinterpret_cast<int*>(b + 0x280) = 10;
                *reinterpret_cast<unsigned char*>(game + 0x82AE) = 0xFF;
                typedef char(__fastcall * PFN_Enter)(char*, void*, int, int);
                if (!reinterpret_cast<PFN_Enter>(0x4E80E0)(h, nullptr, 0, 1))
                {
                    *reinterpret_cast<int*>(b + 0x278) = -1;
                    *reinterpret_cast<unsigned char*>(game + 0x82AE) = 0;
                    return "the game refused the power now";
                }
                return nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return "exception";
            }
        }

        // --- How the fire feels: a rumble that grows with the heat, a big buzz
        // when it catches. The heat is the scripts' (common.lpf, the target's
        // onFireBurn): target.heat grows each burning frame by GetFrameSecs x
        // rankPowerManager.PKHeatRate; at target.firestartResistance
        // onFirestartingTargetReady either ignites it (bOnFire, fire FX) or
        // detonates it (fsExplode); the FirestartingHelper's thermometer
        // shows the same ratio. Each frame of the hold the mod has Lua put
        // heat / resistance (+ 1, so 0 = unknown) in PSYVR_HEAT and bOnFire in
        // PSYVR_LIT, and reads them back (lua_getglobal 0x6AF8C0,
        // lua_tonumber 0x6AF380: a float, lua_settop 0x6AEF40).
        const char* const kFireHeatLua =
            "local p = Global and Global.player "
            "local t = p and p.firestartingTarget "
            "PSYVR_HEAT = 0 PSYVR_LIT = 0 "
            "if type(t) == \"table\" then "
            "local r = t.firestartResistance "
            "if t.bOnFire then PSYVR_LIT = 1 end "
            "if type(r) == \"number\" and r > 0 then PSYVR_HEAT = 1 + (tonumber(t.heat) or 0) / r end "
            "end";

        // A Lua global as a number (0 for nil or not a number).
        bool lua_get_number_seh(const char* name, float* out)
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                void* L = game ? *reinterpret_cast<void* const*>(game + 0x9A3C) : nullptr;
                if (!L)
                    return false;
                reinterpret_cast<void(__cdecl*)(void*, const char*)>(0x6AF8C0)(L, name);   // lua_getglobal
                *out = reinterpret_cast<float(__cdecl*)(void*, int)>(0x6AF380)(L, -1);    // lua_tonumber
                reinterpret_cast<void(__cdecl*)(void*, int)>(0x6AEF40)(L, -2);            // lua_settop: pop
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        struct FireFeel
        {
            bool known = false;     // the target's heat could be read
            float progress = 0.0f;  // heat / resistance, the highest this hold
            bool caught = false;    // the big buzz was given
            ULONGLONG last_log = 0;
        };
        FireFeel g_fire_feel;

        // Vibration at `amplitude` (0..1) times [controls] rumble, capped at 1.
        void fire_haptic(int hand, float seconds, float frequency, float amplitude)
        {
            float a = amplitude * config().controls.rumble;
            if (a > 1.0f)
                a = 1.0f;
            if (a > 0.0f && vr_ready())
                xr_input_haptic(hand, seconds, frequency, a);
        }

        void fire_catch_buzz(const char* why)
        {
            if (g_fire_feel.caught)
                return;
            g_fire_feel.caught = true;
            fire_haptic(0, 0.4f, 0.0f, 1.0f);
            fire_haptic(1, 0.3f, 0.0f, 0.6f);
            log("fire: %s (heat %.0f%%): big buzz", why, 100.0f * g_fire_feel.progress);
        }

        // Each frame of the hold (frame boundary: Lua may run).
        void fire_feel_frame(ULONGLONG t, ULONGLONG since)
        {
            if (g_fire_feel.caught)
                return;
            float heat = 0.0f, lit = 0.0f;
            const bool read = lua_do_string_seh(kFireHeatLua) && lua_get_number_seh("PSYVR_HEAT", &heat) &&
                              lua_get_number_seh("PSYVR_LIT", &lit);
            if (read && heat > 0.0f)
            {
                g_fire_feel.known = true;
                if (heat - 1.0f > g_fire_feel.progress)
                    g_fire_feel.progress = heat - 1.0f;
            }
            if (read && (lit > 0.5f || (g_fire_feel.known && g_fire_feel.progress >= 1.0f)))
            {
                fire_catch_buzz(lit > 0.5f ? "it caught fire" : "fully heated");
                return;
            }
            // The low rumble: faint at first, stronger as it heats. With no
            // heat to read (a target the scripts do not heat), it builds
            // over 3 s and stays there.
            float k = g_fire_feel.known ? g_fire_feel.progress : (float)(t - since) / 3000.0f;
            if (k > 1.0f)
                k = 1.0f;
            if (k < 0.0f)
                k = 0.0f;
            fire_haptic(0, 0.06f, 60.0f, 0.08f + 0.42f * k * k);
            if (t - g_fire_feel.last_log > 500)
            {
                g_fire_feel.last_log = t;
                log("fire: heating, %s %.0f%%", g_fire_feel.known ? "heat" : "no heat to read, time", 100.0f * k);
            }
        }

        // The left hand held out ([body] fire_outstretch): more than fire_reach
        // from the head (level), within 60 degrees of straight ahead, from
        // 0.55 m below to 0.25 m above head height, nearly still (under
        // 1.2 m/s), with the right hand not held out in front (the end of a push),
        // for kSettle before it counts. It starts Firestarting on the lock-on
        // target and holds it until the arm comes back (reach under fire_reach
        // - 0.08 m) or the game ends it (ignited, target lost). After a start
        // or a refusal the arm must come back before it tries again.
        void fire_frame()
        {
            static bool armed = true;
            static ULONGLONG out_since = 0;
            static float last_p[3] = {};
            static bool have_last = false;
            static float last_speed = 0.0f;
            const Config& c = config();
            // The poses' own time step (pose_step), not the frame's. On the
            // same poses again (0) the speed stays; the rest still runs, as
            // the hold is written every frame.
            static double pose_t = 0.0;
            const float dt = pose_step(&pose_t);
            const ULONGLONG t = GetTickCount64();
            auto release = [&](const char* why) {
                // Only while holding: the shield (shield_frame) holds the same byte.
                if (g_fire_holding)
                    fire_hold_byte_seh(false);
                if (g_fire_holding)
                    log("fire: let go (%s), %.1f s, power state %d, heat %s %.0f%%", why, (t - g_fire_since) / 1000.0,
                        fire_state_seh(), g_fire_feel.known ? "read" : "not read", 100.0f * g_fire_feel.progress);
                g_fire_holding = false;
            };
            Mat4 head, hand, other;
            if (!c.fire_outstretch || !gestures_allowed() || !vr_head_in_room_metres(&head) ||
                !vr_hand_in_room_metres(0, &hand) || dt < 0.0f)
            {
                release("no hands or turned off");
                have_last = false;
                out_since = 0;
                return;
            }
            float fx = head.m[2][0], fz = head.m[2][2];
            const float fl = sqrtf(fx * fx + fz * fz);
            if (fl < 1e-4f)
                return;
            fx /= fl;
            fz /= fl;
            const float* p = hand.m[3];
            const float dx = p[0] - head.m[3][0], dy = p[1] - head.m[3][1], dz = p[2] - head.m[3][2];
            const float reach = sqrtf(dx * dx + dz * dz);
            const float ahead = dx * fx + dz * fz;
            float speed = 0.0f;
            if (dt == 0.0f)
                speed = have_last ? last_speed : 0.0f;
            else
            {
                if (have_last)
                    speed = sqrtf((p[0] - last_p[0]) * (p[0] - last_p[0]) + (p[1] - last_p[1]) * (p[1] - last_p[1]) +
                                  (p[2] - last_p[2]) * (p[2] - last_p[2])) / dt;
                memcpy(last_p, p, sizeof(last_p));
            }
            last_speed = speed;
            if (dt > 0.0f)
                have_last = true;
            bool right_out = false;
            if (vr_hand_in_room_metres(1, &other))
            {
                const float ox = other.m[3][0] - head.m[3][0], oz = other.m[3][2] - head.m[3][2];
                // Out in front too (a push's end), not just away from the head.
                const float oreach = sqrtf(ox * ox + oz * oz);
                right_out = oreach > c.fire_reach - 0.05f && ox * fx + oz * fz > 0.7f * oreach;
            }
            if (g_fire_holding)
            {
                const int st = fire_state_seh();
                if (reach < c.fire_reach - 0.08f)
                    release("arm back");
                else if (t - g_fire_since > 1000 && st != 4)
                {
                    // Ended by the game: the last read before an explosion
                    // may come just short of full, so nearly full counts.
                    if (!g_fire_feel.known || g_fire_feel.progress >= 0.9f)
                        fire_catch_buzz(g_fire_feel.known ? "the game ended the burn, nearly fully heated"
                                                          : "the game ended the burn (no heat read)");
                    release("the game ended it: ignited, or the target was lost");
                }
                else
                {
                    fire_hold_byte_seh(true);
                    fire_feel_frame(t, g_fire_since);
                }
                return;
            }
            if (reach < c.fire_reach - 0.08f)
                armed = true;
            const bool far_enough = reach > c.fire_reach, in_front = ahead > 0.5f * reach,
                       height = dy > -0.55f && dy < 0.25f, still = speed < 1.2f;
            const bool out = far_enough && in_front && height && still && !right_out;
            // Why not, while the left hand is mostly out (at most once a second,
            // 40 lines in all).
            static ULONGLONG told = 0;
            static unsigned lines = 0;
            if (lines < 40 && !out && armed && reach > 0.8f * c.fire_reach && t - told > 1000)
            {
                told = t;
                ++lines;
                log("fire: left hand %.2f m out (fire_reach %.2f), %+.2f m up, %.0f%% ahead, %.1f m/s: not yet:%s%s%s%s%s%s",
                    reach, c.fire_reach, dy, reach > 0.0f ? 100.0f * ahead / reach : 0.0f, speed,
                    far_enough ? "" : " not far enough", in_front ? "" : " not in front",
                    height ? "" : " not at shoulder height", still ? "" : " moving", right_out ? " right hand out too" : "",
                    lines == 40 ? " (further ones not logged)" : "");
            }
            if (!out || !armed)
            {
                out_since = 0;
                return;
            }
            const ULONGLONG kSettle = 400;
            if (!out_since)
                out_since = t;
            if (t - out_since < kSettle)
                return;
            armed = false;
            out_since = 0;
            const int id = control_handler_id_seh();
            const char* why = id != 0 ? "Raz is busy (not his normal controls)"
                              : !raz_locked_on_seh() ? "no target (look at one, or lock on)"
                                                     : fire_start_seh();
            if (why)
            {
                log("fire: left arm out (%.2f m, %+.2f m up), not started: %s (pull it back to try again)", reach, dy,
                    why);
                return;
            }
            g_fire_holding = true;
            g_fire_since = t;
            g_fire_feel = FireFeel{};
            log("fire: left arm out (%.2f m, %+.2f m up) -> Firestarting, holding while the arm stays out", reach, dy);
            if (vr_ready())
                xr_input_haptic(0, 0.03f, 0.0f, 0.3f);
        }

        // --- The Psi Shield without a button: the hands swept apart ----------
        // Shield is power 6, a hold like Firestarting (docs/findings.md
        // 2026-11-30). The slot press (FUN_004C4B10, case 6) asks
        // FUN_004C1F30(6, "PsiShieldDuration", "PsiShieldDuration",
        // "lastShieldActivation", &left) and refuses when `left` is at most
        // *(float*)0x7021D8 (used up); no target. The bubble handler's update
        // then starts it with FUN_004C2130 (B + 0x27C = 6, B + 0x240 = 4,
        // "ShieldActivate", Shield_Loop.jan). In state 4 the same held-byte
        // read as fire keeps it up: FUN_004C2300 is true while the time since
        // lastShieldActivation is under PsiShieldDuration; at the end or on
        // release FUN_004C2380 sends "ShieldDeactivate". So the mod starts
        // it as fire does (input code 10, byte game + 0x82AE) and holds the
        // byte while the hands stay apart.
        bool g_shield_holding = false;
        ULONGLONG g_shield_since = 0;
        // The hands closer than this (m, level) drop it.
        const float kShieldDropWidth = 0.55f;
        // The sweep is seen early in its motion (the hands still close), so
        // the width counts only after this long.
        const ULONGLONG kShieldGraceMs = 600;

        const char* shield_start_seh()
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                if (!game)
                    return "no game";
                char* b = *reinterpret_cast<char* const*>(game + 0x823C);
                char* h = *reinterpret_cast<char* const*>(game + 0x8238);
                if (!b || !h)
                    return "no control handlers";
                if (!*reinterpret_cast<const unsigned char*>(0x77F240 + 6))
                    return "not learned";
                if (*reinterpret_cast<const unsigned char*>(0x787920 + 6))
                    return "turned off here";
                const int state = *reinterpret_cast<const int*>(b + 0x240);
                if (state != 0 && state != 3)
                    return "the power wheel is busy";
                // How much shield is left (FUN_004C1F30, thiscall, ret 0x14).
                typedef char(__fastcall * PFN_Left)(char*, void*, int, const char*, const char*, const char*, float*);
                float left = 1.0f;
                reinterpret_cast<PFN_Left>(0x4C1F30)(b, nullptr, 6, "PsiShieldDuration", "PsiShieldDuration",
                                                     "lastShieldActivation", &left);
                if (left <= *reinterpret_cast<const float*>(0x7021D8))
                    return "used up (recharging)";
                *reinterpret_cast<int*>(b + 0x278) = 6;
                *reinterpret_cast<unsigned char*>(b + 0x276) = 0;
                *reinterpret_cast<int*>(b + 0x280) = 10;
                *reinterpret_cast<unsigned char*>(game + 0x82AE) = 0xFF;
                typedef char(__fastcall * PFN_Enter)(char*, void*, int, int);
                if (!reinterpret_cast<PFN_Enter>(0x4E80E0)(h, nullptr, 0, 1))
                {
                    *reinterpret_cast<int*>(b + 0x278) = -1;
                    *reinterpret_cast<unsigned char*>(game + 0x82AE) = 0;
                    return "the game refused the power now";
                }
                return nullptr;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return "exception";
            }
        }

        // The hands' level distance apart, or -1 without both.
        float shield_hands_apart()
        {
            Mat4 l, r;
            if (!vr_hand_in_room_metres(0, &l) || !vr_hand_in_room_metres(1, &r))
                return -1.0f;
            const float dx = l.m[3][0] - r.m[3][0], dz = l.m[3][2] - r.m[3][2];
            return sqrtf(dx * dx + dz * dz);
        }

        bool shield_gesture(unsigned n, float speed)
        {
            if (!config().shield_spread || g_shield_holding || g_fire_holding)
                return false;
            const int id = control_handler_id_seh();
            const char* why = id != 0 ? "Raz is busy (not his normal controls)" : shield_start_seh();
            if (why)
            {
                log("shield: #%u sweep %.2f m/s, not raised: %s", n, speed, why);
                return false;
            }
            g_shield_holding = true;
            g_shield_since = GetTickCount64();
            log("shield: #%u sweep %.2f m/s -> Psi Shield, held while the hands stay apart (%.2f m)", n, speed,
                shield_hands_apart());
            if (vr_ready())
            {
                xr_input_haptic(0, 0.06f, 0.0f, 0.5f);
                xr_input_haptic(1, 0.06f, 0.0f, 0.5f);
            }
            return true;
        }

        void shield_frame()
        {
            if (!g_shield_holding)
                return;
            const ULONGLONG t = GetTickCount64();
            const float apart = shield_hands_apart();
            const int st = fire_state_seh();
            const char* why = nullptr;
            if (!config().shield_spread || !gestures_allowed())
                why = "turned off, or not gameplay";
            else if (apart < 0.0f)
                why = "a hand not tracked";
            else if (apart < kShieldDropWidth && t - g_shield_since > kShieldGraceMs)
                why = "hands together";
            else if (t - g_shield_since > 500 && st != 4)
                why = "the game ended it: the shield ran out";
            if (!why)
            {
                fire_hold_byte_seh(true);
                return;
            }
            fire_hold_byte_seh(false);
            g_shield_holding = false;
            log("shield: dropped (%s), %.1f s, power state %d", why, (t - g_shield_since) / 1000.0, st);
            if (vr_ready())
            {
                xr_input_haptic(0, 0.03f, 0.0f, 0.3f);
                xr_input_haptic(1, 0.03f, 0.0f, 0.3f);
            }
        }

        // --- Levitation without a button ([body] levitate_push) -------------
        // A slot press of Levitation (power 0: FUN_004C4B10 -> FUN_004C2C00(-1))
        // switches Raz to control handler 3 (ELevitationControlHandler,
        // vtable 0x707564, id 3 at vtable +0x1C). The ball then stays until
        // something ends it; no button has to be held (simulator: 10 s on it
        // with nothing pressed, mounted or not). Its update (0x4B9650) asks
        // FUN_004BBED0 (thiscall, (input) -> al) each frame whether
        // Levitation's button was pressed: a slot's flag in the input state
        // (+0x1E / +0x21 / +0x23) with that slot holding power 0 (the bubble
        // handler's +0x2E4 / +0x358 / +0x3CC). Pressed while riding, Raz gets
        // off (FUN_004BC180: Fall, then Land).
        // Here: Lua ActivateLevitation() (0x58B8B0 -> FUN_004C2C00(-1), no
        // slot) starts it, and to get off the hooked check answers "pressed"
        // (g_lev_pulse) until handler 3 has ended; if it has not within
        // 0.5 s, Lua InterruptPowers(1) ends it. The slots are never read or
        // changed, so whichever powers are mounted (or remapped) does not matter.
        typedef char(__fastcall* PFN_LevPressed)(void* self, void* edx, void* input);
        PFN_LevPressed g_lev_check = nullptr;
        volatile LONG g_lev_pulse = 0;      // the mod presses Levitation's button (to get off)
        ULONGLONG g_lev_pulse_at = 0;
        bool g_lev_active = false;          // a ball the mod started, watched for the hands
        bool g_lev_seen = false;            // handler 3 seen since it started
        ULONGLONG g_lev_since = 0;

        char __fastcall lev_pressed_detour(void* self, void* edx, void* input)
        {
            if (g_lev_pulse)
                return 1;
            return g_lev_check(self, edx, input);
        }

        void lev_install()
        {
            // push ebp; mov ebp, esp; sub esp, 0x14
            static const unsigned char kBytes[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x14 };
            if (!g_lev_check)
                hook_install(reinterpret_cast<void*>(0x4BBED0), reinterpret_cast<void*>(&lev_pressed_detour),
                             reinterpret_cast<void**>(&g_lev_check), kBytes, sizeof(kBytes),
                             "levitation button check (levitation without a button)", true);
        }

        // The current control handler's id (game + 0x8238, its id from vtable
        // +0x1C, as FUN_00502250 compares them); -1 = none.
        int control_handler_id_seh()
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                void* h = game ? *reinterpret_cast<void* const*>(game + 0x8238) : nullptr;
                if (!h)
                    return -1;
                void* const* vt = *reinterpret_cast<void* const* const*>(h);
                return reinterpret_cast<int(__fastcall*)(void*, void*)>(vt[7])(h, nullptr);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return -1;
            }
        }

        // Starts Levitation if Raz has learned it (IsPowerEnabled(0)).
        bool lev_start(const char* why)
        {
            if (!game_is_supported_build())
                return false;
            if (control_handler_id_seh() == 3)
            {
                log("levitate: %s, already levitating", why);
                return true;
            }
            if (!lua_do_string_seh("if IsPowerEnabled(0) == 1 then ActivateLevitation() end"))
            {
                log("levitate: %s, but the Lua call failed", why);
                return false;
            }
            g_lev_active = true;
            g_lev_seen = false;
            g_lev_since = GetTickCount64();
            log("levitate: %s -> ActivateLevitation()", why);
            return true;
        }

        // Raz gets off the ball (any ball, the player's own too).
        void lev_get_off(const char* why)
        {
            g_lev_active = false;
            if (control_handler_id_seh() != 3)
                return;
            if (!g_lev_check)
            {
                lua_do_string_seh("InterruptPowers(1)");
                log("levitate: get off (%s): InterruptPowers (no hook)", why);
                return;
            }
            g_lev_pulse_at = GetTickCount64();
            InterlockedExchange(&g_lev_pulse, 1);
            log("levitate: get off (%s), %.1f s on the ball", why, (g_lev_pulse_at - g_lev_since) / 1000.0);
        }

        // A tiny buzz in both hands: the gesture started or ended the ball.
        void lev_buzz()
        {
            if (!vr_ready())
                return;
            xr_input_haptic(0, 0.03f, 0.0f, 0.3f);
            xr_input_haptic(1, 0.03f, 0.0f, 0.3f);
        }

        bool lev_gesture(unsigned n, float speed)
        {
            const Config& c = config();
            if (!c.levitate_push)
                return false;
            // A toggle, as Levitation's button: on the ball (any, the
            // player's own too), the push down gets Raz off.
            if (control_handler_id_seh() == 3)
            {
                char off[48];
                snprintf(off, sizeof(off), "melee #%u push down again", n);
                lev_get_off(off);
                lev_buzz();
                return true;
            }
            char state[48] = "";
            if (raz_action_state_seh(state, sizeof(state)) && in_air_state(state))
                return false;               // in the air: the ground pound
            char why[96];
            snprintf(why, sizeof(why), "melee #%u push down %.2f m/s, Raz \"%s\"", n, speed, state[0] ? state : "?");
            if (lev_start(why))
                lev_buzz();
            return true;
        }

        // The press to get off lasts until handler 3 has ended (or 0.5 s).
        // A ball the mod started is watched only for the log: until the
        // game ends it (a jump off, a hit, water, a cutscene) or it did not
        // start (not learned, or not possible there).
        void lev_frame()
        {
            const ULONGLONG t = GetTickCount64();
            if (!g_lev_pulse && !g_lev_active)
                return;
            const int id = control_handler_id_seh();
            if (g_lev_pulse)
            {
                if (id != 3)
                {
                    InterlockedExchange(&g_lev_pulse, 0);
                    log("levitate: off the ball after %.0f ms", (double)(t - g_lev_pulse_at));
                }
                else if (t - g_lev_pulse_at > 500)
                {
                    InterlockedExchange(&g_lev_pulse, 0);
                    lua_do_string_seh("InterruptPowers(1)");
                    log("levitate: still on the ball after 0.5 s: InterruptPowers");
                }
                return;
            }
            if (id == 3)
                g_lev_seen = true;
            if (id != 3 && (g_lev_seen || t - g_lev_since > 600))
            {
                g_lev_active = false;
                log("levitate: %s", g_lev_seen ? "the ball ended (the game)"
                                              : "did not start: not learned, or not possible here");
                return;
            }
        }
    }

    bool game_clairvoyance_active()
    {
        return clairvoyance_active_seh();
    }

    std::string game_pickup_status()
    {
        const Config& c = config();
        float feet[3], up[3] = { 0.0f, 1.0f, 0.0f };
        if (!read_raz(feet))
            return "error no Raz";
        read_raz_up(up);
        float head[3];
        for (int k = 0; k < 3; ++k)
            head[k] = feet[k] + up[k] * kPickHeadUnits;
        char buf[512];
        int n = sprintf_s(buf, "pickup %s held %d hand %d inside %d %d feet %.1f %.1f %.1f head %.1f %.1f %.1f",
                          c.god_pickup ? "on" : "off", g_pick_held ? 1 : 0, g_pick.hand,
                          g_pick.inside[0] ? 1 : 0, g_pick.inside[1] ? 1 : 0, feet[0], feet[1], feet[2], head[0],
                          head[1], head[2]);
        if (g_out.seat && n > 0)
        {
            // The inverse of blast_room_to_world, in the pipe's `hand` axes
            // (OpenXR: +z back): the room point a hand needs to be at.
            const float s = c.world_scale * (g_out.scale > 0.0f ? g_out.scale : 1.0f);
            float d[3], v[3];
            for (int i = 0; i < 3; ++i)
                d[i] = head[i] - g_out.pos[i];
            for (int j = 0; j < 3; ++j)
                v[j] = g_out.rot[0][j] * d[0] + g_out.rot[1][j] * d[1] + g_out.rot[2][j] * d[2];
            sprintf_s(buf + n, sizeof(buf) - n, " room %.3f %.3f %.3f zone_m %.3f", v[0] / s, v[1] / s, v[2] / s,
                      c.god_pickup_zone * c.world_scale / s);
        }
        return buf;
    }

    std::string game_levitate_command(const char* arg)
    {
        // Control pipe (tests): levitate on (start, no hands), off (get
        // off), status.
        const std::string a = arg ? arg : "";
        char buf[128];
        if (a == "on")
        {
            if (!lev_start("control"))
                return "error Lua failed or unsupported build";
            return "ok started";
        }
        if (a == "off")
        {
            lev_get_off("control");
            return "ok getting off";
        }
        if (a == "status")
        {
            char state[48] = "";
            raz_action_state_seh(state, sizeof(state));
            snprintf(buf, sizeof(buf), "ok handler %d active %d pulse %d hook %d state %s", control_handler_id_seh(),
                     g_lev_active ? 1 : 0, (int)g_lev_pulse, g_lev_check ? 1 : 0, state[0] ? state : "?");
            return buf;
        }
        return "error usage: levitate on|off|status";
    }

    std::string game_melee_command(const char* step)
    {
        // Control pipe (tests): what a gesture does, without the hands.
        if (!step || strlen(step) != 1 || step[0] < 'a' || step[0] > 'd')
            return "error usage: melee a|b|c|d";
        const unsigned n = ++g_melee_count;
        const bool forced = melee_press(step[0], n);
        log("body: melee #%u control -> X (melee%s%c)", n, forced ? ", step " : "", forced ? step[0] : ' ');
        return forced ? "ok forced" : "ok not forced (no Lua hook or melee_force_step off)";
    }

    // --- Telekinesis aimed by hand ([body] tk_*) ------------------------------
    // The player's telekinesis claw (an ETelekinesisEntity, vtable 0x7139D4):
    // *(controls + 0x230 + 4 * *(controls + 0x240)), controls = *(game +
    // 0x8240), as the power's button handler 0x4C15A0 finds it. Its state at
    // + 0x110 (set by 0x5FB620: 0 idle, 1 reaching, 3 closing on, 4
    // TKAttachJoint, 6 holding: a player's grab logs 3 then 6 about 0.17 s
    // later and stays there while held; 8 throwing) and the held entity at
    // + 0x11C (set by the grab 0x5FF890).
    //
    // The aim while holding (docs/findings.md 2026-11-29): no angle or
    // distance is stored. The aim point is the claw's node position
    // (*(claw + 0x10) + 0x40). Each frame the power's update (0x562640, on
    // the object whose + 0x23C is the claw) reads the left stick with
    // 0x4E7E70 (thiscall, (pad, float dir[3] out, float* ref, bool) -> the
    // stick's magnitude 0..1; dir already turned into the world by the
    // camera; its only caller, 0x5640B7), scales the magnitude by
    // *(float*)0x70F30C and passes it to 0x600EB0 -> 0x6024A0, which moves
    // the point by dir * dt * magnitude * speed (dt = *(game + 0x148), speed
    // *(float*)0x7037E0 while an object is held), caps its distance from Raz
    // at claw + 0x16C (0x6080F0) and works the throw's arc out to it. So the
    // stick is a rate, and the throw goes where the point is.
    //
    // The hand gives the point instead: 0x4E7E70 is hooked, and while the
    // hand aims it returns the direction and magnitude that move the point
    // (most of the way, [body] tk_aim_smooth) to where the hand asks for.
    // The hand's level offset from the neck (room metres) is the aim: its
    // direction round Raz (turned into the world by the seat), its length
    // between tk_aim_near and tk_aim_far the throw's distance between the
    // claw's minimum (+ 0x168) and maximum.
    namespace
    {
        bool g_tk_aiming = false;               // the hand is aiming (for the starts / ends log)
        typedef float(__fastcall* TkStickFn)(void* self, void* edx, void* pad, float* dir, const float* ref,
                                             int raw);
        TkStickFn g_tk_stick = nullptr;
        float g_tk_dir[2] = { 0.0f, 1.0f };     // the last world direction the hand gave (level, unit)

        bool tk_claw_seh(int* state, unsigned* held)
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                if (!game)
                    return false;
                const uintptr_t ctl = *reinterpret_cast<const uintptr_t*>(game + 0x8240);
                if (!ctl)
                    return false;
                const unsigned idx = *reinterpret_cast<const unsigned*>(ctl + 0x240);
                if (idx > 3)
                    return false;
                const uintptr_t claw = *reinterpret_cast<const uintptr_t*>(ctl + 0x230 + 4 * idx);
                if (!claw)
                    return false;
                *state = *reinterpret_cast<const int*>(claw + 0x110);
                *held = *reinterpret_cast<const unsigned*>(claw + 0x11C);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // What the stick hook needs from the game: the claw (from the power's
        // object, + 0x23C), its point, Raz's position, the distance limits,
        // and the factors the point's move is made of.
        struct TkWorld
        {
            float claw[3], raz[3];
            float min_dist, max_dist;
            float dt, per_magnitude;    // the point moves dir * magnitude * per_magnitude this frame
        };

        bool tk_world_seh(void* power, TkWorld* w)
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                if (!game || !power)
                    return false;
                const uintptr_t claw = *reinterpret_cast<const uintptr_t*>(reinterpret_cast<uintptr_t>(power) + 0x23C);
                const uintptr_t raz = *reinterpret_cast<const uintptr_t*>(game + 0x818C);
                if (!claw || !raz || !*reinterpret_cast<const uintptr_t*>(claw + 0x11C))
                    return false;   // only while an object is held (the throw aim)
                const uintptr_t cn = *reinterpret_cast<const uintptr_t*>(claw + 0x10);
                const uintptr_t rn = *reinterpret_cast<const uintptr_t*>(raz + 0x10);
                if (!cn || !rn)
                    return false;
                memcpy(w->claw, reinterpret_cast<const void*>(cn + 0x40), 12);
                memcpy(w->raz, reinterpret_cast<const void*>(rn + 0x40), 12);
                w->min_dist = *reinterpret_cast<const float*>(claw + 0x168);
                w->max_dist = *reinterpret_cast<const float*>(claw + 0x16C);
                w->dt = *reinterpret_cast<const float*>(game + 0x148);
                w->per_magnitude = w->dt * *reinterpret_cast<const float*>(0x70F30C) *
                                   *reinterpret_cast<const float*>(0x7037E0);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        // The point the hand asks for (world x, z), or false when the hand
        // does not aim now (then the stick does, as in the game).
        bool tk_hand_point(const TkWorld& w, float want[2])
        {
            const Config& c = config();
            // Any view (2026-11-30): through the seat (god mode, the level
            // seat, the body view), else the game camera's own turn.
            float cam_view[4][4];
            const bool seat = g_out.seat;
            if (!c.tk_hand_aim || !gestures_allowed() || (!seat && !game_camera_view_seh(cam_view)))
                return false;
            Mat4 hand, head;
            if (!vr_hand_in_room_metres(c.tk_aim_hand ? 1 : 0, &hand) || !vr_head_in_room_metres(&head))
                return false;
            // Room metres: x right, y up, z forward; rows 0..2 the axes, row
            // 3 the position. The neck sits about 10 cm under and 8 cm behind
            // the eyes, so nodding does not move the aim.
            float neck[3];
            for (int i = 0; i < 3; ++i)
                neck[i] = head.m[3][i] - 0.10f * head.m[1][i] - 0.08f * head.m[2][i];
            const float ox = hand.m[3][0] - neck[0], oz = hand.m[3][2] - neck[2];
            const float r = sqrtf(ox * ox + oz * oz);
            if (r > 0.03f)
            {
                // Room (left-handed, +z forward) -> world through the seat,
                // as body_ik's room_dir_to_world: flip z, turn by the seat.
                // Without a seat the room is the game camera's view space
                // (the head is composed onto it), row-vector world -> view:
                // world = view * V^T.
                float wx = 0.0f, wz = 0.0f;
                if (seat)
                {
                    const float v[3] = { ox / r, 0.0f, -oz / r };
                    for (int j = 0; j < 3; ++j)
                    {
                        wx += g_out.rot[0][j] * v[j];
                        wz += g_out.rot[2][j] * v[j];
                    }
                }
                else
                {
                    const float v[3] = { ox / r, 0.0f, oz / r };
                    for (int j = 0; j < 3; ++j)
                    {
                        wx += cam_view[0][j] * v[j];
                        wz += cam_view[2][j] * v[j];
                    }
                }
                const float l = sqrtf(wx * wx + wz * wz);
                if (l > 1e-4f)
                {
                    g_tk_dir[0] = wx / l;
                    g_tk_dir[1] = wz / l;
                }
            }
            const float lo = w.min_dist > 0.0f && w.min_dist < 100000.0f ? w.min_dist : 100.0f;
            const float hi = w.max_dist > lo && w.max_dist < 100000.0f ? w.max_dist : fmaxf(lo, 1000.0f);
            const float span = c.tk_aim_far > c.tk_aim_near + 0.01f ? c.tk_aim_far - c.tk_aim_near : 0.01f;
            const float f = fminf(fmaxf((r - c.tk_aim_near) / span, 0.0f), 1.0f);
            const float dist = lo + f * (hi - lo);
            want[0] = w.raz[0] + g_tk_dir[0] * dist;
            want[1] = w.raz[2] + g_tk_dir[1] * dist;
            return true;
        }

        float __fastcall tk_stick_detour(void* self, void* edx, void* pad, float* dir, const float* ref, int raw)
        {
            const float stick = g_tk_stick(self, edx, pad, dir, ref, raw);
            TkWorld w{};
            float want[2];
            const bool aim = tk_world_seh(self, &w) && tk_hand_point(w, want);
            if (aim != g_tk_aiming)
                log("body: telekinesis hand aim %s", aim ? "starts" : "ends");
            g_tk_aiming = aim;
            if (!aim)
                return stick;
            const float ex = want[0] - w.claw[0], ez = want[1] - w.claw[2];
            const float e = sqrtf(ex * ex + ez * ez);
            if (!(w.per_magnitude > 1e-6f) || e < 0.5f)
                return 0.0f;
            // Most of the way this frame: smoothed over tk_aim_smooth seconds.
            const float smooth = config().tk_aim_smooth;
            const float part = smooth > 0.001f ? 1.0f - expf(-w.dt / smooth) : 1.0f;
            dir[0] = ex / e;
            dir[1] = 0.0f;
            dir[2] = ez / e;
            return fminf(e * part / w.per_magnitude, 1000.0f);
        }

        // The claw let go: the aim is over, and the next hold logs its start
        // again even if the stick was not read in between.
        void tk_aim_frame()
        {
            int state = 0;
            unsigned held = 0;
            if (!(tk_claw_seh(&state, &held) && held && (state == 3 || state == 4 || state == 6)))
                g_tk_aiming = false;
        }

        void tk_install()
        {
            // push ebp; mov ebp, esp; sub esp, 8: a common prologue, and the
            // detour reads game data at fixed addresses, so only on a build
            // the fingerprint knows.
            static const unsigned char kStickBytes[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x08 };
            if (!g_tk_stick && game_is_supported_build())
                hook_install(reinterpret_cast<void*>(0x4E7E70), reinterpret_cast<void*>(&tk_stick_detour),
                             reinterpret_cast<void**>(&g_tk_stick), kStickBytes, sizeof(kStickBytes),
                             "telekinesis aim stick (hand aim)");
        }

        // A psi blast's aim (docs/findings.md, "The psi blast's aim"):
        // FUN_005F2DC0 (thiscall on the blast object, game + 0x81A4; one
        // argument, a point or 0) writes the direction a blast with no
        // target flies to + 0x10 .. + 0x18 (world, unit). With 0 it is taken
        // from a matrix of Raz's animation that only turns when he walks,
        // so in VR the blast went the way he last walked. Here, with 0 and a
        // seat (body view, god mode, horizon lock's views), the head's forward
        // replaces it.
        typedef void(__fastcall* BlastAimFn)(void* self, void* edx, const float* point);
        BlastAimFn g_blast_aim = nullptr;

        // + 0x10 holds angles, not a direction: (pitch, yaw, 0) in degrees
        // (FUN_00692890 from a matrix, FUN_0069BA90 from a direction). So
        // the head's aim goes in as a point far along the head's forward,
        // and the game's own point path turns it into its angles.
        // A point of the room (metres; x right, y up, z forward) in the
        // world through the seat, as body_ik's room_point_to_world.
        void blast_room_to_world(const float r[3], float out[3])
        {
            const float s = config().world_scale * (g_out.scale > 0.0f ? g_out.scale : 1.0f);
            const float v[3] = { r[0] * s, r[1] * s, -r[2] * s };
            for (int i = 0; i < 3; ++i)
                out[i] = g_out.pos[i] + g_out.rot[i][0] * v[0] + g_out.rot[i][1] * v[1] + g_out.rot[i][2] * v[2];
        }

        // In first person in his body, where a blast starts: just in front
        // of and below the eyes (room metres along the head's own axes), so
        // it flies along the line of sight. The game starts it at his head
        // bone (HeadJA_1), which is not where the eyes are: off to one side
        // and behind them (eye_forward, his turn deadzone), so a blast aimed
        // by the head flew parallel to the view, beside it (user,
        // 2026-12-02: a little to the right, at every scale and height,
        // full body and hands only).
        bool blast_eye_start(float start[3])
        {
            if (!config().blast_with_head || !g_out.seat || !g_body_drawn || !chase_camera_normal_seh() ||
                !gestures_allowed())
                return false;
            Mat4 head;
            if (!vr_head_in_room_metres(&head))
                return false;
            const float kAhead = 0.20f, kBelow = 0.08f;
            float r[3];
            for (int i = 0; i < 3; ++i)
                r[i] = head.m[3][i] + head.m[2][i] * kAhead - head.m[1][i] * kBelow;
            blast_room_to_world(r, start);
            return true;
        }

        bool blast_head_point(float point[3])
        {
            if (!config().blast_with_head || !g_out.seat || !gestures_allowed())
                return false;
            Mat4 head;
            float raz[3];
            if (!vr_head_in_room_metres(&head) || !read_raz(raz))
                return false;
            // Room -> world through the seat, as body_ik's room_dir_to_world.
            const float v[3] = { head.m[2][0], head.m[2][1], -head.m[2][2] };
            float w[3];
            for (int i = 0; i < 3; ++i)
                w[i] = g_out.rot[i][0] * v[0] + g_out.rot[i][1] * v[1] + g_out.rot[i][2] * v[2];
            const float l = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
            if (!(l > 1e-4f))
                return false;
            // 100 m out, so where the shot starts hardly changes the angle.
            // From the eyes in first person (where the shot then starts,
            // blast_start_detour), else from his head height.
            const float far_units = 10000.0f;
            float eye[3] = { raz[0], raz[1] + 150.0f, raz[2] };
            blast_eye_start(eye);
            for (int i = 0; i < 3; ++i)
                point[i] = eye[i] + w[i] / l * far_units;
            return true;
        }

        // FUN_005F3520 (thiscall on the blast object; the shot's start point,
        // a shot index or -1): fires a shot from `start`. Its one caller,
        // FUN_004C30C0 (0x4C3126), passes HeadJA_1's world position. In
        // first person in his body that start becomes the eyes'
        // (blast_eye_start), target or not: a locked-on shot then flies from
        // the eyes to the target.
        typedef void(__fastcall* BlastFireFn)(void* self, void* edx, const float* start, int index);
        BlastFireFn g_blast_fire = nullptr;

        void __fastcall blast_fire_detour(void* self, void* edx, const float* start, int index)
        {
            float eye[3];
            if (!start || !blast_eye_start(eye))
            {
                g_blast_fire(self, edx, start, index);
                return;
            }
            static int logged = 0;
            if (logged < 20)
            {
                ++logged;
                // The head bone's start, in the head's own axes (game units):
                // how far beside the eyes the game would have started it.
                float d[3] = {};
                __try
                {
                    for (int i = 0; i < 3; ++i)
                        d[i] = start[i] - eye[i];
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
                Mat4 head;
                float right = 0.0f, up = 0.0f, fwd = 0.0f;
                if (vr_head_in_room_metres(&head))
                {
                    float ax[3][3];
                    for (int a = 0; a < 3; ++a)
                    {
                        const float v[3] = { head.m[a][0], head.m[a][1], -head.m[a][2] };
                        for (int i = 0; i < 3; ++i)
                            ax[a][i] = g_out.rot[i][0] * v[0] + g_out.rot[i][1] * v[1] + g_out.rot[i][2] * v[2];
                    }
                    right = d[0] * ax[0][0] + d[1] * ax[0][1] + d[2] * ax[0][2];
                    up = d[0] * ax[1][0] + d[1] * ax[1][1] + d[2] * ax[1][2];
                    fwd = d[0] * ax[2][0] + d[1] * ax[2][1] + d[2] * ax[2][2];
                }
                log("blast: started at the eyes; the head bone was %.1f right, %.1f up, %.1f ahead of that (units)",
                    right, up, fwd);
            }
            g_blast_fire(self, edx, eye, index);
        }

        void __fastcall blast_aim_detour(void* self, void* edx, const float* point)
        {
            float p[3];
            if (point || !self || !blast_head_point(p))
            {
                g_blast_aim(self, edx, point);
                return;
            }
            g_blast_aim(self, edx, p);
            static int logged = 0;
            if (logged < 20)
            {
                ++logged;
                float angles[3] = {};
                __try
                {
                    memcpy(angles, reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(self) + 0x10),
                           sizeof(angles));
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
                log("blast: aimed with the head: pitch %.1f yaw %.1f", angles[0], angles[1]);
            }
        }

        // The target picker (docs/findings.md 2026-11-30, "How the game picks
        // a target"): FUN_00442860, thiscall on Raz (prev, dir, flags). Each
        // candidate scores (constant / distance) x facing x weight; with no
        // dir, facing is against Raz's body facing, remapped so things beside
        // and behind him still score. Every pick without a dir goes through
        // it: the lock-on press, the lock toggle, and the soft target that
        // glows blue (FUN_00443600). In first person in his body, the head's
        // forward (world) is passed as dir instead, the game's own camera
        // mode path: facing is then the plain dot with where you look, and
        // nothing more than 90 degrees off is picked. Nearness still counts
        // ([body] target_with_head).
        typedef int(__fastcall* PickTargetFn)(void* self, void* edx, void* prev, const float* dir, unsigned flags);
        PickTargetFn g_pick_target = nullptr;

        bool head_forward_world(float out[3])
        {
            if (melee_aim_active())
            {
                memcpy(out, g_melee_aim.dir, sizeof(g_melee_aim.dir));
                return true;
            }
            Mat4 head;
            if (!vr_head_in_room_metres(&head))
                return false;
            const float v[3] = { head.m[2][0], head.m[2][1], -head.m[2][2] };
            float w[3];
            for (int i = 0; i < 3; ++i)
                w[i] = g_out.rot[i][0] * v[0] + g_out.rot[i][1] * v[1] + g_out.rot[i][2] * v[2];
            const float l = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
            if (!(l > 1e-4f))
                return false;
            for (int i = 0; i < 3; ++i)
                out[i] = w[i] / l;
            return true;
        }

        // The candidates (docs/findings.md 2026-12-02, "Targets picked by the
        // head"): FUN_005F1630, Raz's vtable + 0x78, thiscall (list, max
        // weight out, flags, dir, origin): every entity in a box of half size
        // Raz + 0x11C round him that passes FUN_004423B0 (its weight) and
        // FUN_005F1090 goes into list = { entries, count }, 12 bytes each
        // { entity, weight, score }. The picker scores weight x facing x
        // (constant / distance); a weight of 0 is never picked. Within a
        // head pick, each weight is scaled by how near the view's centre the
        // candidate is, seen from the eyes ([body] target_cone).
        typedef void(__fastcall* GatherFn)(void* self, void* edx, void* list, float* max_weight, unsigned flags,
                                           const float* dir, const float* origin);
        GatherFn g_gather = nullptr;

        struct HeadPick
        {
            bool active = false;
            float eye[3] = {};
            float fwd[3] = {};
            float up[3] = { 0.0f, 1.0f, 0.0f };
            // The dir the picker is given: the head's forward, then (in the
            // candidates hook) aimed from the picker's origin at the mod's
            // own choice, so the game's facing term (from Raz's feet, or from
            // `prev`) cannot veto it.
            float dir[3] = {};
            uintptr_t current = 0;  // Raz + 0x80 at the call: kept unless clearly beaten
            uintptr_t chosen = 0;   // the mod's own choice in the cone (0: none, the game chose)
        };
        HeadPick g_head_pick;   // game thread, during one picker call

        struct TargetDebugWorld
        {
            bool valid = false;
            unsigned count = 0;
            float cone_deg = 0.0f;
            uintptr_t entity[kTargetDebugMax] = {};
            float point[kTargetDebugMax][3] = {};
            float angle[kTargetDebugMax] = {};
            float weight[kTargetDebugMax] = {};
            unsigned char state[kTargetDebugMax] = {};  // TargetDebugRoom's, without 2 (picked)
            uintptr_t picked = 0;
            unsigned long long time = 0;
        };

        // The last head pick's candidates, for [debug] show_targets (world).
        SRWLOCK g_target_dbg_lock = SRWLOCK_INIT;
        TargetDebugWorld g_target_dbg;

        // A target's height above its position (its feet for people): its
        // nearest point to the line of sight on that segment is what the
        // angle is measured to, so a person is centred by looking at any of
        // them, face included.
        const float kTargetAimHeight = 170.0f;

        // Angle (degrees) between the view and the nearest of a few points
        // up the target's segment; *at the point.
        float target_angle(const HeadPick& h, const float pos[3], float at[3])
        {
            float best = 180.0f;
            for (int k = 0; k <= 4; ++k)
            {
                float p[3], d[3];
                for (int i = 0; i < 3; ++i)
                {
                    p[i] = pos[i] + h.up[i] * kTargetAimHeight * (float)k / 4.0f;
                    d[i] = p[i] - h.eye[i];
                }
                const float l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                if (!(l > 1e-3f))
                    continue;
                float c = (d[0] * h.fwd[0] + d[1] * h.fwd[1] + d[2] * h.fwd[2]) / l;
                c = c > 1.0f ? 1.0f : c < -1.0f ? -1.0f : c;
                const float a = acosf(c) * 57.29578f;
                if (a < best)
                {
                    best = a;
                    memcpy(at, p, sizeof(p));
                }
            }
            return best;
        }

        bool entity_pos_seh(uintptr_t entity, float out[3])
        {
            __try
            {
                const uintptr_t body = entity ? *reinterpret_cast<const uintptr_t*>(entity + 0x10) : 0;
                return body && read_vec3(body + 0x40, out);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void reweigh_candidates_seh(void* list, const float* origin)
        {
            const float cone = config().target_cone;
            TargetDebugWorld dbg{};
            dbg.cone_deg = cone;
            HeadPick& h = g_head_pick;
            __try
            {
                const uintptr_t entries = reinterpret_cast<const uintptr_t*>(list)[0];
                const unsigned count = reinterpret_cast<const unsigned*>(list)[1];
                if (!entries || count > 256)
                    return;
                float angle[kTargetDebugMax], score[kTargetDebugMax], pos[kTargetDebugMax][3];
                const unsigned n = count < kTargetDebugMax ? count : kTargetDebugMax;
                int best = -1;
                for (unsigned i = 0; i < n; ++i)
                {
                    const uintptr_t e = *reinterpret_cast<const uintptr_t*>(entries + i * 12);
                    const float w = *reinterpret_cast<const float*>(entries + i * 12 + 4);
                    angle[i] = 180.0f;
                    score[i] = 0.0f;
                    dbg.entity[i] = e;
                    if (!entity_pos_seh(e, pos[i]))
                        continue;
                    angle[i] = target_angle(h, pos[i], dbg.point[i]);
                    dbg.angle[i] = angle[i];
                    dbg.weight[i] = w;
                    if (!(w > 0.0f) || !(cone > 0.0f) || angle[i] >= cone)
                        continue;
                    // The mod's own score: nearer the view's middle counts
                    // most, nearness a little, the current target kept
                    // unless another is clearly better (no flicker).
                    const float t = angle[i] / cone;
                    float d[3];
                    for (int k = 0; k < 3; ++k)
                        d[k] = dbg.point[i][k] - h.eye[k];
                    const float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                    score[i] = w * (1.0f - t) * (1.0f - t) / sqrtf(dist > 50.0f ? dist : 50.0f);
                    if (e == h.current)
                        score[i] *= 1.5f;
                    if (best < 0 || score[i] > score[best])
                        best = (int)i;
                }
                dbg.count = n;
                h.chosen = best >= 0 ? dbg.entity[best] : 0;
                // The others inside the cone stay as fallbacks (the game
                // drops one it cannot see); outside, out. Nothing inside: the
                // game's own choice with the head as its direction.
                for (unsigned i = 0; i < n; ++i)
                {
                    float* w = reinterpret_cast<float*>(entries + i * 12 + 4);
                    if (best >= 0)
                        *w = score[i] > 0.0f ? *w * score[i] / score[best] : 0.0f;
                    dbg.state[i] = *w > 0.0f ? (best >= 0 ? 1 : 3) : 0;
                }
                for (unsigned i = n; i < count && best >= 0; ++i)
                    *reinterpret_cast<float*>(entries + i * 12 + 4) = 0.0f;
                // Aim the picker's facing at the choice from its own origin.
                if (best >= 0 && origin)
                {
                    float d[3];
                    for (int k = 0; k < 3; ++k)
                        d[k] = pos[best][k] - origin[k];
                    const float l = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                    if (l > 1e-3f)
                        for (int k = 0; k < 3; ++k)
                            h.dir[k] = d[k] / l;
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return;
            }
            dbg.valid = true;
            AcquireSRWLockExclusive(&g_target_dbg_lock);
            g_target_dbg = dbg;
            ReleaseSRWLockExclusive(&g_target_dbg_lock);
        }

        void __fastcall gather_detour(void* self, void* edx, void* list, float* max_weight, unsigned flags,
                                      const float* dir, const float* origin)
        {
            g_gather(self, edx, list, max_weight, flags, dir, origin);
            if (g_head_pick.active && list)
                reweigh_candidates_seh(list, origin);
        }

        int __fastcall pick_target_detour(void* self, void* edx, void* prev, const float* dir, unsigned flags)
        {
            float fwd[3];
            Mat4 head;
            if (dir || !config().target_with_head || !g_out.seat || !g_body_drawn || !gestures_allowed() ||
                !head_forward_world(fwd) || !vr_head_in_room_metres(&head))
                return g_pick_target(self, edx, prev, dir, flags);
            HeadPick& h = g_head_pick;
            const float r[3] = { head.m[3][0], head.m[3][1], head.m[3][2] };
            blast_room_to_world(r, h.eye);
            memcpy(h.fwd, fwd, sizeof(fwd));
            float up[3];
            if (read_raz_up(up))
            {
                const float l = sqrtf(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
                if (l > 1e-3f)
                    for (int i = 0; i < 3; ++i)
                        h.up[i] = up[i] / l;
            }
            memcpy(h.dir, fwd, sizeof(fwd));
            h.current = 0;
            __try
            {
                h.current = *reinterpret_cast<const uintptr_t*>(reinterpret_cast<uintptr_t>(self) + 0x80);
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            h.chosen = 0;
            h.active = true;
            int picked = g_pick_target(self, edx, prev, h.dir, flags);
            h.active = false;
            // During a swing, nothing in the cone round it: no target, so
            // the ghost arm does not pitch or stretch to one off its way
            // (a held lock-on is left to the game).
            if (melee_aim_active() && !h.chosen)
            {
                bool hard = false;
                __try
                {
                    hard = *reinterpret_cast<const unsigned char*>(reinterpret_cast<uintptr_t>(self) + 0x184) != 0;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
                if (!hard)
                    picked = 0;
            }
            AcquireSRWLockExclusive(&g_target_dbg_lock);
            g_target_dbg.picked = static_cast<uintptr_t>(picked);
            g_target_dbg.time = GetTickCount64();
            ReleaseSRWLockExclusive(&g_target_dbg_lock);
            static uintptr_t last = 0, last_lock = 0;
            static int logged = 0, logged_lock = 0;
            // Picks for a lock (flags set, or a prev) and the soft target's
            // re-picks, each when the result changes (100 / 40 lines).
            const bool lock_pick = flags != 0 || prev != nullptr;
            if (lock_pick ? static_cast<uintptr_t>(picked) != last_lock && logged_lock < 100
                          : static_cast<uintptr_t>(picked) != last && logged < 40)
            {
                ++(lock_pick ? logged_lock : logged);
                TargetDebugWorld d;
                AcquireSRWLockShared(&g_target_dbg_lock);
                d = g_target_dbg;
                ReleaseSRWLockShared(&g_target_dbg_lock);
                char buf[400];
                int len = 0;
                for (unsigned i = 0; i < d.count && i < 8 && len < 300; ++i)
                    len += snprintf(buf + len, sizeof(buf) - len, " %08X %.0fdeg w%.2f%s", (unsigned)d.entity[i],
                                    d.angle[i], d.weight[i], d.state[i] == 0 ? " out" : "");
                buf[len] = 0;
                log("target: %s picked %08X by the head (flags 0x%X, prev %08X, current %08X, %u candidates:%s)",
                    lock_pick ? "lock" : "soft", (unsigned)picked, flags, (unsigned)reinterpret_cast<uintptr_t>(prev),
                    (unsigned)h.current, d.count, buf);
            }
            (lock_pick ? last_lock : last) = static_cast<uintptr_t>(picked);
            return picked;
        }

        // While lock-on is held the game keeps its target; only a right
        // stick flick picks again (FUN_0053B200, the flick as dir: no head
        // pick). In first person, every 0.15 s a head pick runs with the
        // flags the flick would use, and a different target chosen inside
        // the cone (the current one counts 1.5 times, so looking between two
        // does not flicker) becomes the lock, as a flick sets it (Raz's
        // vtable + 0x80, (target, 1, 1)). Looking away from every target
        // keeps the lock.
        typedef void(__fastcall* SetTargetFn)(void* self, void* edx, uintptr_t target, int a, int b);

        bool lock_state_seh(uintptr_t* raz, uintptr_t* target, unsigned* target_flags)
        {
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                *raz = game ? *reinterpret_cast<const uintptr_t*>(game + 0x818C) : 0;
                if (!*raz || !*reinterpret_cast<const unsigned char*>(*raz + 0x184))
                    return false;
                *target = *reinterpret_cast<const uintptr_t*>(*raz + 0x80);
                if (!*target)
                    return false;
                *target_flags = *reinterpret_cast<const unsigned*>(*target + 4);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        bool set_target_seh(uintptr_t raz, uintptr_t target)
        {
            __try
            {
                const uintptr_t vtable = *reinterpret_cast<const uintptr_t*>(raz);
                const SetTargetFn fn = *reinterpret_cast<const SetTargetFn*>(vtable + 0x80);
                fn(reinterpret_cast<void*>(raz), nullptr, target, 1, 1);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                return false;
            }
        }

        void lock_follow_frame()
        {
            static ULONGLONG next = 0;
            if (!g_pick_target || !config().target_with_head || !config().lock_follows_gaze ||
                !(config().target_cone > 0.0f) || !g_out.seat ||
                !g_body_drawn || !gestures_allowed() || game_loading_screen())
                return;
            const ULONGLONG now = GetTickCount64();
            if (now < next || melee_aim_active())
                return;
            next = now + 150;
            uintptr_t raz = 0, current = 0;
            unsigned current_flags = 0;
            if (!lock_state_seh(&raz, &current, &current_flags))
                return;
            const unsigned flags = (current_flags & 0x400000) ? 0x400000u : 0x400800u;
            const uintptr_t picked = static_cast<uintptr_t>(
                pick_target_detour(reinterpret_cast<void*>(raz), nullptr, nullptr, nullptr, flags));
            if (!picked || picked == current || picked != g_head_pick.chosen)
                return;
            if (set_target_seh(raz, picked))
            {
                static int logged = 0;
                if (logged++ < 60)
                    log("target: the lock follows the head: %08X -> %08X", (unsigned)current, (unsigned)picked);
            }
        }

        // Room metres (x right, y up, z forward) -> a world direction
        // through the seat, as head_forward_world.
        bool room_dir_to_world(const float r[3], float out[3])
        {
            const float v[3] = { r[0], r[1], -r[2] };
            float w[3];
            for (int i = 0; i < 3; ++i)
                w[i] = g_out.rot[i][0] * v[0] + g_out.rot[i][1] * v[1] + g_out.rot[i][2] * v[2];
            const float l = sqrtf(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
            if (!(l > 1e-4f))
                return false;
            for (int i = 0; i < 3; ++i)
                out[i] = w[i] / l;
            return true;
        }

        void melee_aim_set(const Mat4& head, const float* hand_in, unsigned n, bool start)
        {
            const bool hand_ok = hand_in != nullptr;
            static const float kZero[3] = {};
            const float* hand = hand_ok ? hand_in : kZero;
            if (!g_fp_strafe || !g_out.seat)
                return;
            if (!start && (!g_melee_aim.have || g_melee_aim.n != n || !melee_aim_active()))
                return;
            // Level, from the head to the hand; a hand nearly under the eyes
            // gives no direction, so then the head's own forward.
            float fx = head.m[2][0], fz = head.m[2][2];
            const float fl = sqrtf(fx * fx + fz * fz);
            if (fl < 1e-4f)
                return;
            fx /= fl;
            fz /= fl;
            float dx = hand[0] - head.m[3][0], dz = hand[2] - head.m[3][2];
            const float dl = sqrtf(dx * dx + dz * dz);
            // A swat fires early, with the hand still out to its starting
            // side (user log 2026-12-03: 25 .. 40 deg off at the trigger,
            // about 0 at the peak), so its trigger takes the head's forward
            // (hand = nullptr) and the peaks refine it.
            if (!hand_ok || dl < 0.12f)
            {
                dx = fx;
                dz = fz;
            }
            else
            {
                dx /= dl;
                dz /= dl;
            }
            const float r[3] = { dx, 0.0f, dz };
            float w[3];
            if (!room_dir_to_world(r, w))
                return;
            memcpy(g_melee_aim.dir, w, sizeof(w));
            g_melee_aim.have = true;
            g_melee_aim.n = n;
            if (start)
                g_melee_aim.until = GetTickCount64() + kMeleeAimMs;
            const float off = atan2f(fx * dz - fz * dx, fx * dx + fz * dz) * -57.29578f;   // + = right of the head
            if (!start)
                return;
            // The target for the swing, picked round its direction now, so
            // the arm has it when its attack starts (the press reaches the
            // scripts this frame). A held lock-on is kept.
            uintptr_t raz = 0, current = 0;
            unsigned current_flags = 0;
            if (lock_state_seh(&raz, &current, &current_flags))
            {
                log("body: melee #%u aim %+.0f deg from the head; locked on %08X, kept", n, off, (unsigned)current);
                return;
            }
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                raz = game ? *reinterpret_cast<const uintptr_t*>(game + 0x818C) : 0;
                current = raz ? *reinterpret_cast<const uintptr_t*>(raz + 0x80) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
                raz = 0;
            }
            if (!raz || !g_pick_target || !config().target_with_head || game_loading_screen())
            {
                log("body: melee #%u aim %+.0f deg from the head (no target pick)", n, off);
                return;
            }
            const uintptr_t picked = static_cast<uintptr_t>(
                pick_target_detour(reinterpret_cast<void*>(raz), nullptr, nullptr, nullptr, 0));
            if (picked != current)
                set_target_seh(raz, picked);
            log("body: melee #%u aim %+.0f deg from the head; target %08X (was %08X)", n, off, (unsigned)picked,
                (unsigned)current);
        }

        // While a swing's aim holds (first person, the body view's strafe):
        // Raz faced level at his target, or along the swing; the body's turn
        // to the head waits (body_pose_frame skips it).
        void melee_aim_hold_frame()
        {
            float pos[3], fwd[3], up[3];
            if (!read_raz(pos) || !read_raz_forward(fwd) || !read_raz_up(up))
                return;
            float want[3];
            memcpy(want, g_melee_aim.dir, sizeof(want));
            uintptr_t target = 0;
            __try
            {
                const uintptr_t game = *reinterpret_cast<const uintptr_t*>(0x78BC20);
                const uintptr_t raz = game ? *reinterpret_cast<const uintptr_t*>(game + 0x818C) : 0;
                target = raz ? *reinterpret_cast<const uintptr_t*>(raz + 0x80) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER)
            {
            }
            float tp[3];
            float to_target[3] = {};
            const bool have_target = target && entity_pos_seh(target, tp);
            if (have_target)
                for (int i = 0; i < 3; ++i)
                    to_target[i] = tp[i] - pos[i];
            // Both level about his up.
            auto level = [&](float v[3]) {
                const float d = v[0] * up[0] + v[1] * up[1] + v[2] * up[2];
                for (int i = 0; i < 3; ++i)
                    v[i] -= d * up[i];
                const float l = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                if (!(l > 1e-4f))
                    return false;
                for (int i = 0; i < 3; ++i)
                    v[i] /= l;
                return true;
            };
            if (!level(want) || !level(fwd))
                return;
            // His target, if it is far enough for its direction to mean
            // something (an enemy at his feet gave any direction, behind
            // too) and within the cone round the swing's way.
            if (have_target)
            {
                const float d = to_target[0] * up[0] + to_target[1] * up[1] + to_target[2] * up[2];
                float lv[3];
                for (int i = 0; i < 3; ++i)
                    lv[i] = to_target[i] - d * up[i];
                const float ll = sqrtf(lv[0] * lv[0] + lv[1] * lv[1] + lv[2] * lv[2]);
                const float cone = fmaxf(config().target_cone, 10.0f) + 10.0f;
                if (ll > 60.0f)
                {
                    for (int i = 0; i < 3; ++i)
                        lv[i] /= ll;
                    if (lv[0] * want[0] + lv[1] * want[1] + lv[2] * want[2] > cosf(cone * 0.0174533f))
                        memcpy(want, lv, sizeof(want));
                }
            }
            const float c = fwd[0] * want[0] + fwd[1] * want[1] + fwd[2] * want[2];
            if (c > 0.99995f)
                return;
            const float x[3] = { fwd[1] * want[2] - fwd[2] * want[1], fwd[2] * want[0] - fwd[0] * want[2],
                                 fwd[0] * want[1] - fwd[1] * want[0] };
            const float sn = x[0] * up[0] + x[1] * up[1] + x[2] * up[2];
            const float a = atan2f(sn, c);
            float rv[3] = { up[0] * a, up[1] * a, up[2] * a };
            raz_turn_seh(rotation_from_vector(rv));
            // The rotation's sense is checked, not assumed: if he turned
            // away, the other way, twice as far.
            float after[3];
            if (read_raz_forward(after) && level(after) &&
                after[0] * want[0] + after[1] * want[1] + after[2] * want[2] < c)
            {
                for (int i = 0; i < 3; ++i)
                    rv[i] *= -2.0f;
                raz_turn_seh(rotation_from_vector(rv));
            }
        }

        void target_install()
        {
            // push ebp; mov ebp, esp; and esp, -16
            static const unsigned char kPickBytes[] = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0 };
            if (!g_pick_target && game_is_supported_build())
                hook_install(reinterpret_cast<void*>(0x442860), reinterpret_cast<void*>(&pick_target_detour),
                             reinterpret_cast<void**>(&g_pick_target), kPickBytes, sizeof(kPickBytes),
                             "target picker (head)");
            // push ebp; mov ebp, esp; sub esp, 0xFC
            static const unsigned char kGatherBytes[] = { 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0xFC, 0x00, 0x00, 0x00 };
            if (!g_gather && game_is_supported_build())
                hook_install(reinterpret_cast<void*>(0x5F1630), reinterpret_cast<void*>(&gather_detour),
                             reinterpret_cast<void**>(&g_gather), kGatherBytes, sizeof(kGatherBytes),
                             "target candidates (head cone)");
        }
    }

    bool game_god_scale(float* raz_cm, float* scale, float* zone_m)
    {
        const PickZone z = g_pick_zone;
        if (!z.valid || !g_out.seat)
            return false;
        *raz_cm = z.raz_cm;
        *scale = z.scale;
        *zone_m = z.zone_m;
        return true;
    }

    bool game_pickup_zone(PickupZoneRoom* out)
    {
        const PickZone z = g_pick_zone;
        if (!z.valid || !g_out.seat)
            return false;
        out->points = z.points;
        for (unsigned i = 0; i < z.points; ++i)
        {
            memcpy(out->point[i], z.point[i], sizeof(out->point[i]));
            out->kind[i] = z.kind[i];
        }
        const float s = config().world_scale * (g_out.scale > 0.0f ? g_out.scale : 1.0f);
        // World -> seat -> room, as game_target_debug (a direction without
        // the seat's position).
        auto to_room = [&](const float w[3], bool point, float out3[3]) {
            float v[3], t[3];
            for (int k = 0; k < 3; ++k)
                v[k] = w[k] - (point ? g_out.pos[k] : 0.0f);
            for (int k = 0; k < 3; ++k)
                t[k] = g_out.rot[0][k] * v[0] + g_out.rot[1][k] * v[1] + g_out.rot[2][k] * v[2];
            out3[0] = t[0] / s;
            out3[1] = t[1] / s;
            out3[2] = -t[2] / s;
        };
        const float top[3] = { z.base[0] + z.up[0] * z.height, z.base[1] + z.up[1] * z.height,
                               z.base[2] + z.up[2] * z.height };
        const float ex[3] = { z.right[0] * s, z.right[1] * s, z.right[2] * s };
        const float ez[3] = { z.fwd[0] * s, z.fwd[1] * s, z.fwd[2] * s };
        to_room(z.base, true, out->bottom);
        to_room(top, true, out->top);
        to_room(ex, false, out->axis_x);
        to_room(ez, false, out->axis_z);
        out->radius = z.radius / s;
        out->state = z.state;
        return true;
    }

    bool game_target_debug(TargetDebugRoom* out)
    {
        TargetDebugWorld d;
        AcquireSRWLockShared(&g_target_dbg_lock);
        d = g_target_dbg;
        ReleaseSRWLockShared(&g_target_dbg_lock);
        out->count = 0;
        out->cone_deg = config().target_cone;
        // Shown while picks keep coming (the soft target re-picks often).
        if (!d.valid || !g_out.seat || GetTickCount64() - d.time > 500)
            return false;
        const float s = config().world_scale * (g_out.scale > 0.0f ? g_out.scale : 1.0f);
        for (unsigned i = 0; i < d.count; ++i)
        {
            float v[3];
            for (int k = 0; k < 3; ++k)
                v[k] = d.point[i][k] - g_out.pos[k];
            // World -> seat (the transpose of rot), then -> room (metres,
            // the inverse of blast_room_to_world).
            float t[3];
            for (int k = 0; k < 3; ++k)
                t[k] = g_out.rot[0][k] * v[0] + g_out.rot[1][k] * v[1] + g_out.rot[2][k] * v[2];
            out->room[i][0] = t[0] / s;
            out->room[i][1] = t[1] / s;
            out->room[i][2] = -t[2] / s;
            out->state[i] = d.entity[i] == d.picked && d.state[i] != 0 ? 2 : d.state[i];
        }
        out->count = d.count;
        return true;
    }

    namespace
    {

        void blast_install()
        {
            // push ebp; mov ebp, esp; sub esp, 0xF8
            static const unsigned char kAimBytes[] = { 0x55, 0x8B, 0xEC, 0x81, 0xEC, 0xF8, 0x00, 0x00, 0x00 };
            if (!g_blast_aim && game_is_supported_build())
                hook_install(reinterpret_cast<void*>(0x5F2DC0), reinterpret_cast<void*>(&blast_aim_detour),
                             reinterpret_cast<void**>(&g_blast_aim), kAimBytes, sizeof(kAimBytes),
                             "psi blast aim (head)");
            // push ebp; mov ebp, esp; sub esp, 0x5C
            static const unsigned char kFireBytes[] = { 0x55, 0x8B, 0xEC, 0x83, 0xEC, 0x5C };
            if (!g_blast_fire && game_is_supported_build())
                hook_install(reinterpret_cast<void*>(0x5F3520), reinterpret_cast<void*>(&blast_fire_detour),
                             reinterpret_cast<void**>(&g_blast_fire), kFireBytes, sizeof(kFireBytes),
                             "psi blast start (eyes)");
        }
    }

    std::string game_lua(const char* source)
    {
        if (!source || !*source)
            return "error usage: lua <source>";
        if (!game_is_supported_build())
            return "error unsupported game build";
        return lua_do_string_seh(source) ? "ok" : "error lua_dostring failed (astralathe.log has the message)";
    }

    // --- Levels (the overlay's Levels section) -------------------------------

    namespace
    {
        // The level-load autosave (FUN_00500100, the level loader, at
        // 0x500D78): save(this = *(game + 0x8C80), "Autosave", slot 0,
        // write 1), thiscall, the callee pops its 3 arguments (RET 0xC). Slot
        // 0 is always the autosave; manual saves are slots 1-6 (the save
        // menu's row + 1). The call becomes `add esp, 0xC` so the save is
        // skipped and the stack stays balanced.
        bool g_autosave_off = false;

        bool autosave_turn_off(const char* why)
        {
            if (g_autosave_off)
                return true;
            static const unsigned char expect[] = { 0xE8, 0x93, 0xD8, 0x04, 0x00 };   // call 0x54E610
            static const unsigned char write[] = { 0x83, 0xC4, 0x0C, 0x90, 0x90 };
            g_autosave_off = patch_code(0x500D78, expect, sizeof(expect), write, sizeof(write), "no autosave");
            if (g_autosave_off)
                log("levels: autosave off (%s)", why);
            return g_autosave_off;
        }

        const LevelEntry kLevels[] = {
            { "CAGP", "Whispering Rock (camp)" },
            { "BBA1", "Basic Braining" },
            { "SACU", "Sasha's Shooting Gallery" },
            { "MIFL", "Milla's Dance Party" },
            { "NIMP", "Brain Tumbler Experiment" },
            { "LOMA", "Lungfishopolis" },
            { "ASGR", "Thorney Towers (asylum grounds)" },
            { "MMI1", "The Milkman Conspiracy" },
            { "THMS", "Gloria's Theater" },
            { "WWMA", "Waterloo World" },
            { "BVES", "Black Velvetopia" },
            { "MCTC", "Meat Circus" },
        };

        // From debug/state.lua LoadDebugState('powers') (the debug menu's
        // All Powers): every power, kept in later loads by the saved
        // bUsedAllPowersCheat (LevelScript enableAppropriatePowers), and
        // blast / levitation / shield on empty buttons.
        const char kPowersLua[] =
            "if Global and Global.player then "
            "Global:saveGlobal('bUsedAllPowersCheat', 1) "
            "EnablePower(kPOWER_ALL) "
            "if GetMappedPower(kQUICKPICK_TRIGR) == kPOWER_NONE then MapPowerToButton(kPOWER_PSIBLAST, kQUICKPICK_TRIGR) end "
            "if GetMappedPower(kQUICKPICK_WHITE) == kPOWER_NONE then MapPowerToButton(kPOWER_LEVITATION, kQUICKPICK_WHITE) end "
            "if GetMappedPower(kQUICKPICK_BLACK) == kPOWER_NONE then MapPowerToButton(kPOWER_SHIELD, kQUICKPICK_BLACK) end "
            "end";

        // From LoadDebugState('globalitems') without its 1000 arrowheads:
        // the Dowsing Rod, Brainer and Sea Urchin Whistle exist only in
        // levels whose levelType is 'real' (the camp and the asylum), so this
        // runs again after each level load once asked for.
        const char kItemsLua[] =
            "if Global and Global.player and Global.levelScript then "
            "local p = Global.player "
            "local real = Global.levelScript.levelType == 'real' "
            "if p:isInInventory('duster') ~= 1 and p:isInInventory('CobwebDuster') ~= 1 then "
            "p:addToInventory(SpawnScript('Global.Collectibles.CobwebDuster', 'CobwebDuster', '', 1)) end "
            "if real and p:isInInventory('DowsingRod') ~= 1 then "
            "p:addToInventory(SpawnScript('Global.Collectibles.DowsingRod', 'DowsingRod', '', 1)) end "
            "if p:isInInventory('SmellingSalts') ~= 1 then "
            "p:addToInventory(SpawnScript('Global.Collectibles.SmellingSalts', 'SmellingSalts', '', 1)) end "
            "if real and p:isInInventory('Brainer') ~= 1 then "
            "p:addToInventory(SpawnScript('Global.Props.Brainer', 'Brainer', '', 1), 0, 1) end "
            "if real and p:isInInventory('SeaUrchinWhistle') ~= 1 then "
            "p:addToInventory(SpawnScript('AS.Props.AS_SeaUrchinWhistle', 'SeaUrchinWhistle', '', 1), 0, 1) end "
            "Global:saveGlobal('bHasMentalMagnet', 1) "
            "Global:saveGlobal('bCanChangePSIBallColor', 1) "
            "end";

        // Asked for from the overlay (whatever thread draws it), done in
        // game_frame: 1 + level index = jump, -1 = powers, -2 = items.
        volatile LONG g_level_request = 0;
        bool g_items_wanted = false;        // given again after each level load
        char g_items_level[32] = "";        // the level they were last given in
        unsigned g_items_settle = 0;        // frames the new level has been steady

        void levels_frame()
        {
            const LONG req = InterlockedExchange(&g_level_request, 0);
            const char* blocked = game_levels_blocked();
            if (req)
            {
                if (blocked)
                    log("levels: request %ld not done: %s", (long)req, blocked);
                // Every action first: the next level load would otherwise
                // autosave the jump, powers or items over the Autosave slot.
                else if (!autosave_turn_off(req > 0 ? "level jump" : req == -1 ? "all powers" : "global items"))
                    log("levels: request %ld not done: the autosave could not be turned off", (long)req);
                else if (req > 0 && req <= (LONG)(sizeof(kLevels) / sizeof(kLevels[0])))
                {
                    const LevelEntry& e = kLevels[req - 1];
                    // xLoadNewLevelImpl, not loadNewLevel: with
                    // Global.debugLevelLoads on (Astralathe's debug menu),
                    // loadNewLevel only shows "X: Load / Y: Beat / A: Cancel"
                    // and slows the game to 0.01. The impl fades, saves
                    // LastLevel and calls LoadNewLevel; from the real world
                    // into a mind it goes to the mind's lastSubLevel when one
                    // is saved.
                    char source[96];
                    sprintf_s(source, "Global.levelScript:xLoadNewLevelImpl('%s')", e.code);
                    const bool ok = lua_do_string_seh(source);
                    log("levels: jump from %s to %s (%s): %s", game_level_name(), e.code, e.name,
                        ok ? "ok" : "lua_dostring failed");
                }
                else if (req == -1)
                    log("levels: all powers in %s: %s", game_level_name(),
                        lua_do_string_seh(kPowersLua) ? "ok" : "lua_dostring failed");
                else if (req == -2)
                {
                    g_items_wanted = true;
                    strcpy_s(g_items_level, game_level_name());
                    log("levels: global items in %s: %s", g_items_level,
                        lua_do_string_seh(kItemsLua) ? "ok" : "lua_dostring failed");
                }
            }
            // Again in each level loaded later, once it has run a second.
            if (!g_items_wanted || blocked || game_controls_paused())
            {
                g_items_settle = 0;
                return;
            }
            const char* level = game_level_name();
            if (_stricmp(level, g_items_level) == 0)
                return;
            if (++g_items_settle < 60)
                return;
            g_items_settle = 0;
            strcpy_s(g_items_level, level);
            log("levels: global items again in %s: %s", level,
                lua_do_string_seh(kItemsLua) ? "ok" : "lua_dostring failed");
        }
    }

    const LevelEntry* game_levels(unsigned* count)
    {
        *count = (unsigned)(sizeof(kLevels) / sizeof(kLevels[0]));
        return kLevels;
    }

    const char* game_levels_blocked()
    {
        if (!game_is_supported_build())
            return "not the supported game build";
        if (game_loading_screen())
            return "a level is loading";
        const char* level = game_level_name();
        if (!level[0] || _stricmp(level, "STMU") == 0)
            return "load a save first (not from the main menu)";
        if (_stricmp(level, "CABU") == 0)
            return "the opening is playing";
        return nullptr;
    }

    void game_levels_request(int what)
    {
        InterlockedExchange(&g_level_request, what);
    }

    bool game_autosave_off()
    {
        return g_autosave_off;
    }
}
