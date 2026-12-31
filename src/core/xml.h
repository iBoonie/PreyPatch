/* editing the game's xml in memory, binary (CryXmlB) or text */
#ifndef XML_H
#define XML_H

#include "common.h"

typedef struct {
    UINT32 tag, content;
    UINT16 nattr, nchild;
    UINT32 parent, attr, child, reserved;
} XmlNode;

typedef struct {
    char magic[8];
    UINT32 size, node_pos, nodes, attr_pos, attrs, child_pos, childs, str_pos, str_size;
} XmlHeader;

/* an element with no children */
typedef struct {
    const char *tag;
    const char *attr[3][2];
    int nattr;
} XmlElement;

#define XML_NONE 0xFFFFFFFFu

/* TRUE if it is a sound binary file with this root */
BOOL xml_open(const BYTE *in, size_t len, const char *root);
/* first node with this tag and attribute, or XML_NONE */
UINT32 xml_find(const BYTE *in, const char *tag, const char *key, const char *value);
UINT32 xml_parent(const BYTE *in, UINT32 node);
UINT32 xml_position(const BYTE *in, UINT32 parent, UINT32 node);
/* copy with the elements added as children of parent, before child number at (XML_NONE = last) */
BYTE *xml_add(const BYTE *in, UINT32 parent, UINT32 at, const XmlElement *add, int count, size_t *out_len);

/* text: first word that isn't inside a comment, or NULL */
const char *xml_text_find(const char *in, const char *from, const char *end, const char *word);
const char *xml_text_find_last(const char *from, const char *end, const char *word);
char *xml_text_insert(const char *in, size_t len, const char *at, const char *snippet, size_t *out_len);

#endif
