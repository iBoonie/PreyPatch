/* quiet_loading: effects and voices stay at zero from the start of a level load until the continue
   prompt is closed. the level is already making noise back there and some of it is very loud.
   music is left alone, and the saved volume sliders are never touched. the prompt's own click is let
   through */
#include "../core/common.h"

/* wwise ids are FNV-1 of the lowercase name */
#define VOLUME_SFX 0xDAFAFC77u                /* volume_sfx */
#define VOLUME_DIALOG 0x75613186u             /* volume_dialog */
#define PROMPT_SHOWN 925838225u               /* Play_Show_ContinuePrompt */
#define PROMPT_CLOSED 3868894460u             /* Play_Close_ContinuePrompt */
#define PROMPT_CLICK 2381360357u              /* Play_Pause_Menu_Continue_Open */
#define CLICK_LENGTH 300
#define LEVEL_LOAD_START 21
#define EVERY_OBJECT ((UINT64)-1) /* AK_INVALID_GAME_OBJECT */
#define CVAR_GETFVAL 4
#define GIVE_UP_LOADING (3 * 60 * 1000)       /* a load that never finishes */
#define GIVE_UP_PROMPT (15 * 1000)            /* a load with no prompt after it */

typedef UINT32 (*Post)(UINT32, void *, void *, void *, void *, void *, void *, void *);
typedef int (*SetRtpc)(UINT32 id, float value, UINT64 object, int ms, int curve, int bypass);
typedef void (*SystemEvent)(void *, int, UINT_PTR, UINT_PTR);
static Post real_post;
static SetRtpc real_rtpc;
static SystemEvent real_event;

/* what to put back afterwards */
static struct {
    UINT32 id;
    UINT64 object;
    float value;
} volumes[16];
static int nvolumes;
static BOOL muted;
static ULONGLONG deadline; /* 0 = wait for the prompt to close */
static ULONGLONG click_over; /* volume is up for the click until then */
static CRITICAL_SECTION lock;

/* hold the lock */
static void remember(UINT32 id, UINT64 object, float value)
{
    int i = 0;
    while (i < nvolumes && (volumes[i].id != id || volumes[i].object != object)) {
        i++;
    }
    if (i < 16) {
        volumes[i].id = id;
        volumes[i].object = object;
        volumes[i].value = value;
        if (i == nvolumes) {
            nvolumes++;
        }
    }
}

/* the game only sends a volume once a slider leaves its default, so take them from the settings */
static void remember_sliders(void)
{
    static const struct {
        UINT32 id;
        const char *cvar;
    } sliders[] = {{VOLUME_SFX, "s_SFXVolume"}, {VOLUME_DIALOG, "s_DialogVolume"}};
    void *console = *(void **)(prey + game->console_ptr);
    if (!console || *(BYTE **)console != prey + game->console_vtable) {
        return;
    }
    void *(*get)(void *, const char *) = (void *)(prey + game->get_cvar);
    for (int i = 0; i < 2; i++) {
        void *var = get(console, sliders[i].cvar);
        if (!var) {
            problem("quiet loading: no %s setting", sliders[i].cvar);
            continue;
        }
        float value = ((float (*)(void *))(*(void ***)var)[CVAR_GETFVAL])(var);
        EnterCriticalSection(&lock);
        remember(sliders[i].id, EVERY_OBJECT, value);
        LeaveCriticalSection(&lock);
    }
}

static void set_muted(BOOL mute)
{
    EnterCriticalSection(&lock);
    if (muted != mute) {
        muted = mute;
        for (int i = 0; i < nvolumes; i++) {
            real_rtpc(volumes[i].id, mute ? 0.0f : volumes[i].value, volumes[i].object, 0, 4, 0);
        }
    }
    LeaveCriticalSection(&lock);
}

static int on_set_rtpc(UINT32 id, float value, UINT64 object, int ms, int curve, int bypass)
{
    if (id != VOLUME_SFX && id != VOLUME_DIALOG) {
        return real_rtpc(id, value, object, ms, curve, bypass);
    }
    EnterCriticalSection(&lock);
    remember(id, object, value);
    int result = real_rtpc(id, muted ? 0.0f : value, object, ms, curve, bypass);
    LeaveCriticalSection(&lock);
    return result;
}

static UINT32 on_post(UINT32 id, void *object, void *flags, void *callback, void *cookie, void *externals,
                      void *playing, void *spare)
{
    if (id == PROMPT_SHOWN) {
        deadline = 0;
    } else if (id == PROMPT_CLICK && muted) {
        click_over = GetTickCount64() + CLICK_LENGTH;
        set_muted(FALSE);
    } else if (id == PROMPT_CLOSED) {
        click_over = 0;
        set_muted(FALSE);
    }
    return real_post(id, object, flags, callback, cookie, externals, playing, spare);
}

static void on_system_event(void *game_, int event, UINT_PTR a, UINT_PTR b)
{
    if (event == LEVEL_LOAD_START && quiet_loading) {
        if (!muted) {
            remember_sliders();
        }
        deadline = GetTickCount64() + GIVE_UP_LOADING;
        click_over = 0;
        set_muted(TRUE);
    }
    real_event(game_, event, a, b);
    if (event == (int)game->load_end_event && muted && deadline) {
        deadline = GetTickCount64() + GIVE_UP_PROMPT;
    }
}

/* every frame */
void quiet_loading_tick(void)
{
    /* the screen is still up for a moment after the click */
    if (click_over && GetTickCount64() > click_over) {
        click_over = 0;
        set_muted(TRUE);
    }
    if (muted && deadline && GetTickCount64() > deadline) {
        set_muted(FALSE);
    }
}

/* jump from the start of a function to hook. returns a stub that runs the original.
   len covers whole instructions that don't care where they run from */
static void *detour(DWORD rva, size_t len, const void *hook)
{
    BYTE *stub = alloc_near();
    if (!stub) {
        return NULL;
    }
    put_jump(stub, hook);
    memcpy(stub + 16, prey + rva, len);
    put_jump(stub + 16 + len, prey + rva + len);
    DWORD old;
    if (!VirtualProtect(stub, 4096, PAGE_EXECUTE_READ, &old)) {
        return NULL;
    }
    return stub;
}

static BOOL redirect(DWORD rva, size_t len, const BYTE *stub)
{
    BYTE code[16] = {0xE9};
    INT32 disp = (INT32)(stub - (prey + rva + 5));
    memcpy(code + 1, &disp, 4);
    memset(code + 5, 0x90, len - 5);
    return write_code(prey + rva, code, len);
}

const char *quiet_loading_fix(void)
{
    static const BYTE post_start[5] = {0x48, 0x89, 0x74, 0x24, 0x20};
    static const BYTE rtpc_start[9] = {0x48, 0x83, 0xEC, 0x48, 0x0F, 0xB6, 0x44, 0x24, 0x78};
    void **slot = (void **)(prey + game->system_event_slot);

    if (!expect(game->post_event, post_start, sizeof post_start) ||
        !expect(game->set_rtpc, rtpc_start, sizeof rtpc_start) || !in_prey(slot, 8) ||
        *slot != (void *)(prey + game->system_event)) {
        return "quiet loading skipped: different PreyDll.dll version";
    }
    InitializeCriticalSection(&lock);
    BYTE *post = detour(game->post_event, sizeof post_start, (void *)on_post);
    BYTE *rtpc = detour(game->set_rtpc, sizeof rtpc_start, (void *)on_set_rtpc);
    if (!post || !rtpc) {
        return "quiet loading failed: no memory near PreyDll.dll";
    }
    real_post = (Post)(post + 16);
    real_rtpc = (SetRtpc)(rtpc + 16);
    /* the load events go in last, so nothing gets muted unless it can be undone */
    if (!redirect(game->post_event, sizeof post_start, post) || !redirect(game->set_rtpc, sizeof rtpc_start, rtpc) ||
        !swap_slot(slot, (void *)on_system_event, (void **)&real_event)) {
        return "quiet loading failed: could not patch";
    }
    return "quiet loading installed";
}
