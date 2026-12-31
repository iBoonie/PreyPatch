/* the menus and key maps are xml. every file the game parses passes through here so entries can
   be added in memory. the game ships them as binary xml, mods often ship them as text */
#include "../core/common.h"

typedef BYTE *(*Edit)(const BYTE *in, size_t len, size_t *out_len);
typedef char *(*TextEdit)(const char *in, size_t len, size_t *out_len);

/* runs every edit. returns the patched copy, or NULL if none applied */
static void *apply(const void *in, size_t len, const Edit *edits, int count, size_t *out_len)
{
    void *patched = NULL;
    for (int i = 0; i < count; i++) {
        size_t size = 0;
        void *next = edits[i](patched ? patched : in, patched ? *out_len : len, &size);
        if (next) {
            if (patched) {
                HeapFree(GetProcessHeap(), 0, patched);
            }
            patched = next;
            *out_len = size;
        }
    }
    return patched;
}

/* mode 0 makes the game take its own copy of the buffer */
typedef void **(*XmlFromBuffer)(char *, void **, int, BYTE *, size_t, int *);
typedef void **(*XmlFromFile)(char *, void **, const char *, int *);
static XmlFromBuffer real_xml_from_buffer;
static XmlFromFile real_xml_from_file;

/* TRUE if the buffer needed changes and the patched one loaded */
static BOOL load_patched(char *error, void **node, const BYTE *data, size_t size, int *code)
{
    static const Edit edits[] = {add_volume_slider, add_quick_keys};
    size_t patched_size = 0;
    BYTE *patched = apply(data, size, edits, 2, &patched_size);
    if (!patched) {
        return FALSE;
    }
    real_xml_from_buffer(error, node, 0, patched, patched_size, code);
    HeapFree(GetProcessHeap(), 0, patched);
    if (*code || !*node) {
        problem("menu entries: the game rejected a patched file");
        return FALSE;
    }
    return TRUE;
}

static void **xml_from_buffer_hook(char *error, void **node, int mode, BYTE *data, size_t size, int *code)
{
    /* if we swap it, the original buffer is never freed. it's a few small files, once */
    if (data && load_patched(error, node, data, size, code)) {
        return node;
    }
    return real_xml_from_buffer(error, node, mode, data, size, code);
}

static BOOL ends_with(const char *name, const char *end)
{
    size_t len = strlen(name), want = strlen(end);
    return len >= want && !_stricmp(name + len - want, end);
}

static void **xml_from_file_hook(char *error, void **node, const char *name, int *code)
{
    void *pak = *(void **)(prey + game->pak_ptr);
    if (pak && real_pak_open && name && (ends_with(name, "gameoptions.xml") || ends_with(name, "defaultprofile.xml"))) {
        void **vt = *(void ***)pak;
        void *file = real_pak_open(pak, name, "rb", 0);
        if (file) {
            size_t size = 0;
            BYTE *data = ((PakCached)vt[PAK_CACHED / 8])(pak, file, &size);
            BOOL done = data && load_patched(error, node, data, size, code);
            ((PakClose)vt[PAK_FCLOSE / 8])(pak, file);
            if (done) {
                return node;
            }
        }
    }
    return real_xml_from_file(error, node, name, code);
}

/* both places the game feeds a whole text file to its parser */
typedef int (*XmlParse)(void *parser, const char *text, int len, int last);

static int xml_parse_hook(void *parser, const char *text, int len, int last)
{
    static const Edit edits[] = {(Edit)add_volume_slider_text, (Edit)add_quick_keys_text};
    size_t size = 0;
    char *patched = text && len > 0 && last ? apply(text, (size_t)len, edits, 2, &size) : NULL;
    int result = ((XmlParse)(prey + game->xml_parse))(parser, patched ? patched : text,
                                                      patched ? (int)size : len, last);
    if (patched) {
        HeapFree(GetProcessHeap(), 0, patched); /* the parser keeps its own copy */
    }
    return result;
}

const char *xml_hooks(void)
{
    const struct {
        DWORD site, target;
    } calls[] = {
        {game->xml_call_1, game->xml_from_buffer},
        {game->xml_call_2, game->xml_from_buffer},
        {game->xml_call_3, game->xml_from_file},
        {game->xml_text_1, game->xml_parse},
        {game->xml_text_2, game->xml_parse},
    };
    for (int i = 0; i < 5; i++) {
        BYTE *site = prey + calls[i].site;
        INT32 rel = 0;
        if (in_prey(site, 5)) {
            memcpy(&rel, site + 1, 4);
        }
        if (!in_prey(site, 5) || site[0] != 0xE8 || site + 5 + rel != prey + calls[i].target) {
            return "menu entry hooks skipped: different PreyDll.dll version";
        }
    }
    real_xml_from_buffer = (XmlFromBuffer)(prey + game->xml_from_buffer);
    real_xml_from_file = (XmlFromFile)(prey + game->xml_from_file);
    for (int i = 0; i < 5; i++) {
        void *hook = calls[i].target == game->xml_from_file ? (void *)xml_from_file_hook
                     : calls[i].target == game->xml_parse   ? (void *)xml_parse_hook
                                                            : (void *)xml_from_buffer_hook;
        if (!hook_call(calls[i].site, 5, hook)) {
            return "menu entry hooks failed: could not hook";
        }
    }
    return "menu entry hooks installed";
}
