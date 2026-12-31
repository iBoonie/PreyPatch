#include "common.h"

/* ICVar vtable */
enum { V_GETFVAL = 4, V_GETSTRING = 5, V_FORCESET = 10, V_GETTYPE = 14 };
#define CVAR_STRING 3
#define CVAR_ONCHANGE 0x38
#define HUD_ELEMENT_ID 0x7777
#define MAX_SETTINGS 128
#define RETICLE "g_reticleYPercentage"

/* lines that aren't ours get applied to the game's console variables */
static struct {
    char name[96];
    char value[160];
    int errors;
    BOOL missing_logged;
} settings[MAX_SETTINGS];
static int nsettings;

void clear_game_settings(void)
{
    nsettings = 0;
}

void add_game_setting(const char *name, const char *value)
{
    if (nsettings < MAX_SETTINGS && *name && *value && strlen(name) < sizeof settings[0].name &&
        strlen(value) < sizeof settings[0].value) {
        memset(&settings[nsettings], 0, sizeof settings[0]);
        strcpy(settings[nsettings].name, name);
        strcpy(settings[nsettings].value, value);
        nsettings++;
    }
}

static BOOL matches(void *var, const char *want)
{
    void **vt = *(void ***)var;
    int type = ((int (*)(void *))vt[V_GETTYPE])(var);
    const char *have = ((const char *(*)(void *))vt[V_GETSTRING])(var);
    char *end;
    double w = strtod(want, &end);
    if (type == CVAR_STRING || end == want || *end) {
        return have && !strcmp(have, want);
    }
    double d = w - ((float (*)(void *))vt[V_GETFVAL])(var);
    return d < 0.0001 && d > -0.0001;
}

static void *vcall(void *obj, int offset)
{
    return obj ? ((void *(*)(void *))(*(void ***)obj)[offset / 8])(obj) : NULL;
}

/* same check the cvar handlers do. null in menus and at startup, and some handlers crash then */
static BOOL hud_ready(void)
{
    void *ui = vcall(vcall(*(void **)(prey + game->framework_ptr), game->framework_ui_slot), 0xC0);
    return ui && ((void *(*)(void *, int))(*(void ***)ui)[3])(ui, HUD_ELEMENT_ID);
}

static void force_set(void *var, const char *value)
{
    ((void (*)(void *, const char *))(*(void ***)var)[V_FORCESET])(var, value);
}

/* has an onchange handler, wait for a level */
static BOOL must_wait(void *var)
{
    return *(void **)((BYTE *)var + CVAR_ONCHANGE) && !hud_ready();
}

/* weapon offsets want a centred crosshair. put the old height back when they're turned off */
static void center_reticle(void *var)
{
    static char before[32];
    if (!var || must_wait(var)) {
        return;
    }
    if (!offsets_on) {
        if (before[0]) {
            force_set(var, before);
            before[0] = 0;
        }
    } else if (!matches(var, "0.5")) {
        const char *now = ((const char *(*)(void *))(*(void ***)var)[V_GETSTRING])(var);
        if (!before[0] && now) {
            snprintf(before, sizeof before, "%s", now);
        }
        force_set(var, "0.5");
    }
}

void apply_settings(ULONGLONG now)
{
    static ULONGLONG first;
    if (!first) {
        first = now;
    }
    void *console = *(void **)(prey + game->console_ptr);
    if (!console || *(BYTE **)console != prey + game->console_vtable) {
        return;
    }
    void *(*get)(void *, const char *) = (void *)(prey + game->get_cvar);

    center_reticle(get(console, RETICLE));

    for (int i = 0; i < nsettings; i++) {
        const char *name = settings[i].name, *value = settings[i].value;
        if (offsets_on && !_stricmp(name, RETICLE)) {
            continue;
        }
        void *var = get(console, name);
        if (!var) {
            if (!settings[i].missing_logged && now - first > 60000) {
                problem("%s: no such setting in the game", name);
                settings[i].missing_logged = TRUE;
            }
            continue;
        }
        if (matches(var, value)) {
            continue;
        }
        if (must_wait(var)) {
            continue;
        }
        force_set(var, value);
        if (settings[i].errors < 3 && !matches(var, value)) {
            problem("%s = %s: game did not accept it", name, value);
            settings[i].errors++;
        }
    }
}
