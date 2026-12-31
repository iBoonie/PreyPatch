#include "../core/common.h"

/* the cursor gets stuck after alt-tab or the overlay because the show count drifts */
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
static const struct {
    BYTE op[3];
    BYTE oplen;
} sites[] = {
    {{0xFF, 0x15}, 2},
    {{0xFF, 0x15}, 2},
    {{0x48, 0xFF, 0x25}, 3},
    {{0x48, 0xFF, 0x25}, 3},
};

const char *stuck_cursor_fix(void)
{
    const DWORD at_rva[4] = {game->cursor_1, game->cursor_2, game->cursor_3, game->cursor_4};

    /* check them all before touching any */
    for (int i = 0; i < 4; i++) {
        INT32 disp;
        if (!expect(at_rva[i], sites[i].op, sites[i].oplen)) {
            return "stuck cursor fix skipped: different PreyDll.dll version";
        }
        memcpy(&disp, prey + at_rva[i] + sites[i].oplen, 4);
        if ((INT64)at_rva[i] + sites[i].oplen + 4 + disp != game->showcursor_iat) {
            return "stuck cursor fix skipped: different PreyDll.dll version";
        }
    }

    void **slot = (void **)alloc_near();
    if (!slot) {
        return "stuck cursor fix failed: no memory near PreyDll.dll";
    }
    *slot = (void *)my_show_cursor;

    for (int i = 0; i < 4; i++) {
        BYTE *at = prey + at_rva[i] + sites[i].oplen;
        INT32 disp = (INT32)((BYTE *)slot - (at + 4));
        if (!write_code(at, &disp, 4)) {
            return "stuck cursor fix failed: could not unprotect code";
        }
    }
    return "stuck cursor fix applied";
}
