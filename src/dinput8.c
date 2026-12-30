/* dinput8 proxy for Prey (2017). Patches PreyDll.dll in memory. */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <stdarg.h>
#include <stdio.h>
#include <math.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static HINSTANCE self;
static HMODULE real;
static BYTE *game_base;
static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
static const char *intro_status = "intro skip: PreyDll.dll not found at load";

static BOOL sibling(wchar_t *path, const wchar_t *name)
{
    DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
    if (!n || n >= MAX_PATH) {
        return FALSE;
    }
    wchar_t *slash = wcsrchr(path, L'\\');
    if (!slash || (slash - path) + wcslen(name) + 2 >= MAX_PATH) {
        return FALSE;
    }
    wcscpy(slash + 1, name);
    return TRUE;
}

static BOOL logging; /* prey_custom.cfg: logging = 1 */

static void write_log(const char *fmt, va_list ap)
{
    static BOOL started;
    wchar_t path[MAX_PATH];
    if (!sibling(path, L"prey_fixes.log")) {
        return;
    }
    FILE *f = _wfopen(path, started ? L"a" : L"w");
    if (!f) {
        return;
    }
    started = TRUE;
    vfprintf(f, fmt, ap);
    fputc('\n', f);
    fclose(f);
}

static void logline(const char *fmt, ...)
{
    if (!logging) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    write_log(fmt, ap);
    va_end(ap);
}

static void problem(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    write_log(fmt, ap);
    va_end(ap);
}

static void report(const char *status)
{
    if (strstr(status, " skipped") || strstr(status, " failed") || strstr(status, "not found")) {
        problem("%s", status);
    } else {
        logline("%s", status);
    }
}

/* disable_all_fixes=1 turns us into a plain passthrough */
static BOOL all_off;

static BOOL no_sway; /* prey_custom.cfg: disable_menu_sway = 1 */
static BOOL no_fringe; /* prey_custom.cfg: disable_text_aberration = 1 */

static BOOL psi_leveling; /* prey_custom.cfg: psi_leveling = 1 */
static float psi_volume = 50; /* prey_custom.cfg: psi_volume = 0..100 */

/* last one wins */
static void cfg_value(const char *text, const char *key, char *out, size_t size)
{
    out[0] = 0;
    if (!strncmp(text, "\xEF\xBB\xBF", 3)) {
        text += 3;
    }
    while (*text) {
        const char *p = text, *end = text + strcspn(text, "\n");
        text = *end ? end + 1 : end;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        size_t n = 0;
        while (key[n] && (p[n] | 0x20) == (key[n] | 0x20)) {
            n++;
        }
        if (key[n]) {
            continue;
        }
        p += n;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p++ != '=') {
            continue;
        }
        while (*p == ' ' || *p == '\t' || *p == '"') {
            p++;
        }
        const char *v = p;
        while (p < end && !strchr(" \t\r\"", *p)) {
            p++;
        }
        size_t len = (size_t)(p - v) < size ? (size_t)(p - v) : size - 1;
        memcpy(out, v, len);
        out[len] = 0;
    }
}

static int cfg_flag(const char *text, const char *key)
{
    char value[8];
    cfg_value(text, key, value, sizeof value);
    return !strcmp(value, "1");
}

/* called from DllMain, so no CRT file io */
static void read_startup_flags(void)
{
    static char text[65536];
    wchar_t path[MAX_PATH];
    if (!sibling(path, L"prey_custom.cfg")) {
        return;
    }
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD got = 0;
    BOOL ok = ReadFile(f, text, sizeof text - 1, &got, NULL);
    CloseHandle(f);
    if (!ok) {
        return;
    }
    text[got] = 0;
    all_off = cfg_flag(text, "disable_all_fixes");
    logging = cfg_flag(text, "logging");
    no_sway = cfg_flag(text, "disable_menu_sway");
    no_fringe = cfg_flag(text, "disable_text_aberration");
    psi_leveling = cfg_flag(text, "psi_leveling");
    char volume[16], *end;
    cfg_value(text, "psi_volume", volume, sizeof volume);
    float v = strtof(volume, &end);
    if (end != volume && v >= 0 && v <= 100) {
        psi_volume = v;
    }
}

/* stuck cursor */
/* force the show count to 0 / -1. tries cap so it can't spin */
static int WINAPI my_show_cursor(BOOL show)
{
    int count = ShowCursor(show), tries = 63;
    if (show) {
        while (count < 0 && tries-- > 0) {
            count = ShowCursor(TRUE);
        }
        while (count > 0 && tries-- > 0) {
            count = ShowCursor(FALSE);
        }
    } else {
        while (count >= 0 && tries-- > 0) {
            count = ShowCursor(FALSE);
        }
        while (count < -1 && tries-- > 0) {
            count = ShowCursor(TRUE);
        }
    }
    return count;
}

/* calls through the ShowCursor import */
typedef struct {
    DWORD rva;
    BYTE op[3];
    BYTE oplen;
} Site;
static const Site cursor_sites[] = {
    {0xDD0B61, {0xFF, 0x15}, 2},
    {0xDD0C55, {0xFF, 0x15}, 2},
    {0xDD03BB, {0x48, 0xFF, 0x25}, 3},
    {0xDD03C7, {0x48, 0xFF, 0x25}, 3},
};
#define SHOWCURSOR_IAT_RVA 0x1C73B40
#define NSITES (sizeof cursor_sites / sizeof cursor_sites[0])

/* need something within rel32 range */
static void **alloc_near(BYTE *base)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    ULONG_PTR step = si.dwAllocationGranularity;
    ULONG_PTR start = (ULONG_PTR)base & ~(step - 1);
    for (ULONG_PTR d = step; d < 0x70000000 && d < start; d += step) {
        void *p = VirtualAlloc((void *)(start - d), 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p) {
            return p;
        }
    }
    return NULL;
}

static const char *fix_cursor(BYTE *base)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    DWORD size = nt->OptionalHeader.SizeOfImage;

    /* check all sites first */
    for (size_t i = 0; i < NSITES; i++) {
        const Site *s = &cursor_sites[i];
        if (s->rva + s->oplen + 4 > size) {
            return "cursor fix skipped: different PreyDll.dll version";
        }
        INT32 disp;
        memcpy(&disp, base + s->rva + s->oplen, 4);
        if (memcmp(base + s->rva, s->op, s->oplen) ||
            (INT64)s->rva + s->oplen + 4 + disp != SHOWCURSOR_IAT_RVA) {
            return "cursor fix skipped: PreyDll.dll is modified or a different version";
        }
    }

    void **slot = alloc_near(base);
    if (!slot) {
        return "cursor fix failed: no memory near PreyDll.dll";
    }
    *slot = (void *)my_show_cursor;

    DWORD old[NSITES];
    size_t n;
    for (n = 0; n < NSITES; n++) {
        if (!VirtualProtect(base + cursor_sites[n].rva, 8, PAGE_EXECUTE_READWRITE, &old[n])) {
            break;
        }
    }
    if (n == NSITES) {
        for (size_t i = 0; i < NSITES; i++) {
            BYTE *at = base + cursor_sites[i].rva + cursor_sites[i].oplen;
            INT32 disp = (INT32)((BYTE *)slot - (at + 4));
            memcpy(at, &disp, 4);
        }
    }
    for (size_t i = n; i-- > 0;) {
        DWORD tmp;
        VirtualProtect(base + cursor_sites[i].rva, 8, old[i], &tmp);
        FlushInstructionCache(GetCurrentProcess(), base + cursor_sites[i].rva, 8);
    }
    return n == NSITES ? "cursor fix applied" : "cursor fix failed: could not unprotect code";
}

/* intro videos */
/* playlist = 0 and jump over the four logo adds. startup_loop.bk2 still gets added */
#define INTRO_LIST_RVA 0x0FDBC5Fu

static const char *skip_intros(BYTE *base)
{
    static const BYTE expect[11] = {0x84, 0xD2, 0x75, 0x21, 0x48, 0x8D, 0x05, 0xEE, 0xB3, 0xDF, 0x00};
    static const BYTE patch[4] = {0x31, 0xDB, 0xEB, 0x67};
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    BYTE *at = base + INTRO_LIST_RVA;
    DWORD old, tmp;

    if (INTRO_LIST_RVA + sizeof expect > nt->OptionalHeader.SizeOfImage ||
        memcmp(at, expect, sizeof expect)) {
        return "intro skip skipped: different PreyDll.dll version";
    }
    if (!VirtualProtect(at, sizeof patch, PAGE_EXECUTE_READWRITE, &old)) {
        return "intro skip failed: could not unprotect code";
    }
    memcpy(at, patch, sizeof patch);
    VirtualProtect(at, sizeof patch, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), at, sizeof patch);
    return "intro skip applied";
}

/* per-weapon turn slowdown */
#define WEAPON_TURN_CALL_RVA 0x157CC4Cu
#define WEAPON_TURN_RVA 0x1274F50u
typedef float (*TurnScale)(void *component, float dt);
static TurnScale real_turn_scale;

static float turn_scale_hook(void *component, float dt)
{
    real_turn_scale(component, dt); /* keep calling it, it updates weapon state */
    return 1.0f;
}

static const char *fix_weapon_turn(BYTE *base)
{
    static const BYTE expect[15] = {0x48, 0x8D, 0x8B, 0xB8, 0x14, 0x00, 0x00, 0x0F,
                                    0x28, 0xCE, 0xE8, 0xFF, 0x82, 0xCF, 0xFF};
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    BYTE *site = base + WEAPON_TURN_CALL_RVA;
    if (WEAPON_TURN_CALL_RVA + 5 > nt->OptionalHeader.SizeOfImage ||
        memcmp(site - 10, expect, sizeof expect)) {
        return "weapon turn hook skipped: different PreyDll.dll version";
    }
    BYTE *stub = (BYTE *)alloc_near(base);
    if (!stub) {
        return "weapon turn hook failed: no memory near PreyDll.dll";
    }
    void *target = (void *)turn_scale_hook;
    memcpy(stub, "\xFF\x25\0\0\0\0", 6);
    memcpy(stub + 6, &target, 8);
    DWORD old, tmp;
    if (!VirtualProtect(stub, 4096, PAGE_EXECUTE_READ, &old)) {
        return "weapon turn hook failed: could not protect stub";
    }
    real_turn_scale = (TurnScale)(base + WEAPON_TURN_RVA);
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) {
        return "weapon turn hook failed: could not unprotect code";
    }
    INT32 disp = (INT32)(stub - (site + 5));
    memcpy(site + 1, &disp, 4);
    VirtualProtect(site, 5, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    return "weapon turn hook installed";
}

/* keypads / workstations */
/* game uses cameraSpeedMultiplier here. use tan(fov/2)/tan(mainfov/2) instead so it feels
   like normal look */
#define EXAMINE_LOAD_RVA 0x15AC2C6u
#define EXAMINE_LOOK_CALL_RVA 0x15AC2C1u
#define EXAMINE_ZOOM_CALL_RVA 0x15ABF2Eu
#define LOOK_ROTATION_RVA 0x158F470u
#define ADD_MODIFIER_RVA 0x1490E40u
/* ArkPlayer offsets */
#define PLAYER_INPUT 0x8E0
#define STAT_HFOV 0x1898
#define STAT_CURRENT 0x18
typedef void *(*LookRotation)(void *input, float *out, float dt);
typedef int (*AddModifier)(void *stat, float value, float time, int flag, int order);
static LookRotation real_look;
static AddModifier real_add_modifier;
static float *keypad_speed; /* patched code reads this */
static float main_fov; /* before the zoom */

static BYTE *dll_base;

#define LOOK_GLOBALS_RVA 0x2C16830u /* +8 = cl_hfov, +28 = invert y */
#define DEFAULT_HFOV 85.5656f

/* the FOV slider */
static float slider_fov(void)
{
    BYTE *globals = *(BYTE **)(dll_base + LOOK_GLOBALS_RVA);
    float fov = globals ? *(float *)(globals + 8) : 0.0f;
    return fov >= 20.0f && fov <= 160.0f ? fov : DEFAULT_HFOV;
}

static float match_speed(float fov, float normal)
{
    if (!(fov > 5.0f && fov < 170.0f && normal > 5.0f && normal < 170.0f)) {
        return 1.0f;
    }
    const float half = 3.14159265f / 360.0f;
    return tanf(fov * half) / tanf(normal * half);
}

static int add_modifier_hook(void *stat, float value, float time, int flag, int order)
{
    main_fov = *(float *)((BYTE *)stat + STAT_CURRENT);
    return real_add_modifier(stat, value, time, flag, order);
}

static BOOL in_examine;

static void *examine_look_hook(void *input, float *out, float dt)
{
    BYTE *player = (BYTE *)input - PLAYER_INPUT;
    float fov = *(float *)(player + STAT_HFOV + STAT_CURRENT);
    /* the stat rests at the default whatever the slider says, so shift both */
    float shift = slider_fov() - DEFAULT_HFOV;
    /* main_fov stays 0 if the zoom-in call was never seen. shifting that gives a tiny "normal" FOV
       and a huge multiplier, so assume the resting value */
    float before = main_fov > 0.0f ? main_fov : DEFAULT_HFOV;
    float match = match_speed(fov + shift, before + shift);
    static float logged = -1.0f;
    if (fabsf(match - logged) > 0.05f) {
        logged = match;
        logline("keypad: slider %.1f, fov before %.1f (seen %.1f), now %.1f, multiplier %.3f", slider_fov(),
                before, main_fov, fov, match);
    }
    *keypad_speed = match;
    in_examine = TRUE;
    void *result = real_look(input, out, dt);
    in_examine = FALSE;
    return result;
}

/* rel32 call -> stub -> hook */
static BOOL redirect_call(BYTE *base, BYTE *site, void *hook)
{
    BYTE *stub = (BYTE *)alloc_near(base);
    if (!stub) {
        return FALSE;
    }
    memcpy(stub, "\xFF\x25\0\0\0\0", 6);
    memcpy(stub + 6, &hook, 8);
    DWORD old, tmp;
    if (!VirtualProtect(stub, 4096, PAGE_EXECUTE_READ, &old)) {
        return FALSE;
    }
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) {
        return FALSE;
    }
    INT32 disp = (INT32)(stub - (site + 5));
    memcpy(site + 1, &disp, 4);
    VirtualProtect(site, 5, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    return TRUE;
}

static const char *fix_keypad_speed(BYTE *base)
{
    static const BYTE expect[13] = {0xE8, 0xAA, 0x31, 0xFE, 0xFF, 0xF3, 0x0F,
                                    0x10, 0x86, 0x84, 0x00, 0x00, 0x00};
    static const BYTE zoom[5] = {0xE8, 0x0D, 0x4F, 0xEE, 0xFF};
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    BYTE *site = base + EXAMINE_LOAD_RVA;
    if (EXAMINE_LOAD_RVA + 8 > nt->OptionalHeader.SizeOfImage || memcmp(site - 5, expect, sizeof expect) ||
        memcmp(base + EXAMINE_ZOOM_CALL_RVA, zoom, sizeof zoom)) {
        return "keypad speed fix skipped: different PreyDll.dll version";
    }
    float *value = (float *)alloc_near(base);
    if (!value) {
        return "keypad speed fix failed: no memory near PreyDll.dll";
    }
    *value = 1.0f;
    keypad_speed = value;
    dll_base = base;
    real_look = (LookRotation)(base + LOOK_ROTATION_RVA);
    real_add_modifier = (AddModifier)(base + ADD_MODIFIER_RVA);
    if (!redirect_call(base, base + EXAMINE_ZOOM_CALL_RVA, (void *)add_modifier_hook) ||
        !redirect_call(base, base + EXAMINE_LOOK_CALL_RVA, (void *)examine_look_hook)) {
        return "keypad speed fix failed: could not hook";
    }
    BYTE load[8] = {0xF3, 0x0F, 0x10, 0x05}; /* movss xmm0, [value] */
    INT32 disp = (INT32)((BYTE *)value - (site + 8));
    memcpy(load + 4, &disp, 4);
    DWORD old, tmp;
    if (!VirtualProtect(site, 8, PAGE_EXECUTE_READWRITE, &old)) {
        return "keypad speed fix failed: could not unprotect code";
    }
    memcpy(site, load, 8);
    VirtualProtect(site, 8, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), site, 8);
    return "keypad speed fix installed";
}

/* raw input: overwrite pitch (+38) / yaw (+40) with the dinput counts, skipping CryInput's
   smoothing and accel */
static BOOL direct_mouse = TRUE;
static float direct_scale = 1.0f;
static LONG new_x, new_y, frame_x, frame_y;
static BOOL new_data;
static LookRotation game_look; /* original, past our jmp */

/* zoom sensitivity like TF2: sens * zoomfov/fov * ratio. replaces the game's aim slowdown */
#define PLAYER_INPUT_OFFSET 0x8E0
#define HFOV_NOW (0x1898 + 0x18)
static float zoom_ratio = 1.0f; /* 0 = leave the game's */

/* 1.0 when not zoomed */
static float zoom_fraction(BYTE *input)
{
    float normal = slider_fov();
    float fov = *(float *)(input - PLAYER_INPUT_OFFSET + HFOV_NOW) - DEFAULT_HFOV + normal;
    if (!(fov >= 1.0f && fov < normal - 0.5f)) {
        return 1.0f;
    }
    return fov / normal;
}

static void note_move(long x, long y)
{
    new_x += x;
    new_y += y;
    new_data = TRUE;
}

static void *look_hook(void *input, float *out, float dt)
{
    if (new_data) { /* can run more than once per poll */
        frame_x = new_x;
        frame_y = new_y;
        new_x = new_y = 0;
        new_data = FALSE;
    }
    float *pitch = (float *)((BYTE *)input + 0x38), *yaw = (float *)((BYTE *)input + 0x40);
    /* both 0 in menus/cutscenes, leave those alone */
    if (*pitch != 0.0f || *yaw != 0.0f) {
        if (direct_mouse) {
            BYTE *globals = *(BYTE **)(dll_base + LOOK_GLOBALS_RVA);
            BOOL invert = globals && *(int *)(globals + 0x28);
            *pitch = (invert ? (float)frame_y : -(float)frame_y) * direct_scale;
            *yaw = -(float)frame_x * direct_scale;
        }
    }
    float zoom = !in_examine && zoom_ratio > 0.0f && (*pitch != 0.0f || *yaw != 0.0f)
                     ? zoom_fraction((BYTE *)input)
                     : 1.0f;
    if (zoom >= 1.0f) {
        return game_look(input, out, dt);
    }

    /* game's aim slowdown off for this call only */
    float *aim = (float *)((BYTE *)input + 0x98);
    float old_pitch = *pitch, old_yaw = *yaw, old_aim = *aim;
    *pitch *= zoom * zoom_ratio;
    *yaw *= zoom * zoom_ratio;
    *aim = 1.0f;
    void *result = game_look(input, out, dt);
    *pitch = old_pitch;
    *yaw = old_yaw;
    *aim = old_aim;
    return result;
}

static const char *fix_direct_mouse(BYTE *base)
{
    static const BYTE start[9] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC};
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    BYTE *site = base + LOOK_ROTATION_RVA;
    if (LOOK_GLOBALS_RVA + 8 > nt->OptionalHeader.SizeOfImage || memcmp(site, start, sizeof start)) {
        return "raw input skipped: different PreyDll.dll version";
    }
    BYTE *stub = (BYTE *)alloc_near(base);
    if (!stub) {
        return "raw input failed: no memory near PreyDll.dll";
    }
    /* +0 hook, +16 stolen bytes + jmp back */
    void *hook = (void *)look_hook, *back = site + 5;
    memcpy(stub, "\xFF\x25\0\0\0\0", 6);
    memcpy(stub + 6, &hook, 8);
    memcpy(stub + 16, site, 5);
    memcpy(stub + 21, "\xFF\x25\0\0\0\0", 6);
    memcpy(stub + 27, &back, 8);
    dll_base = base;
    game_look = (LookRotation)(stub + 16);
    DWORD old, tmp;
    if (!VirtualProtect(stub, 4096, PAGE_EXECUTE_READ, &old) ||
        !VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) {
        return "raw input failed: could not unprotect code";
    }
    INT32 disp = (INT32)(stub - (site + 5));
    site[0] = 0xE9;
    memcpy(site + 1, &disp, 4);
    VirtualProtect(site, 5, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    return "raw input ready";
}

/* r_Supersampling breaks use/pickup and markers: they mix render size with window size via
   the HUD viewport. fix up the viewport at those 3 calls */
#define RENDERER_RVA 0x224DAA0u
#define SYSTEM_RVA 0x224DA60u
#define AIM_VIEW_RVA 0x158540Au
#define MARKER1_RVA 0x1665825u
#define MARKER2_RVA 0x1665937u
typedef void (*GetViewport)(void *hud, int *x, int *y, int *w, int *h, float *aspect);
static BYTE *view_base;

typedef struct {
    int render_w, render_h, window_w, window_h;
} Sizes;

static BOOL supersampled(Sizes *z)
{
    BYTE *r = *(BYTE **)(view_base + RENDERER_RVA);
    if (!r) {
        return FALSE;
    }
    z->render_w = *(int *)(r + 0x9580);
    z->render_h = *(int *)(r + 0x9584);
    z->window_w = *(int *)(r + 0x9594);
    z->window_h = *(int *)(r + 0x9598);
    return z->window_w > 0 && z->window_h > 0 && z->render_h > 0 &&
           z->render_w * 4 > z->window_w * 5; /* 1.25x+ */
}

/* game does (x + w*frac) * render/window / camw. pick x,w so that equals frac */
static void aim_viewport(void *hud, int *x, int *y, int *w, int *h, float *aspect)
{
    ((GetViewport)(*(void ***)hud)[0x1E8 / 8])(hud, x, y, w, h, aspect);
    Sizes z;
    BYTE *system = *(BYTE **)(view_base + SYSTEM_RVA);
    if (!supersampled(&z) || !system) {
        return;
    }
    BYTE *camera = ((BYTE * (*)(void *))(*(void ***)system)[0x388 / 8])(system);
    if (!camera) {
        return;
    }
    int cw = *(int *)(camera + 0x38), ch = *(int *)(camera + 0x3C);
    if (cw <= 0 || ch <= 0) {
        return;
    }
    static BOOL logged;
    if (!logged) {
        logged = TRUE;
        logline("supersampling fix: render %dx%d, window %dx%d, HUD %d,%d %dx%d, camera %dx%d", z.render_w,
                z.render_h, z.window_w, z.window_h, *x, *y, *w, *h, cw, ch);
    }
    *x = *y = 0;
    *w = (int)((long long)cw * z.window_w / z.render_w);
    *h = (int)((long long)ch * z.window_h / z.render_h);
}

/* markers want window pixels */
static void marker_viewport(void *hud, int *x, int *y, int *w, int *h, float *aspect)
{
    ((GetViewport)(*(void ***)hud)[0x1E8 / 8])(hud, x, y, w, h, aspect);
    Sizes z;
    if (!supersampled(&z) || *w * 4 <= z.window_w * 5) {
        return;
    }
    *x = (int)((long long)*x * z.window_w / z.render_w);
    *w = (int)((long long)*w * z.window_w / z.render_w);
    *y = (int)((long long)*y * z.window_h / z.render_h);
    *h = (int)((long long)*h * z.window_h / z.render_h);
}

/* for the 6/7 byte indirect calls */
static BOOL replace_call(BYTE *base, BYTE *site, int len, void *hook)
{
    BYTE *stub = (BYTE *)alloc_near(base);
    if (!stub) {
        return FALSE;
    }
    memcpy(stub, "\xFF\x25\0\0\0\0", 6);
    memcpy(stub + 6, &hook, 8);
    DWORD old, tmp;
    if (!VirtualProtect(stub, 4096, PAGE_EXECUTE_READ, &old)) {
        return FALSE;
    }
    if (!VirtualProtect(site, len, PAGE_EXECUTE_READWRITE, &old)) {
        return FALSE;
    }
    INT32 disp = (INT32)(stub - (site + 5));
    site[0] = 0xE8;
    memcpy(site + 1, &disp, 4);
    memset(site + 5, 0x90, len - 5);
    VirtualProtect(site, len, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), site, len);
    return TRUE;
}

static const char *fix_supersampling(BYTE *base)
{
    static const BYTE aim[6] = {0xFF, 0x90, 0xE8, 0x01, 0x00, 0x00};
    static const BYTE marker[7] = {0x41, 0xFF, 0x92, 0xE8, 0x01, 0x00, 0x00};
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (RENDERER_RVA + 8 > nt->OptionalHeader.SizeOfImage || memcmp(base + AIM_VIEW_RVA, aim, 6) ||
        memcmp(base + MARKER1_RVA, marker, 7) || memcmp(base + MARKER2_RVA, marker, 7)) {
        return "supersampling fix skipped: different PreyDll.dll version";
    }
    view_base = base;
    if (!replace_call(base, base + AIM_VIEW_RVA, 6, (void *)aim_viewport) ||
        !replace_call(base, base + MARKER1_RVA, 7, (void *)marker_viewport) ||
        !replace_call(base, base + MARKER2_RVA, 7, (void *)marker_viewport)) {
        return "supersampling fix failed: could not hook";
    }
    return "supersampling fix installed";
}

/* weapon angle */
/* CProceduralWeaponAnimation::Update rebuilds the weapon hand offset every frame (quat at +2D8, then
   position). turn that quat after it's built. same spot the Vee.ViewmodelTweaks mod uses */
#define WEAPON_OFFSETS_CALL_RVA 0x17FFE63u
#define WEAPON_OFFSETS_RVA 0x17FE460u
#define WEAPON_QUAT 0x2D8
typedef void (*WeaponOffsets)(void *anim, float dt);
static WeaponOffsets real_weapon_offsets;

/* weapon_offset = pitch yaw roll height side (degrees, degrees, degrees, cm up, cm right).
   weapon_offset.pistol = ... replaces it for one weapon */
enum { PITCH, YAW, ROLL, HEIGHT, SIDE, AXES };
static BOOL offsets_on = TRUE; /* prey_custom.cfg: weapon_offset_enabled */
static float all_weapons[AXES];
static const struct {
    const char *name, *class_name; /* class_name follows "ArkWeapon" */
} weapon_names[] = {
    {"wrench", "Wrench"},
    {"doublewrench", "DoubleWrench"},
    {"pistol", "Pistol"},
    {"shotgun", "Shotgun"},
    {"gloo", "GooGun"},
    {"disruptor", "StunGun"},
    {"qbeam", "Instalaser"},
    {"boltcaster", "ToyGun"},
    {"nullwave", "NullwaveTransmitter"},
    {"recycler", "RecyclerGrenade"},
    {"emp", "EMPGrenade"},
    {"lure", "LureGrenade"},
    {"discrifle", "DiscRifle"},
};
#define WEAPONS (sizeof weapon_names / sizeof *weapon_names)
static float per_weapon[WEAPONS][AXES];
static BOOL per_weapon_set[WEAPONS];

static int find_weapon(const char *class_name)
{
    if (strncmp(class_name, "ArkWeapon", 9)) {
        return -1;
    }
    for (int i = 0; i < (int)WEAPONS; i++) {
        if (!_stricmp(class_name + 9, weapon_names[i].class_name)) {
            return i;
        }
    }
    return -1;
}

/* up to five numbers, spaces or commas. the ones left off are 0 */
static BOOL parse_offset(const char *text, float *out)
{
    float v[AXES] = {0};
    int count = 0;
    for (;;) {
        text += strspn(text, " \t,");
        if (!*text) {
            break;
        }
        if (count == AXES) {
            return FALSE;
        }
        char *end;
        double number = strtod(text, &end);
        double limit = count >= HEIGHT ? 30.0 : 45.0;
        if (end == text || (*end && !strchr(" \t,", *end)) || !(number >= -limit && number <= limit)) {
            return FALSE;
        }
        v[count++] = (float)number;
        text = end;
    }
    if (!count) {
        return FALSE;
    }
    memcpy(out, v, sizeof v);
    return TRUE;
}

/* TRUE if the line was a weapon_offset setting, good or bad */
static BOOL weapon_setting(const char *name, const char *value)
{
    if (_strnicmp(name, "weapon_offset", 13) || (name[13] && name[13] != '.')) {
        return FALSE;
    }
    float *out = all_weapons;
    int weapon = -1;
    if (name[13]) {
        for (int i = 0; i < (int)WEAPONS; i++) {
            if (!_stricmp(name + 14, weapon_names[i].name)) {
                weapon = i;
            }
        }
        if (weapon < 0) {
            problem("%s: unknown weapon", name);
            return TRUE;
        }
        out = per_weapon[weapon];
    }
    if (!parse_offset(value, out)) {
        problem("%s: use pitch yaw roll height side, e.g. 2 0 0 1 -1 (angles -45..45, height and side -30..30)", name);
    } else if (weapon >= 0) {
        per_weapon_set[weapon] = TRUE;
    }
    return TRUE;
}

/* out = a * b, both x y z w */
static void quat_mul(const float *a, const float *b, float *out)
{
    float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

/* view space: x right, y forward, z up. +pitch = muzzle up, +yaw = muzzle left */
static void turn_weapon(float *q, float pitch, float yaw, float roll)
{
    const float half = 3.14159265f / 360.0f;
    float rx[4] = {sinf(pitch * half), 0, 0, cosf(pitch * half)};
    float ry[4] = {0, sinf(roll * half), 0, cosf(roll * half)};
    float rz[4] = {0, 0, sinf(yaw * half), cosf(yaw * half)};
    float turn[4];
    quat_mul(rz, ry, turn);
    quat_mul(turn, rx, turn);
    quat_mul(turn, q, q);
}

#define WEAPONS_COMPONENT 0x14B8
#define CURRENT_WEAPON 0x58
#define ENTITY_SYSTEM_PTR 0x224DA38u
#define GET_ENTITY 0x70
#define GET_ENTITY_RVA 0x921A10u
#define ENTITY_GET_CLASS 0x18
#define CLASS_GET_NAME 0x10
static BYTE *weapon_base;

/* does this look like an object with its code in PreyDll? */
static BOOL game_object(const void *object)
{
    if ((UINT_PTR)object < 0x10000 || ((UINT_PTR)object & 7)) {
        return FALSE;
    }
    const BYTE *vtable = *(const BYTE *const *)object;
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)weapon_base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(weapon_base + dos->e_lfanew);
    return vtable >= weapon_base && vtable < weapon_base + nt->OptionalHeader.SizeOfImage;
}

/* index into weapon_names of what's in the player's hands, -1 if unknown */
static int held_weapon(void)
{
    BYTE *player = ((BYTE * (*)(void))(weapon_base + 0x157C990u))();
    if (!player) {
        return -1;
    }
    UINT32 id = *(UINT32 *)(player + WEAPONS_COMPONENT + CURRENT_WEAPON);
    void *system = *(void **)(weapon_base + ENTITY_SYSTEM_PTR);
    if (!id || !game_object(system) || (*(void ***)system)[GET_ENTITY / 8] != (void *)(weapon_base + GET_ENTITY_RVA)) {
        return -1;
    }
    void *entity = ((void *(*)(void *, UINT32))(weapon_base + GET_ENTITY_RVA))(system, id);
    if (!game_object(entity)) {
        return -1;
    }
    void *cls = ((void *(*)(void *))(*(void ***)entity)[ENTITY_GET_CLASS / 8])(entity);
    if (!game_object(cls)) {
        return -1;
    }
    const char *name = ((const char *(*)(void *))(*(void ***)cls)[CLASS_GET_NAME / 8])(cls);
    if (!name) {
        return -1;
    }
    int found = find_weapon(name);
    static char last[64];
    if (strncmp(last, name, sizeof last - 1)) {
        strncpy(last, name, sizeof last - 1);
        logline("holding %s (%s)", found < 0 ? "?" : weapon_names[found].name, name);
    }
    return found;
}

static void weapon_offsets_hook(void *anim, float dt)
{
    real_weapon_offsets(anim, dt);
    if (!offsets_on) {
        return;
    }
    BOOL any = logging;
    for (int i = 0; i < (int)WEAPONS; i++) {
        any = any || per_weapon_set[i];
    }
    int weapon = any ? held_weapon() : -1;
    const float *offset = weapon >= 0 && per_weapon_set[weapon] ? per_weapon[weapon] : all_weapons;
    if (offset[PITCH] == 0.0f && offset[YAW] == 0.0f && offset[ROLL] == 0.0f && offset[HEIGHT] == 0.0f &&
        offset[SIDE] == 0.0f) {
        return;
    }
    float *q = (float *)((BYTE *)anim + WEAPON_QUAT);
    float length = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    if (length > 0.9f && length < 1.1f) { /* leave anything odd alone */
        turn_weapon(q, offset[PITCH], offset[YAW], offset[ROLL]);
        q[4] += offset[SIDE] / 100.0f;
        q[6] += offset[HEIGHT] / 100.0f; /* position follows the quat: right, forward, up (meters) */
    }
}

static const char *fix_weapon_angle(BYTE *base)
{
    static const BYTE expect[11] = {0x0F, 0x28, 0xCE, 0x48, 0x8B, 0xCF, 0xE8, 0xF8, 0xE5, 0xFF, 0xFF};
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    BYTE *site = base + WEAPON_OFFSETS_CALL_RVA;
    if (WEAPON_OFFSETS_CALL_RVA + 5 > nt->OptionalHeader.SizeOfImage ||
        memcmp(site - 6, expect, sizeof expect)) {
        return "weapon angle skipped: different PreyDll.dll version";
    }
    real_weapon_offsets = (WeaponOffsets)(base + WEAPON_OFFSETS_RVA);
    weapon_base = base;
    if (!redirect_call(base, site, (void *)weapon_offsets_hook)) {
        return "weapon angle failed: could not hook";
    }
    return "weapon angle installed";
}

/* scroll wheel weapon switching */
#define DISPATCH_CALL_RVA 0x158FA05u
#define DISPATCH_RVA 0x15883F0u
#define SLOT_HANDLER_RVA 0x13371D0u /* quick select (number keys) */
#define GET_PLAYER_RVA 0x157C990u
#define SLOT_WEAPON_RVA 0x13312F0u
#define FIND_ENTITY_RVA 0x16A5650u
#define ACTION_NAMES_PTR 0x2C16838u
#define ACTION_SLOT0 0xB90 /* slots 1-9. slot 10 is at 0xB88 */
typedef void *(*Dispatch)(void *input, const char **action, int mode, float value);
typedef void *(*SlotHandler)(void *quickselect, const char **action, int mode, float value);
typedef BYTE *(*GetPlayer)(void);
typedef UINT32 *(*SlotWeapon)(void *variant);
typedef void *(*FindEntity)(UINT32 id);
static BOOL wheel_weapons = TRUE;
static int wheel_move; /* pending, signed */
static unsigned wheel_count;
static ULONGLONG wheel_time;

static void note_wheel(long z)
{
    if (!z) {
        return;
    }
    ULONGLONG now = GetTickCount64();
    int notches = (int)((z > 0 ? z : -z) / 120);
    if (!notches) {
        notches = 1;
    }
    if (now - wheel_time >= 60) {
        wheel_move = 0; /* stale, probably scrolled in a menu */
    }
    wheel_move += z > 0 ? -notches : notches;
    wheel_count++;
    wheel_time = now;
}

static void cycle_weapon(BYTE *quickselect, int step)
{
    BYTE *player = ((GetPlayer)(dll_base + GET_PLAYER_RVA))();
    BYTE *names = *(BYTE **)(dll_base + ACTION_NAMES_PTR);
    if (!player || !quickselect || !names) {
        return;
    }
    BYTE *weapons = player + 0x14B8;
    UINT32 current = *(UINT32 *)(weapons + 0x58); /* not updated until holstered */
    static UINT32 picked;
    static ULONGLONG picked_time;
    ULONGLONG now = GetTickCount64();
    UINT32 from = picked && now - picked_time < 1500 ? picked : current;
    int slot[10], count = 0, at = -1;
    UINT32 held[10];
    for (int i = 0; i < 10; i++) {
        BYTE *entry = quickselect + 0x80 + 24 * i;
        if (*(int *)entry != 1) {
            continue;
        }
        UINT32 *id = ((SlotWeapon)(dll_base + SLOT_WEAPON_RVA))(entry + 8);
        if (!id || !*id || !((FindEntity)(dll_base + FIND_ENTITY_RVA))(*id)) {
            continue;
        }
        if (*id == from) {
            at = count;
        }
        held[count] = *id;
        slot[count++] = i;
    }
    if (!count) {
        return;
    }
    int next = at < 0 ? (step > 0 ? 0 : count - 1) : ((at + step) % count + count) % count;
    picked = held[next];
    picked_time = now;
    if (picked == current) {
        /* pressing the current weapon does nothing. if it's on its way out, requeue it */
        if (weapons[0x78]) {
            *(UINT32 *)(weapons + 0x64) = current;
        }
        return;
    }
    /* equips on press */
    int key = slot[next] == 9 ? 0xB88 : ACTION_SLOT0 + 8 * slot[next];
    const char **action = (const char **)(names + key);
    SlotHandler handler = (SlotHandler)(dll_base + SLOT_HANDLER_RVA);
    handler(quickselect, action, 1, 1.0f);
    handler(quickselect, action, 2, 0.0f);
}

/* wheel is bound to this (opens the weapon menu). other keys use it too, so only eat it
   right after a scroll */
#define WHEEL_MENU_ACTION "mouse_enter_focusmode"

static void *dispatch_hook(void *input, const char **action, int mode, float value)
{
    static char swallowed[64];
    static unsigned done;
    const char *name = action ? *action : NULL;
    if (wheel_weapons && name && *name) {
        BOOL fresh = wheel_time && GetTickCount64() - wheel_time < 60;
        if (!fresh && mode == 1 && !strcmp(name, WHEEL_MENU_ACTION)) {
            swallowed[0] = 0;
        }
        if (fresh && !strcmp(name, WHEEL_MENU_ACTION)) {
            strncpy(swallowed, name, sizeof swallowed - 1);
            if (done != wheel_count) {
                done = wheel_count;
                int step = wheel_move;
                wheel_move = 0;
                if (step) {
                    cycle_weapon(*(BYTE **)((BYTE *)input + 0x48), step);
                }
            }
            return NULL;
        }
        if (swallowed[0] && mode == 2 && !strcmp(swallowed, name)) {
            swallowed[0] = 0;
            return NULL;
        }
    }
    return ((Dispatch)(dll_base + DISPATCH_RVA))(input, action, mode, value);
}

static const char *fix_wheel(BYTE *base)
{
    static const BYTE call[5] = {0xE8, 0xE6, 0x89, 0xFF, 0xFF};
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (ACTION_NAMES_PTR + 8 > nt->OptionalHeader.SizeOfImage || memcmp(base + DISPATCH_CALL_RVA, call, 5)) {
        return "weapon wheel skipped: different PreyDll.dll version";
    }
    dll_base = base;
    if (!redirect_call(base, base + DISPATCH_CALL_RVA, (void *)dispatch_hook)) {
        return "weapon wheel failed: could not hook";
    }
    return "weapon wheel installed";
}

/* prey_custom.cfg */
#define CONSOLE_PTR_RVA 0x224DA40
#define CONSOLE_VTABLE_RVA 0x1DA79A8
#define GETCVAR_RVA 0x0E20E80
#define RUNCALLBACKS_IAT_RVA 0x1C74798 /* runs once a frame */
#define FRAMEWORK_PTR_RVA 0x224DA28
#define HUD_ELEMENT_ID 0x7777
#define CVAR_ONCHANGE_OFFSET 0x38

/* ICVar vtable */
enum { V_GETFVAL = 4, V_GETSTRING = 5, V_FORCESET = 10, V_GETTYPE = 14 };
#define CVAR_STRING 3
#define MAX_SETTINGS 128

typedef struct {
    char name[96];
    char value[160];
    int writes;
    BOOL missing_logged;
    BOOL wait_logged;
} Setting;
static Setting settings[MAX_SETTINGS];
static int nsettings;
static FILETIME cfg_time;
static BYTE *game;
static ULONGLONG first_tick, last_tick;
static void (*real_run_callbacks)(void);

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    char *e = s + strlen(s);
    while (e > s && strchr(" \t\r\n", e[-1])) {
        *--e = 0;
    }
    return s;
}

/* trailing comments: needs whitespace before, ignored inside quotes */
static void strip_comment(char *s)
{
    int quoted = 0;
    for (char *p = s; *p; p++) {
        if (*p == '"') {
            quoted = !quoted;
        } else if (!quoted && p > s && (p[-1] == ' ' || p[-1] == '\t') &&
                   (*p == '#' || *p == ';' || (*p == '/' && p[1] == '/') || (*p == '-' && p[1] == '-'))) {
            *p = 0;
            return;
        }
    }
}

static void load_settings(void)
{
    wchar_t path[MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (!sibling(path, L"prey_custom.cfg") || !GetFileAttributesExW(path, GetFileExInfoStandard, &info)) {
        logging = FALSE;
        no_sway = FALSE;
        no_fringe = FALSE;
        nsettings = 0;
        wheel_weapons = TRUE;
        offsets_on = TRUE;
        direct_mouse = TRUE;
        direct_scale = 1.0f;
        zoom_ratio = 1.0f;
        memset(all_weapons, 0, sizeof all_weapons);
        memset(per_weapon_set, 0, sizeof per_weapon_set);
        memset(&cfg_time, 0, sizeof cfg_time);
        return;
    }
    if (!CompareFileTime(&info.ftLastWriteTime, &cfg_time)) {
        return;
    }
    FILE *f = _wfopen(path, L"r");
    if (!f) {
        return; /* locked by the editor, retry later */
    }
    cfg_time = info.ftLastWriteTime;
    logging = FALSE;
    no_sway = FALSE;
    no_fringe = FALSE;
    nsettings = 0;
    wheel_weapons = TRUE;
    offsets_on = TRUE;
    direct_mouse = TRUE;
    direct_scale = 1.0f;
    zoom_ratio = 1.0f;
    memset(all_weapons, 0, sizeof all_weapons);
    memset(per_weapon_set, 0, sizeof per_weapon_set);
    char line[512];
    BOOL top = TRUE;
    while (nsettings < MAX_SETTINGS && fgets(line, sizeof line, f)) {
        char *p = line;
        if (top && !strncmp(p, "\xEF\xBB\xBF", 3)) {
            p += 3; /* BOM */
        }
        top = FALSE;
        p = trim(p);
        if (!*p || *p == ';' || *p == '#' || !strncmp(p, "--", 2) || !strncmp(p, "//", 2)) {
            continue;
        }
        strip_comment(p);
        p = trim(p);
        char *eq = strchr(p, '=');
        if (!eq) {
            problem("ignored line without '=': %s", p);
            continue;
        }
        *eq = 0;
        char *name = trim(p), *value = trim(eq + 1);
        size_t len = strlen(value);
        if (len >= 2 && value[0] == '"' && value[len - 1] == '"') {
            value[len - 1] = 0;
            value++;
        }
        if (!_stricmp(name, "disable_all_fixes")) {
            if (!strcmp(value, "1")) {
                problem("disable_all_fixes: takes effect after a restart");
            }
            continue;
        }
        if (!_stricmp(name, "logging")) {
            logging = !strcmp(value, "1");
            continue;
        }
        if (!_stricmp(name, "disable_text_aberration")) {
            no_fringe = !strcmp(value, "1");
            continue;
        }
        if (!_stricmp(name, "psi_leveling")) {
            continue; /* startup only, same as psi_volume */
        }
        if (!_stricmp(name, "psi_volume")) {
            continue; /* read at startup, the bank only loads once */
        }
        if (!_stricmp(name, "disable_menu_sway")) {
            no_sway = !strcmp(value, "1");
            continue;
        }
        if (!_stricmp(name, "weapon_offset_enabled")) {
            offsets_on = strcmp(value, "0") != 0;
            continue;
        }
        if (weapon_setting(name, value)) {
            continue;
        }
        if (!_stricmp(name, "wheel_weapons")) {
            wheel_weapons = strcmp(value, "0") != 0;
            continue;
        }
        if (!_stricmp(name, "raw_input") || !_stricmp(name, "direct_mouse")) {
            direct_mouse = !strcmp(value, "1");
            continue;
        }
        if (!_stricmp(name, "raw_input_scale") || !_stricmp(name, "direct_mouse_scale")) {
            char *end;
            double v = strtod(value, &end);
            if (end != value && !*end && v >= 0.05 && v <= 20.0) {
                direct_scale = (float)v;
            } else {
                problem("raw_input_scale: use a number from 0.05 to 20");
            }
            continue;
        }
        if (!_stricmp(name, "zoom_sensitivity_ratio")) {
            char *end;
            double v = strtod(value, &end);
            if (end != value && !*end && (v == 0.0 || (v >= 0.05 && v <= 10.0))) {
                zoom_ratio = (float)v;
            } else {
                problem("zoom_sensitivity_ratio: use a number from 0.05 to 10, or 0 for the game's own");
            }
            continue;
        }
        Setting *s = &settings[nsettings];
        if (!*name || !*value || strlen(name) >= sizeof s->name || strlen(value) >= sizeof s->value) {
            continue;
        }
        memset(s, 0, sizeof *s);
        strcpy(s->name, name);
        strcpy(s->value, value);
        nsettings++;
    }
    fclose(f);
    logline("prey_custom.cfg: %d setting(s) loaded", nsettings);
}

static BOOL matches(void *var, const char *want)
{
    void **vt = *(void ***)var;
    int type = ((int (*)(void *))vt[V_GETTYPE])(var);
    const char *have = ((const char *(*)(void *))vt[V_GETSTRING])(var);
    if (type == CVAR_STRING) {
        return have && !strcmp(have, want);
    }
    char *end;
    double w = strtod(want, &end);
    if (end == want || *end) {
        return have && !strcmp(have, want);
    }
    double d = w - ((float (*)(void *))vt[V_GETFVAL])(var);
    return d < 0.0001 && d > -0.0001;
}

/* same check the cvar handlers do. null in menus/startup and some handlers crash then */
static void *vcall(void *obj, int offset)
{
    return obj ? ((void *(*)(void *))(*(void ***)obj)[offset / 8])(obj) : NULL;
}

static BOOL hud_ready(void)
{
    void *ui = vcall(vcall(*(void **)(game + FRAMEWORK_PTR_RVA), 0x70), 0xC0);
    return ui && ((void *(*)(void *, int))(*(void ***)ui)[3])(ui, HUD_ELEMENT_ID);
}

static void apply_settings(ULONGLONG now)
{
    void *console = *(void **)(game + CONSOLE_PTR_RVA);
    if (!console || *(BYTE **)console != game + CONSOLE_VTABLE_RVA) {
        return;
    }
    void *(*get)(void *, const char *) = (void *)(game + GETCVAR_RVA);

    for (int i = 0; i < nsettings; i++) {
        Setting *s = &settings[i];
        void *var = get(console, s->name);
        if (!var) {
            if (!s->missing_logged && now - first_tick > 60000) {
                problem("%s: no such setting in the game", s->name);
                s->missing_logged = TRUE;
            }
            continue;
        }
        if (matches(var, s->value)) {
            continue;
        }
        /* has an onchange handler, wait for a level */
        if (*(void **)((BYTE *)var + CVAR_ONCHANGE_OFFSET) && !hud_ready()) {
            if (!s->wait_logged) {
                logline("%s: waiting until a level is loaded", s->name);
                s->wait_logged = TRUE;
            }
            continue;
        }
        ((void (*)(void *, const char *))(*(void ***)var)[V_FORCESET])(var, s->value);
        if (s->writes < 3) {
            if (matches(var, s->value)) {
                logline("%s = %s applied", s->name, s->value);
            } else {
                problem("%s = %s: game did not accept it", s->name, s->value);
            }
            s->writes++;
        }
    }
}

#define GAME_PTR_RVA 0x224DA28u

/* prey's own entry in the windows volume mixer. windows remembers it for Prey.exe.
   level < 0 only reads it */
static BOOL mixer_volume(float *level)
{
    static const GUID clsid = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
    static const GUID iid_enum = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
    static const GUID iid_mgr = {0xBFA971F1, 0x4D5E, 0x40BB, {0x93, 0x5E, 0x96, 0x70, 0x39, 0xBF, 0xBE, 0xE4}};
    IMMDeviceEnumerator *list = NULL;
    IMMDevice *device = NULL;
    IAudioSessionManager *manager = NULL;
    ISimpleAudioVolume *volume = NULL;
    HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    BOOL ok = SUCCEEDED(CoCreateInstance(&clsid, NULL, CLSCTX_ALL, &iid_enum, (void **)&list)) &&
              SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(list, eRender, eConsole, &device)) &&
              SUCCEEDED(IMMDevice_Activate(device, &iid_mgr, CLSCTX_ALL, NULL, (void **)&manager)) &&
              SUCCEEDED(IAudioSessionManager_GetSimpleAudioVolume(manager, NULL, FALSE, &volume)) &&
              SUCCEEDED(*level < 0 ? ISimpleAudioVolume_GetMasterVolume(volume, level)
                                   : ISimpleAudioVolume_SetMasterVolume(volume, *level, NULL));
    if (volume) {
        ISimpleAudioVolume_Release(volume);
    }
    if (manager) {
        IAudioSessionManager_Release(manager);
    }
    if (device) {
        IMMDevice_Release(device);
    }
    if (list) {
        IMMDeviceEnumerator_Release(list);
    }
    if (SUCCEEDED(com)) {
        CoUninitialize();
    }
    return ok;
}

/* IConsole::Register(name, float *, default, flags, help, onchange, modify) */
typedef void *(*RegisterFloat)(void *, const char *, float *, float, int, const char *, void *, BYTE);
#define REGISTER_FLOAT_SLOT 0x40
#define VOLUME_CVAR "prey_global_volume"

static void update_volume(void)
{
    static float wanted = 1.0f, applied;
    static BOOL registered;
    static ULONGLONG last;
    ULONGLONG now = GetTickCount64();
    if (now - last < 50) {
        return;
    }
    last = now;
    if (!registered) {
        void *console = *(void **)(game + CONSOLE_PTR_RVA);
        if (!console || *(BYTE **)console != game + CONSOLE_VTABLE_RVA) {
            return;
        }
        float current = -1.0f;
        if (!mixer_volume(&current) || !(current >= 0.0f && current <= 1.0f)) {
            current = 1.0f;
        }
        RegisterFloat add = (RegisterFloat)(*(void ***)console)[REGISTER_FLOAT_SLOT / 8];
        add(console, VOLUME_CVAR, &wanted, current, 0, "Prey's volume in the Windows mixer", NULL, 1);
        wanted = applied = current;
        registered = TRUE;
        logline("global volume: starting at %.0f%%", current * 100.0f);
        return;
    }
    if (wanted == applied || !(wanted >= 0.0f && wanted <= 1.0f)) {
        return;
    }
    float level = wanted;
    if (mixer_volume(&level)) {
        applied = wanted;
    }
}

static void on_frame(void)
{
    real_run_callbacks();
    update_volume();
    ULONGLONG now = GetTickCount64();
    if (now - last_tick < 500) {
        return;
    }
    if (!first_tick) {
        first_tick = now;
    }
    last_tick = now;
    load_settings();
    if (nsettings) {
        apply_settings(now);
    }
}

static const char *hook_frame(BYTE *base)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    DWORD size = nt->OptionalHeader.SizeOfImage;
    void **vt = (void **)(base + CONSOLE_VTABLE_RVA);
    if (CONSOLE_PTR_RVA + 8 > size || vt[0xB8 / 8] != (void *)(base + GETCVAR_RVA)) {
        return "custom settings skipped: different PreyDll.dll version";
    }

    void **slot = (void **)(base + RUNCALLBACKS_IAT_RVA);
    HMODULE steam = GetModuleHandleW(L"steam_api64.dll");
    if (steam && *slot != (void *)GetProcAddress(steam, "SteamAPI_RunCallbacks")) {
        logline("note: SteamAPI_RunCallbacks was already hooked by something else; chaining to it");
    }
    DWORD old, tmp;
    if (!VirtualProtect(slot, 8, PAGE_READWRITE, &old)) {
        return "custom settings failed: could not unprotect import table";
    }
    game = base;
    real_run_callbacks = (void (*)(void)) * slot;
    *slot = (void *)on_frame;
    VirtualProtect(slot, 8, old, &tmp);
    return "custom settings ready";
}

/* containers replaying their open sound after load */
/* postload replays anim_open from frame 0, sounds and all. start it on the last frame instead */
#define POSTLOAD_CALL_RVA 0x10D9E6A
#define PLAY_ANIM_RVA 0x10D9840
#define ACTIVATE_RVA 0x16AF410

typedef struct {
    float transTime, keyTime, speed, multilayer, unused0, weight;
    UINT32 flags, userToken;
    UINT64 extra[3];
} AnimParams;

static void restore_open(BYTE *container, const char **animName)
{
    static int logged;
    void *entity = *(void **)(container + 0x38);
    ((void (*)(void *, char))(game_base + ACTIVATE_RVA))(entity, 1);
    void *character = ((void *(*)(void *, int))(*(void ***)entity)[0x2D8 / 8])(entity, 0);
    if (!character) {
        return;
    }
    void *skeleton = ((void *(*)(void *))(*(void ***)character)[0x28 / 8])(character);
    void *animSet = ((void *(*)(void *))(*(void ***)character)[0x68 / 8])(character);
    int id = ((int (*)(void *, const char *))(*(void ***)animSet)[0x10 / 8])(animSet, *animName);
    if (id < 0) {
        return;
    }

    AnimParams p;
    memset(&p, 0, sizeof p);
    p.transTime = 0.0f;
    p.keyTime = 1.0f; /* game passes -1 */
    p.speed = 1.0f;
    p.multilayer = 1.0f;
    p.weight = 1.0f;
    p.flags = 4; /* CA_REPEAT_LAST_KEY */
    ((void (*)(void *, int, float))(*(void ***)skeleton)[0x50 / 8])(skeleton, 0, 0.0f);
    ((void (*)(void *, int, const AnimParams *))(*(void ***)skeleton)[0x48 / 8])(skeleton, id, &p);
    if (logged < 5) {
        logline("container restored already open (%s)", *animName);
        logged++;
    }
}

static const char *fix_containers(BYTE *base)
{
    static const BYTE play_start[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x56, 0x48, 0x83,
                                      0xEC, 0x60, 0x48, 0x8B, 0x59, 0x38, 0x48, 0x8B};
    static const BYTE call[] = {0xE8, 0xD1, 0xF9, 0xFF, 0xFF};
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (ACTIVATE_RVA >= nt->OptionalHeader.SizeOfImage ||
        memcmp(base + PLAY_ANIM_RVA, play_start, sizeof play_start) ||
        memcmp(base + POSTLOAD_CALL_RVA, call, sizeof call)) {
        return "container fix skipped: PreyDll.dll is modified or a different version";
    }

    BYTE *stub = (BYTE *)alloc_near(base);
    if (!stub) {
        return "container fix failed: no memory near PreyDll.dll";
    }
    void *target = (void *)restore_open;
    memcpy(stub, "\xFF\x25\0\0\0\0", 6);
    memcpy(stub + 6, &target, 8);
    DWORD old, tmp;
    if (!VirtualProtect(stub, 4096, PAGE_EXECUTE_READ, &old)) {
        return "container fix failed: could not protect stub";
    }

    game_base = base;
    BYTE *site = base + POSTLOAD_CALL_RVA;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) {
        return "container fix failed: could not unprotect code";
    }
    INT32 disp = (INT32)(stub - (site + 5));
    memcpy(site + 1, &disp, 4);
    VirtualProtect(site, 5, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    return "container fix applied";
}

/* sfx slider */
/* the bank applies the slider curve 2x on sfx and 3x on enemies (-12/-18 dB at half).
   flatten the extras as Init.bnk is read */
#define BANKREAD_SLOT_RVA 0x1D91FB8 /* IAkIOHookBlocking::Read */
#define BANKREAD_RVA 0x0D7EBD0

typedef struct {
    UINT64 position;
    UINT32 bufferSize, requestedSize;
} TransferInfo;
typedef int (*BankRead)(void *, void *, const void *, void *, TransferInfo *);
static BankRead real_bank_read;
static const char *slider_status = "sfx slider fix: PreyDll.dll not found at load";
static const char *sprint_status = "sprint look fix: PreyDll.dll not found at load";

/* param, type, accum, prop, curve id, scaling, npoints, (0,-1) */
static const struct {
    const char *name;
    BYTE sig[22];
} extra_curves[] = {
    {"sfx bus, voice volume", {0x77, 0xFC, 0xFA, 0xDA, 0x00, 0x01, 0x00, 0x52, 0xBC, 0x2B, 0x1D,
                               0x02, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0xBF}},
    {"enemies bus, bus volume", {0x77, 0xFC, 0xFA, 0xDA, 0x00, 0x01, 0x05, 0x9C, 0x78, 0x08, 0x08,
                                 0x02, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0xBF}},
};

static void flatten_curves(BYTE *data, UINT32 size)
{
    if (size < sizeof extra_curves[0].sig) {
        return;
    }
    for (UINT32 i = 0; i <= size - sizeof extra_curves[0].sig; i++) {
        if (data[i] != extra_curves[0].sig[0]) {
            continue;
        }
        for (int c = 0; c < 2; c++) {
            if (memcmp(data + i, extra_curves[c].sig, sizeof extra_curves[c].sig)) {
                continue;
            }
            memset(data + i + 18, 0, 4); /* -1 -> 0 */
            static int logged;
            if (logged < 8) {
                logline("sfx slider fix: removed extra curve (%s)", extra_curves[c].name);
                logged++;
            }
        }
    }
}

/* every psi power hangs off one actor mixer in Player.bnk, on the "psi" bus. it has a single
   property (priority 80), so we turn that into a volume and keep the size the same */
static void quiet_psi(BYTE *data, UINT32 size)
{
    /* bus, parent, flags, prop count, prop id, value */
    static const BYTE sig[15] = {0x23, 0x53, 0x77, 0x3C, 0x00, 0x00, 0x00, 0x00,
                                 0x00, 0x01, 0x06, 0x00, 0x00, 0xA0, 0x42};
    if (psi_volume >= 100 || size < sizeof sig) {
        return;
    }
    for (UINT32 i = 0; i <= size - sizeof sig; i++) {
        if (data[i] != sig[0] || memcmp(data + i, sig, sizeof sig)) {
            continue;
        }
        float db = psi_volume > 0 ? 20.0f * log10f(psi_volume / 100.0f) : -96.0f;
        data[i + 10] = 0; /* AkPropID volume */
        memcpy(data + i + 11, &db, 4);
        logline("psi volume: set to %.0f%% (%.1f dB)", psi_volume, db);
    }
}

static int bank_read_hook(void *self_, void *file, const void *hint, void *buffer, TransferInfo *info)
{
    int result = real_bank_read(self_, file, hint, buffer, info);
    if (result == 1) {
        flatten_curves(buffer, info->requestedSize);
        quiet_psi(buffer, info->requestedSize);
    }
    return result;
}

/* only Init.bnk goes through the io hook. the game reads the other banks itself and hands
   them to wwise from memory, through this audio impl method */
#define REGBANK_SLOT_RVA 0x1D91848
#define REGBANK_RVA 0x0D7BD70
#define UNREGBANK_RVA 0x0D7CDF0 /* the next slot */

typedef struct {
    BYTE *data;
    void *unused;
    size_t size;
} FileEntry;
typedef int (*RegisterBank)(void *, FileEntry *);
static RegisterBank real_register_bank, real_unregister_bank;
static const char *psi_status = "psi volume: PreyDll.dll not found at load";

/* psi_leveling = 1: the loud psi sounds get turned down to a bit under what a typical one measures.
   sound id in Player.bnk, attenuation in tenths of a dB. measured offline from the recordings */
typedef struct {
    UINT32 id;
    UINT16 cut;
} Trim;
static const Trim psi_trims[] = {
    {11995400u, 8},
    {21836470u, 64},
    {26564068u, 33},
    {42293012u, 56},
    {86255320u, 56},
    {89148264u, 73},
    {116881141u, 6},
    {120684957u, 56},
    {124445441u, 25},
    {132355784u, 6},
    {134534748u, 56},
    {159944065u, 45},
    {170793680u, 25},
    {182192378u, 56},
    {186810740u, 30},
    {194152254u, 66},
    {197326524u, 30}, /* combat focus ending, turned down by ear */
    {208675821u, 5},
    {216052423u, 80},
    {224674929u, 8},
    {232739542u, 36},
    {243684866u, 64},
    {253882998u, 56},
    {299962091u, 56},
    {303215427u, 142},
    {311480059u, 30},
    {330551450u, 39},
    {331984015u, 66},
    {335092293u, 80},
    {335405549u, 22},
    {341306637u, 5},
    {343631187u, 45},
    {356213222u, 25},
    {370376705u, 30},
    {396856296u, 9},
    {430014837u, 48},
    {431717394u, 12},
    {468869246u, 80},
    {484025482u, 54},
    {488440548u, 36},
    {494873168u, 142},
    {509025019u, 45},
    {530254937u, 42},
    {569679454u, 142},
    {575782479u, 36},
    {586967900u, 26},
    {591587256u, 15},
    {597475528u, 56},
    {609860370u, 64},
    {612272797u, 26},
    {613006909u, 30},
    {620204883u, 36},
    {632638564u, 39},
    {634680040u, 82},
    {648209192u, 28},
    {652575258u, 66},
    {653076084u, 80},
    {659293950u, 62},
    {676693341u, 56},
    {714716883u, 48},
    {720518441u, 142},
    {722177639u, 73},
    {741521580u, 56},
    {745692335u, 48},
    {757083632u, 36},
    {760406326u, 34},
    {765309039u, 45},
    {796450901u, 33},
    {824790892u, 36},
    {825827887u, 64},
    {827005969u, 56},
    {831812924u, 19},
    {844039446u, 22},
    {874929629u, 22},
    {874983233u, 50},
    {880717634u, 15},
    {907830009u, 48},
    {908785940u, 30},
    {918616975u, 73},
    {936952080u, 36},
    {937152129u, 25},
    {943098222u, 42},
    {957701918u, 56},
    {981355030u, 42},
    {987040820u, 26},
    {1000329267u, 48},
    {1010531035u, 11},
    {1014843550u, 48},
    {1040621760u, 56},
    {1041961138u, 15},
    {1047239387u, 54},
    {1055907714u, 38},
    {1061359555u, 18},
    {1061368216u, 32},
    {1063614959u, 56},
    {1070441535u, 56},
};
#define NTRIMS (sizeof psi_trims / sizeof psi_trims[0])

static int find_trim(UINT32 id)
{
    int low = 0, high = (int)NTRIMS - 1;
    while (low <= high) {
        int mid = (low + high) / 2;
        if (psi_trims[mid].id == id) {
            return psi_trims[mid].cut;
        }
        if (psi_trims[mid].id < id) {
            low = mid + 1;
        } else {
            high = mid - 1;
        }
    }
    return 0;
}

/* where the property count sits inside a sound object, or 0 if it doesn't parse.
   object: id, source (14 bytes), fx, attach flag, bus, parent, flags, count, ids, values */
static size_t sound_props(const BYTE *object, size_t len)
{
    size_t at = 4 + 14;
    if (len < at + 2 || (object[4] & 15) != 1) { /* plain codec sources only */
        return 0;
    }
    BYTE effects = object[at + 1];
    at += 2;
    if (effects) {
        at += 1 + 7 * (size_t)effects;
    }
    at += 1 + 4 + 4 + 1;
    if (at >= len || at + 1 + 5 * (size_t)object[at] > len || object[at] > 40) {
        return 0;
    }
    return at;
}

/* a copy of the bank with the quieter volumes in it, or NULL if it has none of these sounds.
   most sounds have no volume property, so one is added and the bank grows. HIRC has to be the
   last chunk, so nothing that is used in place moves */
static BYTE *level_bank(const BYTE *bank, size_t size, size_t *out_size, int *changed)
{
    size_t chunk = 0;
    UINT32 len = 0;
    while (chunk + 8 <= size) {
        memcpy(&len, bank + chunk + 4, 4);
        if (len > size - chunk - 8) {
            return NULL;
        }
        if (!memcmp(bank + chunk, "HIRC", 4)) {
            break;
        }
        chunk += 8 + (size_t)len;
    }
    if (chunk + 12 > size || chunk + 8 + len != size) {
        return NULL;
    }

    BYTE *out = VirtualAlloc(NULL, size + 5 * NTRIMS, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!out) {
        return NULL;
    }
    memcpy(out, bank, chunk + 12);
    size_t in = chunk + 12, to = in;
    UINT32 count, done = 0;
    memcpy(&count, bank + chunk + 8, 4);
    *changed = 0;
    for (; done < count && in + 9 <= size; done++) {
        UINT32 length, id;
        memcpy(&length, bank + in + 1, 4);
        if (length < 4 || length > size - in - 5) {
            break;
        }
        const BYTE *object = bank + in + 5;
        memcpy(&id, object, 4);
        int cut = bank[in] == 2 ? find_trim(id) : 0;
        size_t props = cut ? sound_props(object, length) : 0;
        /* room for every entry once. a second copy of an id would overflow it */
        if (!props || *changed >= (int)NTRIMS) {
            memcpy(out + to, bank + in, 5 + (size_t)length);
            to += 5 + (size_t)length;
            in += 5 + (size_t)length;
            continue;
        }
        BYTE n = object[props];
        const BYTE *ids = object + props + 1, *values = ids + n;
        int volume = -1;
        for (int i = 0; i < n; i++) {
            if (ids[i] == 0) {
                volume = i;
            }
        }
        BYTE *o = out + to + 5;
        memcpy(o, object, props);
        /* up to 3 dB under typical for the loud ones, less for those that were only just over */
        float db = -(cut + (cut < 30 ? cut : 30)) / 10.0f;
        UINT32 grown = length;
        if (volume >= 0) {
            memcpy(o + props, object + props, length - props);
            float old;
            memcpy(&old, values + 4 * volume, 4);
            db += old;
            memcpy(o + props + 1 + n + 4 * volume, &db, 4);
        } else {
            BYTE *p = o + props;
            *p++ = (BYTE)(n + 1);
            *p++ = 0; /* AkPropID volume */
            memcpy(p, ids, n);
            p += n;
            memcpy(p, &db, 4);
            p += 4;
            memcpy(p, values, length - props - 1 - n);
            grown = length + 5;
        }
        out[to] = bank[in];
        memcpy(out + to + 1, &grown, 4);
        to += 5 + (size_t)grown;
        in += 5 + (size_t)length;
        ++*changed;
    }
    if (done != count || in != size || !*changed) {
        VirtualFree(out, 0, MEM_RELEASE);
        return NULL;
    }
    UINT32 chunk_len = (UINT32)(to - chunk - 8);
    memcpy(out + chunk + 4, &chunk_len, 4);
    *out_size = to;
    return out;
}

/* banks we swapped. wwise finds a bank by its address when unloading, so it needs ours back */
static struct {
    FileEntry *entry;
    BYTE *copy;
} leveled[8];

static int register_bank_hook(void *self_, FileEntry *entry)
{
    if (!entry || !entry->data) {
        return real_register_bank(self_, entry);
    }
    quiet_psi(entry->data, (UINT32)entry->size);

    int slot = 0, changed = 0;
    while (slot < 8 && leveled[slot].copy) {
        slot++;
    }
    size_t size = 0;
    BYTE *copy = psi_leveling && slot < 8 ? level_bank(entry->data, entry->size, &size, &changed) : NULL;
    if (!copy) {
        return real_register_bank(self_, entry);
    }
    BYTE *data = entry->data;
    size_t old_size = entry->size;
    entry->data = copy;
    entry->size = size;
    int result = real_register_bank(self_, entry);
    entry->data = data;
    entry->size = old_size;
    if (result != 1) {
        problem("psi leveling: the game rejected the changed bank");
        VirtualFree(copy, 0, MEM_RELEASE);
        return real_register_bank(self_, entry);
    }
    leveled[slot].entry = entry;
    leveled[slot].copy = copy;
    logline("psi leveling: turned down %d sounds", changed);
    return result;
}

static int unregister_bank_hook(void *self_, FileEntry *entry)
{
    for (int i = 0; i < 8; i++) {
        if (!leveled[i].copy || leveled[i].entry != entry) {
            continue;
        }
        BYTE *data = entry->data;
        entry->data = leveled[i].copy;
        int result = real_unregister_bank(self_, entry);
        entry->data = data;
        if (result == 1) {
            VirtualFree(leveled[i].copy, 0, MEM_RELEASE);
            leveled[i].copy = NULL;
        }
        return result;
    }
    return real_unregister_bank(self_, entry);
}

static const char *fix_psi_volume(BYTE *base)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    void **slot = (void **)(base + REGBANK_SLOT_RVA);
    if (REGBANK_SLOT_RVA + 16 > nt->OptionalHeader.SizeOfImage || slot[0] != (void *)(base + REGBANK_RVA) ||
        slot[1] != (void *)(base + UNREGBANK_RVA)) {
        return "psi volume skipped: different PreyDll.dll version";
    }
    DWORD old, tmp;
    if (!VirtualProtect(slot, 16, PAGE_READWRITE, &old)) {
        return "psi volume failed: could not unprotect data";
    }
    real_register_bank = (RegisterBank)slot[0];
    real_unregister_bank = (RegisterBank)slot[1];
    slot[0] = (void *)register_bank_hook;
    slot[1] = (void *)unregister_bank_hook;
    VirtualProtect(slot, 16, old, &tmp);
    return "psi volume hook installed";
}

/* has to happen in DllMain, Init.bnk loads early */
static const char *fix_sfx_slider(BYTE *base)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    void **slot = (void **)(base + BANKREAD_SLOT_RVA);
    if (BANKREAD_SLOT_RVA + 8 > nt->OptionalHeader.SizeOfImage || *slot != (void *)(base + BANKREAD_RVA)) {
        return "sfx slider fix skipped: different PreyDll.dll version";
    }
    DWORD old, tmp;
    if (!VirtualProtect(slot, 8, PAGE_READWRITE, &old)) {
        return "sfx slider fix failed: could not unprotect data";
    }
    real_bank_read = (BankRead)*slot;
    *slot = (void *)bank_read_hook;
    VirtualProtect(slot, 8, old, &tmp);
    return "sfx slider fix installed";
}

/* sprint look slowdown */
/* scale = (1 + blend*(sprint-1)) * weapon. zero the middle term */
#define SPRINT_SCALE_RVA 0x158F563u

static const char *fix_sprint_look(BYTE *base)
{
    static const BYTE expect[20] = {0xF3, 0x0F, 0x5C, 0x0D, 0xBD, 0xF5, 0x6E, 0x00, 0xF3, 0x0F,
                                    0x59, 0xC1, 0xF3, 0x0F, 0x58, 0x05, 0xB1, 0xF5, 0x6E, 0x00};
    static const BYTE zero[4] = {0x0F, 0x57, 0xC0, 0x90}; /* xorps xmm0,xmm0; nop */
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    BYTE *at = base + SPRINT_SCALE_RVA;
    if (SPRINT_SCALE_RVA + sizeof expect > nt->OptionalHeader.SizeOfImage ||
        memcmp(at, expect, sizeof expect)) {
        return "sprint look fix skipped: different PreyDll.dll version";
    }
    DWORD old, tmp;
    if (!VirtualProtect(at + 8, 4, PAGE_EXECUTE_READWRITE, &old)) {
        return "sprint look fix failed: could not unprotect code";
    }
    memcpy(at + 8, zero, 4);
    VirtualProtect(at + 8, 4, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), at + 8, 4);
    return "sprint look fix installed";
}

/* menu sway: every menu file has a CameraPerspective class that tilts and shifts the screen after
   the cursor or right stick. both its functions scale that by 2, so make it 0 in the unpacked file the
   game holds in memory */
#define PAK_VTABLE_RVA 0x1d94530u
#define PAK_FOPEN 0x118
#define PAK_FREADRAW 0x128
#define PAK_CACHED 0x138
#define PAK_FSEEK 0x1a0
#define PAK_FCLOSE 0x1b0
#define PAK_FOPEN_RVA 0xd97d50u
#define PAK_FREADRAW_RVA 0xd986e0u
#define PAK_CACHED_RVA 0xd974a0u
#define PAK_FSEEK_RVA 0xd98d10u
#define PAK_FCLOSE_RVA 0xd96f50u
#define MENU_LIMIT (4u << 20)

typedef void *(*PakOpen)(void *pak, const char *name, const char *mode, unsigned flags);
typedef size_t (*PakRead)(void *pak, void *data, size_t size, size_t count, void *file);
typedef int (*PakClose)(void *pak, void *file);
typedef void *(*PakCached)(void *pak, void *file, size_t *size);
typedef size_t (*PakSeek)(void *pak, void *file, long offset, int mode);

static PakOpen real_pak_open;
static CRITICAL_SECTION menu_lock;

/* storereg; pop; push 2; storereg; pop - the registers tell the two functions apart */
static int still_menu(BYTE *data, size_t size)
{
    static const BYTE mouse[18] = {0x87, 1, 0, 7, 0x17, 0x96, 5, 0, 7, 2, 0, 0, 0, 0x87, 1, 0, 6, 0x17};
    static const BYTE stick[18] = {0x87, 1, 0, 4, 0x17, 0x96, 5, 0, 7, 2, 0, 0, 0, 0x87, 1, 0, 3, 0x17};
    int found = 0;
    for (size_t i = 0; i + sizeof mouse <= size; i++) {
        if (!memcmp(data + i, mouse, sizeof mouse) || !memcmp(data + i, stick, sizeof stick)) {
            data[i + 9] = 0;
            found++;
        }
    }
    return found;
}

/* the red double on menu text is a drop shadow baked into the files: pure red, no blur, 4 or 5 px.
   layout: id, rgba, blur x, blur y, angle, distance, strength, flags. clear the alpha */
static int hide_red_text(BYTE *data, size_t size)
{
    static const BYTE red[5] = {0, 0xFF, 0, 0, 0xFF};
    static const BYTE no_blur[8];
    int found = 0;
    for (size_t i = 0; i + 24 <= size; i++) {
        const BYTE *p = data + i;
        if (!memcmp(p, red, sizeof red) && !memcmp(p + 5, no_blur, sizeof no_blur) && !p[17] && !p[18] &&
            (p[19] == 4 || p[19] == 5) && !p[20]) {
            data[i + 4] = 0;
            found++;
        }
    }
    return found;
}

static int patch_menu(BYTE *data, size_t size)
{
    return (no_sway ? still_menu(data, size) : 0) + (no_fringe ? hide_red_text(data, size) : 0);
}

/* files stored without compression are read straight from the pak, past our edit. a fresh read
   that still has something to patch means that happened */
static BOOL reads_unpatched(void *pak, const char *name, unsigned flags)
{
    void **vt = *(void ***)pak;
    PakRead read_raw = (PakRead)vt[PAK_FREADRAW / 8];
    static BYTE data[MENU_LIMIT];
    void *in = real_pak_open(pak, name, "rb", flags);
    if (!in) {
        return FALSE;
    }
    size_t size = 0, got;
    while (size < sizeof data && (got = read_raw(pak, data + size, 1, sizeof data - size, in)) > 0 &&
           got <= sizeof data - size) {
        size += got;
    }
    ((PakClose)vt[PAK_FCLOSE / 8])(pak, in);
    return patch_menu(data, size) > 0;
}

static BOOL is_menu(const char *name)
{
    const char *ext = strrchr(name, '.');
    return ext && !_stricmp(ext, ".gfx") && !strchr(name, ':');
}

/* global volume slider */
/* the settings menu is built from gameoptions.xml (binary xml). we add one entry to the audio page,
   bound to a setting of our own, which drives prey's entry in the windows volume mixer */

typedef struct {
    UINT32 tag, content;
    UINT16 nattr, nchild;
    UINT32 parent, attr, child, reserved;
} XmlNode;

typedef struct {
    char magic[8];
    UINT32 size, node_pos, nodes, attr_pos, attrs, child_pos, childs, str_pos, str_size;
} XmlHeader;

static const char *const slider_strings[] = {
    "ArkOptionAttribute", "Action", VOLUME_CVAR, "Label", "Global Volume", "SetOnChange", "true",
    "Default", "1", "Widget", "ArkOptionSlider", "Min", "0.0", "Max", "1.0", "Decimals", "2",
    "Unit", "0.01", "Normalize", "",
};
enum {
    S_ATTRIBUTE, S_ACTION, S_CVAR, S_LABEL, S_NAME, S_ONCHANGE, S_TRUE, S_DEFAULT, S_ONE, S_WIDGET,
    S_SLIDER, S_MIN, S_ZERO, S_MAX, S_FULL, S_DECIMALS, S_TWO, S_UNIT, S_STEP, S_NORMALIZE, S_EMPTY,
    S_COUNT
};

/* returns a patched copy, or NULL if this isn't the file we expect */
static BYTE *add_volume_slider(const BYTE *in, size_t len, size_t *out_len)
{
    XmlHeader h;
    if (len < sizeof h) {
        return NULL;
    }
    memcpy(&h, in, sizeof h);
    if (memcmp(h.magic, "CryXmlB", 8) || h.size != len || h.nodes > 100000 || h.attrs > 100000 ||
        h.childs > 100000 || h.node_pos + h.nodes * sizeof(XmlNode) > len || h.attr_pos + h.attrs * 8 > len ||
        h.child_pos + h.childs * 4 > len || h.str_pos + h.str_size != len || !h.str_size || in[len - 1]) {
        return NULL;
    }
    const XmlNode *node = (const XmlNode *)(in + h.node_pos);
    const UINT32 *attr = (const UINT32 *)(in + h.attr_pos);
    const char *str = (const char *)(in + h.str_pos);

    if (node[0].tag >= h.str_size || strcmp(str + node[0].tag, "ArkOptionLayout")) {
        return NULL;
    }

    /* the list holding the music slider */
    UINT32 list = 0;
    for (UINT32 n = 0; n < h.nodes && !list; n++) {
        for (UINT32 a = node[n].attr; a < node[n].attr + node[n].nattr && a < h.attrs; a++) {
            if (attr[a * 2 + 1] < h.str_size && !strcmp(str + attr[a * 2 + 1], "s_MusicVolume")) {
                list = node[n].parent;
            }
        }
    }
    if (!list || list >= h.nodes || node[list].child + node[list].nchild > h.childs) {
        return NULL;
    }

    UINT32 off[S_COUNT], extra = 0;
    for (int i = 0; i < S_COUNT; i++) {
        off[i] = h.str_size + extra;
        extra += (UINT32)strlen(slider_strings[i]) + 1;
    }

    XmlHeader o = h;
    o.nodes = h.nodes + 3;
    o.attrs = h.attrs + 9;
    o.childs = h.childs + node[list].nchild + 3; /* the list's children move to the end */
    o.node_pos = sizeof o;
    /* the game rejects the file unless the tables come in this order */
    o.child_pos = o.node_pos + o.nodes * sizeof(XmlNode);
    o.attr_pos = o.child_pos + o.childs * 4;
    o.str_pos = o.attr_pos + o.attrs * 8;
    o.str_size = h.str_size + extra;
    o.size = o.str_pos + o.str_size;

    BYTE *out = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, o.size);
    if (!out) {
        return NULL;
    }
    memcpy(out, &o, sizeof o);
    XmlNode *nodes = (XmlNode *)(out + o.node_pos);
    UINT32 *attrs = (UINT32 *)(out + o.attr_pos);
    UINT32 *childs = (UINT32 *)(out + o.child_pos);
    char *strings = (char *)(out + o.str_pos);
    memcpy(nodes, node, h.nodes * sizeof(XmlNode));
    memcpy(attrs, attr, h.attrs * 8);
    memcpy(childs, in + h.child_pos, h.childs * 4);
    memcpy(strings, str, h.str_size);
    for (int i = 0; i < S_COUNT; i++) {
        strcpy(strings + off[i], slider_strings[i]);
    }

    static const BYTE pairs[9][2] = {
        {S_ACTION, S_CVAR}, {S_LABEL, S_NAME}, {S_ONCHANGE, S_TRUE}, {S_DEFAULT, S_ONE},
        {S_MIN, S_ZERO}, {S_MAX, S_FULL}, {S_DECIMALS, S_TWO}, {S_UNIT, S_STEP}, {S_NORMALIZE, S_TRUE},
    };
    for (int i = 0; i < 9; i++) {
        attrs[(h.attrs + i) * 2] = off[pairs[i][0]];
        attrs[(h.attrs + i) * 2 + 1] = off[pairs[i][1]];
    }

    /* attribute > widget > slider, listed above music */
    UINT32 first = h.childs, count = node[list].nchild;
    UINT32 a = h.nodes, w = a + 1, s = a + 2;
    childs[first] = a;
    memcpy(childs + first + 1, childs + node[list].child, count * 4);
    childs[first + count + 1] = w;
    childs[first + count + 2] = s;
    nodes[list].child = first;
    nodes[list].nchild = (UINT16)(count + 1);
    nodes[a] = (XmlNode){off[S_ATTRIBUTE], off[S_EMPTY], 4, 1, list, h.attrs, first + count + 1, 0};
    nodes[w] = (XmlNode){off[S_WIDGET], off[S_EMPTY], 0, 1, a, h.attrs + 4, first + count + 2, 0};
    nodes[s] = (XmlNode){off[S_SLIDER], off[S_EMPTY], 5, 0, w, h.attrs + 4, o.childs, 0};

    *out_len = o.size;
    return out;
}

/* every binary xml goes through one of these calls. we swap the options layout in memory */
#define XML_FROM_BUFFER_RVA 0xE437E0u
#define XML_FROM_FILE_RVA 0xE43900u
#define PAK_PTR_RVA 0x224D9E8u
/* mode 0 makes the game take its own copy of the buffer */
typedef void **(*XmlFromBuffer)(char *, void **, int, BYTE *, size_t, int *);
typedef void **(*XmlFromFile)(char *, void **, const char *, int *);
static XmlFromBuffer real_xml_from_buffer;
static XmlFromFile real_xml_from_file;

/* TRUE if the buffer was the options layout and the patched one loaded */
static BOOL load_with_slider(char *error, void **node, const BYTE *data, size_t size, int *code)
{
    size_t patched_size = 0;
    BYTE *patched = add_volume_slider(data, size, &patched_size);
    if (!patched) {
        return FALSE;
    }
    real_xml_from_buffer(error, node, 0, patched, patched_size, code);
    HeapFree(GetProcessHeap(), 0, patched);
    if (*code || !*node) {
        problem("volume slider: the game rejected the patched menu");
        return FALSE;
    }
    logline("volume slider: added to the settings menu");
    return TRUE;
}

static void **xml_from_buffer_hook(char *error, void **node, int mode, BYTE *data, size_t size, int *code)
{
    /* if we swap it, the original buffer is never freed. it's 30 KB, once */
    if (data && load_with_slider(error, node, data, size, code)) {
        return node;
    }
    return real_xml_from_buffer(error, node, mode, data, size, code);
}

static void **xml_from_file_hook(char *error, void **node, const char *name, int *code)
{
    void *pak = *(void **)(weapon_base + PAK_PTR_RVA);
    size_t len = name ? strlen(name) : 0, want = strlen("gameoptions.xml");
    if (pak && real_pak_open && len >= want && !_stricmp(name + len - want, "gameoptions.xml")) {
        void **vt = *(void ***)pak;
        void *file = real_pak_open(pak, name, "rb", 0);
        if (file) {
            size_t size = 0;
            BYTE *data = ((PakCached)vt[PAK_CACHED / 8])(pak, file, &size);
            BOOL done = data && load_with_slider(error, node, data, size, code);
            ((PakClose)vt[PAK_FCLOSE / 8])(pak, file);
            if (done) {
                return node;
            }
        }
    }
    return real_xml_from_file(error, node, name, code);
}

static const char *hook_xml(BYTE *base)
{
    static const struct {
        DWORD site, target;
    } calls[] = {
        {0xE3B6BB, XML_FROM_BUFFER_RVA},
        {0xE3C8B2, XML_FROM_BUFFER_RVA},
        {0xE4A14E, XML_FROM_FILE_RVA},
    };
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    for (int i = 0; i < 3; i++) {
        BYTE *site = base + calls[i].site;
        int rel;
        if (calls[i].site + 5 > nt->OptionalHeader.SizeOfImage || site[0] != 0xE8) {
            return "volume slider skipped: different PreyDll.dll version";
        }
        memcpy(&rel, site + 1, 4);
        if (site + 5 + rel != base + calls[i].target) {
            return "volume slider skipped: different PreyDll.dll version";
        }
    }
    weapon_base = base;
    real_xml_from_buffer = (XmlFromBuffer)(base + XML_FROM_BUFFER_RVA);
    real_xml_from_file = (XmlFromFile)(base + XML_FROM_FILE_RVA);
    for (int i = 0; i < 3; i++) {
        void *hook = calls[i].target == XML_FROM_FILE_RVA ? (void *)xml_from_file_hook : (void *)xml_from_buffer_hook;
        if (!redirect_call(base, base + calls[i].site, hook)) {
            return "volume slider failed: could not hook";
        }
    }
    return "volume slider hooks installed";
}

static void *pak_open_hook(void *pak, const char *name, const char *mode, unsigned flags)
{
    void *file = real_pak_open(pak, name, mode, flags);
    if (!file || !name || !mode || mode[0] != 'r') {
        return file;
    }
    if ((!no_sway && !no_fringe) || !is_menu(name)) {
        return file;
    }
    void **vt = *(void ***)pak;
    EnterCriticalSection(&menu_lock);
    size_t size = 0;
    BYTE *data = ((PakCached)vt[PAK_CACHED / 8])(pak, file, &size);
    if (data && size <= MENU_LIMIT && patch_menu(data, size)) {
        if (reads_unpatched(pak, name, flags)) {
            problem("menu patch: the game reads around it for %s", name);
        } else {
            logline("menu file patched: %s", name);
        }
    }
    /* getting the data moved the read position to the end */
    ((PakSeek)vt[PAK_FSEEK / 8])(pak, file, 0, SEEK_SET);
    LeaveCriticalSection(&menu_lock);
    return file;
}

static const char *hook_pak(BYTE *base)
{
    IMAGE_DOS_HEADER *dos = (IMAGE_DOS_HEADER *)base;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
    if (PAK_VTABLE_RVA + PAK_FCLOSE + 8 > nt->OptionalHeader.SizeOfImage) {
        return "menu sway hook skipped: different PreyDll.dll version";
    }
    void **vt = (void **)(base + PAK_VTABLE_RVA);
    if (vt[PAK_FOPEN / 8] != (void *)(base + PAK_FOPEN_RVA) ||
        vt[PAK_FREADRAW / 8] != (void *)(base + PAK_FREADRAW_RVA) ||
        vt[PAK_FCLOSE / 8] != (void *)(base + PAK_FCLOSE_RVA) ||
        vt[PAK_CACHED / 8] != (void *)(base + PAK_CACHED_RVA) ||
        vt[PAK_FSEEK / 8] != (void *)(base + PAK_FSEEK_RVA)) {
        return "menu sway hook skipped: different PreyDll.dll version";
    }
    void **slot = &vt[PAK_FOPEN / 8];
    DWORD old, tmp;
    if (!VirtualProtect(slot, 8, PAGE_READWRITE, &old)) {
        return "menu sway hook failed: could not unprotect data";
    }
    InitializeCriticalSection(&menu_lock);
    real_pak_open = (PakOpen)*slot;
    *slot = (void *)pak_open_hook;
    VirtualProtect(slot, 8, old, &tmp);
    return "menu sway hook installed";
}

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
    if (all_off) {
        logline("all fixes disabled (disable_all_fixes = 1 in prey_custom.cfg)");
        return TRUE;
    }
    BYTE *prey = (BYTE *)GetModuleHandleW(L"PreyDll.dll");
    report(intro_status);
    report(slider_status);
    report(psi_status);
    report(sprint_status);
    if (prey) {
        report(hook_pak(prey));
        report(hook_xml(prey));
        report(fix_cursor(prey));
        report(hook_frame(prey));
        report(fix_containers(prey));
        report(fix_weapon_turn(prey));
        report(fix_keypad_speed(prey));
        report(fix_wheel(prey));
        report(fix_direct_mouse(prey));
        report(fix_supersampling(prey));
        report(fix_weapon_angle(prey));
    } else {
        problem("PreyDll.dll not loaded, nothing else patched");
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
/* dinput: grab mouse deltas and wheel */
typedef HRESULT(WINAPI *CreateDevice)(void *self, const GUID *guid, void **device, void *outer);
typedef HRESULT(WINAPI *GetState)(void *device, DWORD size, void *data);
static CreateDevice real_create_device;
static GetState real_get_state;

static HRESULT WINAPI get_state_hook(void *device, DWORD size, void *data)
{
    HRESULT hr = real_get_state(device, size, data);
    if (SUCCEEDED(hr) && data && (size == 16 || size == 20)) {
        LONG *move = (LONG *)data;
        note_move(move[0], move[1]);
        note_wheel(move[2]);
    }
    return hr;
}

static BOOL swap_slot(void **slot, void *with, void **old_value)
{
    DWORD old, tmp;
    if (*slot == with) {
        return TRUE;
    }
    if (!VirtualProtect(slot, 8, PAGE_READWRITE, &old)) {
        return FALSE;
    }
    *old_value = *slot;
    *slot = with;
    VirtualProtect(slot, 8, old, &tmp);
    return TRUE;
}

typedef HRESULT(WINAPI *SetCoop)(void *device, HWND window, DWORD flags);
static SetCoop real_set_coop;
static void *keyboard;

static HRESULT WINAPI set_coop_hook(void *device, HWND window, DWORD flags)
{
    /* NOWINKEY (0x10) also turns off every other program's RegisterHotKey, and exclusive (1) does
       too. ask for plain shared (2) instead */
    if (device == keyboard && (flags & 0x11)) {
        DWORD wanted = (flags & ~0x11u) | 2;
        logline("keyboard: cooperative level 0x%lx changed to 0x%lx", flags, wanted);
        flags = wanted;
    }
    return real_set_coop(device, window, flags);
}

static HRESULT WINAPI create_device_hook(void *self, const GUID *guid, void **device, void *outer)
{
    static const GUID mouse = {0x6F1D2B60, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
    static const GUID keys = {
        0x6F1D2B61, 0xD5A0, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
    HRESULT hr = real_create_device(self, guid, device, outer);
    if (SUCCEEDED(hr) && guid && !memcmp(guid, &keys, sizeof keys)) {
        keyboard = *device;
        if (!swap_slot((*(void ***)*device) + 13, (void *)set_coop_hook, (void **)&real_set_coop)) {
            problem("hotkey fix failed: could not hook the keyboard");
        }
    }
    if (SUCCEEDED(hr) && guid && !memcmp(guid, &mouse, sizeof mouse)) {
        swap_slot((*(void ***)*device) + 9, (void *)get_state_hook, (void **)&real_get_state);
    }
    return hr;
}

HRESULT WINAPI DirectInput8Create(HINSTANCE a, DWORD b, const void *c, void **d, void *e)
{
    HRESULT(WINAPI * f)(HINSTANCE, DWORD, const void *, void **, void *) = (void *)fwd("DirectInput8Create");
    HRESULT hr = f ? f(a, b, c, d, e) : E_FAIL;
    if (!all_off && SUCCEEDED(hr) && d && *d) {
        swap_slot((*(void ***)*d) + 3, (void *)create_device_hook, (void **)&real_create_device);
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
        /* before PreyDll runs anything */
        wchar_t log[MAX_PATH];
        if (sibling(log, L"prey_fixes.log")) {
            DeleteFileW(log);
        }
        read_startup_flags();
        BYTE *prey = (BYTE *)GetModuleHandleW(L"PreyDll.dll");
        if (prey && !all_off) {
            intro_status = skip_intros(prey);
            slider_status = fix_sfx_slider(prey);
            psi_status = fix_psi_volume(prey);
            sprint_status = fix_sprint_look(prey);
        }
    }
    return TRUE;
}
