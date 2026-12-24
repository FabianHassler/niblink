/* generated from nldbgs.s and nldbg.offs (srv/build/hpoffs, models gx sx 49): do not edit */
#define HELLO_CATCH 1487	/* dbPx - dbCatch: the hello sends dbPx */
#define HELLO_BASE 7	/* dbB (the register block) - dbPx */
#define CATCH_MARK 2	/* dbMark - dbCatch */
#define CATCH_SAVE 12	/* dbSave - dbCatch */
#define CATCH_HOOK 4	/* dbCatch - dbHook (RTN, NOP4 for a Go) */
#define CATCH_STB 14	/* dbCatch - dbStb */
#define CATCH_HK 335	/* dbCatch - dbHk (the hook stubs, 10 nibbles each) */
#define DB_HK_SIZE 321	/* the stubs' room: 10 * NL_DBG_HOOKN + 1 */
#define DB_END 807	/* the engine's end - dbB */
#define DB_BLKN 207	/* its size (NL_DBG_BLKN) */
#define O_R0 0	/* R0 .. R4 (16 each) */
#define O_ST 80	/* ST */
#define O_D1 84	/* D1 */
#define O_A 89	/* A */
#define O_B 105	/* B */
#define O_D 121	/* D */
#define O_RS 137	/* RSTK level 8 .. level 1 */
#define O_C 177	/* C */
#define O_D0 193	/* D0 */
#define O_PC 198	/* PC */
#define O_P 203	/* P */
#define O_CY 204	/* carry */
#define O_MD 205	/* mode */
#define O_HS 206	/* HST */
#define O_XB 223	/* the PC's buffer, after the trampoline */
#define O_CTX 271	/* the entry D1 B D D0 Abort restores */
#define P_BASE 308	/* the probe */
