#include "../core/common.h"

/* empty the video list and jump past the four logos. startup_loop.bk2 still gets added */
const char *skip_intro_videos(void)
{
    if (!expect(game->intro_list, game->intro_before, sizeof game->intro_before)) {
        return "skip intro videos skipped: different PreyDll.dll version";
    }
    if (!write_code(prey + game->intro_list, game->intro_patch, sizeof game->intro_patch)) {
        return "skip intro videos failed: could not unprotect code";
    }
    return "skip intro videos applied";
}
