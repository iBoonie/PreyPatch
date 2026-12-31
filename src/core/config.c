#include "common.h"

BOOL no_sway = TRUE, no_fringe = TRUE, psi_leveling = TRUE, quiet_loading = TRUE, no_crouch_vignette = TRUE;
float psi_volume = 100;

/* plain win32, this also runs from DllMain */
static char *read_cfg(void)
{
    static char text[65536];
    wchar_t path[MAX_PATH];
    if (!sibling(path, L"prey_custom.cfg")) {
        return NULL;
    }
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    DWORD got = 0;
    BOOL ok = ReadFile(f, text, sizeof text - 1, &got, NULL);
    CloseHandle(f);
    if (!ok) {
        return NULL;
    }
    text[got] = 0;
    return strncmp(text, "\xEF\xBB\xBF", 3) ? text : text + 3; /* BOM */
}

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    char *e = s + strlen(s);
    while (e > s && strchr(" \t\r\n", e[-1])) {
        *--e = 0;
    }
    return s;
}

/* trailing comments: need whitespace before, ignored inside quotes */
static void strip_comment(char *s)
{
    int quoted = 0;
    for (char *p = s; *p; p++) {
        if (*p == '"') {
            quoted = !quoted;
        } else if (!quoted && p > s && (p[-1] == ' ' || p[-1] == '\t') &&
                   (*p == '#' || *p == ';' || (*p == '/' && p[1] == '/') || (*p == '-' && p[1] == '-'))) {
            *p = 0;
            return;
        }
    }
}

/* cuts the next "name = value" out of the text. value is NULL if there's no '=' */
static BOOL next_setting(char **text, char **name, char **value)
{
    while (**text) {
        char *line = *text, *end = line + strcspn(line, "\n");
        *text = *end ? end + 1 : end;
        *end = 0;
        line = trim(line);
        if (!*line || *line == ';' || *line == '#' || !strncmp(line, "--", 2) || !strncmp(line, "//", 2)) {
            continue;
        }
        strip_comment(line);
        line = trim(line);
        char *eq = strchr(line, '=');
        *name = line;
        *value = NULL;
        if (eq) {
            *eq = 0;
            *name = trim(line);
            *value = trim(eq + 1);
            size_t len = strlen(*value);
            if (len >= 2 && (*value)[0] == '"' && (*value)[len - 1] == '"') {
                (*value)[len - 1] = 0;
                (*value)++;
            }
        }
        return TRUE;
    }
    return FALSE;
}

/* the ones needed before the game is running */
void read_startup_flags(void)
{
    char *text = read_cfg(), *name, *value;
    while (text && next_setting(&text, &name, &value)) {
        if (!value) {
            continue;
        }
        BOOL on = !strcmp(value, "1");
        if (!_stricmp(name, "disable_menu_sway")) {
            no_sway = on;
        } else if (!_stricmp(name, "disable_text_aberration")) {
            no_fringe = on;
        } else if (!_stricmp(name, "psi_leveling")) {
            psi_leveling = on;
        } else if (!_stricmp(name, "psi_volume")) {
            char *end;
            float v = strtof(value, &end);
            if (end != value && v >= 0 && v <= 100) {
                psi_volume = v;
            }
        }
    }
}

static void reset_settings(void)
{
    no_sway = no_fringe = no_crouch_vignette = quiet_loading = TRUE;
    raw_input = scroll_cycles_weapons = offsets_on = TRUE;
    raw_scale = zoom_ratio = 1.0f;
    clear_game_settings();
    reset_weapon_offsets();
}

static void set_number(const char *name, const char *value, float *out, double low, double high, BOOL zero_ok)
{
    char *end;
    double v = strtod(value, &end);
    if (end != value && !*end && ((zero_ok && v == 0.0) || (v >= low && v <= high))) {
        *out = (float)v;
    } else {
        problem("%s: use a number from %g to %g%s", name, low, high, zero_ok ? ", or 0" : "");
    }
}

static void apply_line(const char *name, const char *value)
{
    BOOL on = !strcmp(value, "1"), not_off = strcmp(value, "0") != 0;
    if (!_stricmp(name, "psi_volume") || !_stricmp(name, "psi_leveling")) {
        /* startup only */
    } else if (!_stricmp(name, "disable_crouch_vignette")) {
        no_crouch_vignette = on;
    } else if (!_stricmp(name, "disable_menu_sway")) {
        no_sway = on;
    } else if (!_stricmp(name, "disable_text_aberration")) {
        no_fringe = on;
    } else if (!_stricmp(name, "quiet_loading")) {
        quiet_loading = on;
    } else if (!_stricmp(name, "raw_input")) {
        raw_input = on;
    } else if (!_stricmp(name, "raw_input_scale")) {
        set_number(name, value, &raw_scale, 0.05, 20.0, FALSE);
    } else if (!_stricmp(name, "zoom_sensitivity_ratio")) {
        set_number(name, value, &zoom_ratio, 0.05, 10.0, TRUE);
    } else if (!_stricmp(name, "scroll_cycles_weapons")) {
        scroll_cycles_weapons = not_off;
    } else if (!_stricmp(name, "weapon_offset_enabled")) {
        offsets_on = not_off;
    } else if (!weapon_setting(name, value)) {
        add_game_setting(name, value);
    }
}

/* rereads the file when it changes */
void load_settings(void)
{
    static FILETIME cfg_time;
    wchar_t path[MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (!sibling(path, L"prey_custom.cfg") || !GetFileAttributesExW(path, GetFileExInfoStandard, &info)) {
        reset_settings();
        memset(&cfg_time, 0, sizeof cfg_time);
        return;
    }
    if (!CompareFileTime(&info.ftLastWriteTime, &cfg_time)) {
        return;
    }
    char *text = read_cfg(), *name, *value;
    if (!text) {
        return; /* locked by the editor, retry later */
    }
    cfg_time = info.ftLastWriteTime;
    reset_settings();
    while (next_setting(&text, &name, &value)) {
        if (value) {
            apply_line(name, value);
        } else {
            problem("ignored line without '=': %s", name);
        }
    }
}
