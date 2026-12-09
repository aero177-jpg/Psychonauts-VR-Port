#include "overlay.h"
#include "window.h"
#include "game_psy.h"

#include "../common/config.h"
#include "../common/log.h"
#include "../vr/hud.h"
#include "../vr/menu_pointer.h"
#include "../vr/vr_pad.h"
#include "../vr/vr_session.h"

#include "imgui.h"
#include "imgui_internal.h"     // the active widget's id (ImGuiContext::ActiveId)
#include "imgui_impl_dx9.h"
#include "imgui_impl_win32.h"

#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <windows.h>
#include <xinput.h>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg,
                                                             WPARAM wParam,
                                                             LPARAM lParam);

namespace psyvr
{
    namespace
    {
        const UINT kToggleKey = VK_INSERT;

        IDirect3DDevice9* g_device = nullptr;   // referenced by the backend
        HWND g_hwnd = nullptr;
        WNDPROC g_game_proc = nullptr;
        HHOOK g_hook = nullptr;
        bool g_unicode = false;
        bool g_ready = false;
        bool g_failed = false;
        bool g_open = false;

        // --- the panel in the headset (overlay_vr_frame) -------------------
        //
        // While VR is up the window is laid out in a square of this many
        // pixels (io.DisplaySize), filling it, and rendered into a texture
        // of that size, which goes into both eyes as a panel in the room.
        // The same draw data then goes to the desktop mirror at window
        // pixels, as without VR, so the mouse still lines up with it.
        const unsigned kPanelSize = 768;
        IDirect3DTexture9* g_panel = nullptr;
        IDirect3DSurface9* g_panel_surface = nullptr;
        bool g_panel_failed = false;
        bool g_panel_logged = false;
        // Where the panel was put in the room (panel space -> room, metres),
        // for which recentre and at what distance.
        Mat4 g_panel_to_room = Mat4::identity();
        bool g_panel_placed = false;
        unsigned g_panel_recenter = 0;
        float g_panel_distance = 0.0f;
        float g_panel_yaw = 0.0f;
        float g_panel_pitch = 0.0f;

        // This frame's ImGui frame has been built (by overlay_vr_frame), so
        // overlay_frame only draws it to the mirror; the window's client
        // size at the time, which the mirror scales from.
        bool g_frame_built = false;
        ImVec2 g_client_size(0.0f, 0.0f);
        // Set at the open edge: the frame after gives the controllers a
        // visible, focused first item to start from.
        bool g_just_opened = false;
        // A tab, and optionally a header in it, to show at the next frame
        // (control pipe `overlay open <tab>[/<header>]`); "" = none.
        char g_open_tab[48] = "";
        char g_open_header[48] = "";
        // The pointer on the panel last frame (feed_pointer).
        bool g_pointer_on = false;
        bool g_pointer_down = false;
        // Whichever was used last leads: the pointer once it has moved
        // kPointerLeadPixels from where it was at the last D-pad / left stick
        // move (or came onto the panel), the D-pad again at its next move.
        // While the pointer leads, an A press is its click (on the item under
        // it, as the trigger), not ImGui's activate (the focused item).
        const float kPointerLeadPixels = 12.0f;
        bool g_pointer_leads = false;
        float g_lead_x = 0.0f, g_lead_y = 0.0f;
        bool g_a_click = false;     // this A press is the pointer's click
        bool g_a_prev = false;

        // The controllers (vr_pad_menu_state) as ImGui sees them this frame.
        XINPUT_GAMEPAD g_pad{};
        // Buttons held when the overlay opened (or at the last frame): only
        // a fresh press counts, so the press that was in flight neither
        // activates the first item nor closes it again.
        WORD g_held_at_open = 0;
        WORD g_prev_buttons = 0;
        // The left stick as a D-pad (hysteresis, so a stick resting near the
        // threshold does not stutter): ImGui moves its focus with the D-pad
        // only; its left stick scrolls.
        WORD g_stick_dpad = 0;

        LRESULT call_game(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
        {
            return g_unicode ? CallWindowProcW(g_game_proc, hwnd, msg, wp, lp)
                             : CallWindowProcA(g_game_proc, hwnd, msg, wp, lp);
        }

        // In front of the game's window procedure. Closed, it only watches
        // for the toggle key. Open, the mouse and keyboard stop here: the
        // game recentres the cursor on every mouse move it sees, and would
        // act on every key typed into a field.
        //
        // Two places, because the game has two: its message loop may read
        // the queue itself (PeekMessage) and act before the window procedure
        // is ever called, so queued input is taken in a WH_GETMESSAGE hook,
        // which sees each message first and can blank it. The window
        // procedure is still replaced for what is sent, not queued, and as
        // the fallback if the hook cannot be installed.
        bool is_mouse(UINT msg)
        {
            return msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST;
        }

        bool is_key(UINT msg)
        {
            return msg == WM_KEYDOWN || msg == WM_KEYUP || msg == WM_CHAR ||
                   msg == WM_INPUT;
        }

        void set_open(bool open)
        {
            g_open = open;
            if (g_ready)
                ImGui::GetIO().MouseDrawCursor = g_open;
            window_block_game_mouse(g_open);
            log("overlay: %s", g_open ? "opened" : "closed");
        }

        // True if the message was the overlay's and the game must not see it.
        bool take_input(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
        {
            if (msg == WM_KEYDOWN && wp == kToggleKey)
            {
                if (!(lp & 0x40000000))
                    set_open(!g_open);
                return true;
            }
            if (!g_open || !g_ready || (!is_mouse(msg) && !is_key(msg)))
                return false;
            ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp);
            return true;
        }

        LRESULT CALLBACK overlay_get_message(int code, WPARAM wp, LPARAM lp)
        {
            MSG* msg = reinterpret_cast<MSG*>(lp);
            if (code >= 0 && wp == PM_REMOVE && msg && g_hwnd &&
                (msg->hwnd == g_hwnd || IsChild(g_hwnd, msg->hwnd)))
            {
                // Typed characters come from TranslateMessage, which the
                // game's loop will not reach for a blanked key.
                if (g_open && g_ready && msg->message == WM_KEYDOWN &&
                    msg->wParam != kToggleKey)
                    TranslateMessage(msg);
                if (take_input(msg->hwnd, msg->message, msg->wParam,
                               msg->lParam))
                    msg->message = WM_NULL;
            }
            return CallNextHookEx(g_hook, code, wp, lp);
        }

        LRESULT CALLBACK overlay_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
        {
            if (take_input(hwnd, msg, wp, lp))
                return 0;
            if (g_open && g_ready)
                ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp);
            return call_game(hwnd, msg, wp, lp);
        }

        bool init(IDirect3DSwapChain9* chain)
        {
            if (g_ready)
                return true;
            if (g_failed || !chain)
                return false;

            IDirect3DDevice9* device = nullptr;
            if (FAILED(chain->GetDevice(&device)) || !device)
                return false;

            HWND hwnd = window_handle();
            if (!hwnd)
            {
                D3DDEVICE_CREATION_PARAMETERS params{};
                if (SUCCEEDED(device->GetCreationParameters(&params)))
                    hwnd = params.hFocusWindow;
            }
            if (!hwnd || !IsWindow(hwnd))
            {
                device->Release();
                return false;       // no window yet; try again next frame
            }

            IMGUI_CHECKVERSION();
            ImGui::CreateContext();
            ImGuiIO& io = ImGui::GetIO();
            // Window positions are not kept: another imgui.ini beside the
            // game would be shared with any other ImGui tool loaded there.
            io.IniFilename = nullptr;
            io.LogFilename = nullptr;

            // Something more legible than the built-in bitmap font, if
            // Windows has it where it always has.
            wchar_t windir[MAX_PATH]{};
            char font[MAX_PATH * 3]{};
            if (GetWindowsDirectoryW(windir, MAX_PATH))
            {
                wchar_t wide[MAX_PATH]{};
                swprintf_s(wide, L"%s\\Fonts\\segoeui.ttf", windir);
                if (GetFileAttributesW(wide) != INVALID_FILE_ATTRIBUTES)
                    WideCharToMultiByte(CP_UTF8, 0, wide, -1, font,
                                        (int)sizeof(font), nullptr, nullptr);
            }
            if (!font[0] || !io.Fonts->AddFontFromFileTTF(font, 18.0f))
                io.Fonts->AddFontDefault();
            ImGui::StyleColorsDark();
            // Bigger targets for a hand-held ray (as the Underworld mod).
            ImGui::GetStyle().FramePadding = ImVec2(8.0f, 5.0f);
            ImGui::GetStyle().ItemSpacing = ImVec2(8.0f, 6.0f);

            if (!ImGui_ImplWin32_Init(hwnd) || !ImGui_ImplDX9_Init(device))
            {
                log("overlay: Dear ImGui would not start; no settings overlay");
                ImGui::DestroyContext();
                device->Release();
                g_failed = true;
                return false;
            }

            // The VR controllers navigate it (feed_gamepad). The Win32
            // backend's own XInput polling is compiled out (build.bat
            // IMGUI_IMPL_WIN32_DISABLE_GAMEPAD): it would read only a real
            // pad, and fight this feed over the same keys.
            io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
            io.BackendFlags |= ImGuiBackendFlags_HasGamepad;

            g_unicode = IsWindowUnicode(hwnd) != FALSE;
            g_game_proc = reinterpret_cast<WNDPROC>(g_unicode
                ? SetWindowLongPtrW(hwnd, GWLP_WNDPROC,
                                    reinterpret_cast<LONG_PTR>(&overlay_proc))
                : SetWindowLongPtrA(hwnd, GWLP_WNDPROC,
                                    reinterpret_cast<LONG_PTR>(&overlay_proc)));
            if (!g_game_proc)
            {
                log("overlay: could not get in front of the game's window "
                    "procedure; no settings overlay");
                ImGui_ImplDX9_Shutdown();
                ImGui_ImplWin32_Shutdown();
                ImGui::DestroyContext();
                device->Release();
                g_failed = true;
                return false;
            }

            g_device = device;      // the backend took its own reference
            device->Release();
            g_hwnd = hwnd;
            g_hook = SetWindowsHookExW(WH_GETMESSAGE, &overlay_get_message,
                nullptr, GetWindowThreadProcessId(hwnd, nullptr));
            if (!g_hook)
                log("overlay: no message hook (error %lu); input is taken at "
                    "the window procedure only", GetLastError());
            g_ready = true;
            log("overlay: settings overlay ready -- Insert opens it on the "
                "desktop window");
            return true;
        }

        void release_panel()
        {
            if (g_panel_surface)
                g_panel_surface->Release();
            if (g_panel)
                g_panel->Release();
            g_panel_surface = nullptr;
            g_panel = nullptr;
        }

        bool ensure_panel()
        {
            if (g_panel_surface)
                return true;
            if (g_panel_failed || !g_device)
                return false;
            const HRESULT hr = g_device->CreateTexture(kPanelSize, kPanelSize, 1,
                                                       D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8,
                                                       D3DPOOL_DEFAULT, &g_panel, nullptr);
            if (FAILED(hr) || !g_panel || FAILED(g_panel->GetSurfaceLevel(0, &g_panel_surface)))
            {
                log("overlay: could not create the %ux%u VR panel target (0x%08lX); the "
                    "settings overlay stays on the desktop only", kPanelSize, kPanelSize, hr);
                g_panel_failed = true;
                release_panel();
                return false;
            }
            return true;
        }

        // The open and close edges, seen once a frame by whichever of
        // overlay_vr_frame / overlay_frame runs first. set_open() may run
        // from the window procedure at any time; this is where the rest of
        // the mod hears of it.
        void sync_open()
        {
            static bool was_open = false;
            if (g_open == was_open)
                return;
            was_open = g_open;
            if (g_open)
            {
                g_just_opened = true;
                g_panel_placed = false;     // in front of the head again
                g_held_at_open = 0xFFFF;    // everything counts as held until let go
            }
            else
            {
                // Closed with the window's own close button too: give the
                // mouse back.
                ImGui::GetIO().MouseDrawCursor = false;
                window_block_game_mouse(false);
            }
            vr_pad_block_game(g_open);
        }

        // Once a frame while open: the controllers' pad, with presses that
        // began before the overlay opened masked until released. The menu
        // (Start) button closes it. False if it just closed.
        bool poll_pad()
        {
            XINPUT_GAMEPAD pad{};
            vr_pad_menu_state(&pad);
            g_held_at_open &= pad.wButtons;
            pad.wButtons &= ~g_held_at_open;
            const WORD pressed = pad.wButtons & ~g_prev_buttons;
            g_prev_buttons = pad.wButtons;
            if (pressed & XINPUT_GAMEPAD_START)
            {
                set_open(false);
                sync_open();
                return false;
            }

            // The left stick as a D-pad: in at 0.5, out at 0.3.
            const float lx = pad.sThumbLX / 32767.0f, ly = pad.sThumbLY / 32767.0f;
            const struct { WORD bit; float v; } dirs[] = {
                { XINPUT_GAMEPAD_DPAD_LEFT, -lx },  { XINPUT_GAMEPAD_DPAD_RIGHT, lx },
                { XINPUT_GAMEPAD_DPAD_DOWN, -ly },  { XINPUT_GAMEPAD_DPAD_UP, ly },
            };
            for (const auto& d : dirs)
            {
                if (d.v > 0.5f)
                    g_stick_dpad |= d.bit;
                else if (d.v < 0.3f)
                    g_stick_dpad &= ~d.bit;
            }
            g_pad = pad;
            return true;
        }

        // g_pad into ImGui. ImGui 1.91 moves its focus with the D-pad (and
        // tweaks an active slider with it) and scrolls with its left stick;
        // the Quest's controllers have no D-pad, so the left stick feeds the
        // D-pad keys (poll_pad) and the right stick ImGui's left-stick keys
        // (scrolling), as well as its own.
        void feed_gamepad(ImGuiIO& io)
        {
            io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
            WORD buttons = g_pad.wButtons | g_stick_dpad;
            if (g_a_click)
                buttons &= ~XINPUT_GAMEPAD_A;   // the pointer's click (feed_pointer)
            const struct { ImGuiKey key; WORD bit; } map[] = {
                { ImGuiKey_GamepadFaceDown, XINPUT_GAMEPAD_A },
                { ImGuiKey_GamepadFaceRight, XINPUT_GAMEPAD_B },
                { ImGuiKey_GamepadFaceLeft, XINPUT_GAMEPAD_X },
                { ImGuiKey_GamepadFaceUp, XINPUT_GAMEPAD_Y },
                { ImGuiKey_GamepadL1, XINPUT_GAMEPAD_LEFT_SHOULDER },
                { ImGuiKey_GamepadR1, XINPUT_GAMEPAD_RIGHT_SHOULDER },
                { ImGuiKey_GamepadDpadLeft, XINPUT_GAMEPAD_DPAD_LEFT },
                { ImGuiKey_GamepadDpadRight, XINPUT_GAMEPAD_DPAD_RIGHT },
                { ImGuiKey_GamepadDpadUp, XINPUT_GAMEPAD_DPAD_UP },
                { ImGuiKey_GamepadDpadDown, XINPUT_GAMEPAD_DPAD_DOWN },
                { ImGuiKey_GamepadBack, XINPUT_GAMEPAD_BACK },
            };
            for (const auto& m : map)
                io.AddKeyEvent(m.key, (buttons & m.bit) != 0);

            // Past XInput's own dead zone, 0..1 (as the Win32 backend does).
            const auto analog = [&io](ImGuiKey key, int v) {
                const float dead = (float)XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE;
                float n = ((float)v - dead) / (32767.0f - dead);
                n = n < 0.0f ? 0.0f : n > 1.0f ? 1.0f : n;
                io.AddKeyAnalogEvent(key, n > 0.1f, n);
            };
            const int rx = g_pad.sThumbRX, ry = g_pad.sThumbRY;
            analog(ImGuiKey_GamepadLStickLeft, -rx);
            analog(ImGuiKey_GamepadLStickRight, rx);
            analog(ImGuiKey_GamepadLStickUp, ry);
            analog(ImGuiKey_GamepadLStickDown, -ry);
            analog(ImGuiKey_GamepadRStickLeft, -rx);
            analog(ImGuiKey_GamepadRStickRight, rx);
            analog(ImGuiKey_GamepadRStickUp, ry);
            analog(ImGuiKey_GamepadRStickDown, -ry);
        }

        // Who leads (g_pointer_leads) and whether this A press is the
        // pointer's click. Before feed_gamepad and feed_pointer.
        void pointer_or_pad()
        {
            float x = 0.0f, y = 0.0f;
            bool down = false;
            const bool on = pointer_on_panel(&x, &y, &down);
            const WORD nav = (g_pad.wButtons & (XINPUT_GAMEPAD_DPAD_LEFT | XINPUT_GAMEPAD_DPAD_RIGHT |
                                                XINPUT_GAMEPAD_DPAD_UP | XINPUT_GAMEPAD_DPAD_DOWN)) |
                             g_stick_dpad;
            if (!on)
                g_pointer_leads = false;
            else if (nav)
            {
                g_pointer_leads = false;
                g_lead_x = x;
                g_lead_y = y;
            }
            else if (!g_pointer_on ||
                     (x - g_lead_x) * (x - g_lead_x) + (y - g_lead_y) * (y - g_lead_y) >
                         kPointerLeadPixels * kPointerLeadPixels)
                g_pointer_leads = true;

            const bool a = (g_pad.wButtons & XINPUT_GAMEPAD_A) != 0;
            if (!a)
                g_a_click = false;
            else if (!g_a_prev)
                g_a_click = on && g_pointer_leads;
            g_a_prev = a;
        }

        // The menu pointer (menu_pointer.h) on the panel is ImGui's mouse: its
        // position in panel pixels and the trigger (or A while the pointer
        // leads, pointer_or_pad) as the left button. Added after the Win32
        // backend's own mouse events, so it wins while it is on the panel;
        // when it leaves, the mouse is let go.
        void feed_pointer(ImGuiIO& io)
        {
            float x = 0.0f, y = 0.0f;
            bool down = false;
            if (pointer_on_panel(&x, &y, &down))
            {
                down = down || g_a_click;
                io.AddMouseSourceEvent(ImGuiMouseSource_Mouse);
                io.AddMousePosEvent(x, y);
                if (down != g_pointer_down)
                    io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
                g_pointer_on = true;
                g_pointer_down = down;
            }
            else if (g_pointer_on)
            {
                if (g_pointer_down)
                    io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
                io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
                g_pointer_on = false;
                g_pointer_down = false;
            }
        }

        // --- widgets ------------------------------------------------------
        //
        // None of these touches the Config. Each shows the current value,
        // and when the user changes it writes psyvr.ini and asks for the
        // live reload, which the game thread runs at its next frame
        // boundary (before the next overlay frame reads the value back).

        // Slider drags write at most this often; releasing always writes.
        const ULONGLONG kWriteIntervalMs = 100;
        ULONGLONG g_last_write = 0;

        bool write_due(bool force)
        {
            const ULONGLONG now = GetTickCount64();
            if (!force && now - g_last_write < kWriteIntervalMs)
                return false;
            g_last_write = now;
            return true;
        }

        void save_float(const wchar_t* section, const wchar_t* key, float v)
        {
            wchar_t text[32]{};
            swprintf_s(text, L"%.4g", v);
            config_save_setting(section, key, text);
            log("overlay: saved [%ls] %ls = %ls", section, key, text);
        }

        // The hovered or focused control's description, shown in the bar at
        // the bottom of the window (a tooltip under a laser would cover the
        // controls next to it; as the Underworld mod). Keep each to about
        // two lines there.
        const char* g_help_text = nullptr;
        float g_footer_height = 0.0f;

        // [overlay] show_advanced, set at the top of build_ui. Off: only the
        // settings a player who just wants to play would touch; the hidden
        // ones keep their values.
        bool g_adv = false;

        void help(const char* text)
        {
            if (text && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                g_help_text = text;
        }

        void warn_restart()
        {
            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "Restart the game to apply this.");
        }

        // `min_nonzero` is for the settings where 0 means off and anything
        // else has a floor (view_switch_hold, cull_fov_degrees): a value
        // between is snapped, so the file never holds one the loader would
        // warn about. `saved_per_shown`: for a slider that shows a multiple
        // of what the file holds (first person's world scale).
        void slider(const char* label, float current, float low, float high,
                    const char* format, const wchar_t* section,
                    const wchar_t* key, const char* tip,
                    float min_nonzero = 0.0f, bool logarithmic = false,
                    float saved_per_shown = 1.0f)
        {
            // While dragged, the slider keeps its own value: the loaded one
            // lags the drag by a frame.
            ImGuiStorage* store = ImGui::GetStateStorage();
            const ImGuiID id = ImGui::GetID(label);
            float v = ImGui::GetCurrentContext()->ActiveId == id ? store->GetFloat(id, current)
                                                 : current;
            ImGuiSliderFlags flags = ImGuiSliderFlags_AlwaysClamp;
            if (logarithmic)
                flags |= ImGuiSliderFlags_Logarithmic;
            const bool changed = ImGui::SliderFloat(label, &v, low, high,
                                                    format, flags);
            const bool done = ImGui::IsItemDeactivatedAfterEdit();
            store->SetFloat(id, v);
            if (min_nonzero > 0.0f)
            {
                if (v < min_nonzero * 0.5f)
                    v = 0.0f;
                else if (v < min_nonzero)
                    v = min_nonzero;
            }
            if ((changed || done) && write_due(done))
                save_float(section, key, v * saved_per_shown);
            help(tip);
        }

        // A distance multiplier where 0 means "unlimited" (lod_distance,
        // prop_distance): x1 (the game's own) at the left, larger to the
        // right, and the right end is the unlimited 0, so further right is
        // always more.
        void distance_slider(const char* label, float current, float high, const char* top_text,
                             const wchar_t* section, const wchar_t* key, const char* tip)
        {
            ImGuiStorage* store = ImGui::GetStateStorage();
            const ImGuiID id = ImGui::GetID(label);
            // A file value past the slider's end (the loader allows more)
            // shows just under it, not as unlimited.
            const float shown = current <= 0.0f ? high : current < high ? current : high - 0.1f;
            float v = ImGui::GetCurrentContext()->ActiveId == id ? store->GetFloat(id, shown) : shown;
            const bool changed = ImGui::SliderFloat(label, &v, 1.0f, high,
                                                    v >= high ? top_text : "x%.1f",
                                                    ImGuiSliderFlags_AlwaysClamp);
            const bool done = ImGui::IsItemDeactivatedAfterEdit();
            store->SetFloat(id, v);
            if ((changed || done) && write_due(done))
                save_float(section, key, v >= high ? 0.0f : v);
            help(tip);
        }

        void toggle(const char* label, bool current, const wchar_t* section,
                    const wchar_t* key, const char* tip)
        {
            bool v = current;
            if (ImGui::Checkbox(label, &v))
            {
                config_save_setting(section, key, v ? L"1" : L"0");
                log("overlay: saved [%ls] %ls = %d", section, key, v ? 1 : 0);
            }
            help(tip);
        }

        // A setting with a few named values 0..n-1.
        void choice(const char* label, int current, const char* const* names, int n,
                    const wchar_t* section, const wchar_t* key, const char* tip)
        {
            int v = current;
            if (ImGui::Combo(label, &v, names, n) && v != current)
            {
                wchar_t text[16]{};
                swprintf_s(text, L"%d", v);
                config_save_setting(section, key, text);
                log("overlay: saved [%ls] %ls = %d", section, key, v);
            }
            help(tip);
        }

        // The lit (chosen) button's colour.
        bool lit_button(const char* label, bool lit, float width)
        {
            if (lit)
                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.55f, 0.25f, 1.0f));
            const bool pressed = ImGui::Button(label, ImVec2(width, 0.0f));
            if (lit)
                ImGui::PopStyleColor();
            return pressed;
        }

        // The width of each of n buttons in a row as wide as a slider.
        float row_button_width(int n)
        {
            return (ImGui::CalcItemWidth() - ImGui::GetStyle().ItemInnerSpacing.x * (n - 1)) / n;
        }

        // A setting picked from named presets (one key, or two for a range):
        // "[Low][Medium][High] Label", laid out like a slider, the one in use
        // lit. The ini still takes any value; one that matches no preset lights
        // none and the label says "custom".
        struct FloatPreset
        {
            const char* name;
            float a, b;
        };

        void preset_choice(const char* label, float cur_a, float cur_b, const FloatPreset* p, int n,
                           const wchar_t* section, const wchar_t* key_a, const wchar_t* key_b, const char* tip)
        {
            int sel = -1;
            for (int i = 0; i < n; ++i)
                if (fabsf(cur_a - p[i].a) < 0.005f && (!key_b || fabsf(cur_b - p[i].b) < 0.005f))
                    sel = i;
            ImGui::PushID(label);
            const float w = row_button_width(n);
            const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
            for (int i = 0; i < n; ++i)
            {
                if (i)
                    ImGui::SameLine(0.0f, spacing);
                if (lit_button(p[i].name, i == sel, w) && i != sel)
                {
                    save_float(section, key_a, p[i].a);
                    if (key_b)
                        save_float(section, key_b, p[i].b);
                }
                help(tip);
            }
            ImGui::SameLine(0.0f, spacing);
            ImGui::AlignTextToFramePadding();
            ImGui::Text(sel >= 0 ? "%s" : "%s (custom)", label);
            help(tip);
            ImGui::PopID();
        }

        // --- Controller guide: what each Quest 3 (Touch) input does -----------
        // Built from [controls] and the gestures in vr_pad.cpp / dpad_gesture.h,
        // so it follows the settings as they change. Keep in step with them.
        // After the Tomb Raider: Legend mod's button layout.
        enum BindInput
        {
            BindLeftStick, BindLeftClick, BindMenu, BindX, BindY,
            BindLeftTrigger, BindLeftGrip,
            BindRightStick, BindRightClick, BindA, BindB,
            BindRightTrigger, BindRightGrip,
            BindBothSticks, BindRightMenu,
            BindCount
        };

        struct Binding
        {
            const char* input = nullptr;
            char brief[56] = {};    // the drawing's label ("" = unused)
            char full[300] = {};    // the table's text ("" = row hidden)
        };

        void append(char* dst, size_t size, const char* text)
        {
            const size_t len = strlen(dst);
            if (len + 1 < size)
                snprintf(dst + len, size - len, "%s", text);
        }

        // The pad buttons a physical control presses, from [controls]
        // ("A", "LB + L3"). Not Start (the pause text covers it), R3 (the
        // right stick click's gestures do) or anything on the D-pad modifier
        // (a modifier is not also a button).
        void pad_names(const ControlMap& m, ControlSource src, char* out, size_t size)
        {
            out[0] = 0;
            if (src == SrcNone || src == m.dpad_modifier)
                return;
            const struct { const char* name; ControlSource src; } list[] = {
                { "A", m.a }, { "B", m.b }, { "X", m.x }, { "Y", m.y },
                { "Back", m.back }, { "LB", m.lb }, { "RB", m.rb }, { "L3", m.l3 },
            };
            for (const auto& e : list)
                if (e.src == src)
                {
                    if (out[0])
                        append(out, size, " + ");
                    append(out, size, e.name);
                }
        }

        // view: 0 classic, 1 god mode, 2 first person.
        void describe(const Config& c, int view, ControlSource src, const char* input,
                      Binding& b)
        {
            const ControlMap& m = c.controls;
            char names[48];
            pad_names(m, src, names, sizeof(names));
            b.input = input;
            b.brief[0] = b.full[0] = 0;
            const auto part = [&](const char* brief, const char* full) {
                if (b.brief[0])
                    append(b.brief, sizeof(b.brief), ". ");
                append(b.brief, sizeof(b.brief), brief);
                if (b.full[0])
                    append(b.full, sizeof(b.full), " ");
                append(b.full, sizeof(b.full), full);
            };
            char t[200];
            if (src != SrcNone && src == m.dpad_modifier)
                part("D-pad: click, slide",
                     "Click, then slide the stick: D-pad (left = item wheel, up / down = "
                     "zoom). Pause then presses Back.");
            if (src != SrcNone && src == m.start)
            {
                if (c.overlay_vr_open_hold > 0.0f)
                {
                    snprintf(t, sizeof(t), "Pause. Hold %.1f s: this settings menu.",
                             c.overlay_vr_open_hold);
                    part("Pause. Hold: settings", t);
                }
                else
                    part("Pause", "Pause.");
            }
            if (src != SrcNone && src == m.r3)
            {
                const float hold = m.god_toggle_hold;
                if (view == 2)
                {
                    if (hold > 0.0f)
                    {
                        snprintf(t, sizeof(t), "Hold %.1f s: switch view (back to classic).", hold);
                        part("Hold: switch view", t);
                    }
                    else
                        part("-", "Nothing in this view.");
                }
                else
                {
                    const char* tap = "Tap: the camera glides back behind Raz.";
                    const char* push = view == 1
                        ? "Click and push: left / right = Raz's size, up / down = the seat's height."
                        : "Click and push: left / right = camera distance, up / down = view height.";
                    if (hold > 0.0f)
                    {
                        snprintf(t, sizeof(t), "%s Hold %.1f s: switch view (classic, god mode%s). %s",
                                 tap, hold, m.first_person_in_cycle ? ", first person" : "", push);
                        part("Tap: reset. Hold: view", t);
                    }
                    else
                    {
                        snprintf(t, sizeof(t), "%s %s", tap, push);
                        part("Tap: reset", t);
                    }
                }
            }
            if (names[0])
            {
                snprintf(t, sizeof(t), "Pad %s.", names);
                part(names, t);
            }
            if (!b.brief[0])
                part("-", "Nothing.");
        }

        void fixed(Binding& b, const char* input, const char* brief, const char* full)
        {
            b.input = input;
            snprintf(b.brief, sizeof(b.brief), "%s", brief);
            snprintf(b.full, sizeof(b.full), "%s", full);
        }

        void build_bindings(const Config& c, int view, Binding out[BindCount])
        {
            fixed(out[BindLeftStick], "Left stick", "Move", "Move.");
            describe(c, view, SrcLeftStick, "Left stick click", out[BindLeftClick]);
            describe(c, view, SrcLeftMenu, "Menu (left)", out[BindMenu]);
            describe(c, view, SrcLeftPrimary, "X", out[BindX]);
            describe(c, view, SrcLeftSecondary, "Y", out[BindY]);
            fixed(out[BindLeftTrigger], "Left trigger", "Lock on", "Pad LT: lock on.");
            describe(c, view, SrcLeftGrip, "Left grip", out[BindLeftGrip]);

            fixed(out[BindRightStick], "Right stick",
                  view == 1 ? "Turn / zoom" : view == 2 ? "Look" : "Camera",
                  view == 1 ? "Turn the view round Raz (left / right) and zoom (up / down)."
                  : view == 2 ? "Look round." : "Turn the camera.");
            describe(c, view, SrcRightStick, "Right stick click", out[BindRightClick]);
            describe(c, view, SrcRightPrimary, "A", out[BindA]);
            describe(c, view, SrcRightSecondary, "B", out[BindB]);
            fixed(out[BindRightTrigger], "Right trigger", "RT", "Pad RT.");
            describe(c, view, SrcRightGrip, "Right grip", out[BindRightGrip]);

            // [controls] sticks_menu: the second pause button (vr_pad.cpp).
            if (c.controls.sticks_menu)
            {
                char both[160];
                if (c.overlay_vr_open_hold > 0.0f)
                    snprintf(both, sizeof(both), "Pause. Hold %.1f s: this settings menu.", c.overlay_vr_open_hold);
                else
                    snprintf(both, sizeof(both), "Pause.");
                fixed(out[BindBothSticks], "Both stick clicks", "", both);
            }
            else
                fixed(out[BindBothSticks], "Both stick clicks", "", "Recentre the view.");
            describe(c, view, SrcRightMenu, "Menu (right)", out[BindRightMenu]);
            // Touch controllers have no right menu button.
            if (out[BindRightMenu].full[0] && strcmp(out[BindRightMenu].brief, "-") != 0)
                append(out[BindRightMenu].full, sizeof(out[BindRightMenu].full),
                       " (Touch has no right menu button.)");
            else
                out[BindRightMenu].full[0] = 0;
        }

        // A Quest 3 controller pair seen from above, drawn with ImGui shapes
        // and labelled from the bindings; sizes follow the font so it scales
        // with the window.
        void draw_controllers(const Binding b[BindCount])
        {
            const float s = ImGui::GetFontSize() / 13.0f;
            const float width = ImGui::GetContentRegionAvail().x;
            const float height = 228.0f * s;
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            // Opaque: the style's colours are see-through, and the shell's
            // overlapping shapes would show their seams.
            const auto opaque = [](ImGuiCol col, float shade) {
                ImVec4 v = ImGui::GetStyleColorVec4(col);
                return ImGui::ColorConvertFloat4ToU32(
                    ImVec4(v.x * shade, v.y * shade, v.z * shade, 1.0f));
            };
            const ImU32 body = opaque(ImGuiCol_FrameBg, 1.0f);
            const ImU32 part = opaque(ImGuiCol_Button, 0.8f);
            const ImU32 edge = ImGui::GetColorU32(ImGuiCol_Border, 2.0f);
            const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
            const ImU32 lead = ImGui::GetColorU32(ImGuiCol_TextDisabled);
            const float mid = p0.x + width * 0.5f;
            const float face_r = 40.0f * s;
            const float cy = p0.y + 76.0f * s;

            for (int hand = 0; hand < 2; ++hand)
            {
                // inner: +1 toward the other controller.
                const float inner = hand == 0 ? 1.0f : -1.0f;
                const float cx = mid - inner * 58.0f * s;
                const ImVec2 c(cx, cy);
                const auto at = [&](float dx, float dy) {
                    return ImVec2(cx + inner * dx * s, cy + dy * s);
                };

                // Under the shell: trigger at the front, grip on the inner
                // side of the handle.
                dl->AddRectFilled(ImVec2(cx - 14.0f * s, cy - face_r - 9.0f * s),
                                  ImVec2(cx + 14.0f * s, cy - face_r + 8.0f * s),
                                  part, 5.0f * s);
                const ImVec2 g0 = at(16.0f, 36.0f), g1 = at(27.0f, 66.0f);
                dl->AddRectFilled(ImVec2(fminf(g0.x, g1.x), g0.y),
                                  ImVec2(fmaxf(g0.x, g1.x), g1.y),
                                  part, 4.0f * s);

                // The shell: a round face and a tapering handle.
                const ImVec2 handle[4] = { at(-24.0f, 20.0f), at(24.0f, 20.0f),
                                           at(17.0f, 112.0f), at(-17.0f, 112.0f) };
                dl->AddConvexPolyFilled(handle, 4, body);
                dl->AddCircleFilled(at(0.0f, 112.0f), 17.0f * s, body);
                dl->AddCircleFilled(c, face_r, body, 48);
                dl->AddCircle(c, face_r, edge, 48, 1.0f);

                // Face, as the Quest 3: the stick toward the outside, the
                // two buttons toward the inside, the menu / Meta button
                // below the stick.
                const ImVec2 stick = at(-19.0f, -12.0f);
                dl->AddCircleFilled(stick, 13.0f * s, part, 24);
                dl->AddCircle(stick, 13.0f * s, edge, 24, 1.0f);
                dl->AddCircleFilled(stick, 7.0f * s, body, 16);
                const ImVec2 top_button = at(12.0f, -13.0f);
                const ImVec2 low_button = at(0.0f, 8.0f);
                const ImVec2 small_button = at(-23.0f, 14.0f);
                dl->AddCircleFilled(top_button, 7.5f * s, part, 20);
                dl->AddCircleFilled(low_button, 7.5f * s, part, 20);
                dl->AddCircleFilled(small_button, 3.5f * s, part, 12);
                const char* top_name = hand == 0 ? "Y" : "B";
                const char* low_name = hand == 0 ? "X" : "A";
                const ImVec2 tn = ImGui::CalcTextSize(top_name);
                dl->AddText(ImVec2(top_button.x - tn.x * 0.5f,
                                   top_button.y - tn.y * 0.5f), ink, top_name);
                const ImVec2 ln = ImGui::CalcTextSize(low_name);
                dl->AddText(ImVec2(low_button.x - ln.x * 0.5f,
                                   low_button.y - ln.y * 0.5f), ink, low_name);

                // Labels on the outer side, one row each, with a leader to
                // the part.
                struct Label { ImVec2 anchor; const char* text; };
                const Label labels[7] = {
                    { ImVec2(cx, cy - face_r - 5.0f * s),
                      b[hand == 0 ? BindLeftTrigger : BindRightTrigger].brief },
                    { top_button, b[hand == 0 ? BindY : BindB].brief },
                    { low_button, b[hand == 0 ? BindX : BindA].brief },
                    { stick, b[hand == 0 ? BindLeftStick : BindRightStick].brief },
                    { stick, b[hand == 0 ? BindLeftClick : BindRightClick].brief },
                    { small_button, hand == 0 ? b[BindMenu].brief : "System" },
                    { ImVec2((g0.x + g1.x) * 0.5f, (g0.y + g1.y) * 0.5f),
                      b[hand == 0 ? BindLeftGrip : BindRightGrip].brief },
                };
                static const char* const kPrefix[7] = { "Trigger: ", "",
                    "", "Stick: ", "Click: ", "", "Grip: " };
                const float column = cx - inner * (face_r + 14.0f * s);
                for (int i = 0; i < 7; ++i)
                {
                    char text[96];
                    snprintf(text, sizeof(text), "%s%s", kPrefix[i],
                             labels[i].text[0] ? labels[i].text : "-");
                    // Two lines when it does not fit beside the controller:
                    // split at the last space that fits.
                    const float room = inner > 0.0f
                        ? column - 3.0f * s - p0.x
                        : p0.x + width - column - 3.0f * s;
                    const char* split = nullptr;
                    if (ImGui::CalcTextSize(text).x > room)
                        for (const char* q = text; *q; ++q)
                            if (*q == ' ' &&
                                ImGui::CalcTextSize(text, q).x <= room)
                                split = q;
                    const float line = ImGui::GetTextLineHeight();
                    const float y = p0.y + (6.0f + i * 31.0f) * s;
                    const float lines = split ? 2.0f : 1.0f;
                    dl->AddLine(labels[i].anchor,
                                ImVec2(column + inner * 3.0f * s,
                                       y + line * lines * 0.5f), lead, 1.0f);
                    const char* parts[2][2] = { { text, split ? split : nullptr },
                                                { split ? split + 1 : nullptr,
                                                  nullptr } };
                    for (int k = 0; k < (split ? 2 : 1); ++k)
                    {
                        const char* from = parts[k][0];
                        const char* to = parts[k][1];
                        const float w = ImGui::CalcTextSize(from, to).x;
                        const float x = inner > 0.0f
                            ? column - 3.0f * s - w : column + 3.0f * s;
                        dl->AddText(ImVec2(x, y + k * line), ink, from, to);
                    }
                }
            }
            ImGui::Dummy(ImVec2(width, height));
        }

        void controls_guide(const Config& c)
        {
            static int view = -1;
            if (view < 0)
                view = c.god_mode ? 1 : 0;
            static const char* const kViews[] = { "Classic", "God mode", "First person" };
            ImGui::Combo("Show for", &view, kViews, 3);
            help("The right stick and its click differ per view. The game sees an Xbox pad; "
                 "remap in psyvr.ini [controls].");
            Binding b[BindCount];
            build_bindings(c, view, b);
            draw_controllers(b);
            if (ImGui::BeginTable("##bindings", 2,
                                  ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH |
                                  ImGuiTableFlags_SizingStretchProp))
            {
                ImGui::TableSetupColumn("Input", ImGuiTableColumnFlags_WidthFixed,
                                        ImGui::CalcTextSize("Right stick click  ").x);
                ImGui::TableSetupColumn("Action");
                ImGui::TableHeadersRow();
                for (int i = 0; i < BindCount; ++i)
                {
                    if (!b[i].input || !b[i].full[0])
                        continue;
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextUnformatted(b[i].input);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextWrapped("%s", b[i].full);
                }
                ImGui::EndTable();
            }
        }

        // --- the tabs --------------------------------------------------------
        //
        // One tab per task: View, First person, Gestures, God mode, HUD,
        // Controls, System. Each shows the everyday settings; with [overlay]
        // show_advanced (System tab) the fine tuning follows under them. What
        // has no control here (developer switches) is still in psyvr.ini.

        // A header in a tab; `overlay open <tab>/<header>` opens it.
        bool header(const char* label, ImGuiTreeNodeFlags flags = 0)
        {
            if (g_open_header[0] && !g_open_tab[0] && strcmp(g_open_header, label) == 0)
            {
                ImGui::SetNextItemOpen(true);
                ImGui::SetScrollHereY(0.0f);
                g_open_header[0] = 0;
            }
            return ImGui::CollapsingHeader(label, flags);
        }

        // The cinema screen ([theatre]): its mode as a row of buttons.
        void theatre_section(const Config& c)
        {
            ImGui::SeparatorText("Cutscene theatre");
            {
                static const char* const kModes[] = { "Off", "Cutscenes", "Always" };
                static const wchar_t* const kValues[] = { L"0", L"1", L"2" };
                static const char* const kTips[] = {
                    "Cutscenes play all around you. Videos and loading screens still use the "
                    "screen.",
                    "Cutscenes and scripted camera shots play on a floating 3D screen.",
                    "Gameplay plays on the screen too, with the game's own camera. Most "
                    "gestures are off then.",
                };
                const float w = row_button_width(3);
                const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
                ImGui::PushID("theatre_mode");
                for (int i = 0; i < 3; ++i)
                {
                    if (i)
                        ImGui::SameLine(0.0f, spacing);
                    if (lit_button(kModes[i], c.theatre_mode == i, w) && c.theatre_mode != i)
                    {
                        config_save_setting(L"theatre", L"mode", kValues[i]);
                        log("overlay: saved [theatre] mode = %d", i);
                    }
                    help(kTips[i]);
                }
                ImGui::SameLine(0.0f, spacing);
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted("Theatre");
                ImGui::PopID();
            }
            slider("Screen distance", c.theatre_distance, 0.3f, 50.0f, "%.2f m", L"theatre",
                   L"distance", "How far away the screen is. Recentre to bring it in front of you.",
                   0.0f, true);
            slider("Screen width", c.theatre_width_degrees, 10.0f, 150.0f, "%.0f deg", L"theatre",
                   L"width_degrees", "How wide the screen looks.");
            slider("3D depth", c.theatre_depth, 0.0f, 3.0f, "%.2f", L"theatre", L"depth",
                   "Strength of the 3D on the screen. 0 = flat, 1 = life size.");
            if (!g_adv)
                return;
            static const char* const kStyles[] = { "Screen", "Window" };
            choice("Theatre style", c.theatre_style, kStyles, 2, L"theatre", L"style",
                   "Screen: a fixed 3D picture. Window: leaning looks into the scene and round "
                   "its edges.");
            slider("Screen shape", c.theatre_aspect, 0.5f, 4.0f, "%.2f", L"theatre", L"aspect",
                   "Width : height. 1.33 = 4:3 (loading screens fit), 1.78 = 16:9.");
        }

        void view_tab(const Config& c)
        {
            {
                static const char* const kModes[] = { "Off", "Auto", "On" };
                static const wchar_t* const kModeNames[] = { L"off", L"auto", L"on" };
                int sel = c.horizon_lock >= 0 && c.horizon_lock <= 2 ? c.horizon_lock : 1;
                if (ImGui::Combo("Horizon lock", &sel, kModes, 3))
                {
                    config_save_setting(L"vr", L"horizon_lock", kModeNames[sel]);
                    log("overlay: saved [vr] horizon_lock = %ls", kModeNames[sel]);
                }
                help("Keeps the horizon level; look up and down with your head. Auto: off in "
                     "levels with their own gravity.");
            }
            if (g_adv)
                slider("Gravity level hold", c.horizon_lock_gravity_hold, 0.0f, 180.0f, "%.0f deg", L"vr",
                       L"horizon_lock_gravity_hold",
                       "Milkman Conspiracy: the horizon keeps the up Raz had at the last door or view "
                       "reset until his gravity turns this far from it. 0 = always follow his "
                       "gravity, 180 = hold until the next door or reset.");
            if (g_adv)
                toggle("Horizon lock sky", c.sky_lock, L"vr", L"sky_lock",
                       "Where horizon lock is off (gravity levels), the sky turns only left and "
                       "right, not with the camera's roll and tilt.");
            slider("Camera distance", c.chase_radius_scale, 0.1f, 3.0f, "x %.2f",
                   L"camera", L"chase_radius_scale",
                   "How far the camera follows behind Raz. In play: D-pad up / down, or hold the "
                   "right stick click and push left / right.");

            theatre_section(c);

            if (!g_adv)
                return;
            ImGui::SeparatorText("Advanced");
            slider("World scale (all views)", c.world_scale, 10.0f, 1000.0f, "%.0f", L"vr",
                   L"world_scale",
                   "Base scale for every view, in game units per metre (100 = life size). Higher "
                   "= smaller world.", 0.0f, true);
            toggle("Camera shake", c.camera_shake, L"camera", L"camera_shake",
                   "The game's shake on landings and explosions. Uncomfortable in VR. Applies "
                   "at the next level load.");
            toggle("Reduce underwater effects", c.reduce_underwater, L"graphics", L"reduce_underwater_effects",
                   "Lair of the Lungfish: a fainter shimmer over the view with the camera out in the water, "
                   "and a lighter one inside the air bubble. Off: the game's own strength.");
            toggle("First person in view switch", c.controls.first_person_in_cycle, L"controls",
                   L"first_person_in_cycle",
                   "Holding the right stick click switches views: classic, god mode, and first "
                   "person if this is on.");
            slider("View switch hold", c.controls.god_toggle_hold, 0.0f, 3.0f, "%.1f s",
                   L"controls", L"god_toggle_hold",
                   "How long to hold the right stick click to switch views. 0 = no switching.");
            slider("View glide", c.controls.view_transition_seconds, 0.0f, 2.0f, "%.2f s",
                   L"controls", L"view_transition_seconds",
                   "Time to glide from one view to the next. 0 = cut.");
            slider("Cull field of view", c.cull_fov_degrees, 0.0f, 179.0f, "%.0f deg", L"vr",
                   L"cull_fov_degrees",
                   "How wide the game draws. Raise it if things pop in at the edges. 0 = the "
                   "game's own. Lowering it may wait for a level load.", 10.0f);
            slider("Start menu zoom", c.start_menu_zoom, 0.0f, 5.0f, "%.2f m",
                   L"camera", L"start_menu_zoom",
                   "Brings the start menu's scene closer (also: right stick up / down there).");
            slider("Start menu near limit", c.start_menu_near_limit, 0.0f, 10.0f, "%.1f m",
                   L"camera", L"start_menu_near_limit",
                   "Keeps the start menu's floating layers at least this far away. 0 = off.");
        }

        // First person in Raz's body ([body]).
        void first_person_tab(const Config& c)
        {
            const BodyPreset preset = config_body_preset(c.body_arms);
            const bool body = c.controls.first_person_body;
            const bool full = preset == BodyPresetFull;
            {
                const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
                const float w = row_button_width(2);
                if (lit_button("Full body", body && full, w))
                {
                    config_select_body_preset(BodyPresetFull);
                    log("overlay: first-person preset full body");
                }
                help("You see Raz's body below you.");
                ImGui::SameLine(0.0f, spacing);
                if (lit_button("Hands only", body && !full, w))
                {
                    config_select_body_preset(BodyPresetHands);
                    log("overlay: first-person preset hands only");
                }
                help("Only his gloves, at your controllers, in a smaller world seen from higher up.");
                ImGui::SameLine(0.0f, spacing);
                if (ImGui::Button("Reset preset"))
                {
                    config_reset_body_preset();
                    log("overlay: first-person preset reset");
                }
                help("Puts this preset's scale, height, hands, body turn and lean back to the "
                     "defaults. Each preset keeps its own changes.");
            }
            if (!body)
                ImGui::TextWrapped("Using the game's own first-person look (no body). Pick a "
                                   "preset to play in Raz's body.");

            toggle("Raz's height", c.body_raz_height, L"body", L"raz_height",
                   "On: your eyes are in Raz's own head and the world scale changes to match, so "
                   "you feel as tall, and psi blasts and eye effects line up.");
            // With Raz's height the eyes are his (107) and the world scale is
            // lowered by as much (god_frame.cpp): show what is in use.
            const bool raz = c.body_raz_height && c.body_eye_height > 1.0f;
            const float k = raz ? kRazEyeHeight / c.body_eye_height : 1.0f;
            slider("World scale (first person)", c.body_scale * k, 0.5f * k, 3.0f * k, "%.2f x",
                   L"body", L"world_scale",
                   "How many times smaller than life the world is in first person. At 1 it feels "
                   "large (Raz's eyes are at 1.07 m).", 0.0f, false, 1.0f / k);
            if (raz)
            {
                float eyes = kRazEyeHeight;
                ImGui::BeginDisabled();
                ImGui::SliderFloat("Eye height", &eyes, 50.0f, 220.0f, "%.0f (Raz's)");
                ImGui::EndDisabled();
                help("Raz's own eyes. Turn off Raz's height to set your own.");
            }
            else
                slider("Eye height", c.body_eye_height, 50.0f, 220.0f, "%.0f", L"body",
                       L"eye_height", "Your eyes above Raz's feet (100 = 1 m at his size).");
            // The hands follow the controllers: hands only, or IK arms.
            if (c.body_arms != 0)
                slider("Hand size", c.body_hand_scale, 0.4f, 2.0f, "%.2f x", L"body", L"hand_scale",
                       "The size of Raz's hands.");
            slider("Body turn deadzone", c.body_turn_deadzone, 0.0f, 90.0f, "%.0f deg", L"body",
                   L"turn_deadzone", "How far you turn your head before his body follows.");
            toggle("Hide invisibility eye glow", c.body_hide_eye_glow, L"body", L"hide_eye_glow",
                   "Hides the glow at Raz's eyes while he is invisible, which would sit in "
                   "your face.");
            if (full)
            {
                bool ik = c.body_arms == 2;
                if (ImGui::Checkbox("IK arms", &ik))
                {
                    config_save_setting(L"body", L"arms", ik ? L"2" : L"0");
                    log("overlay: saved [body] arms = %d", ik ? 2 : 0);
                }
                help("His whole arms reach for your controllers. Off: the game's arm animation.");
            }

            if (!g_adv)
                return;
            ImGui::SeparatorText("Advanced");
            toggle("Raz turns with your head", c.body_turn_raz, L"body", L"turn_raz",
                   "Raz faces where you look, so attacks and lock-on go that way. Walking "
                   "doesn't turn him around: he strafes and steps back, as with lock-on held.");
            slider("Body turn time", c.body_turn_seconds, 0.0f, 2.0f, "%.2f s", L"body",
                   L"turn_seconds", "How quickly his body catches up. 0 = at once.");
            toggle("Lock on follows gaze", c.lock_follows_gaze, L"body", L"lock_follows_gaze",
                   "While lock-on is held, it moves to the target you look at. Off: it stays on "
                   "its target until you flick the right stick.");
            if (!full && !c.body_raz_height)
                toggle("Raise his head to your eyes", c.body_raise_head, L"body", L"raise_head",
                       "Moves Raz's hidden head up to your eyes so the psi blast starts there. "
                       "Nothing drawn changes.");
            // These place the drawn body, which hands only does not show.
            if (full)
            {
                slider("Eye forward", c.body_eye_forward, -20.0f, 50.0f, "%.0f", L"body",
                       L"eye_forward", "Your eyes in front of his neck. More puts his body further back.");
                toggle("Body follows your lean", c.body_follow_lean, L"body", L"follow_lean",
                       "His body slides under your head as you lean. Off: leaning moves only "
                       "your eyes.");
            }
        }

        // One gesture's on / off, in the guide's two columns. The label is
        // "what Raz does: what you do".
        void gesture(const char* label, bool current, const wchar_t* key, const char* tip)
        {
            toggle(label, current, L"body", key, tip);
        }

        // Hand and head gestures ([body]); they work in every view. The
        // toggles are also the player's list of what there is to do.
        void gestures_tab(const Config& c)
        {
            if (ImGui::BeginTable("##gestures", 2, ImGuiTableFlags_SizingStretchSame))
            {
                ImGui::TableNextColumn();
                ImGui::SeparatorText("Attacks");
                gesture("Melee: right hand swat", c.swat_melee, L"swat_melee",
                        "Swat your right hand inward, across you, for a melee attack.");
                gesture("Push: both hands forward", c.push_melee, L"push_melee",
                        "Push both hands forward: Raz's two-hand push.");
                gesture("Ground pound: double jump, hands down", c.pound_melee, L"pound_melee",
                        "Mid double jump, push both hands down.");
                ImGui::SeparatorText("Movement");
                gesture("Float: right hand overhead, in air", c.raise_float, L"raise_float",
                        "In the air, hold your right hand above your head to float down.");
                gesture("Levitation: hands down, standing", c.levitate_push, L"levitate_push",
                        "On the ground, push both hands down to get on the Levitation ball; again "
                        "to get off.");

                ImGui::TableNextColumn();
                ImGui::SeparatorText("Talk and powers");
                gesture("Interact (Y): left temple tap", c.tap_interact, L"tap_interact",
                        "Tap the side of your headset with your left hand to talk or interact.");
                gesture("Clairvoyance: right temple tap (lock on)", c.tap_clairvoyance, L"tap_clairvoyance",
                        "Locked on, tap your right temple and keep your hand there a moment; again "
                        "to stop.");
                gesture("Firestarting: left arm out (lock on)", c.fire_outstretch, L"fire_outstretch",
                        "Locked on, hold your left arm out for Firestarting; pull it back to stop.");
                gesture("Psi Shield: spread hands", c.shield_spread, L"shield_spread",
                        "Sweep both hands apart, out to your sides, for the Psi Shield; keep them "
                        "apart to hold it, bring them together to drop it.");
                ImGui::SeparatorText("Aiming");
                gesture("Psi Blast: aim by looking", c.blast_with_head, L"blast_with_head",
                        "A psi blast with no target goes where you look (not in the classic view "
                        "with horizon lock off).");
                if (g_adv)
                    gesture("Targets: pick by looking", c.target_with_head, L"target_with_head",
                            "In first person, lock-on and the blue glow of who you can talk to go to "
                            "what you look at, not where Raz's body faces. Nearer things still count "
                            "for more.");
                gesture("Telekinesis: aim by hand", c.tk_hand_aim, L"tk_hand_aim",
                        "While holding something with telekinesis, point your hand where to "
                        "throw: further out = further.");
                ImGui::EndTable();
            }
            if (g_adv && c.target_with_head)
            {
                slider("Target cone", c.target_cone, 0.0f, 45.0f, "%.0f deg", L"body", L"target_cone",
                       "How far from the middle of your view a target can be picked; nearer the middle "
                       "counts for more. 0 = no cone.");
                toggle("Show target markers", c.debug_show_targets, L"debug", L"show_targets",
                       "Debug: a ring the size of the cone, and a dot on each target: green picked, "
                       "yellow in the cone, red left out, white the game's own choice.");
            }

            ImGui::SeparatorText("Sensitivity and reach");
            // Sensitivity: the speed (m/s) a gesture needs, so High is the
            // lowest. Medium is the default. From a headset session's peaks
            // (Virtual Desktop, 2026-12-02): swats 3.1 .. 5.9 m/s, most 3.7
            // .. 4.2, and High at 3.2 still took some unmeant ones; pushes
            // 2.3 .. 3.0 (docs/findings.md).
            static const FloatPreset kSwat[] = { { "Low", 5.5f, 0 }, { "Medium", 4.2f, 0 },
                                                 { "High", 3.2f, 0 } };
            preset_choice("Swat", c.swat_speed, 0, kSwat, 3, L"body", L"swat_speed", nullptr,
                          "High: gentler swats count, with more false hits.");
            static const FloatPreset kPush[] = { { "Low", 4.2f, 0 }, { "Medium", 3.5f, 0 },
                                                 { "High", 2.9f, 0 } };
            preset_choice("Push", c.push_speed, 0, kPush, 3, L"body", L"push_speed", nullptr,
                          "For pushes forward and down. High: gentler pushes count, with more "
                          "false hits.");
            static const FloatPreset kFire[] = { { "Near", 0.40f, 0 }, { "Medium", 0.50f, 0 },
                                                 { "Far", 0.60f, 0 } };
            preset_choice("Fire arm", c.fire_reach, 0, kFire, 3, L"body", L"fire_reach", nullptr,
                          "How far out your arm must be for Firestarting. Near suits shorter arms.");
            static const FloatPreset kTk[] = { { "Near", 0.10f, 0.40f }, { "Medium", 0.15f, 0.55f },
                                               { "Far", 0.20f, 0.70f } };
            preset_choice("Telekinesis", c.tk_aim_near, c.tk_aim_far, kTk, 3, L"body",
                          L"tk_aim_near", L"tk_aim_far",
                          "How far your hand reaches for the shortest and longest throw. Near suits "
                          "shorter arms.");
            static const char* const kHands[] = { "Left", "Right" };
            choice("Telekinesis hand", c.tk_aim_hand, kHands, 2, L"body", L"tk_aim_hand",
                   "Which hand aims the throw.");

            ImGui::SeparatorText("Your hands");
            static const char* const kShowHands[] = { "None", "Raz's gloves", "Hand model" };
            choice("Hands in other views", c.show_hands, kShowHands, 3, L"body", L"show_hands",
                   "What shows at your controllers in classic and god mode: Raz's gloves, or "
                   "translucent hands of your real size whose fingers follow the controller.");
            if (c.show_hands == 1)
                slider("Glove size", c.show_hands_scale, 0.2f, 1.0f, "%.2f x", L"body",
                       L"show_hands_scale", "Their size in classic and god mode.");
            if (c.show_hands == 2)
                slider("Model opacity", c.ghost_hands_opacity, 0.05f, 1.0f, "%.2f", L"body",
                       L"ghost_hands_opacity", "How solid the hand model is.");

            if (!g_adv)
                return;
            ImGui::SeparatorText("Advanced");
            toggle("Melee: left hand swat too", c.swat_left, L"body", L"swat_left",
                   "Swat your left hand inward for his left chop.");
            toggle("Each gesture its own move", c.melee_force_step, L"body", L"melee_force_step",
                   "Each gesture plays its matching attack. Off: the game's combo order.");
            slider("Strike time", c.melee_strike_ms, 0.0f, 300.0f, "%.0f ms", L"body",
                   L"melee_strike_ms",
                   "Speeds up the wind-up so the hit lands this soon. 0 = the game's timing.");
            slider("Swat cone", c.swat_cone, 5.0f, 90.0f, "%.0f deg", L"body", L"swat_cone",
                   "How far off straight inward a swat may move.");
            slider("Swat palm", c.swat_palm_cone, 10.0f, 180.0f, "%.0f deg", L"body",
                   L"swat_palm_cone",
                   "How far off inward your palm may face (180 = any). Stops pushes counting.");
            slider("Swat cooldown", c.swat_cooldown, 0.0f, 3.0f, "%.2f s", L"body",
                   L"swat_cooldown", "Pause before the next swat can count.");
            slider("Swat press", c.swat_press, 0.02f, 1.0f, "%.2f s", L"body", L"swat_press",
                   "How long the attack button is held.");
            slider("Tap distance", c.tap_distance, 0.08f, 0.30f, "%.2f m", L"body",
                   L"tap_distance",
                   "How near your head a tap must come. Larger is easier, with more false taps.");
            slider("Clairvoyance hold time", c.tap_hold_seconds, 0.5f, 5.0f, "%.1f s", L"body",
                   L"tap_hold_seconds", "How long your hand stays at the headset.");
            slider("Telekinesis smoothing", c.tk_aim_smooth, 0.0f, 0.5f, "%.2f s", L"body",
                   L"tk_aim_smooth", "How softly the throw aim follows your hand. 0 = at once.");
        }

        void god_tab(const Config& c)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("A tabletop view with Raz a few centimetres tall. Right stick "
                               "turns and zooms; click it and push to resize Raz or raise your seat.");
            ImGui::PopStyleColor();
            slider("Raz height", c.god_raz_height_cm, 1.0f, 125.0f, "%.0f cm", L"god",
                   L"raz_height_cm", "How tall Raz looks. Smaller = a bigger world.", 0.0f, true);
            slider("Seat distance", c.god_distance, 0.05f, 5.0f, "%.2f m", L"god",
                   L"distance", "How far back you sit.", 0.0f, true);
            slider("Seat height", c.god_height, -1.0f, 5.0f, "%.2f m", L"god",
                   L"height", "How high you sit.");
            toggle("Pick Raz up (experimental)", c.god_pickup, L"god", L"pickup",
                   "Grip with your hand touching him to lift him; he turns with your hand. Let go to drop him, or let go mid-swing to throw him.");
            // Throw strength: [god] throw_scale (Advanced has the slider).
            // Limb looseness ([god] ragdoll) is in the ini only (user
            // 2026-12-08: settled at 0.41, the default).
            static const FloatPreset kThrow[] = { { "Toss", 0.5f, 0 }, { "Throw", 1.0f, 0 },
                                                  { "Launch", 2.0f, 0 } };
            if (c.god_pickup)
                preset_choice("Throw strength", c.god_throw_scale, 0, kThrow, 3, L"god", L"throw_scale", nullptr,
                              "How far a throw sends him. Throw: as fast as your hand moved.");
            if (c.god_pickup)
                toggle("Hand platform", c.god_palm, L"god", L"palm",
                       "He can stand on your upturned open hand: let him go over it, or bring it up under "
                       "his feet. Turn it over to drop him.");
            if (c.god_pickup && c.god_palm)
                slider("Palm tip angle", c.god_palm_tip_deg, 10.0f, 80.0f, "%.0f deg", L"god", L"palm_tip_deg",
                       "How far your palm can tilt from level before he falls off it.");
            if (c.god_pickup)
                slider("Tumble", c.god_throw_spin, 0.0f, 3.0f, "%.2f", L"god", L"throw_spin",
                       "How much a throw spins him in the air. 0 = none.");
            {
                float cm = 0.0f, scale = 0.0f, zone = 0.0f;
                if (c.god_pickup && game_god_scale(&cm, &scale, &zone))
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                    ImGui::Text("Now: Raz looks %.0f cm tall (world %.2fx smaller), grab zone %.2f m", cm, scale, zone);
                    ImGui::PopStyleColor();
                }
            }
            if (!g_adv)
                return;
            ImGui::SeparatorText("Advanced");
            toggle("Show grab zone", c.god_pickup_show_zone, L"god", L"pickup_show_zone",
                   "Rings round him (white, green with a hand in it, yellow while held) and dots on the points of your hands that touch him (green the one in use, yellow a palm).");
            if (c.god_pickup)
                slider("Throw strength", c.god_throw_scale, 0.0f, 3.0f, "%.2f", L"god", L"throw_scale",
                       "A throw's speed times this. 1 = as fast as your hand.");
            slider("Grab zone", c.god_pickup_zone, 0.1f, 2.0f, "%.2f m", L"god", L"pickup_zone",
                   "How far round his body a hand can grab him, at his size. With gates set (below) the zone follows them as he is resized. Inside it that controller is the pick-up's, not the game's.");
            // Debug (user 2026-12-09): gates for the grab zone by world
            // scale. Each button keeps the Grab zone above with the scale he
            // is shown at now; the zone then follows the set gates.
            {
                float cm = 0.0f, scale = 0.0f, zone = 0.0f;
                const bool have = game_god_scale(&cm, &scale, &zone);
                static const char* const kName[3] = { "small", "medium", "large" };
                static const wchar_t* const kKey[3] = { L"small", L"medium", L"large" };
                const float w = row_button_width(3);
                for (int i = 0; i < 3; ++i)
                {
                    if (i)
                        ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
                    char label[48];
                    sprintf_s(label, "Set %s##gate%d", kName[i], i);
                    if (ImGui::Button(label, ImVec2(w, 0.0f)) && have)
                    {
                        wchar_t key[48];
                        swprintf_s(key, L"zone_%s_scale", kKey[i]);
                        save_float(L"god", key, scale);
                        swprintf_s(key, L"zone_%s_m", kKey[i]);
                        save_float(L"god", key, c.god_pickup_zone);
                        log("overlay: grab zone gate %s = %.2f m at world scale %.2f (Raz %.0f cm)", kName[i],
                            c.god_pickup_zone, scale, cm);
                    }
                    help("Debug: keeps Grab zone with the size Raz is shown at now. The zone then follows "
                         "the gates set as he is resized.");
                }
                ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
                ImGui::AlignTextToFramePadding();
                ImGui::Text("Grab zone gates");
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                for (int i = 0; i < 3; ++i)
                    if (c.god_zone_gate_scale[i] > 0.0f)
                        ImGui::Text("  %s: %.2f m at %.2fx (Raz %.0f cm)", kName[i], c.god_zone_gate_m[i],
                                    c.god_zone_gate_scale[i], 125.0f / c.god_zone_gate_scale[i]);
                    else
                        ImGui::Text("  %s: not set", kName[i]);
                ImGui::PopStyleColor();
                if (ImGui::Button("Clear gates"))
                {
                    for (int i = 0; i < 3; ++i)
                    {
                        wchar_t key[48];
                        swprintf_s(key, L"zone_%s_scale", kKey[i]);
                        save_float(L"god", key, 0.0f);
                        swprintf_s(key, L"zone_%s_m", kKey[i]);
                        save_float(L"god", key, 0.0f);
                    }
                    log("overlay: grab zone gates cleared");
                }
            }
            if (c.god_palm)
                slider("Palm height", c.god_palm_lift_cm, 0.0f, 6.0f, "%.1f cm", L"god", L"palm_lift_cm",
                       "How far above the middle of your palm his feet stand (real cm). Raise it if he sinks into your hand.");
            slider("Leash", c.god_leash, 0.0f, 3.0f, "%.2f m", L"god", L"leash",
                   "How far Raz walks before your seat follows. 0 = always on him.");
            slider("Leash height", c.god_leash_height, 0.0f, 2.0f, "%.2f m", L"god",
                   L"leash_height", "The same, up and down.");
            slider("Turn speed", c.god_turn_speed, 0.0f, 360.0f, "%.0f deg/s", L"god",
                   L"turn_speed", "How fast the right stick turns the view.");
        }

        // This settings window in the headset.
        void panel_section(const Config& c)
        {
            slider("Panel distance", c.overlay_vr_distance, 0.3f, 5.0f, "%.2f m",
                   L"overlay", L"vr_distance", "How far away this window floats.");
            slider("Panel width", c.overlay_vr_width_degrees, 10.0f, 120.0f,
                   "%.0f deg", L"overlay", L"vr_width_degrees", "How wide this window looks.");
            if (!g_adv)
                return;
            slider("Panel to the left", c.overlay_vr_yaw_degrees, -90.0f, 90.0f,
                   "%.0f deg", L"overlay", L"vr_yaw_degrees",
                   "Degrees left of straight ahead (negative = right).");
            slider("Panel up", c.overlay_vr_pitch_degrees, -60.0f, 60.0f,
                   "%.0f deg", L"overlay", L"vr_pitch_degrees",
                   "Degrees above straight ahead (negative = below).");
            slider("Hold to open", c.overlay_vr_open_hold, 0.0f, 3.0f, "%.1f s", L"overlay",
                   L"vr_open_hold",
                   "Hold the left menu button (or both stick clicks, see Controls) this long to "
                   "open this window. 0 = only the Insert key.");
        }

        void hud_tab(const Config& c)
        {
            ImGui::SeparatorText("In-game HUD");
            slider("HUD distance", c.hud_distance, 0.1f, 100.0f, "%.2f m", L"hud",
                   L"distance", "How far away the HUD floats.", 0.0f, true);
            slider("HUD width", c.hud_width_degrees, 2.0f, 179.0f, "%.0f deg",
                   L"hud", L"width_degrees", "How wide the HUD looks.");
            toggle("HUD stays put as you look around", c.hud_body_locked, L"hud", L"body_locked",
                   "On: the HUD stays straight ahead (recentre moves it). Off: it follows your "
                   "head, so the reticle marks where you look.");
            static const char* const kPowerSlotNames[] = { "On the HUD", "Left hand", "Right hand" };
            choice("Power slots", c.hud_power_slots, kPowerSlotNames, 3, L"hud", L"power_slots",
                   "Your power buttons and cool-downs. On a hand they sit on its back like a "
                   "watch.");
            if (c.hud_power_slots != 0)
            {
                toggle("Only when you look at it", c.hud_power_slots_glance, L"hud",
                       L"power_slots_glance",
                       "Shows only while the back of that hand faces you.");
                slider("Power slots size", c.hud_power_slots_width, 0.04f, 0.3f, "%.2f m",
                       L"hud", L"power_slots_width", "Their width on your hand.");
            }

            ImGui::SeparatorText("Menus and loading screens");
            slider("Menu distance", c.hud_menu_distance, 0.1f, 100.0f, "%.2f m", L"hud",
                   L"menu_distance", "How far away menus and loading screens are.", 0.0f, true);
            slider("Menu width", c.hud_menu_width_degrees, 2.0f, 179.0f, "%.0f deg", L"hud",
                   L"menu_width_degrees", "How wide the menu screen looks.");

            if (header("This settings window"))
                panel_section(c);

            if (!g_adv)
                return;
            ImGui::SeparatorText("Advanced");
            toggle("HUD on a screen", c.hud_enabled, L"hud", L"enabled",
                   "Off: the HUD and menus are drawn into each eye as the game lays them out.");
            slider("HUD shape", c.hud_aspect, 0.0f, 4.0f, "%.2f", L"hud", L"aspect",
                   "Crops the HUD screen to this width : height. 0 = the whole screen.", 1.0f);
            slider("Menu shape", c.hud_menu_aspect, 0.0f, 4.0f, "%.2f", L"hud", L"menu_aspect",
                   "Crops the menu screen to this width : height. 0 = the whole screen.", 1.0f);
            toggle("Menus stay in the room", c.hud_world_locked, L"hud", L"world_locked",
                   "On: menus stay where they appeared. Off: they move with your head.");
            toggle("3D lock-on reticle", c.hud_lock_reticle, L"hud", L"lock_reticle",
                   "Locked on, the reticle sits on the target in 3D.");
            if (c.hud_lock_reticle)
            {
                slider("Reticle size", c.hud_lock_reticle_scale, 0.1f, 10.0f, "%.1fx",
                       L"hud", L"lock_reticle_scale", "The 3D reticle's size.");
                slider("Reticle height", c.hud_lock_reticle_height, -2.0f, 5.0f, "%.2f m",
                       L"hud", L"lock_reticle_height", "How high above the target's feet it sits.");
            }
            static const char* const kTintNames[] = { "On the HUD", "Whole view", "Off" };
            choice("Fades to black", c.hud_screen_fades, kTintNames, 3, L"hud", L"screen_fades",
                   "The game's fades between areas.");
            choice("Screen flashes", c.hud_screen_flashes, kTintNames, 3, L"hud", L"screen_flashes",
                   "The game's colour flashes, like the ground pound's orange.");
        }

        void controls_tab(const Config& c)
        {
            toggle("Point at menus", c.pointer_enabled, L"pointer", L"enabled",
                   "Point a controller at the game's menus or this window; the trigger clicks. "
                   "Needed for the game's Options pages.");
            static const char* const kHands[] = { "Left", "Right" };
            choice("Pointing hand", c.pointer_hand, kHands, 2, L"pointer", L"hand",
                   "Which controller points and clicks.");
            slider("Vibration", c.controls.rumble, 0.0f, 3.0f, "%.1f x", L"controls", L"rumble",
                   "Controller vibration strength. 0 = off.");
            toggle("Both sticks: pause and settings", c.controls.sticks_menu, L"controls", L"sticks_menu",
                   "On: click both sticks to pause; hold them to open this window (as the menu "
                   "button). For SteamVR over Steam Link, which keeps the menu button. Off: both "
                   "sticks recentre the view (the menu button still pauses and opens this window).");
            ImGui::SeparatorText("Button guide");
            controls_guide(c);
        }

        // Jump to a world from a loaded save, keeping its progress, and the
        // game's own powers and items cheats. Each turns the level-load
        // autosave off first (game_psy.cpp, levels_frame).
        void levels_section()
        {
            ImGui::TextWrapped("Jump to a world from your loaded save, keeping its progress, or "
                               "add powers and items.");
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.8f, 0.3f, 1.0f));
            ImGui::TextWrapped("Back up first: copy the profiles folder in your Psychonauts folder "
                               "somewhere else. If you save after using these, that save keeps the "
                               "changes for good, and saving over a slot replaces it. The game "
                               "stops autosaving until you restart.");
            ImGui::PopStyleColor();
            const char* blocked = game_levels_blocked();
            if (blocked)
                ImGui::TextDisabled("Not now: %s.", blocked);
            else if (game_autosave_off())
                ImGui::TextDisabled("Autosave is off until the game restarts.");
            static int sel = 0;
            unsigned n = 0;
            const LevelEntry* levels = game_levels(&n);
            if (sel < 0 || sel >= (int)n)
                sel = 0;
            ImGui::Combo("World", &sel, [](void* data, int i) -> const char* {
                return static_cast<const LevelEntry*>(data)[i].name;
            }, const_cast<LevelEntry*>(levels), (int)n);
            ImGui::BeginDisabled(blocked != nullptr);
            if (ImGui::Button("Go to world"))
            {
                game_levels_request(sel + 1);
                log("overlay: levels jump to %s asked for", levels[sel].code);
            }
            help("Loads that world's start (or your last area in a mind). Finished worlds load "
                 "as revisits.");
            ImGui::SameLine();
            if (ImGui::Button("All powers"))
            {
                game_levels_request(-1);
                log("overlay: levels all powers asked for");
            }
            help("Every psychic power (the game's All Powers cheat). A save made afterwards "
                 "has them for good.");
            ImGui::SameLine();
            if (ImGui::Button("Global items"))
            {
                game_levels_request(-2);
                log("overlay: levels global items asked for");
            }
            help("Cobweb Duster, Smelling Salts and more, given again in each area (in any save "
                 "you load) until you restart. Close the popup (B).");
            ImGui::EndDisabled();
        }

        // [Quality][Performance] Graphics: five of the fine-tuning settings at
        // once (config.h, GraphicsPreset), the one in use lit.
        void graphics_preset_row(const Config& c)
        {
            static const char* const kNames[] = { "Quality", "Performance" };
            static const char* const kTips[] = {
                "The default. Everything is shown: full shapes and sharp textures far away, and "
                "props never fade out.",
                "The game's own draw distances: far props pop in and far shapes are simpler. "
                "Screen effects stay on (advanced settings can turn them off).",
            };
            const GraphicsPreset now = config_graphics_preset(c);
            ImGui::PushID("graphics_preset");
            const float w = row_button_width(2);
            const float spacing = ImGui::GetStyle().ItemInnerSpacing.x;
            for (int i = 0; i < 2; ++i)
            {
                if (i)
                    ImGui::SameLine(0.0f, spacing);
                if (lit_button(kNames[i], now == i, w) && now != i)
                {
                    config_select_graphics_preset(static_cast<GraphicsPreset>(i));
                    log("overlay: graphics preset %s", kNames[i]);
                }
                help(kTips[i]);
            }
            ImGui::SameLine(0.0f, spacing);
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(now == GraphicsCustom ? "Graphics (custom)" : "Graphics");
            ImGui::PopID();
        }

        void system_tab(const Config& c)
        {
            toggle("Show advanced settings", c.overlay_show_advanced, L"overlay", L"show_advanced",
                   "Shows fine tuning and experiments on every tab. Hidden settings keep their "
                   "values.");
            ImGui::SeparatorText("Performance");
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("Psychonauts leans heavily on the CPU, so Quality and Performance "
                               "may run much the same. Resolution scale and MSAA save the most "
                               "graphics-card time.");
            ImGui::PopStyleColor();
            // Both wait for a restart: shown as saved, not as running.
            const Config& saved = config_saved();
            slider("Resolution scale", saved.resolution_scale, 0.5f, 1.5f, "%.2f", L"vr",
                   L"resolution_scale",
                   "Each eye's render size. Lower is faster (0.75 draws about half the pixels). "
                   "Restart to apply.");
            {
                static const char* const kMsaa[] = { "Off", "2x", "4x", "8x" };
                static const int kMsaaValue[] = { 0, 2, 4, 8 };
                int sel = saved.msaa >= 8 ? 3 : saved.msaa >= 4 ? 2 : saved.msaa >= 2 ? 1 : 0;
                if (ImGui::Combo("Anti-aliasing (MSAA)", &sel, kMsaa, 4))
                {
                    wchar_t text[4]{};
                    swprintf_s(text, L"%d", kMsaaValue[sel]);
                    config_save_setting(L"graphics", L"msaa", text);
                    log("overlay: saved [graphics] msaa = %ls", text);
                }
                help("Smoother edges, but costly in VR. Restart to apply.");
            }
            if (fabsf(saved.resolution_scale - c.resolution_scale) > 0.001f || saved.msaa != c.msaa)
                warn_restart();
            graphics_preset_row(c);
            if (g_adv)
            {
                ImGui::SeparatorText("Graphics fine tuning");
                toggle("Fast fades", c.fast_fades, L"graphics", L"fast_fades",
                       "Draws fading far objects more cheaply; looks the same. Saves graphics-card time.");
                toggle("Skip full-screen effects", c.debug_skip_fullscreen, L"debug",
                       L"skip_fullscreen_passes",
                       "Saves graphics-card time, but loses glow, far fade-ins, some character shading "
                       "and the telekinesis hand.");
                toggle("Detail culling", c.detail_culling, L"vr", L"detail_culling",
                       "On: the game hides tiny far things. Less to draw, which can help an older CPU "
                       "a little.");
                distance_slider("Model shape distance", c.lod_distance, 20.0f, "always full",
                                L"vr", L"lod_distance",
                                "How far props and characters keep their full shape before the game "
                                "swaps in simpler models (10 to 20 m), times that. x1 = the game's "
                                "own; right end = always. A few percent more for the graphics card.");
                distance_slider("Prop fade distance", c.prop_distance, 10.0f, "never fade",
                                L"vr", L"prop_distance",
                                "How far plants, lanterns and other small props stay before the game "
                                "fades them out (about 50 m), times that. x1 = the game's own; right "
                                "end = never. Costs a little CPU.");
                toggle("Sharp textures far away", c.full_detail, L"vr", L"full_detail",
                       "Far props keep their close-up textures and lighting, and far animals keep "
                       "moving, as in the game's cutscenes. Costs a little CPU.");
                toggle("World behind popups and menus", c.live_popups, L"vr", L"live_popups",
                       "Item and tutorial popups and the pause notebook show over the paused "
                       "world instead of a black screen, so you can still look round.");
                ImGui::SeparatorText("Compatibility");
                toggle("Texture pack support", c.texture_pack_compat, L"graphics",
                       L"texture_pack_compat",
                       "Lets effects work with HD texture packs. Turn off if something looks "
                       "wrong.");
                toggle("Game brightness in headset", c.game_brightness, L"graphics",
                       L"game_brightness",
                       "Applies the game's Brightness setting to the headset picture.");
            }
            if (header("Level select"))
                levels_section();
        }

        // A tab whose page scrolls on its own; the tab bar and the
        // description bar stay put.
        bool begin_tab(const char* name)
        {
            ImGuiTabItemFlags flags = 0;
            if (g_open_tab[0] && strcmp(g_open_tab, name) == 0)
            {
                flags |= ImGuiTabItemFlags_SetSelected;
                g_open_tab[0] = 0;
            }
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 9.0f));
            const bool open = ImGui::BeginTabItem(name, nullptr, flags);
            ImGui::PopStyleVar();
            if (!open)
                return false;
            ImGui::BeginChild("##page", ImVec2(0.0f, -g_footer_height), ImGuiChildFlags_NavFlattened);
            ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * 0.55f);
            return true;
        }

        void end_tab()
        {
            ImGui::PopItemWidth();
            ImGui::EndChild();
            ImGui::EndTabItem();
        }

        // `vr`: laid out for the headset panel (the window fills the
        // panel's square and stays put), else for the desktop window.
        void build_ui(bool vr)
        {
            const Config& c = config();
            g_adv = c.overlay_show_advanced;
            ImGuiWindowFlags flags = 0;
            if (vr)
            {
                ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
                ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize, ImGuiCond_Always);
                flags |= ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoCollapse;
            }
            else
            {
                ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_FirstUseEver);
                ImGui::SetNextWindowSize(ImVec2(620.0f, 640.0f),
                                         ImGuiCond_FirstUseEver);
            }
            // Focused on opening, so the controllers start on its first item
            // (the Recentre button) without a click.
            if (g_just_opened)
                ImGui::SetNextWindowFocus();
            if (!ImGui::Begin("Psychonauts VR settings", &g_open, flags))
            {
                ImGui::End();
                return;
            }
            g_help_text = nullptr;
            g_footer_height = ImGui::GetTextLineHeightWithSpacing() * 3.0f +
                              ImGui::GetStyle().ItemSpacing.y * 2.0f;
            if (ImGui::Button("Recentre"))
                vr_recenter();
            if (g_just_opened)
                ImGui::SetItemDefaultFocus();
            help(config().controls.sticks_menu
                     ? "Recentre the view where you are looking (also: F8, or your headset's own recentre)."
                     : "Recentre the view where you are looking (also: click both sticks).");
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%.0f fps", (double)ImGui::GetIO().Framerate);
            ImGui::SameLine();
            ImGui::TextDisabled(vr ? "Point and trigger, or stick + A. Right stick scrolls."
                                   : "Insert closes. Ctrl+click a slider to type.");
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 9.0f));
            const bool tabs = ImGui::BeginTabBar("##tabs", ImGuiTabBarFlags_FittingPolicyResizeDown);
            ImGui::PopStyleVar();
            if (tabs)
            {
                static const struct { const char* name; void (*page)(const Config&); } kTabs[] = {
                    { "View", view_tab }, { "First person", first_person_tab },
                    { "Gestures", gestures_tab }, { "God mode", god_tab }, { "HUD", hud_tab },
                    { "Controls", controls_tab }, { "System", system_tab },
                };
                for (const auto& t : kTabs)
                    if (begin_tab(t.name))
                    {
                        t.page(c);
                        end_tab();
                    }
                ImGui::EndTabBar();
            }
            ImGui::Separator();
            ImGui::TextWrapped("%s", g_help_text ? g_help_text
                                                 : "Point at a setting to see what it does. "
                                                   "Changes save to psyvr.ini.");
            ImGui::End();
        }
    }

    bool overlay_open()
    {
        return g_ready && g_open;
    }

    bool overlay_request_open(bool open)
    {
        if (!g_ready)
            return false;
        if (open != g_open)
            set_open(open);                 // the same path as Insert
        return true;
    }

    bool overlay_request_section(const char* section)
    {
        if (!g_ready || !section)
            return false;
        // "<tab>" or "<tab>/<header>".
        const char* slash = strchr(section, '/');
        strncpy_s(g_open_tab, section, slash ? (size_t)(slash - section) : _TRUNCATE);
        strncpy_s(g_open_header, slash ? slash + 1 : "", _TRUNCATE);
        if (!g_open)
            set_open(true);
        return true;
    }

    void overlay_before_reset()
    {
        // The panel target is in D3DPOOL_DEFAULT: made again on next use.
        release_panel();
        g_panel_failed = false;
        if (g_ready)
            ImGui_ImplDX9_InvalidateDeviceObjects();
    }

    void overlay_device_closing(IDirect3DDevice9* real_device)
    {
        if (!g_ready || real_device != g_device)
            return;
        // The window outlives the device, so hand its procedure back and
        // start again on the next device.
        if (g_hwnd && IsWindow(g_hwnd) && g_game_proc)
        {
            if (g_unicode)
                SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC,
                                  reinterpret_cast<LONG_PTR>(g_game_proc));
            else
                SetWindowLongPtrA(g_hwnd, GWLP_WNDPROC,
                                  reinterpret_cast<LONG_PTR>(g_game_proc));
        }
        if (g_hook)
            UnhookWindowsHookEx(g_hook);
        g_hook = nullptr;
        window_block_game_mouse(false);
        if (g_open)
            vr_pad_block_game(false);
        release_panel();
        g_panel_failed = false;
        g_frame_built = false;
        ImGui_ImplDX9_Shutdown();
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        g_device = nullptr;
        g_hwnd = nullptr;
        g_game_proc = nullptr;
        g_ready = false;
        g_open = false;
    }

    namespace
    {
        // One ImGui frame: the controllers in, the window laid out, drawn
        // into draw data. False if the menu button closed it instead.
        bool build_frame(bool vr)
        {
            if (!poll_pad())
                return false;
            ImGui_ImplDX9_NewFrame();
            ImGui_ImplWin32_NewFrame();
            ImGuiIO& io = ImGui::GetIO();
            g_client_size = io.DisplaySize;     // the Win32 backend's: client pixels
            if (vr)
                io.DisplaySize = ImVec2((float)kPanelSize, (float)kPanelSize);
            const bool pointer_led = g_pointer_leads;
            if (vr)
                pointer_or_pad();
            else
                g_pointer_leads = g_a_click = false;
            feed_gamepad(io);
            if (vr)
                feed_pointer(io);
            ImGui::NewFrame();
            // The focus ring on the first item from the start: by default
            // ImGui shows it only after a directional press. Hidden while the
            // pointer leads (A then clicks under the pointer, not there).
            if (g_just_opened)
                ImGui::SetNavCursorVisible(true);
            if (g_pointer_leads && !pointer_led)
                ImGui::SetNavCursorVisible(false);
            build_ui(vr);
            g_just_opened = false;
            ImGui::Render();
            g_frame_built = true;
            // Two widgets with one id (the same label in one window): ImGui
            // shows "Programmer error ... conflicting ID" over the hovered
            // one. Logged so a test sweeping the pointer finds them.
            {
                static ImGuiID told[8] = {};
                const ImGuiID id = ImGui::GetCurrentContext()->DebugDrawIdConflicts;
                bool known = id == 0;
                for (ImGuiID t : told)
                    known = known || t == id;
                if (!known)
                {
                    for (ImGuiID& t : told)
                        if (!t)
                        {
                            t = id;
                            break;
                        }
                    log("overlay: ImGui reports %d widgets sharing the id 0x%08X (the hovered one)",
                        ImGui::GetCurrentContext()->DebugDrawIdConflictsCount, id);
                }
            }
            return true;
        }

        // The draw data onto `target`, which the device state is restored
        // around (the backend restores what it changes, but not the render
        // target, which the game may have left on anything). `clear` first
        // clears it to transparent (the panel); the game's depth buffer is
        // left out (ImGui does not depth test, and it may not fit).
        void render_to(IDirect3DSurface9* target, ImDrawData* data, bool clear)
        {
            IDirect3DSurface9* old_target = nullptr;
            IDirect3DSurface9* old_depth = nullptr;
            D3DVIEWPORT9 old_viewport{};
            g_device->GetRenderTarget(0, &old_target);
            g_device->GetDepthStencilSurface(&old_depth);
            g_device->GetViewport(&old_viewport);
            if (SUCCEEDED(g_device->SetRenderTarget(0, target)))
            {
                g_device->SetDepthStencilSurface(nullptr);
                if (clear)
                    g_device->Clear(0, nullptr, D3DCLEAR_TARGET,
                                    D3DCOLOR_ARGB(0, 0, 0, 0), 1.0f, 0);
                if (SUCCEEDED(g_device->BeginScene()))
                {
                    ImGui_ImplDX9_RenderDrawData(data);
                    g_device->EndScene();
                }
            }
            if (old_target)
            {
                g_device->SetRenderTarget(0, old_target);
                g_device->SetViewport(&old_viewport);
                old_target->Release();
            }
            g_device->SetDepthStencilSurface(old_depth);
            if (old_depth)
                old_depth->Release();
        }
    }

    void overlay_vr_frame(IDirect3DSwapChain9* chain, IDirect3DSurface9* back_buffer)
    {
        // Nothing at all while closed (or before the overlay is up).
        if (!g_open || !init(chain))
            return;
        sync_open();
        if (!g_open || !back_buffer || !ensure_panel() || !build_frame(true))
            return;
        ImDrawData* data = ImGui::GetDrawData();
        if (!data || data->DisplaySize.x <= 0.0f || data->DisplaySize.y <= 0.0f)
            return;
        render_to(g_panel_surface, data, true);

        // World-locked like the game's menus (hud.cpp): put level in front
        // of the head when it opens, at a recentre, or when its distance is
        // changed (the slider then shows its effect where you look), and
        // left there so it can be read by leaning and looking around. With
        // no head pose it rides in front of the head.
        const float distance = config().overlay_vr_distance;
        const float yaw = config().overlay_vr_yaw_degrees;
        const float pitch = config().overlay_vr_pitch_degrees;
        Mat4 head_to_room = Mat4::identity();
        Mat4 panel_to_room = translation(0.0f, 0.0f, distance);
        if (vr_head_in_room_metres(&head_to_room))
        {
            if (!g_panel_placed || g_panel_recenter != vr_recenter_count() ||
                g_panel_distance != distance || g_panel_yaw != yaw || g_panel_pitch != pitch)
            {
                g_panel_to_room = hud_place_round_head(head_to_room, distance,
                                                       yaw * 0.01745329f, pitch * 0.01745329f);
                g_panel_placed = true;
                g_panel_recenter = vr_recenter_count();
                g_panel_distance = distance;
                g_panel_yaw = yaw;
                g_panel_pitch = pitch;
            }
            panel_to_room = g_panel_to_room;
        }
        else
        {
            head_to_room = Mat4::identity();
            g_panel_placed = false;
        }
        const float half_w = distance * tanf(config().overlay_vr_width_degrees * 0.5f * 0.01745329f);
        hud_draw_panel(g_device, back_buffer, g_panel, panel_to_room, head_to_room,
                       half_w, half_w, 0.0f, 1.0f, false);
        // For the pointer (next frame): where the panel is in the room.
        if (g_panel_placed)
            pointer_set_panel(true, panel_to_room, half_w, half_w, (float)kPanelSize);
        if (!g_panel_logged)
        {
            g_panel_logged = true;
            log("overlay: shown in the headset as a %ux%u panel, %.2f m away, %.0f deg wide",
                kPanelSize, kPanelSize, distance, config().overlay_vr_width_degrees);
        }
    }

    void overlay_frame(IDirect3DSwapChain9* chain)
    {
        // Initialised even while closed: the toggle key is seen by the
        // window procedure this installs.
        if (!init(chain))
            return;
        sync_open();
        if (!g_open)
        {
            g_frame_built = false;
            return;
        }

        IDirect3DSurface9* back = nullptr;
        D3DSURFACE_DESC desc{};
        if (FAILED(chain->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &back)) ||
            !back)
            return;
        if (FAILED(back->GetDesc(&desc)) || !desc.Width || !desc.Height)
        {
            back->Release();
            return;
        }

        // Already built for the headset this frame (overlay_vr_frame): the
        // same draw data, not a second frame.
        const bool built = g_frame_built;
        g_frame_built = false;
        if (!built && !build_frame(false))
        {
            back->Release();
            return;
        }

        // ImGui laid this out in the window's client pixels (for the
        // headset, in the panel's square at the client's top left). The back
        // buffer is the two-eye image, usually far larger and of another
        // shape, and is squeezed into the window when presented -- so the
        // draw data is stretched to the back buffer here, and comes out at
        // its intended size and shape on the monitor, under the mouse.
        ImDrawData* data = ImGui::GetDrawData();
        const ImVec2 client = g_client_size.x > 0.0f && g_client_size.y > 0.0f
                            ? g_client_size : (data ? data->DisplaySize : ImVec2(0.0f, 0.0f));
        if (data && client.x > 0.0f && client.y > 0.0f)
        {
            const ImVec2 scale((float)desc.Width / client.x,
                               (float)desc.Height / client.y);
            for (int n = 0; n < data->CmdListsCount; ++n)
            {
                ImDrawList* list = data->CmdLists[n];
                for (int i = 0; i < list->VtxBuffer.Size; ++i)
                {
                    list->VtxBuffer[i].pos.x *= scale.x;
                    list->VtxBuffer[i].pos.y *= scale.y;
                }
            }
            data->ScaleClipRects(scale);
            data->DisplayPos.x *= scale.x;
            data->DisplayPos.y *= scale.y;
            data->DisplaySize = ImVec2((float)desc.Width, (float)desc.Height);
            render_to(back, data, false);
        }
        back->Release();
    }
}
