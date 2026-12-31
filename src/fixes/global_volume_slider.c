#include "../core/xml.h"

/* a Global Volume slider on the audio settings page. the menu is built from gameoptions.xml, so we
   add an entry there in memory, bound to a variable of our own that drives the windows mixer */

#define VOLUME_CVAR "prey_global_volume"
static const char *const slider_strings[] = {
    "ArkOptionAttribute", "Action", VOLUME_CVAR, "Label", "Global Volume", "SetOnChange", "true",
    "Default", "1", "Widget", "ArkOptionSlider", "Min", "0.0", "Max", "1.0", "Decimals", "2",
    "Unit", "0.01", "Normalize", "",
};
enum {
    S_ATTRIBUTE, S_ACTION, S_CVAR, S_LABEL, S_NAME, S_ONCHANGE, S_TRUE, S_DEFAULT, S_ONE, S_WIDGET,
    S_SLIDER, S_MIN, S_ZERO, S_MAX, S_FULL, S_DECIMALS, S_TWO, S_UNIT, S_STEP, S_NORMALIZE, S_EMPTY,
    S_COUNT
};

/* returns a patched copy, or NULL if this isn't the options menu */
BYTE *add_volume_slider(const BYTE *in, size_t len, size_t *out_len)
{
    if (!xml_open(in, len, "ArkOptionLayout")) {
        return NULL;
    }
    XmlHeader h;
    memcpy(&h, in, sizeof h);
    const XmlNode *node = (const XmlNode *)(in + h.node_pos);
    const UINT32 *attr = (const UINT32 *)(in + h.attr_pos);
    const char *str = (const char *)(in + h.str_pos);

    /* the list holding the music slider */
    UINT32 list = 0;
    for (UINT32 n = 0; n < h.nodes && !list; n++) {
        for (UINT32 a = node[n].attr; a < node[n].attr + node[n].nattr && a < h.attrs; a++) {
            if (attr[a * 2 + 1] < h.str_size && !strcmp(str + attr[a * 2 + 1], "s_MusicVolume")) {
                list = node[n].parent;
            }
        }
    }
    if (!list || list >= h.nodes || node[list].child + node[list].nchild > h.childs) {
        problem("volume slider: no music volume entry in the options menu");
        return NULL;
    }

    UINT32 off[S_COUNT], extra = 0;
    for (int i = 0; i < S_COUNT; i++) {
        off[i] = h.str_size + extra;
        extra += (UINT32)strlen(slider_strings[i]) + 1;
    }

    XmlHeader o = h;
    o.nodes = h.nodes + 3;
    o.attrs = h.attrs + 9;
    o.childs = h.childs + node[list].nchild + 3; /* the list's children move to the end */
    o.node_pos = sizeof o;
    /* the game rejects the file unless the tables come in this order */
    o.child_pos = o.node_pos + o.nodes * sizeof(XmlNode);
    o.attr_pos = o.child_pos + o.childs * 4;
    o.str_pos = o.attr_pos + o.attrs * 8;
    o.str_size = h.str_size + extra;
    o.size = o.str_pos + o.str_size;

    BYTE *out = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, o.size);
    if (!out) {
        return NULL;
    }
    memcpy(out, &o, sizeof o);
    XmlNode *nodes = (XmlNode *)(out + o.node_pos);
    UINT32 *attrs = (UINT32 *)(out + o.attr_pos);
    UINT32 *childs = (UINT32 *)(out + o.child_pos);
    char *strings = (char *)(out + o.str_pos);
    memcpy(nodes, node, h.nodes * sizeof(XmlNode));
    memcpy(attrs, attr, h.attrs * 8);
    memcpy(childs, in + h.child_pos, h.childs * 4);
    memcpy(strings, str, h.str_size);
    for (int i = 0; i < S_COUNT; i++) {
        strcpy(strings + off[i], slider_strings[i]);
    }

    static const BYTE pairs[9][2] = {
        {S_ACTION, S_CVAR}, {S_LABEL, S_NAME}, {S_ONCHANGE, S_TRUE}, {S_DEFAULT, S_ONE},
        {S_MIN, S_ZERO}, {S_MAX, S_FULL}, {S_DECIMALS, S_TWO}, {S_UNIT, S_STEP}, {S_NORMALIZE, S_TRUE},
    };
    for (int i = 0; i < 9; i++) {
        attrs[(h.attrs + i) * 2] = off[pairs[i][0]];
        attrs[(h.attrs + i) * 2 + 1] = off[pairs[i][1]];
    }

    /* attribute > widget > slider, listed above music */
    UINT32 first = h.childs, count = node[list].nchild;
    UINT32 a = h.nodes, w = a + 1, s = a + 2;
    childs[first] = a;
    memcpy(childs + first + 1, childs + node[list].child, count * 4);
    childs[first + count + 1] = w;
    childs[first + count + 2] = s;
    nodes[list].child = first;
    nodes[list].nchild = (UINT16)(count + 1);
    nodes[a] = (XmlNode){off[S_ATTRIBUTE], off[S_EMPTY], 4, 1, list, h.attrs, first + count + 1, 0};
    nodes[w] = (XmlNode){off[S_WIDGET], off[S_EMPTY], 0, 1, a, h.attrs + 4, first + count + 2, 0};
    nodes[s] = (XmlNode){off[S_SLIDER], off[S_EMPTY], 5, 0, w, h.attrs + 4, o.childs, 0};

    *out_len = o.size;
    return out;
}

static const char text_slider[] =
    "<ArkOptionAttribute Action=\"" VOLUME_CVAR "\" Label=\"Global Volume\" SetOnChange=\"true\" Default=\"1\">"
    "<Widget><ArkOptionSlider Min=\"0.0\" Max=\"1.0\" Decimals=\"2\" Unit=\"0.01\" Normalize=\"true\"/></Widget>"
    "</ArkOptionAttribute>\n";

/* same job for a text file */
char *add_volume_slider_text(const char *in, size_t len, size_t *out_len)
{
    if (len < 64 || len > 0x100000) {
        return NULL;
    }
    const char *end = in + len, *head = in + (len < 1024 ? len : 1024);
    if (!xml_text_find(in, in, head, "<ArkOptionLayout>")) {
        return NULL;
    }
    const char *music = xml_text_find(in, in, end, "Action=\"s_MusicVolume\"");
    const char *entry = music ? xml_text_find_last(in, music, "<ArkOptionAttribute") : NULL;
    if (!entry) {
        problem("volume slider: no music volume entry in the options menu");
        return NULL;
    }
    return xml_text_insert(in, len, entry, text_slider, out_len);
}

/* prey's own entry in the windows volume mixer, windows remembers it. level < 0 only reads it */
static BOOL mixer_volume(float *level)
{
    static const GUID clsid = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
    static const GUID iid_enum = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
    static const GUID iid_mgr = {0xBFA971F1, 0x4D5E, 0x40BB, {0x93, 0x5E, 0x96, 0x70, 0x39, 0xBF, 0xBE, 0xE4}};
    IMMDeviceEnumerator *list = NULL;
    IMMDevice *device = NULL;
    IAudioSessionManager *manager = NULL;
    ISimpleAudioVolume *volume = NULL;
    HRESULT com = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    BOOL ok = SUCCEEDED(CoCreateInstance(&clsid, NULL, CLSCTX_ALL, &iid_enum, (void **)&list)) &&
              SUCCEEDED(IMMDeviceEnumerator_GetDefaultAudioEndpoint(list, eRender, eConsole, &device)) &&
              SUCCEEDED(IMMDevice_Activate(device, &iid_mgr, CLSCTX_ALL, NULL, (void **)&manager)) &&
              SUCCEEDED(IAudioSessionManager_GetSimpleAudioVolume(manager, NULL, FALSE, &volume)) &&
              SUCCEEDED(*level < 0 ? ISimpleAudioVolume_GetMasterVolume(volume, level)
                                   : ISimpleAudioVolume_SetMasterVolume(volume, *level, NULL));
    if (volume) {
        ISimpleAudioVolume_Release(volume);
    }
    if (manager) {
        IAudioSessionManager_Release(manager);
    }
    if (device) {
        IMMDevice_Release(device);
    }
    if (list) {
        IMMDeviceEnumerator_Release(list);
    }
    if (SUCCEEDED(com)) {
        CoUninitialize();
    }
    return ok;
}

/* IConsole::Register(name, float *, default, flags, help, onchange, modify) */
typedef void *(*RegisterFloat)(void *, const char *, float *, float, int, const char *, void *, BYTE);
#define REGISTER_FLOAT_SLOT 0x40

void update_volume(void)
{
    static float wanted = 1.0f, applied;
    static BOOL registered;
    static ULONGLONG last;
    ULONGLONG now = GetTickCount64();
    if (now - last < 50) {
        return;
    }
    last = now;
    if (!registered) {
        void *console = *(void **)(prey + game->console_ptr);
        if (!console || *(BYTE **)console != prey + game->console_vtable) {
            return;
        }
        float current = -1.0f;
        if (!mixer_volume(&current) || !(current >= 0.0f && current <= 1.0f)) {
            current = 1.0f;
        }
        RegisterFloat add = (RegisterFloat)(*(void ***)console)[REGISTER_FLOAT_SLOT / 8];
        add(console, VOLUME_CVAR, &wanted, current, 0, "Prey's volume in the Windows mixer", NULL, 1);
        wanted = applied = current;
        registered = TRUE;
        return;
    }
    if (wanted == applied || !(wanted >= 0.0f && wanted <= 1.0f)) {
        return;
    }
    float level = wanted;
    if (mixer_volume(&level)) {
        applied = wanted;
    }
}
