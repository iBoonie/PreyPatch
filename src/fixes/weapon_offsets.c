#include "../core/common.h"

/* CProceduralWeaponAnimation::Update rebuilds the weapon hand offset every frame (quat at +2D8, then
   position). turn it after it's built */
#define WEAPON_QUAT 0x2D8
#define GET_ENTITY 0x70
#define ENTITY_GET_CLASS 0x18
#define CLASS_GET_NAME 0x10

typedef void (*WeaponOffsets)(void *anim, float dt);
static WeaponOffsets real_weapon_offsets;

BOOL offsets_on = TRUE;
/* weapon_offset = pitch yaw roll height side (three angles in degrees, then cm up and cm right) */
enum { PITCH, YAW, ROLL, HEIGHT, SIDE, AXES };
static float all_weapons[AXES];
static BOOL all_weapons_set;

/* preset is used until the config says otherwise. weapons without one are left at 0 */
static const struct {
    const char *name, *class_name; /* class_name follows "ArkWeapon" */
    float preset[AXES];
} weapon_names[] = {
    {"wrench", "Wrench", {0}},
    {"doublewrench", "DoubleWrench", {0}},
    {"pistol", "Pistol", {-1, -4, 0, 0, 3}},
    {"shotgun", "Shotgun", {5, 0, 0, -4, 0}},
    {"gloo", "GooGun", {3}},
    {"disruptor", "StunGun", {2, 0, 0, 0, 3}},
    {"qbeam", "Instalaser", {4.5f, 0, 0, -7, 0}},
    {"boltcaster", "ToyGun", {3, 0, 0, -5, 0}},
    {"nullwave", "NullwaveTransmitter", {0}},
    {"recycler", "RecyclerGrenade", {0}},
    {"emp", "EMPGrenade", {0}},
    {"lure", "LureGrenade", {0}},
    {"discrifle", "DiscRifle", {0}},
    {"cutter", "Sword", {0}}, /* mooncrash */
};
#define WEAPONS (int)(sizeof weapon_names / sizeof weapon_names[0])

/* weapon_offset.pistol = ... beats weapon_offset = ..., which beats the presets */
static float per_weapon[WEAPONS][AXES];
static BOOL per_weapon_set[WEAPONS];

void reset_weapon_offsets(void)
{
    memset(all_weapons, 0, sizeof all_weapons);
    memset(per_weapon_set, 0, sizeof per_weapon_set);
    all_weapons_set = FALSE;
}

static int find_weapon(const char *class_name)
{
    if (strncmp(class_name, "ArkWeapon", 9)) {
        return -1;
    }
    for (int i = 0; i < WEAPONS; i++) {
        if (!_stricmp(class_name + 9, weapon_names[i].class_name)) {
            return i;
        }
    }
    return -1;
}

/* up to five numbers, spaces or commas. the ones left off are 0 */
static BOOL parse_offset(const char *text, float *out)
{
    float v[AXES] = {0};
    int count = 0;
    for (;;) {
        text += strspn(text, " \t,");
        if (!*text) {
            break;
        }
        if (count == AXES) {
            return FALSE;
        }
        char *end;
        double number = strtod(text, &end);
        double limit = count >= HEIGHT ? 30.0 : 45.0;
        if (end == text || (*end && !strchr(" \t,", *end)) || !(number >= -limit && number <= limit)) {
            return FALSE;
        }
        v[count++] = (float)number;
        text = end;
    }
    if (!count) {
        return FALSE;
    }
    memcpy(out, v, sizeof v);
    return TRUE;
}

/* TRUE if the line was a weapon_offset setting, good or bad */
BOOL weapon_setting(const char *name, const char *value)
{
    if (_strnicmp(name, "weapon_offset", 13) || (name[13] && name[13] != '.')) {
        return FALSE;
    }
    float *out = all_weapons;
    int weapon = -1;
    if (name[13]) {
        for (int i = 0; i < WEAPONS; i++) {
            if (!_stricmp(name + 14, weapon_names[i].name)) {
                weapon = i;
            }
        }
        if (weapon < 0) {
            problem("%s: unknown weapon", name);
            return TRUE;
        }
        out = per_weapon[weapon];
    }
    if (!parse_offset(value, out)) {
        problem("%s: use pitch yaw roll height side, e.g. 2 0 0 1 -1 (angles -45..45, height and side -30..30)", name);
    } else if (weapon >= 0) {
        per_weapon_set[weapon] = TRUE;
    } else {
        all_weapons_set = TRUE;
    }
    return TRUE;
}

/* out = a * b, both x y z w */
static void quat_mul(const float *a, const float *b, float *out)
{
    float x = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    float y = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    float z = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    float w = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

/* view space: x right, y forward, z up. +pitch = muzzle up, +yaw = muzzle left */
static void turn_weapon(float *q, float pitch, float yaw, float roll)
{
    const float half = 3.14159265f / 360.0f;
    float rx[4] = {sinf(pitch * half), 0, 0, cosf(pitch * half)};
    float ry[4] = {0, sinf(roll * half), 0, cosf(roll * half)};
    float rz[4] = {0, 0, sinf(yaw * half), cosf(yaw * half)};
    float turn[4];
    quat_mul(rz, ry, turn);
    quat_mul(turn, rx, turn);
    quat_mul(turn, q, q);
}

/* does this look like an object with its code in PreyDll? */
static BOOL game_object(const void *object)
{
    if ((UINT_PTR)object < 0x10000 || ((UINT_PTR)object & 7)) {
        return FALSE;
    }
    return in_prey(*(const BYTE *const *)object, 1);
}

/* index into weapon_names of what's in the player's hands, -1 if unknown */
static int held_weapon(void)
{
    BYTE *player = ((BYTE * (*)(void))(prey + game->get_player))();
    if (!player) {
        return -1;
    }
    UINT32 id = *(UINT32 *)(player + game->player_weapons + CURRENT_WEAPON);
    void *system = *(void **)(prey + game->entity_system_ptr);
    if (!id || !game_object(system) || (*(void ***)system)[GET_ENTITY / 8] != (void *)(prey + game->get_entity)) {
        return -1;
    }
    void *entity = ((void *(*)(void *, UINT32))(prey + game->get_entity))(system, id);
    if (!game_object(entity)) {
        return -1;
    }
    void *cls = ((void *(*)(void *))(*(void ***)entity)[ENTITY_GET_CLASS / 8])(entity);
    if (!game_object(cls)) {
        return -1;
    }
    const char *name = ((const char *(*)(void *))(*(void ***)cls)[CLASS_GET_NAME / 8])(cls);
    if (!name) {
        return -1;
    }
    return find_weapon(name);
}

static void weapon_offsets_hook(void *anim, float dt)
{
    real_weapon_offsets(anim, dt);
    if (!offsets_on) {
        return;
    }
    int weapon = held_weapon();
    const float *offset = all_weapons;
    if (weapon >= 0 && per_weapon_set[weapon]) {
        offset = per_weapon[weapon];
    } else if (weapon >= 0 && !all_weapons_set) {
        offset = weapon_names[weapon].preset;
    }
    float *q = (float *)((BYTE *)anim + WEAPON_QUAT);
    float length = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
    if (length > 0.9f && length < 1.1f) { /* leave anything odd alone */
        turn_weapon(q, offset[PITCH], offset[YAW], offset[ROLL]);
        q[4] += offset[SIDE] / 100.0f; /* the position follows the quat: right, forward, up in metres */
        q[6] += offset[HEIGHT] / 100.0f;
    }
}

const char *weapon_offsets(void)
{
    static const BYTE before[11] = {0x0F, 0x28, 0xCE, 0x48, 0x8B, 0xCF, 0xE8, 0xF8, 0xE5, 0xFF, 0xFF};
    if (!expect(game->weapon_offsets_call - 6, before, sizeof before)) {
        return "weapon offsets skipped: different PreyDll.dll version";
    }
    real_weapon_offsets = (WeaponOffsets)(prey + game->weapon_offsets);
    if (!hook_call(game->weapon_offsets_call, 5, (void *)weapon_offsets_hook)) {
        return "weapon offsets failed: could not hook";
    }
    return "weapon offsets installed";
}
