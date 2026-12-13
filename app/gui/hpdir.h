/* hpdir.h: the HP directory listing behind one small interface.
 * A provider fills a struct array (newest first, as VARS; a tree as a flat array: depth + parent).
 * hpdir_nlvars = the HP (srv/obj/nlvars.a, one table read with r); hpdir_stub = a canned list (tests). */
#ifndef HPDIR_H
#define HPDIR_H
#include "niblink.h"

enum {
    HPDIR_TREE = 1,     /* descend into subdirectories (nlvars flag 1) */
    HPDIR_HIDDEN = 4,   /* also the hidden entries, marked (nlvars flag 4) */
    HPDIR_CRC = 8,      /* CRC of every object (nlvars flag 8) */
    HPDIR_HOME = 0x100  /* HOME instead of the current directory */
};

typedef struct hpent {
    char name[200];     /* UTF-8 for the display; "" = the null name (hidden directory) */
    unsigned char id[128];  /* the name in HP characters (for an ID object) */
    int idlen;
    unsigned prolog;    /* 02xxx */
    long size;          /* nibbles */
    int depth;          /* 0 = top level of the listing */
    int parent;         /* index of the directory entry, -1 at the top */
    int hidden;         /* not shown by VARS: drawn gray */
    long crc;           /* -1: not computed */
    int libnum;         /* port object: library number, -1 = a backup object */
    int attached;       /* library attached to HOME */
    unsigned inner;     /* backup object: prolog of the object it holds */
    int part;           /* port object: R's port byte of its part (GX/SX: the port) */
    long off;           /* port object: its offset from its part's start (hpports_t pstart) */
} hpent_t;

typedef struct hplist {
    hpent_t *e;
    int n;
} hplist_t;

/* the ports (nlports): port 0 = main RAM; merged ports are not in it. HP49G: port 1 = the parts
   CE2 and NCE3, port 2 = flash banks 8-15, each port one entry with its parts' objects */
typedef struct hpport {
    int num;
    int ram;            /* 0: ROM card */
    long freen, used;   /* nibbles */
    long start;         /* its (first part's) address, as R reads it (port byte: GX covered ports) */
    int first, n;       /* its objects: o[first .. first+n-1], in port order */
    int cut;            /* an unknown object stopped the walk: the list is incomplete */
} hpport_t;

#define HP_NPARTS 64        /* port bytes: GX ports up to 33, HP49G parts up to #1F */
typedef struct hpports {
    hpport_t *p;
    int np;
    hpent_t *o;         /* libraries (prolog 02B40, name = title) and backups (02B62) */
    int no;
    long pstart[HP_NPARTS]; /* by part (R's port byte): its start as listed, -1 not listed */
} hpports_t;

typedef struct hpdir_provider {
    const char *name;
    /* fill *out (malloc'ed e, free with hpdir_free); NL_OK or a NL_E* code with text in hp->msg */
    int (*list)(nl_t *hp, int flags, hplist_t *out);
    int (*ports)(nl_t *hp, hpports_t *out);    /* free with hpports_free */
} hpdir_provider_t;

extern const hpdir_provider_t hpdir_stub, hpdir_nlvars;
extern const hpdir_provider_t *hpdir_provider;     /* the one in use */

/* the nlvars table t (n nibbles, freed here) of a listing with these flags into *out; the flags
 * as nlvars' patch and root cell (nl_table / nl_view) */
int hpdir_parse(nl_t *hp, int flags, uint8_t *t, long n, hplist_t *out);
int hpdir_vflags(int flags);
long hpdir_vroot(int flags);
void hpdir_free(hplist_t *l);
void hpports_free(hpports_t *p);
const hpport_t *hpport_find(const hpports_t *p, int num);   /* NULL: not listed */
const char *hp_typename(unsigned prolog);
void hpent_filename(const hpent_t *e, char *nm, size_t max);  /* NAME.bak, TITLE.lib */          /* "Real", "Program", ...; "?" if unknown */

#endif
