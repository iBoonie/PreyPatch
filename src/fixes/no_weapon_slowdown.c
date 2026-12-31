#include "../core/common.h"

/* the game multiplies the look rotation by a per weapon turn scale. jump over all of that.
   rcx has to be set for the call we land in front of */
const char *no_weapon_slowdown(void)
{
    if (!expect(game->weapon_turn, game->turn_before, sizeof game->turn_before)) {
        return "no weapon slowdown skipped: different PreyDll.dll version";
    }
    if (!write_code(prey + game->weapon_turn, game->turn_patch, sizeof game->turn_patch)) {
        return "no weapon slowdown failed: could not unprotect code";
    }
    return "no weapon slowdown applied";
}
