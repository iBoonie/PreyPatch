#include "xml.h"

BOOL xml_open(const BYTE *in, size_t len, const char *root)
{
    XmlHeader h;
    if (len < sizeof h) {
        return FALSE;
    }
    memcpy(&h, in, sizeof h);
    if (memcmp(h.magic, "CryXmlB", 8) || h.size != len || !h.nodes || h.nodes > 100000 || h.attrs > 100000 ||
        h.childs > 100000 || h.node_pos + h.nodes * sizeof(XmlNode) > len || h.attr_pos + h.attrs * 8 > len ||
        h.child_pos + h.childs * 4 > len || h.str_pos + h.str_size != len || !h.str_size || in[len - 1]) {
        return FALSE;
    }
    const XmlNode *node = (const XmlNode *)(in + h.node_pos);
    return node[0].tag < h.str_size && !strcmp((const char *)in + h.str_pos + node[0].tag, root);
}

UINT32 xml_find(const BYTE *in, const char *tag, const char *key, const char *value)
{
    const XmlHeader *h = (const XmlHeader *)in;
    const XmlNode *node = (const XmlNode *)(in + h->node_pos);
    const UINT32 *attr = (const UINT32 *)(in + h->attr_pos);
    const char *str = (const char *)in + h->str_pos;
    for (UINT32 n = 0; n < h->nodes; n++) {
        if (node[n].tag >= h->str_size || strcmp(str + node[n].tag, tag)) {
            continue;
        }
        for (UINT32 a = node[n].attr; a < node[n].attr + node[n].nattr && a < h->attrs; a++) {
            if (attr[a * 2] < h->str_size && attr[a * 2 + 1] < h->str_size && !strcmp(str + attr[a * 2], key) &&
                !strcmp(str + attr[a * 2 + 1], value)) {
                return n;
            }
        }
    }
    return XML_NONE;
}

UINT32 xml_parent(const BYTE *in, UINT32 n)
{
    const XmlHeader *h = (const XmlHeader *)in;
    const XmlNode *node = (const XmlNode *)(in + h->node_pos);
    return n < h->nodes && node[n].parent < h->nodes ? node[n].parent : XML_NONE;
}

UINT32 xml_position(const BYTE *in, UINT32 parent, UINT32 n)
{
    const XmlHeader *h = (const XmlHeader *)in;
    const XmlNode *node = (const XmlNode *)(in + h->node_pos);
    const UINT32 *childs = (const UINT32 *)(in + h->child_pos);
    for (UINT32 i = 0; i < node[parent].nchild && node[parent].child + i < h->childs; i++) {
        if (childs[node[parent].child + i] == n) {
            return i;
        }
    }
    return XML_NONE;
}

BYTE *xml_add(const BYTE *in, UINT32 parent, UINT32 at, const XmlElement *add, int count, size_t *out_len)
{
    XmlHeader h;
    memcpy(&h, in, sizeof h);
    const XmlNode *node = (const XmlNode *)(in + h.node_pos);
    const char *str = (const char *)in + h.str_pos;
    if (parent >= h.nodes || node[parent].child + node[parent].nchild > h.childs) {
        return NULL;
    }
    UINT32 children = node[parent].nchild;
    if (at > children) {
        at = children;
    }

    UINT32 new_attrs = 0, extra = 1; /* one empty string for the content */
    for (int i = 0; i < count; i++) {
        new_attrs += add[i].nattr;
        extra += (UINT32)strlen(add[i].tag) + 1;
        for (int a = 0; a < add[i].nattr; a++) {
            extra += (UINT32)(strlen(add[i].attr[a][0]) + strlen(add[i].attr[a][1])) + 2;
        }
    }

    XmlHeader o = h;
    o.nodes = h.nodes + count;
    o.attrs = h.attrs + new_attrs;
    o.childs = h.childs + children + count; /* the parent's children move to the end */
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
    UINT32 *childs = (UINT32 *)(out + o.child_pos);
    UINT32 *attrs = (UINT32 *)(out + o.attr_pos);
    char *strings = (char *)out + o.str_pos;
    memcpy(nodes, node, h.nodes * sizeof(XmlNode));
    memcpy(childs, in + h.child_pos, h.childs * 4);
    memcpy(attrs, in + h.attr_pos, h.attrs * 8);
    memcpy(strings, str, h.str_size);

    UINT32 used = h.str_size;
    UINT32 empty = used++;
    UINT32 next_attr = h.attrs;
    UINT32 first = h.childs;
    const UINT32 *old = (const UINT32 *)(in + h.child_pos) + node[parent].child;
    memcpy(childs + first, old, at * 4);
    memcpy(childs + first + at + count, old + at, (children - at) * 4);
    for (int i = 0; i < count; i++) {
        UINT32 n = h.nodes + i, tag = used;
        strcpy(strings + used, add[i].tag);
        used += (UINT32)strlen(add[i].tag) + 1;
        nodes[n] = (XmlNode){tag, empty, (UINT16)add[i].nattr, 0, parent, next_attr, o.childs, 0};
        for (int a = 0; a < add[i].nattr; a++, next_attr++) {
            for (int k = 0; k < 2; k++) {
                attrs[next_attr * 2 + k] = used;
                strcpy(strings + used, add[i].attr[a][k]);
                used += (UINT32)strlen(add[i].attr[a][k]) + 1;
            }
        }
        childs[first + at + i] = n;
    }
    nodes[parent].child = first;
    nodes[parent].nchild = (UINT16)(children + count);

    *out_len = o.size;
    return out;
}

const char *xml_text_find_last(const char *from, const char *end, const char *word)
{
    size_t n = strlen(word);
    for (const char *p = end - n; p >= from; p--) {
        if (!memcmp(p, word, n)) {
            return p;
        }
    }
    return NULL;
}

const char *xml_text_find(const char *in, const char *from, const char *end, const char *word)
{
    size_t n = strlen(word);
    for (const char *p = from; p + n <= end; p++) {
        if (memcmp(p, word, n)) {
            continue;
        }
        const char *comment = xml_text_find_last(in, p, "<!--");
        if (!comment || xml_text_find_last(comment, p, "-->")) {
            return p;
        }
    }
    return NULL;
}

char *xml_text_insert(const char *in, size_t len, const char *at, const char *snippet, size_t *out_len)
{
    size_t before = (size_t)(at - in), add = strlen(snippet);
    char *out = HeapAlloc(GetProcessHeap(), 0, len + add);
    if (!out) {
        return NULL;
    }
    memcpy(out, in, before);
    memcpy(out + before, snippet, add);
    memcpy(out + before + add, at, len - before);
    *out_len = len + add;
    return out;
}
