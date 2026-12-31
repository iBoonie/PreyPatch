#include "common.h"


static void (*real_run_callbacks)(void);

static void on_frame(void)
{
    static ULONGLONG last;
    real_run_callbacks();
    update_volume();
    quiet_loading_tick();
    ULONGLONG now = GetTickCount64();
    if (now - last < 500) {
        return;
    }
    last = now;
    load_settings();
    apply_settings(now);
}

const char *frame_tick(void)
{
    void **console = (void **)(prey + game->console_vtable);
    if (!in_prey(prey + game->console_ptr, 8) || console[0xB8 / 8] != (void *)(prey + game->get_cvar)) {
        return "frame tick skipped: different PreyDll.dll version";
    }
    if (!swap_slot((void **)(prey + game->run_callbacks_iat), (void *)on_frame, (void **)&real_run_callbacks)) {
        return "frame tick failed: could not unprotect import table";
    }
    return "frame tick ready";
}
