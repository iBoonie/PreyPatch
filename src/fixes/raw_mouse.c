#include "../core/common.h"

#define LOOK_PITCH 0x38
#define LOOK_YAW 0x40

BOOL raw_input = TRUE;
float raw_scale = 1.0f;
float zoom_ratio = 1.0f; /* 0 = leave the game's */
static LONG new_x, new_y, frame_x, frame_y;
static BOOL new_data;
static LookRotation game_look; /* the original, past our jmp */

void note_move(long x, long y)
{
    new_x += x;
    new_y += y;
    new_data = TRUE;
}

/* zoomed fov over normal fov, 1.0 when not zoomed */
static float zoom_fraction(BYTE *input)
{
    float normal = slider_fov();
    float fov = *(float *)(input - game->player_input + game->player_hfov) - DEFAULT_HFOV + normal;
    return fov >= 1.0f && fov < normal - 0.5f ? fov / normal : 1.0f;
}

static void *look_hook(void *input, float *out, float dt)
{
    if (new_data) { /* can run more than once per poll */
        frame_x = new_x;
        frame_y = new_y;
        new_x = new_y = 0;
        new_data = FALSE;
    }
    float *pitch = (float *)((BYTE *)input + LOOK_PITCH), *yaw = (float *)((BYTE *)input + LOOK_YAW);
    /* both are 0 in menus and cutscenes, leave those alone */
    if (*pitch == 0.0f && *yaw == 0.0f) {
        return game_look(input, out, dt);
    }
    if (raw_input) { /* skips CryInput's smoothing and accel */
        BYTE *globals = *(BYTE **)(prey + game->look_globals);
        BOOL invert = globals && *(int *)(globals + 0x28);
        *pitch = (invert ? (float)frame_y : -(float)frame_y) * raw_scale;
        *yaw = -(float)frame_x * raw_scale;
    }
    float zoom = !in_examine && zoom_ratio > 0.0f && (*pitch != 0.0f || *yaw != 0.0f)
                     ? zoom_fraction((BYTE *)input)
                     : 1.0f;
    if (zoom >= 1.0f) {
        return game_look(input, out, dt);
    }

    /* scale by the zoom amount, with the game's own aim slowdown off for this call */
    float *aim = (float *)((BYTE *)input + game->aim_slowdown);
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

const char *raw_mouse(void)
{
    static const BYTE start[9] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC};
    BYTE *site = prey + game->look_rotation;
    if (!in_prey(prey + game->look_globals, 8) || !expect(game->look_rotation, start, sizeof start)) {
        return "raw mouse skipped: different PreyDll.dll version";
    }
    BYTE *stub = alloc_near();
    if (!stub) {
        return "raw mouse failed: no memory near PreyDll.dll";
    }
    /* +0 jumps to the hook. +16 is the 5 bytes we overwrite, then back to the original */
    put_jump(stub, (void *)look_hook);
    memcpy(stub + 16, site, 5);
    put_jump(stub + 21, site + 5);
    game_look = (LookRotation)(stub + 16);

    BYTE jump[5] = {0xE9};
    INT32 disp = (INT32)(stub - (site + 5));
    memcpy(jump + 1, &disp, 4);
    DWORD old;
    if (!VirtualProtect(stub, 4096, PAGE_EXECUTE_READ, &old) || !write_code(site, jump, sizeof jump)) {
        return "raw mouse failed: could not unprotect code";
    }
    return "raw mouse ready";
}
