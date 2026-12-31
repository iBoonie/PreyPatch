#include "../core/common.h"

typedef struct {
    float transTime, keyTime, speed, multilayer, unused0, weight;
    UINT32 flags, userToken;
    UINT64 extra[3];
} AnimParams;

/* after a load the game replays an open container's animation from frame 0, sounds and all.
   start it on the last frame instead */
static void restore_open(BYTE *container, const char **animName)
{
    void *entity = *(void **)(container + 0x38);
    ((void (*)(void *, char))(prey + game->activate))(entity, 1);
    void *character = ((void *(*)(void *, int))(*(void ***)entity)[0x2D8 / 8])(entity, 0);
    if (!character) {
        return;
    }
    void *skeleton = ((void *(*)(void *))(*(void ***)character)[0x28 / 8])(character);
    void *animSet = ((void *(*)(void *))(*(void ***)character)[0x68 / 8])(character);
    int id = ((int (*)(void *, const char *))(*(void ***)animSet)[0x10 / 8])(animSet, *animName);
    if (id < 0) {
        return;
    }

    AnimParams p = {0};
    p.keyTime = 1.0f; /* game passes -1 */
    p.speed = 1.0f;
    p.multilayer = 1.0f;
    p.weight = 1.0f;
    p.flags = 4; /* CA_REPEAT_LAST_KEY */
    ((void (*)(void *, int, float))(*(void ***)skeleton)[0x50 / 8])(skeleton, 0, 0.0f);
    ((void (*)(void *, int, const AnimParams *))(*(void ***)skeleton)[0x48 / 8])(skeleton, id, &p);
}

const char *container_replay_fix(void)
{
    static const BYTE play[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x56, 0x48, 0x83,
                                0xEC, 0x60, 0x48, 0x8B, 0x59, 0x38, 0x48, 0x8B};
    if (!in_prey(prey + game->activate, 1) || !expect(game->play_anim, play, sizeof play) ||
        !expect(game->postload_call, game->postload_bytes, sizeof game->postload_bytes)) {
        return "container replay fix skipped: different PreyDll.dll version";
    }
    if (!hook_call(game->postload_call, 5, (void *)restore_open)) {
        return "container replay fix failed: could not hook";
    }
    return "container replay fix applied";
}
