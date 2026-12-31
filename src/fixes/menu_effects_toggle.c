#include "../core/common.h"

#define PAK_FOPEN 0x118
#define PAK_FSEEK 0x1a0
#define MENU_LIMIT (4u << 20)

typedef size_t (*PakSeek)(void *pak, void *file, long offset, int mode);
PakOpen real_pak_open;

/* menu sway: each menu file's CameraPerspective class tilts and shifts the screen after the cursor or
   right stick, and both of its functions scale that by 2. make it 0 */
static void still_menu(BYTE *data, size_t size)
{
    /* storereg; pop; push 2; storereg; pop. the registers tell the two functions apart */
    static const BYTE mouse[18] = {0x87, 1, 0, 7, 0x17, 0x96, 5, 0, 7, 2, 0, 0, 0, 0x87, 1, 0, 6, 0x17};
    static const BYTE stick[18] = {0x87, 1, 0, 4, 0x17, 0x96, 5, 0, 7, 2, 0, 0, 0, 0x87, 1, 0, 3, 0x17};
    for (size_t i = 0; i + sizeof mouse <= size; i++) {
        if (!memcmp(data + i, mouse, sizeof mouse) || !memcmp(data + i, stick, sizeof stick)) {
            data[i + 9] = 0;
        }
    }
}

/* the red double on menu text is a drop shadow baked into the files: pure red, no blur, 4 or 5 px.
   layout: id, rgba, blur x, blur y, angle, distance, strength, flags. clear the alpha */
static void hide_red_text(BYTE *data, size_t size)
{
    static const BYTE red[5] = {0, 0xFF, 0, 0, 0xFF};
    static const BYTE no_blur[8];
    for (size_t i = 0; i + 24 <= size; i++) {
        const BYTE *p = data + i;
        if (!memcmp(p, red, sizeof red) && !memcmp(p + 5, no_blur, sizeof no_blur) && !p[17] && !p[18] &&
            (p[19] == 4 || p[19] == 5) && !p[20]) {
            data[i + 4] = 0;
        }
    }
}

/* patch the unpacked copy the game holds in memory, as each menu file is opened */
static void *pak_open_hook(void *pak, const char *name, const char *mode, unsigned flags)
{
    void *file = real_pak_open(pak, name, mode, flags);
    if (!file || !name || !mode || mode[0] != 'r' || (!no_sway && !no_fringe)) {
        return file;
    }
    const char *ext = strrchr(name, '.');
    if (!ext || _stricmp(ext, ".gfx") || strchr(name, ':')) {
        return file;
    }
    void **vt = *(void ***)pak;
    size_t size = 0;
    BYTE *data = ((PakCached)vt[PAK_CACHED / 8])(pak, file, &size);
    if (data && size <= MENU_LIMIT) {
        if (no_sway) {
            still_menu(data, size);
        }
        if (no_fringe) {
            hide_red_text(data, size);
        }
    }
    /* getting the data moved the read position to the end */
    ((PakSeek)vt[PAK_FSEEK / 8])(pak, file, 0, SEEK_SET);
    return file;
}

const char *menu_effects_toggle(void)
{
    void **vt = (void **)(prey + game->pak_vtable);
    if (!in_prey(vt, PAK_FCLOSE + 8) || vt[PAK_FOPEN / 8] != (void *)(prey + game->pak_fopen) ||
        vt[PAK_FCLOSE / 8] != (void *)(prey + game->pak_fclose) ||
        vt[PAK_CACHED / 8] != (void *)(prey + game->pak_cached) ||
        vt[PAK_FSEEK / 8] != (void *)(prey + game->pak_fseek)) {
        return "menu effects toggle skipped: different PreyDll.dll version";
    }
    if (!swap_slot(&vt[PAK_FOPEN / 8], (void *)pak_open_hook, (void **)&real_pak_open)) {
        return "menu effects toggle failed: could not unprotect data";
    }
    return "menu effects toggle installed";
}
