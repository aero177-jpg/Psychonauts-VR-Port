#pragma once
// Code sites that identify the game build the mod's addresses come from: the
// first 16 bytes of eleven functions spread over Psychonauts.exe's code,
// among them every game function the mod calls without checking it first
// (Lua's API, the key event). Read from the Steam build in memory once
// SteamStub had decrypted it (docs/findings.md 2026-11-29). Another copy
// (GOG, a DRM-free exe) whose code matches here is the same compile, so every
// fixed address holds; one that does not match is a different build.
//
// The installer (release/installer/psyvr_install.ps1, $CodeFingerprint) checks
// the same table in the exe on disk; test.bat checks the two lists are equal
// (tools/check_fingerprint.ps1). Bytes as hex, in memory order.

namespace psyvr
{
    struct CodeSite
    {
        unsigned va;
        const char* hex;    // 32 hex digits
    };

    const CodeSite kCodeFingerprint[] = {
        { 0x405470, "558BEC0FB6450C85C0746A8B4D080FB6" },   // key event (cdecl)
        { 0x4C15A0, "558BEC83EC48894DB88B4DB8E8DF4702" },
        { 0x4CDF20, "558BEC51894DFC8B45FCD940308BE55D" },
        { 0x56A7C0, "558BEC83EC0C8B450850E85147140083" },
        { 0x5C0C70, "558BEC83EC188B450850E8A1E20E0083" },
        { 0x600EB0, "558BEC81ECAC030000898DC0FCFFFF8B" },
        { 0x6024A0, "558BEC83E4F081EC980600005657898C" },
        { 0x6AF5C0, "558BEC8B45088B08C701010000008B55" },   // lua_pushnil
        { 0x6AF7B0, "558BEC83EC10837D0C00750E8B450850" },   // lua_pushstring
        { 0x6AFBF0, "558BEC518B45088B08894DFC8B550C52" },   // lua_setglobal
        { 0x6B0CA0, "558BEC83EC108B450C8945FC8B4DFC83" },   // lua_dostring
    };
}
