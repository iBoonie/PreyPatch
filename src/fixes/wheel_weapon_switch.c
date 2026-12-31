#include "../core/common.h"

typedef void *(*Dispatch)(void *input, const char **action, int mode, float value);
typedef void *(*SlotHandler)(void *quickselect, const char **action, int mode, float value);
typedef BYTE *(*GetPlayer)(void);
typedef UINT32 *(*SlotWeapon)(void *variant);
typedef void *(*FindEntity)(UINT32 id);
BOOL scroll_cycles_weapons = TRUE;
static int wheel_move; /* notches not acted on yet */
static unsigned wheel_count;
static ULONGLONG wheel_time;

void note_wheel(long z)
{
    if (!z) {
        return;
    }
    ULONGLONG now = GetTickCount64();
    int notches = (int)((z > 0 ? z : -z) / 120);
    if (!notches) {
        notches = 1;
    }
    if (now - wheel_time >= 60) {
        wheel_move = 0; /* stale, probably scrolled in a menu */
    }
    wheel_move += z > 0 ? -notches : notches;
    wheel_count++;
    wheel_time = now;
}

static void cycle_weapon(BYTE *quickselect, int step)
{
    BYTE *player = ((GetPlayer)(prey + game->get_player))();
    BYTE *names = *(BYTE **)(prey + game->action_names_ptr);
    if (!player || !quickselect || !names) {
        return;
    }
    BYTE *weapons = player + game->player_weapons;
    UINT32 current = *(UINT32 *)(weapons + CURRENT_WEAPON); /* not updated until holstered */
    static UINT32 picked;
    static ULONGLONG picked_time;
    ULONGLONG now = GetTickCount64();
    UINT32 from = picked && now - picked_time < 1500 ? picked : current;
    int slot[10], count = 0, at = -1;
    UINT32 held[10];
    for (int i = 0; i < 10; i++) {
        BYTE *entry = quickselect + 0x80 + 24 * i;
        if (*(int *)entry != 1) {
            continue;
        }
        UINT32 *id = ((SlotWeapon)(prey + game->slot_weapon))(entry + 8);
        if (!id || !*id || !((FindEntity)(prey + game->find_entity))(*id)) {
            continue;
        }
        if (*id == from) {
            at = count;
        }
        held[count] = *id;
        slot[count++] = i;
    }
    if (!count) {
        return;
    }
    int next = at < 0 ? (step > 0 ? 0 : count - 1) : ((at + step) % count + count) % count;
    picked = held[next];
    picked_time = now;
    if (picked == current) {
        /* pressing the current weapon does nothing. if it's on its way out, requeue it */
        if (weapons[0x78]) {
            *(UINT32 *)(weapons + 0x64) = current;
        }
        return;
    }
    /* equips on press */
    int key = slot[next] == 9 ? game->action_slot_10 : game->action_slot_1 + 8 * slot[next];
    const char **action = (const char **)(names + key);
    SlotHandler handler = (SlotHandler)(prey + game->slot_handler);
    handler(quickselect, action, 1, 1.0f);
    handler(quickselect, action, 2, 0.0f);
}

/* the wheel is bound to this, which opens the weapon menu. other keys use it too, so only eat it
   right after a scroll */
#define WHEEL_MENU_ACTION "mouse_enter_focusmode"

static void *dispatch_hook(void *input, const char **action, int mode, float value)
{
    static BOOL swallowed;
    static unsigned done;
    if (action && *action && quick_item_action(*action, mode)) {
        return NULL;
    }
    if (scroll_cycles_weapons && action && *action && !strcmp(*action, WHEEL_MENU_ACTION)) {
        if (wheel_time && GetTickCount64() - wheel_time < 60) {
            swallowed = TRUE;
            if (done != wheel_count) {
                done = wheel_count;
                int step = wheel_move;
                wheel_move = 0;
                if (step) {
                    cycle_weapon(*(BYTE **)((BYTE *)input + game->input_quickselect), step);
                }
            }
            return NULL;
        }
        if (mode == 1) {
            swallowed = FALSE;
        } else if (mode == 2 && swallowed) {
            swallowed = FALSE;
            return NULL;
        }
    }
    return ((Dispatch)(prey + game->dispatch))(input, action, mode, value);
}

const char *wheel_weapon_switch(void)
{
    if (!in_prey(prey + game->action_names_ptr, 8) || !expect(game->dispatch_call, game->dispatch_bytes, sizeof game->dispatch_bytes)) {
        return "wheel weapon switch skipped: different PreyDll.dll version";
    }
    if (!hook_call(game->dispatch_call, 5, (void *)dispatch_hook)) {
        return "wheel weapon switch failed: could not hook";
    }
    return "wheel weapon switch installed";
}
