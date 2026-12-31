#include "../core/common.h"

typedef void (*EnableEffect)(void *effects, UINT64 id);
static EnableEffect real_enable;

/* the screen effect the game turns on when you crouch or crawl. it still gets its normal disable
   when you stand up, which does nothing if it never started */
static void enable_hook(void *effects, UINT64 id)
{
    if (!no_crouch_vignette) {
        real_enable(effects, id);
    }
}

const char *crouch_vignette_toggle(void)
{
    /* mov rdx, 0x21b554f05790f517 */
    static const BYTE effect_id[10] = {0x48, 0xBA, 0x17, 0xF5, 0x90, 0x57, 0xF0, 0x54, 0xB5, 0x21};
    DWORD call = game->vignette_call;
    BYTE expected[5] = {0xE8};
    INT32 disp = (INT32)(game->effect_enable - (call + 5));
    memcpy(expected + 1, &disp, 4);
    if (!expect(call - 17, effect_id, sizeof effect_id) || !expect(call, expected, sizeof expected)) {
        return "crouch vignette toggle skipped: different PreyDll.dll version";
    }
    real_enable = (EnableEffect)(prey + game->effect_enable);
    if (!hook_call(call, sizeof expected, (void *)enable_hook)) {
        return "crouch vignette toggle failed: could not hook";
    }
    return "crouch vignette toggle installed";
}
