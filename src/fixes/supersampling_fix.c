#include "../core/common.h"

/* r_Supersampling breaks use/pickup and markers: they mix up render size and window size through
   the HUD viewport. fix up the viewport at those 3 calls */
typedef void (*GetViewport)(void *hud, int *x, int *y, int *w, int *h, float *aspect);

typedef struct {
    int render_w, render_h, window_w, window_h;
} Sizes;

static BOOL supersampled(Sizes *z)
{
    BYTE *r = *(BYTE **)(prey + game->renderer_ptr);
    if (!r) {
        return FALSE;
    }
    z->render_w = *(int *)(r + game->render_size);
    z->render_h = *(int *)(r + game->render_size + 4);
    z->window_w = *(int *)(r + game->window_size);
    z->window_h = *(int *)(r + game->window_size + 4);
    return z->window_w > 0 && z->window_h > 0 && z->render_h > 0 &&
           z->render_w * 4 > z->window_w * 5; /* 1.25x+ */
}

/* game does (x + w*frac) * render/window / camw. pick x,w so that equals frac */
static void aim_viewport(void *hud, int *x, int *y, int *w, int *h, float *aspect)
{
    ((GetViewport)(*(void ***)hud)[0x1E8 / 8])(hud, x, y, w, h, aspect);
    Sizes z;
    BYTE *system = *(BYTE **)(prey + game->system_ptr);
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

const char *supersampling_fix(void)
{
    static const BYTE aim[6] = {0xFF, 0x90, 0xE8, 0x01, 0x00, 0x00};
    static const BYTE marker[7] = {0x41, 0xFF, 0x92, 0xE8, 0x01, 0x00, 0x00};
    if (!in_prey(prey + game->renderer_ptr, 8) || !expect(game->aim_view, aim, sizeof aim) ||
        !expect(game->marker_1, marker, sizeof marker) || !expect(game->marker_2, marker, sizeof marker)) {
        return "supersampling fix skipped: different PreyDll.dll version";
    }
    if (!hook_call(game->aim_view, sizeof aim, (void *)aim_viewport) ||
        !hook_call(game->marker_1, sizeof marker, (void *)marker_viewport) ||
        !hook_call(game->marker_2, sizeof marker, (void *)marker_viewport)) {
        return "supersampling fix failed: could not hook";
    }
    return "supersampling fix installed";
}
