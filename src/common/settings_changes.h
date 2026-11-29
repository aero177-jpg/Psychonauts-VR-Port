#pragma once
// Settings a mod update has to change in a psyvr.ini the player kept.
//
// The mod never rewrites the player's file: a key it does not find gets its
// default added, and everything else stays as the player left it. That keeps
// their choices, but a default that changed for a reason (a fix) would then
// never reach someone who updated over an older file. So psyvr.ini carries
// [meta] settings_version, and at start load_config applies, once, each
// change below that is newer than the file's number, then writes
// kSettingsVersion. A file without the key (0.1.1 and earlier) is 0; a fresh
// file is written at kSettingsVersion (release/psyvr.sample.ini), so it gets
// none.
//
// To change a default in a release: change it in psyvr.sample.ini and
// config.cpp, and if players who kept their file need it too, add a line here
// with the next number and raise kSettingsVersion (and settings_version in the
// sample; configtest checks they agree). `old_value`: the change is made only
// while the file still has that value (the old default), so a value the
// player chose themselves is kept; nullptr replaces whatever is there (only
// for a value known to break something). Each change is logged.

namespace psyvr
{
    struct SettingChange
    {
        int version;
        const wchar_t* section;
        const wchar_t* key;
        const wchar_t* old_value;   // nullptr = any value
        const wchar_t* new_value;
    };

    const int kSettingsVersion = 1;

    const SettingChange kSettingChanges[] = {
        // After 0.1.1: Sasha's Shooting Gallery joins the levels with the game's
        // own camera (horizon lock auto).
        {1, L"vr", L"horizon_lock_off_levels", L"STMU MM", L"STMU SACU MM"},
        // After 0.1.1: fast fades are off by default.
        {1, L"graphics", L"fast_fades", L"1", L"0"},
    };
}
