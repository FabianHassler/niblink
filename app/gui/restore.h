/* restore.h: a backup .zip (OP_BACKUP's layout) read for Restore: HOME.hp's variables as a tree
 * and the port objects. Used by the UI (the dialog, the clashes) and the worker (the transfer). */
#ifndef RESTORE_H
#define RESTORE_H
#include "niblink.h"
#include "hpdir.h"

/* what happens to a variable / port object (one byte each, UI -> worker) */
enum {
    RA_NEW,     /* not on the HP: stored */
    RA_MERGE,   /* a directory that is on the HP as a directory: its variables one by one */
    RA_OVER,    /* on the HP: replaced (a directory on either side: purged first) */
    RA_SKIP,    /* not restored (asked, unticked, or not possible) */
    RA_WITH     /* inside a directory stored whole (RA_NEW / RA_OVER) */
};
#define RA_HPDIR 0x10   /* with RA_OVER: the one on the HP is a directory (PGDIR) */
#define RA_PART 0x20    /* a directory stored with entries left out: made with CRDIR, then filled */

typedef struct rsvar {
    int parent, depth;      /* index of the directory, -1 = HOME */
    int isdir, hidden;      /* hidden: HOME's hidden directory (the null name) or inside it */
    unsigned char id[128];
    int idlen;
    char name[200];         /* UTF-8 */
    long off, size;         /* the object in rsset_t.home */
} rsvar_t;

typedef struct rsport {
    char file[300];         /* portN/... in the zip */
    int port, libnum;       /* libnum -1: a backup object named id */
    unsigned char id[128];
    int idlen;
    char name[200];         /* UTF-8: library title or backup name */
    uint8_t *obj;           /* nibbles (malloc'ed) */
    long n;
} rsport_t;

typedef struct rsset {
    uint8_t *home;          /* HOME.hp: the backup object (nibbles), NULL if the zip has none */
    long homen;
    rsvar_t *v;             /* per directory oldest first (the order to store them), a
                               directory's variables right behind it */
    int nv;
    rsport_t *p;
    int np;
    int odd;                /* entries older than HOME's hidden directory: left out */
    uint8_t *flags;         /* flags.hp: the system + user flags as RCLF's list (STOF), NULL if none */
    long nflags;
} rsset_t;

int rs_load(const char *zip, rsset_t *s, char *msg);   /* NL_OK, else msg */
/* the manifest lines of HOME's entries (a header line, then path, kind, hidden, prolog, nibbles,
   CRC per variable) from HOME's backup object; *out malloc'ed */
int rs_lines(const uint8_t *home, long n, char **out, size_t *outn, char *msg);
void rs_free(rsset_t *s);
/* the HP tree entry (HPDIR_TREE | HPDIR_HOME | HPDIR_HIDDEN) for variable i, whose directory
   is HP entry hpdir (-1 = HOME); -1 = none */
int rs_find(const rsset_t *s, int i, const hplist_t *t, int hpdir);
/* actions for every variable from the HP tree: clash[i] = 1 where it is to be asked (on the HP,
   not two directories); act[i] = RA_NEW/RA_MERGE/RA_WITH, RA_SKIP inside a skipped directory, for
   the hidden directory when hidden is 0, or unticked (tick[i] 0; tick NULL = all), and for a
   variable the same on the HP (t listed with CRCs: prolog, size, CRC). Asked items start as RA_OVER. Stored directories with unticked entries inside get RA_PART. */
void rs_plan(const rsset_t *s, const hplist_t *t, int hidden, const unsigned char *tick, unsigned char *act,
             unsigned char *clash);
/* after the asks: children of skipped / replaced directories follow their directory (unticked stay out) */
void rs_settle(const rsset_t *s, const unsigned char *tick, unsigned char *act);

/* variable i is NAME in HOME's hidden directory */
int rs_ishid(const rsset_t *s, int i, const char *name);
/* Alarms are merged, never replaced: the backup's alarms (list bk) that the HP's list (hp; NULL =
   none) lacks (same 13-nibble time and same action), without the one-time ones already past due at
   now (ticks); each as MAKEALARM makes it (flags 8 if past due, else 0), in *out one after the other
   (malloc'ed, NULL if none). Alarm = list { hxs24 action }, hxs24 = time 13, repeat 10, flags 1. */
int rs_alarm_merge(const uint8_t *bk, long bkn, const uint8_t *hp, long hpn, unsigned long long now,
                   uint8_t **out, long *outn, int *nadd, int *npast, char *msg);

#endif
