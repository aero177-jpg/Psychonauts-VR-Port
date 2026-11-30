#pragma once
// Logging to psyvr.log, next to the game executable.
//
// The log is the only way to see what happened inside a 2006 game running
// under a headset, so it records what the mod actually did, not what it was
// configured to do.

namespace psyvr
{
    // Directory containing the running executable, with a trailing backslash.
    const wchar_t* exe_dir();

    void log_open();
    void log_close();
    void log(const char* fmt, ...);

    // So that a crash report says where it happened:
    // - name every call into the OpenXR runtime or DXVK while it runs, so the report
    //   says which one it was (a string literal; null = none);
    // - on an unhandled crash, log the fault (code, module + offset, that
    //   call) and write psyvr_crash.dmp, keeping the previous run's log and
    //   dump as .prev. Installed at Direct3DCreate9; whatever handler was
    //   there before still runs afterwards.
    void log_set_activity(const char* what);
    const char* log_get_activity();
    void log_install_crash_handler();
}
