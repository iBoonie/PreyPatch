#include "../core/common.h"

/* look scale is (1 + blend * (sprint - 1)) * weapon. zero the middle term */
const char *no_sprint_slowdown(void)
{
    static const BYTE patch[4] = {0x0F, 0x57, 0xC0, 0x90}; /* xorps xmm0,xmm0; nop */

    if (!expect(game->sprint_scale, game->sprint_before, sizeof game->sprint_before)) {
        return "no sprint slowdown skipped: different PreyDll.dll version";
    }
    if (!write_code(prey + game->sprint_scale + 8, patch, sizeof patch)) {
        return "no sprint slowdown failed: could not unprotect code";
    }
    return "no sprint slowdown applied";
}
