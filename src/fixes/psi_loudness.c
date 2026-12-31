#include "../core/common.h"
#include "psi_loudness_table.h"

/* every psi power hangs off one actor mixer in Player.bnk, on the "psi" bus. it has a single
   property (priority 80), so we turn that into a volume and keep the size the same */
void quiet_psi(BYTE *data, UINT32 size)
{
    /* bus, parent, flags, prop count, prop id, value */
    static const BYTE sig[15] = {0x23, 0x53, 0x77, 0x3C, 0x00, 0x00, 0x00, 0x00,
                                 0x00, 0x01, 0x06, 0x00, 0x00, 0xA0, 0x42};
    if (psi_volume >= 100 || size < sizeof sig) {
        return;
    }
    for (UINT32 i = 0; i <= size - sizeof sig; i++) {
        if (data[i] != sig[0] || memcmp(data + i, sig, sizeof sig)) {
            continue;
        }
        float db = psi_volume > 0 ? 20.0f * log10f(psi_volume / 100.0f) : -96.0f;
        data[i + 10] = 0; /* AkPropID volume */
        memcpy(data + i + 11, &db, 4);
    }
}

/* only Init.bnk goes through the io hook. the game reads the other banks itself and hands
   them to wwise from memory, through this audio impl method */

typedef struct {
    BYTE *data;
    void *unused;
    size_t size;
} FileEntry;
typedef int (*RegisterBank)(void *, FileEntry *);
static RegisterBank real_register_bank, real_unregister_bank;

/* where the property count sits inside a sound object, or 0 if it doesn't parse.
   object: id, source (14 bytes), fx, attach flag, bus, parent, flags, count, ids, values */
static size_t sound_props(const BYTE *object, size_t len)
{
    size_t at = 4 + 14;
    if (len < at + 2 || (object[4] & 15) != 1) { /* plain codec sources only */
        return 0;
    }
    BYTE effects = object[at + 1];
    at += 2;
    if (effects) {
        at += 1 + 7 * (size_t)effects;
    }
    at += 1 + 4 + 4 + 1;
    if (at >= len || at + 1 + 5 * (size_t)object[at] > len || object[at] > 40) {
        return 0;
    }
    return at;
}

/* sounds outside the psi set that are far louder than everything around them. tenths of a dB */
static const Trim loud_sounds[] = {
    {793251904u, 120}, /* mooncrash satellite oxygen vent */
};
#define NLOUD (sizeof loud_sounds / sizeof loud_sounds[0])

/* how much to turn a sound down, in tenths of a dB */
static int cut_for(UINT32 id)
{
    for (UINT32 i = 0; i < NLOUD; i++) {
        if (loud_sounds[i].id == id) {
            return loud_sounds[i].cut;
        }
    }
    if (!psi_leveling) {
        return 0;
    }
    /* up to 3 dB under typical for the loud ones, less for those that were only just over */
    int cut = find_trim(id);
    return cut + (cut < 30 ? cut : 30);
}

/* a copy of the bank with the quieter volumes in it, or NULL if it has none of these sounds.
   most sounds have no volume property, so one is added and the bank grows. HIRC has to be the
   last chunk, so nothing that is used in place moves */
static BYTE *level_bank(const BYTE *bank, size_t size, size_t *out_size, int *changed)
{
    size_t chunk = 0;
    UINT32 len = 0;
    while (chunk + 8 <= size) {
        memcpy(&len, bank + chunk + 4, 4);
        if (len > size - chunk - 8) {
            return NULL;
        }
        if (!memcmp(bank + chunk, "HIRC", 4)) {
            break;
        }
        chunk += 8 + (size_t)len;
    }
    if (chunk + 12 > size || chunk + 8 + len != size) {
        return NULL;
    }

    BYTE *out = VirtualAlloc(NULL, size + 5 * (NTRIMS + NLOUD), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!out) {
        return NULL;
    }
    memcpy(out, bank, chunk + 12);
    size_t in = chunk + 12, to = in;
    UINT32 count, done = 0;
    memcpy(&count, bank + chunk + 8, 4);
    *changed = 0;
    for (; done < count && in + 9 <= size; done++) {
        UINT32 length, id;
        memcpy(&length, bank + in + 1, 4);
        if (length < 4 || length > size - in - 5) {
            break;
        }
        const BYTE *object = bank + in + 5;
        memcpy(&id, object, 4);
        int cut = bank[in] == 2 ? cut_for(id) : 0;
        size_t props = cut ? sound_props(object, length) : 0;
        /* room for every entry once. a second copy of an id would overflow it */
        if (!props || *changed >= (int)(NTRIMS + NLOUD)) {
            memcpy(out + to, bank + in, 5 + (size_t)length);
            to += 5 + (size_t)length;
            in += 5 + (size_t)length;
            continue;
        }
        BYTE n = object[props];
        const BYTE *ids = object + props + 1, *values = ids + n;
        int volume = -1;
        for (int i = 0; i < n; i++) {
            if (ids[i] == 0) {
                volume = i;
            }
        }
        BYTE *o = out + to + 5;
        memcpy(o, object, props);
        float db = -cut / 10.0f;
        UINT32 grown = length;
        if (volume >= 0) {
            memcpy(o + props, object + props, length - props);
            float old;
            memcpy(&old, values + 4 * volume, 4);
            db += old;
            memcpy(o + props + 1 + n + 4 * volume, &db, 4);
        } else {
            BYTE *p = o + props;
            *p++ = (BYTE)(n + 1);
            *p++ = 0; /* AkPropID volume */
            memcpy(p, ids, n);
            p += n;
            memcpy(p, &db, 4);
            p += 4;
            memcpy(p, values, length - props - 1 - n);
            grown = length + 5;
        }
        out[to] = bank[in];
        memcpy(out + to + 1, &grown, 4);
        to += 5 + (size_t)grown;
        in += 5 + (size_t)length;
        ++*changed;
    }
    if (done != count || in != size || !*changed) {
        VirtualFree(out, 0, MEM_RELEASE);
        return NULL;
    }
    UINT32 chunk_len = (UINT32)(to - chunk - 8);
    memcpy(out + chunk + 4, &chunk_len, 4);
    *out_size = to;
    return out;
}

/* banks we swapped. wwise finds a bank by its address when unloading, so it needs ours back */
static struct {
    FileEntry *entry;
    BYTE *copy;
} leveled[8];

static int register_bank_hook(void *self_, FileEntry *entry)
{
    if (!entry || !entry->data) {
        return real_register_bank(self_, entry);
    }
    quiet_psi(entry->data, (UINT32)entry->size);

    int slot = 0, changed = 0;
    while (slot < 8 && leveled[slot].copy) {
        slot++;
    }
    size_t size = 0;
    BYTE *copy = slot < 8 ? level_bank(entry->data, entry->size, &size, &changed) : NULL;
    if (!copy) {
        return real_register_bank(self_, entry);
    }
    BYTE *data = entry->data;
    size_t old_size = entry->size;
    entry->data = copy;
    entry->size = size;
    int result = real_register_bank(self_, entry);
    entry->data = data;
    entry->size = old_size;
    if (result != 1) {
        problem("sound leveling: the game rejected the changed bank");
        VirtualFree(copy, 0, MEM_RELEASE);
        return real_register_bank(self_, entry);
    }
    leveled[slot].entry = entry;
    leveled[slot].copy = copy;
    return result;
}

static int unregister_bank_hook(void *self_, FileEntry *entry)
{
    for (int i = 0; i < 8; i++) {
        if (!leveled[i].copy || leveled[i].entry != entry) {
            continue;
        }
        BYTE *data = entry->data;
        entry->data = leveled[i].copy;
        int result = real_unregister_bank(self_, entry);
        entry->data = data;
        if (result == 1) {
            VirtualFree(leveled[i].copy, 0, MEM_RELEASE);
            leveled[i].copy = NULL;
        }
        return result;
    }
    return real_unregister_bank(self_, entry);
}

const char *psi_loudness(void)
{
    void **slot = (void **)(prey + game->regbank_slot);
    if (!in_prey(slot, 16) || slot[0] != (void *)(prey + game->regbank) || slot[1] != (void *)(prey + game->unregbank)) {
        return "psi loudness skipped: different PreyDll.dll version";
    }
    if (!swap_slot(&slot[0], (void *)register_bank_hook, (void **)&real_register_bank) ||
        !swap_slot(&slot[1], (void *)unregister_bank_hook, (void **)&real_unregister_bank)) {
        return "psi loudness failed: could not unprotect data";
    }
    return "psi loudness hook installed";
}
