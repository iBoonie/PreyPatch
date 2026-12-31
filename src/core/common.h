#ifndef COMMON_H
#define COMMON_H

#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <stdarg.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "game.h"

/* offsets that are the same in both games */
#define DEFAULT_HFOV 85.5656f
#define CURRENT_WEAPON 0x58 /* inside the weapons component */
#define PAK_CACHED 0x138
#define PAK_FCLOSE 0x1b0

typedef void *(*LookRotation)(void *input, float *out, float dt);
typedef void *(*PakOpen)(void *pak, const char *name, const char *mode, unsigned flags);
typedef int (*PakClose)(void *pak, void *file);
typedef void *(*PakCached)(void *pak, void *file, size_t *size);

extern HINSTANCE self;
extern BYTE *prey; /* PreyDll.dll */

/* log.c */
BOOL sibling(wchar_t *path, const wchar_t *name);
void problem(const char *fmt, ...);
void report(const char *status);

/* memory_patch.c */
BOOL in_prey(const void *at, size_t len);
BOOL expect(DWORD rva, const void *bytes, size_t len);
BOOL write_code(void *at, const void *bytes, size_t len);
BYTE *alloc_near(void);
void put_jump(BYTE *at, const void *target);
BOOL hook_call(DWORD rva, size_t len, void *hook);
BOOL swap_slot(void **slot, void *with, void **old_value);

/* config.c */
extern BOOL no_sway, no_fringe, no_crouch_vignette, psi_leveling, quiet_loading;
extern float psi_volume;
void read_startup_flags(void);
void load_settings(void);

/* game_cvars.c */
void clear_game_settings(void);
void add_game_setting(const char *name, const char *value);
void apply_settings(ULONGLONG now);

/* settings owned by the fixes */
extern BOOL raw_input, scroll_cycles_weapons, offsets_on;
extern float raw_scale, zoom_ratio;
void reset_weapon_offsets(void);
BOOL weapon_setting(const char *name, const char *value);

/* shared between fixes */
extern BOOL in_examine;
extern PakOpen real_pak_open;
float slider_fov(void);
void note_move(long x, long y);
void note_wheel(long z);
void quiet_psi(BYTE *data, UINT32 size);
void update_volume(void);
void quiet_loading_tick(void);
BOOL quick_item_action(const char *action, int mode);
BYTE *add_quick_keys(const BYTE *in, size_t len, size_t *out_len);
char *add_quick_keys_text(const char *in, size_t len, size_t *out_len);
BYTE *add_volume_slider(const BYTE *in, size_t len, size_t *out_len);
char *add_volume_slider_text(const char *in, size_t len, size_t *out_len);

/* one per file in fixes/. those returning text give a status line for the log */
void dinput_hooks(void *dinput);
const char *skip_intro_videos(void);
const char *sfx_slider_fix(void);
const char *psi_loudness(void);
const char *no_sprint_slowdown(void);
const char *menu_effects_toggle(void);
const char *xml_hooks(void);
const char *stuck_cursor_fix(void);
const char *frame_tick(void);
const char *container_replay_fix(void);
const char *no_weapon_slowdown(void);
const char *screen_look_speed(void);
const char *wheel_weapon_switch(void);
const char *raw_mouse(void);
const char *supersampling_fix(void);
const char *weapon_offsets(void);
const char *quiet_loading_fix(void);
const char *crouch_vignette_toggle(void);
const char *quick_item_keys(void);

#endif
