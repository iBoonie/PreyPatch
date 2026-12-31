/* dinput8 proxy for Prey (2017) and Mooncrash. patches PreyDll.dll in memory */
#include "core/common.h"

HINSTANCE self;
static HMODULE real;
static INIT_ONCE once = INIT_ONCE_STATIC_INIT;

/* these have to go in before the game runs: videos and sound banks load early */
static const char *(*const early_fixes[])(void) = {skip_intro_videos, sfx_slider_fix, psi_loudness, no_sprint_slowdown,
                                                  quiet_loading_fix};
static const char *early_status[5]; /* logged later, DllMain is no place for file io */

/* order matters: keypad before raw input */
static const char *(*const fixes[])(void) = {
    menu_effects_toggle, xml_hooks,           stuck_cursor_fix,  frame_tick,         container_replay_fix, no_weapon_slowdown,
    screen_look_speed,   wheel_weapon_switch, raw_mouse,         supersampling_fix,  weapon_offsets,       crouch_vignette_toggle,
    quick_item_keys,
};

static BOOL CALLBACK init(PINIT_ONCE o, PVOID p, PVOID *c)
{
    wchar_t path[MAX_PATH];
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (n && n + 13 < MAX_PATH) {
        wcscat(path, L"\\dinput8.dll");
        real = LoadLibraryW(path);
    }
    if (!real) {
        problem("could not load the Windows dinput8.dll");
    }
    if (early_status[0]) {
        for (int i = 0; i < 5; i++) {
            report(early_status[i]);
        }
    } else {
        problem("PreyDll.dll wasn't loaded at startup, early fixes skipped");
    }
    prey = (BYTE *)GetModuleHandleW(L"PreyDll.dll");
    if (!prey) {
        problem("PreyDll.dll not loaded, nothing patched");
        return TRUE;
    }
    detect_game();
    for (size_t i = 0; i < sizeof fixes / sizeof fixes[0]; i++) {
        report(fixes[i]());
    }
    return TRUE;
}

static FARPROC fwd(const char *name)
{
    InitOnceExecuteOnce(&once, init, NULL, NULL);
    return real ? GetProcAddress(real, name) : NULL;
}

#define FORWARD(name, params, args)                                                                          \
    HRESULT WINAPI name params                                                                               \
    {                                                                                                        \
        HRESULT(WINAPI *f) params = (void *)fwd(#name);                                                      \
        return f ? f args : E_FAIL;                                                                          \
    }

HRESULT WINAPI DirectInput8Create(HINSTANCE a, DWORD b, const void *c, void **d, void *e)
{
    HRESULT(WINAPI * f)(HINSTANCE, DWORD, const void *, void **, void *) = (void *)fwd("DirectInput8Create");
    HRESULT hr = f ? f(a, b, c, d, e) : E_FAIL;
    if (SUCCEEDED(hr) && d && *d) {
        dinput_hooks(*d);
    }
    return hr;
}

FORWARD(DllCanUnloadNow, (void), ())
FORWARD(DllGetClassObject, (REFCLSID a, REFIID b, void **c), (a, b, c))
FORWARD(DllRegisterServer, (void), ())
FORWARD(DllUnregisterServer, (void), ())

const void *WINAPI GetdfDIJoystick(void)
{
    const void *(WINAPI * f)(void) = (void *)fwd("GetdfDIJoystick");
    return f ? f() : NULL;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r)
{
    if (reason == DLL_PROCESS_ATTACH) {
        self = h;
        DisableThreadLibraryCalls(h);
        wchar_t log[MAX_PATH];
        if (sibling(log, L"prey_fixes.log")) {
            DeleteFileW(log);
        }
        read_startup_flags();
        prey = (BYTE *)GetModuleHandleW(L"PreyDll.dll");
        if (prey) {
            detect_game();
            for (int i = 0; i < 5; i++) {
                early_status[i] = early_fixes[i]();
            }
        }
    }
    return TRUE;
}
