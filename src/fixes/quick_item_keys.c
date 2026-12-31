/* "Use Medkit" and "Use Psi Hypo" key bindings. the actions go into the game's key map, the
   entries into the controls menu, and they use the same functions as the favorites wheel */
#include "../core/xml.h"

#define HEAL_ACTION "prey_quickheal"
#define PSI_ACTION "prey_quickpsi"

typedef void *(*GetItem)(void);
typedef int (*UseItem)(void *item); /* 0 = none carried, 1 = not needed, 2 = used */
typedef void (*Notify)(void *unused, int type, const char *message);
typedef void *(*GetPlayer)(void);

static BOOL ready;

static void use(DWORD item, int message_type, const char *none, const char *full)
{
    int result = ((UseItem)(prey + game->use_item))(((GetItem)(prey + item))());
    if (result != 2) {
        ((Notify)(prey + game->item_message))(NULL, message_type, result ? full : none);
    }
}

/* TRUE if the action was one of ours */
BOOL quick_item_action(const char *action, int mode)
{
    BOOL heal = !strcmp(action, HEAL_ACTION);
    if (!heal && strcmp(action, PSI_ACTION)) {
        return FALSE;
    }
    /* mode 1 is the press. the item lookups remember their first answer, so never ask without a
       player. keys typed on a keypad or screen don't count */
    if (ready && mode == 1 && !in_examine && ((GetPlayer)(prey + game->get_player))()) {
        if (heal) {
            use(game->medkit_item, 1, "@ui_NoMedkits", "@ui_HealthFull");
        } else {
            use(game->psi_hypo_item, 2, "@ui_NoPsiHypos", "@ui_PsiFull");
        }
    }
    return TRUE;
}

/* the two files we add to: the controls menu and the default key map */
BYTE *add_quick_keys(const BYTE *in, size_t len, size_t *out_len)
{
    static const XmlElement entries[2] = {
        {"ArkOptionAttribute", {{"Action", "player." HEAL_ACTION}, {"Label", "Use Medkit"}}, 2},
        {"ArkOptionAttribute", {{"Action", "player." PSI_ACTION}, {"Label", "Use Psi Hypo"}}, 2},
    };
    static const XmlElement actions[2] = {
        {"action", {{"name", HEAL_ACTION}, {"onPress", "1"}, {"keyboard", "h"}}, 3},
        {"action", {{"name", PSI_ACTION}, {"onPress", "1"}, {"keyboard", "b"}}, 3},
    };
    if (xml_open(in, len, "ArkOptionLayout")) {
        UINT32 lean = xml_find(in, "ArkOptionAttribute", "Action", "player.leanleft");
        UINT32 list = lean == XML_NONE ? XML_NONE : xml_parent(in, lean);
        if (list == XML_NONE) {
            problem("quick item keys: no lean left entry in the controls menu");
            return NULL;
        }
        return xml_add(in, list, xml_position(in, list, lean), entries, 2, out_len);
    }
    if (xml_open(in, len, "profile")) {
        UINT32 map = xml_find(in, "actionmap", "name", "player");
        return map == XML_NONE ? NULL : xml_add(in, map, XML_NONE, actions, 2, out_len);
    }
    return NULL;
}

char *add_quick_keys_text(const char *in, size_t len, size_t *out_len)
{
    if (len < 64 || len > 0x100000) {
        return NULL;
    }
    const char *end = in + len, *head = in + (len < 1024 ? len : 1024);

    if (xml_text_find(in, in, head, "<ArkOptionLayout>")) {
        const char *lean = xml_text_find(in, in, end, "Action=\"player.leanleft\"");
        const char *entry = lean ? xml_text_find_last(in, lean, "<ArkOptionAttribute") : NULL;
        if (!entry) {
            problem("quick item keys: no lean left entry in the controls menu");
            return NULL;
        }
        return xml_text_insert(in, len, entry,
                               "<ArkOptionAttribute Action=\"player." HEAL_ACTION "\" Label=\"Use Medkit\"/>\n"
                               "<ArkOptionAttribute Action=\"player." PSI_ACTION "\" Label=\"Use Psi Hypo\"/>\n",
                               out_len);
    }
    if (xml_text_find(in, in, head, "<profile ")) {
        const char *map = xml_text_find(in, in, end, "<actionmap name=\"player\"");
        const char *close = map ? xml_text_find(in, map, end, ">") : NULL;
        if (!close) {
            return NULL;
        }
        return xml_text_insert(in, len, close + 1,
                               "\n<action name=\"" HEAL_ACTION "\" onPress=\"1\" keyboard=\"h\"/>"
                               "\n<action name=\"" PSI_ACTION "\" onPress=\"1\" keyboard=\"b\"/>",
                               out_len);
    }
    return NULL;
}

const char *quick_item_keys(void)
{
    static const BYTE getter[13] = {0x48, 0x83, 0xEC, 0x28, 0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0, 0, 0};
    static const BYTE use_start[10] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B, 0xD9, 0xE8};
    static const BYTE message_start[12] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x89, 0x54, 0x24, 0x10, 0x55, 0x56, 0x57};
    if (!expect(game->medkit_item, getter, sizeof getter) || !expect(game->psi_hypo_item, getter, sizeof getter) ||
        !expect(game->use_item, use_start, sizeof use_start) ||
        !expect(game->item_message, message_start, sizeof message_start)) {
        return "quick item keys skipped: different PreyDll.dll version";
    }
    ready = TRUE;
    return "quick item keys ready";
}
