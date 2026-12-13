/* nl_model.c: the HP models NIBLINK runs on (nl_model_t in niblink.h), their RAM cells and their
 * NIBLINK library files. A new model: a row in models[] (col = its place in the Makefile's MODELS)
 * and, when its RAM differs from the GX's, a cell table like ramsx. */
#include <stddef.h>
#include "niblink.h"
#include "nl_lib.h"             /* generated: nl_niblink[] = srv/niblink.lib, nl_niblink_sx[], ...; NL_LIBS */

/* GX RAM cells the PC side uses -> SX (entries.tsv; own cells: the server's nlBUF = TESTMSG) */
static const long ramsx[][2] = {
    { 0x806F8, 0x70579 }, { 0x80716, 0x70597 }, { 0x80711, 0x70592 }, { 0x8071B, 0x7059C },  /* DSKTOP PORT0TOP HOMETOP CONTEXT */
    { 0x80702, 0x70583 }, { 0x80707, 0x70588 }, { 0x809A3, 0x707D9 }, { 0x806E9, 0x7056A },  /* TEMPENV DOLPENV ROMPTAB TEMPBOT */
    { 0x806EE, 0x7056F }, { 0x806D0, 0x70551 }, { 0x806D5, 0x70556 }, { 0x806DA, 0x7055B },  /* TEMPTOP VDISP2 ADISP VDISP */
    { 0x8069A, 0x7051B }, { 0x80843, 0x706C5 }, { 0x80853, 0x706D5 }, { 0x807F2, 0x70673 },  /* LINECOUNTg flags ERROR */
    { 0x807D9, 0x7065A },                                                                      /* LASTROMWDOB */
    { NL_SIZEOUT, 0x700AC }, { NL_SIZEOUT + 5, 0x700B1 }, { NL_RATE, 0x700A3 }
};

/* GX RAM cells the PC side uses -> HP49G (entries.tsv hp49): the same but ROMPTAB, flags, ERROR,
   LASTROMWDOB; own cells (nlBUF) as the GX */
static const long ram49[][2] = {
    { 0x806F8, 0x806F8 }, { 0x80716, 0x80716 }, { 0x80711, 0x80711 }, { 0x8071B, 0x8071B },  /* DSKTOP PORT0TOP HOMETOP CONTEXT */
    { 0x80702, 0x80702 }, { 0x80707, 0x80707 }, { 0x809A3, 0x8611D }, { 0x806E9, 0x806E9 },  /* TEMPENV DOLPENV ROMPTAB TEMPBOT */
    { 0x806EE, 0x806EE }, { 0x806D0, 0x806D0 }, { 0x806D5, 0x806D5 }, { 0x806DA, 0x806DA },  /* TEMPTOP VDISP2 ADISP VDISP */
    { 0x8069A, 0x8069A }, { 0x80843, 0x80F02 }, { 0x80853, 0x80F22 }, { 0x807F2, 0x80EA5 },  /* LINECOUNTg flags ERROR */
    { 0x807D9, 0x80829 },                                                                      /* LASTROMWDOB */
    { NL_SIZEOUT, NL_SIZEOUT }, { NL_SIZEOUT + 5, NL_SIZEOUT + 5 }, { NL_RATE, NL_RATE }
};

/* GX ROM entries the PC side uses that moved on the SX */
static const long romsx[][2] = {
    { 0x2150F, 0x214F4 }, { 0x56DBD, 0x28A6D },                                                /* XEQXSTO PC=A */
};

/* GX ROM entries the PC side uses that moved on the HP49G (entries.tsv hp49; a FLASHPTR: its
   redirect stub when there is one (RUNID1 runs that FLASHPTR; 5 nibbles), else NL_FPTR) */
static const long rom49[][2] = {
    { 0x631B9, 0x36202 }, { 0x631CD, 0x36216 }, { 0x1A125, 0x393EA }, { 0x20B81, 0x2F2A3 },  /* TWO{}N THREE{}N xPATH XEQRCL (stub) */
    { 0x1A15B, 0x39420 }, { 0x1A140, 0x39405 }, { 0x1854F, 0x154BE }, { 0x18513, 0x15482 },  /* xUPDIR xHOME ?PURGE_HERE ?STO_HERE */
    { 0x18595, 0x15504 }, { 0x18EBA, 0x262FB }, { 0x21761, 0x2F2C6 }, { 0x2150F, NL_FPTR(2, 0x11) },  /* XEQPGDIR COMPEVAL XEQXRCL (stub) XEQXSTO */
    { 0x217F1, NL_FPTR(2, 0x12) }, { 0x640BE, 0x3714A }, { 0x1C619, 0x3B715 }, { 0x184E1, 0x15450 },  /* XEQXPURGE SetHiddenRes xRCLF CREATEDIR */
    { 0x0E235, 0x2F178 }, { 0x1982D, 0x39093 }, { 0x0DECF, 0x4DB98 }, { 0x62C69, 0x35C90 },  /* ALARMS@ (stub) xTICKS StoAlarms TOTEMPSWAP */
    { 0x0DEAC, 0x4DB75 }, { 0x0172B, 0x01532 }, { 0x1C6A2, 0x3B76C }, { 0x21B2F, 0x2F293 },  /* InsertAlarm CLKMODCMPT DOSTOALLF RESTOREBAK (stub) */
    { 0x1853B, 0x154AA }, { 0x619AD, 0x34A13 }, { 0x62154, 0x35109 }, { 0x14088, 0x12C2C },  /* SAFE@_HERE NOTcase DUPTYPECSTR? DO>STR */
    { 0x1CB26, 0x3BBD9 }, { 0x0CD53, 0x4CFD9 }, { 0x53784, 0x26170 }, { 0x61AD8, 0x34B3E },  /* xSTR> SETTOD* TestSysFlag ITE */
    { 0x0CD2B, 0x2F03B }, { 0x15B13, 0x13ED5 }, { 0x634CF, 0x36518 }, { 0x613B6, 0x34616 },  /* SETDATE* (stub) DECOMP$ 1LAMBIND 1GETLAM */
    { 0x40BC9, 0x2EF6C }, { 0x18295, 0x2648B },          /* AtUserStack RestoreUStk (49: unnamed slot of the vector table, same code) */
    { 0x18C92, 0x262E7 },                                                                    /* SETNONEXTERR */
    /* the GUI's small programs (gui.c A_*) */
    { 0x1FBD8, 0x3DC3B }, { 0x1FBBD, 0x3DC20 }, { 0x1FC29, 0x3DC8C }, { 0x1FC0E, 0x3DC71 },  /* xDROP xSWAP xOVER xROT */
    { 0x1FCEB, 0x3DD4E }, { 0x1A3BE, 0x395AC }, { 0x1FCB5, 0x3DD18 }, { 0x1FB87, 0x3DBEA },  /* xCLEAR xEVAL xROLL xDUP */
    { 0x20CCD, 0x3E739 }, { 0x1FC9A, 0x3DCFD }, { 0x1A105, 0x393CA }, { 0x6191F, 0x34985 },  /* xSTO xPICK xCRDIR case2drop */
    { 0x11066, 0x265B2 },                                                                    /* IDCONFERR */
    /* the RPL debugger's (nl_dbg.c) */
    { 0x2D564, 0x05149 }, { 0x62A34, 0x35A5B }, { 0x61A6D, 0x34AD3 }, { 0x61B45, 0x34BAB },  /* Loop SAFE@ COLA_EVAL 2@REVAL */
    { 0x61B55, 0x34BBB }, { 0x18ECE, 0x26300 }, { 0x18F12, 0x26314 }, { 0x632D1, 0x3631A },  /* 3@REVAL CK1&Dispatch CK5&Dispatch ::NEVAL */
    { 0x632E5, 0x3632E }, { 0x18AB2, 0x26297 }, { 0x18A8D, 0x2629C }, { 0x18A68, 0x262A1 },  /* 2GETEVAL CK1NOLASTWD CK2.. CK3NOLASTWD */
    { 0x18B9F, 0x262A6 }, { 0x18B7A, 0x262AB }, { 0x56DBD, 0x18E7A },                        /* CK4NOLASTWD CK5NOLASTWD PC=A */
    { 0x217A9, NL_NOROM }, { 0x5D036, NL_NOROM }, { 0x5CDA7, 0x79C78 },                     /* 'R:RSKPEVAL 1GETEVAL 1GETCOLAEVAL */
    { 0x19128, 0x20E80 },                                                                    /* MTCHTBL (49: none; #20E76 + 10) */
};

static const nl_model_t models[] = {    /* the first: the default (W without a model) */
    { 'G', "HP48GX", 0, NL_CAP_ZREAD | NL_CAP_F3, 0x80000, NULL, 0, NULL, 0, 2, 16 },
    { 'S', "HP48SX", 1, 0, 0x70000, ramsx, sizeof ramsx / sizeof *ramsx, romsx, sizeof romsx / sizeof *romsx, 1, 8 },
    { '9', "HP49G", 2, NL_CAP_ZREAD | NL_CAP_F3 | NL_CAP_PARTS, 0x80000, ram49, sizeof ram49 / sizeof *ram49, rom49, sizeof rom49 / sizeof *rom49, 1, 16 },
};

static const struct { const uint8_t *b; size_t n; } libs[] = { NL_LIBS };
/* a row per library (the Makefile's MODELS), then the GX light one: else the build stops here */
typedef char nl_models_match[sizeof libs / sizeof *libs == sizeof models / sizeof *models + 1 ? 1 : -1];

const nl_model_t *nl_model(int id)
{
    for (size_t i = 0; i < sizeof models / sizeof *models; i++)
        if (models[i].id == id)
            return &models[i];
    return &models[0];
}

long nl_ram(const nl_t *hp, long gx)
{
    const nl_model_t *m = NL_MODEL(hp);
    if (!m->ram)
        return gx;
    for (int i = 0; i < m->nram; i++)
        if (m->ram[i][0] == gx)
            return m->ram[i][1];
    return -1;
}

long nl_rom(const nl_t *hp, long gx)
{
    const nl_model_t *m = NL_MODEL(hp);
    for (int i = 0; i < m->nrom; i++)
        if (m->rom[i][0] == gx)
            return m->rom[i][1];
    return gx;
}

int nl_rom_nibs(const nl_t *hp, long gx, uint8_t *p)
{
    long a = nl_rom(hp, gx);
    if (a < NL_FPTR(0, 0)) {
        nl_num_nibs((unsigned long)a, p);
        return 5;
    }
    nl_num_nibs(0x026AC, p);                    /* DOFLASHP: bank (3) command (4) */
    a &= ~NL_FPTR(0, 0);                        /* (the marker, not the bank) */
    for (int i = 0; i < 3; i++)
        p[5 + i] = (uint8_t)(a >> 16 >> 4 * i & 15);
    for (int i = 0; i < 4; i++)
        p[8 + i] = (uint8_t)(a >> 4 * i & 15);
    return 12;
}

const uint8_t *nl_niblink_file(int model, int lite, size_t *n)
{
    int c = nl_model(model)->col;
    if (lite && !c)
        c = sizeof models / sizeof *models;         /* the GX light library: after the models' */
    *n = libs[c].n;
    return libs[c].b;
}
