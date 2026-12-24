* nlpurge - detach and purge a library from its port, no warm start (niblink, PC side)
* ( %lib --> )  Sent with P, run with E. GX and SX (hpobj -m sx: HACK's SX branch).
* The library branch of HACK's PG (prog_hp48/hack94/pg.s, Mika Heiskanen):
* find the library's port in ROMPTAB (ROM libraries: error), check that the port is
* writeable, remove its HOME attachment, purge it (XPURGEp/XPURGEp0 also take it out of
* ROMPTAB), then TOSRRP brings a copy in another port into use, if there is one. The last
* step runs from TEMPOB (TOTEMPOB COLA_EVAL), so even the running NIBLINK could be purged.
ASSEMBLE
	IFNZ	fSX
	INCLUDE	entries.sx.a
	ELSE
	INCLUDE	entries.a
	ENDIF
RPL
::
  COERCE			( #romid )
  CODE
	GOSBVL	=SAVPTR
	GOSBVL	=POP#
	B=A	A		B[A]=romid
	D0=(5)	=ROMPTAB
	C=DAT0	A		C[X]=libs
	D0=D0+	3
pgnext	C=C-1	X
	GOC	pgfail
	A=DAT0	A
	IFNZ	fSX
	D0=D0+	8		SX slot: lib(3) address(5)
	ELSE
	D0=D0+	16
	ENDIF
	?A<B	X
	GOYES	pgnext
	?A=B	X
	GOYES	pgfound
pgfail	GOVLNG	=GPPushFLoop
pgfound
	IFNZ	fSX
	D0=D0-	5
	C=0	A		no access
	ELSE
	D0=D0-	8
	C=DAT0	A		C[A]=access
	D0=D0-	5
	ENDIF
	A=DAT0	A		A[A]=address
	GOSUB	pggetport	C[A]=port
	C=C+1	A
	GOC	pgfail		Can't purge ROM library
	C=C-1	A
	R0=C
	GOVLNG	=Push#TLoop	( --> #port TRUE )
**********************************************************************
* Name:   pggetport
* Entry:  A[A] = ->lib (library address)
*         C[A] = access (entry, GX; 0 = not covered)
*         P = 0
* Exit:   C[A] = port (-1 for a ROM library)
* Uses:   C D[A] D0 CRY
*
* Description:
* port number of a library by its address
**********************************************************************
pggetport
	IFZER	fSX
	?C=0	A
	GOYES	pgp1
	P=	4
	PC=C			`jump: =ACCESSPort` (its port's vector)
	ENDIF
pgp1	C=0	A
	C=C-1	A
	D=C	A
	LC(5)	=RAMSTART
	?A<C	A
	GOYES	pggotport
	D=D+1	A		port++
	D0=(5)	=RAMEND
	C=DAT0	A
	?A<C	A
	GOYES	pggotport
	D=D+1	A		port++
	IFNZ	fSX
	LC(5)	=CARD2		SX: port 2 card from here
	?A<C	A		  (HACK's -1 below it made port 1 ROM)
	GOYES	pggotport
	D=D+1	A		port++
	GONC	pggotport	`= GOTO` carry clear by D=D+1 A
	ELSE
	D0=(5)	=CTAB_STAT1
	C=DAT0	S
	?C#0	S
	GOYES	pggotport
	ENDIF
pgrom	D=D-CON	A,2
pggotport
	C=D	A
	RTN
  ENDCODE
  NOTcase SETPORTNOTAV		( ROM library or not found )
  :: DUP#0=case TRUE		( can always purge from port 0 )
     DUP PORTSTATUS		( otherwise check port status )
     3DROP SWAPDROP		( leave writeable? flag on stack )
  ;
  NOTcase SETPORTNOTAV		( not writeable: avoid detach too )
  OVER				( #romid #port #romid )
  CODE
	GOSBVL	=SETSRRP	( Detach library from HOME )
	D=0	A
	GOTO	pginto
pgoff1	C=DAT0	A
	?C=A	X
	GOYES	pgoffnow
	D0=D0+	13
pginto	B=B-1	X		libs--
	GONC	pgoff1
	GOC	pgoffexit
pgoffnow
	D1=D1+	5
	C=DAT1	A
	C=C-1	A		attachments--
	DAT1=C	A
	AD0EX
	LC(5)	13
	GOSBVL	=MOVEDSU	Remove attachment (*safe*)
pgoffexit
	GOVLNG	=GETPTRLOOP
  ENDCODE
  OVERSWAP			( #romid #romid #port )
  ' :: 0LastRomWrd!
       DUP#0=ITE			( port 0? HACK tests it with OVER past its gx? flag )
       :: DROP XPURGEp0 ;
       XPURGEp
       TOSRRP
    ;
  TOTEMPOB COLA_EVAL
;
