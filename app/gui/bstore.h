/* bstore.h: the incremental backup store, a folder (the Backup folder setting):
 *   objects/<key>.hp      one HPHP48-R file per distinct object (HOME variable, library, backup
 *                         object); key = 24 hex digits: FNV-1a 64 over the nibbles, then CRC-32 of
 *                         the packed bytes; never rewritten once there
 *   <name>_<date>.txt     one manifest per backup: the calculator's name (the user's, the HP has
 *                         no ID) and "YYYY-MM-DD_HH-MM-SS" (no spaces); the full state of what was backed up,
 *                         every entry pointing to its object (unchanged ones to an older file)
 * No HP I/O here: the worker lists and reads, this module stores, reads back, assembles and
 * exports (OP_BACKUP's .zip layout, so Restore takes it unchanged). */
#ifndef BSTORE_H
#define BSTORE_H
#include <stdint.h>
#include "niblink.h"

enum { BS_VAR, BS_DIR, BS_LIB, BS_BAK, BS_FLAGS };   /* BS_FLAGS: system + user flags, the list RCLF makes */

typedef struct bsent {
    int kind;               /* BS_* */
    /* HOME tree (BS_VAR, BS_DIR): memory order = per directory oldest first, a directory's
       entries right behind it (as rsset_t); parent = index of the directory, -1 = HOME */
    int depth, parent;
    int hidden;             /* HOME's hidden directory (null name) and every entry older than it, and inside */
    unsigned char id[128];  /* name in HP characters (BS_VAR, BS_DIR, BS_BAK); idlen 0 = the null name */
    int idlen;
    char name[200];         /* UTF-8 for display: name, library title, backup name */
    unsigned prolog;        /* 02xxx */
    long size;              /* nibbles of the object (BS_DIR: the whole directory object as on the HP) */
    long crc;               /* BS_VAR: HP CRC of the object (nlvars); BS_LIB/BS_BAK: its last 4
                               nibbles (the library's / backup's own CRC); -1 = none */
    char key[25];           /* the object's file (BS_VAR, BS_LIB, BS_BAK); "" for BS_DIR */
    uint8_t hdr[3 + 13 * 32];   /* BS_DIR: its attached-library field (3 nibbles count, #7FF = none,
                               then 13 per library) as on the HP */
    int nhdr;
    int port, libnum, attached;     /* BS_LIB / BS_BAK */
    char file[300];         /* BS_LIB / BS_BAK: "portN/<file name>" as OP_BACKUP names it in the zip */
} bsent_t;

typedef struct bsman {
    char name[64];          /* calculator */
    char date[20];          /* "YYYY-MM-DD HH:MM:SS" */
    char model[16];         /* "HP48GX" */
    int home;               /* HOME is in it (its BS_VAR/BS_DIR entries, possibly none: empty HOME) */
    uint64_t ports;         /* ports backed up: bit k = port k */
    int cut;                /* a port's walk stopped at an unknown object: incomplete */
    bsent_t *e;             /* HOME entries first (memory order), then port objects (port order) */
    int n;
    char path[1024];        /* the manifest file (bs_read / bs_write fill it) */
} bsman_t;

/* the key of an object's nibbles (25 bytes with the 0) */
void bs_key(const uint8_t *nibs, long n, char key[25]);
/* objects/<key>.hp written (folder made if needed) unless it exists; key out */
int bs_put(const char *dir, const uint8_t *nibs, long n, char key[25], char *msg);
int bs_has(const char *dir, const char *key);           /* 1: objects/<key>.hp exists */
int bs_get(const char *dir, const char *key, uint8_t **nibs, long *n, char *msg);  /* free() */

int bs_add(bsman_t *m, bsent_t **e);                    /* one more entry, zeroed; NL_ENOMEM */
/* the manifest as dir/"<name> <date with - for :>.txt" (m->path filled); NL_ERR if it exists */
int bs_write(const char *dir, bsman_t *m, char *msg);
int bs_read(const char *path, bsman_t *m, char *msg);
void bs_free(bsman_t *m);
/* 1: same entries (kind, tree, names, prolog, size, crc, key, port fields) and same scope */
int bs_same(const bsman_t *a, const bsman_t *b);
/* entry i's path, for matching across backups: kind + ids (hex) of its directories and itself,
   or port + library number / backup name */
void bs_path(const bsman_t *m, int i, char *out, size_t max);

/* the manifests in dir: newest first within a name, names sorted */
typedef struct bsinfo {
    char name[64], date[20];
    char path[1024];
} bsinfo_t;
typedef struct bslist {
    bsinfo_t *b;
    int n;
    int nbad;           /* *.txt that may be manifests but could not be listed (bs_prune then removes nothing) */
} bslist_t;
int bs_list(const char *dir, bslist_t *l, char *msg);  /* a missing dir = empty list, NL_OK */
void bs_list_free(bslist_t *l);

/* HOME of m as a backup object exactly as the worker's home_backup makes it (02B62 "HOME",
   HOME's directory with #7FF attached, CRC); NL_ERR if m has no HOME */
int bs_home(const char *dir, const bsman_t *m, uint8_t **out, long *n, char *msg);
/* entry i as an object: BS_VAR/BS_LIB/BS_BAK its stored object, BS_DIR the directory rebuilt */
int bs_object(const char *dir, const bsman_t *m, int i, uint8_t **out, long *n, char *msg);
/* m as a stored .zip in OP_BACKUP's layout (HOME.hp, flags.hp, portN/..., manifest.txt) */
/* the backup's model as NibLink's id ('G', 'S', '9'), from its "HP48GX" ... */
int bs_modelc(const bsman_t *m);
int bs_export(const char *dir, const bsman_t *m, const char *zip, char *msg);

/* deleting: the manifest at path, then the objects no manifest uses any more (*nrm files) */
int bs_delete(const char *dir, const char *path, long *nrm, char *msg);
/* all but the newest keep backups of calculator name (keep <= 0: none), then the unused objects */
int bs_thin(const char *dir, const char *name, int keep, int *ndel, long *nrm, char *msg);
/* objects/ files no manifest uses (and leftover .tmp files) removed; an unreadable manifest: none */
int bs_prune(const char *dir, long *nrm, char *msg);

#endif
