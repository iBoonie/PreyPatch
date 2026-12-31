#include "../core/common.h"

#define STAT_CURRENT 0x18

typedef int (*AddModifier)(void *stat, float value, float time, int flag, int order);
static float *keypad_speed; /* patched code reads this */
static float main_fov; /* before the zoom */
BOOL in_examine;

/* the FOV slider */
float slider_fov(void)
{
    BYTE *globals = *(BYTE **)(prey + game->look_globals);
    float fov = globals ? *(float *)(globals + 8) : 0.0f;
    return fov >= 20.0f && fov <= 160.0f ? fov : DEFAULT_HFOV;
}

/* tan(fov/2) / tan(normal/2), so a zoomed screen feels like normal look */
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
    return ((AddModifier)(prey + game->add_modifier))(stat, value, time, flag, order);
}

static void *examine_look_hook(void *input, float *out, float dt)
{
    float fov = *(float *)((BYTE *)input - game->player_input + game->player_hfov);
    /* the stat rests at the default whatever the slider says, so shift both */
    float shift = slider_fov() - DEFAULT_HFOV;
    /* main_fov stays 0 if the zoom-in call was never seen. shifting that would give a huge multiplier */
    float before = main_fov > 0.0f ? main_fov : DEFAULT_HFOV;
    *keypad_speed = match_speed(fov + shift, before + shift);
    in_examine = TRUE;
    void *result = ((LookRotation)(prey + game->look_rotation))(input, out, dt);
    in_examine = FALSE;
    return result;
}

/* keypads and workstations use cameraSpeedMultiplier for look speed. feed them our own number */
const char *screen_look_speed(void)
{
    if (!expect(game->examine_look_call, game->examine_look, sizeof game->examine_look) ||
        !expect(game->examine_zoom_call, game->examine_zoom, sizeof game->examine_zoom)) {
        return "screen look speed skipped: different PreyDll.dll version";
    }
    keypad_speed = (float *)alloc_near();
    if (!keypad_speed) {
        return "screen look speed failed: no memory near PreyDll.dll";
    }
    *keypad_speed = 1.0f;
    if (!hook_call(game->examine_zoom_call, 5, (void *)add_modifier_hook) ||
        !hook_call(game->examine_look_call, 5, (void *)examine_look_hook)) {
        return "screen look speed failed: could not hook";
    }
    BYTE load[8] = {0xF3, 0x0F, 0x10, 0x05}; /* movss xmm0,[keypad_speed] */
    INT32 disp = (INT32)((BYTE *)keypad_speed - (prey + game->examine_load + 8));
    memcpy(load + 4, &disp, 4);
    if (!write_code(prey + game->examine_load, load, sizeof load)) {
        return "screen look speed failed: could not unprotect code";
    }
    return "screen look speed applied";
}
