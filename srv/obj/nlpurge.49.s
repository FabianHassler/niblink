* nlpurge - detach and purge a library from its port, no warm start (niblink, PC side)
* ( %lib --> )  Sent with P, run with E. HP49G (hpobj -m 49; GX and SX: nlpurge.s).
* The port from the library's ROMPTAB slot (lib(3) address(5) access(5) 000): access 0 =
* port 0 (an address in ROM: a ROM library), the ERAM parts' access entries = port 1, flash
* = port 2. Then the 49's port PURGE (FLASHPTR 2 12 = XEQXPURGE) of :port:%lib, which also
* takes it out of ROMPTAB and HOME. Its Object In Use check stays: a running NIBLINK in port 0
* is replaced by the update program after X (NLSRV), when nothing points into it.
ASSEMBLE
	INCLUDE	gentries.49.a
RPL
::
  DUP COERCE			( %lib #romid )
  CODE
	GOSBVL	=POP#		popped before SAVPTR: GETPTR keeps it off
	GOSBVL	=SAVPTR
	B=A	A		B[A]=romid
	D0=(5)	=ROMPTAB
	C=DAT0	A		C[X]=libs
	D0=D0+	3
pgnext	C=C-1	X
	GOC	pgfail
	A=DAT0	A
	D0=D0+	16
	?A<B	X
	GOYES	pgnext
	?A=B	X
	GOYES	pgfound
pgfail	GOVLNG	=GPPushFLoop
pgfound	D0=D0-	8
	A=DAT0	A		A[A]=access
	D=0	A		port 0
	?A#0	A
	GOYES	pgacc
	D0=D0-	5
	A=DAT0	A		address
	LC(5)	#80000		RAM from here
	?A<C	A
	GOYES	pgfail		ROM library
	GONC	pgport
pgacc	D=D+1	A		port 1: an ERAM part's access
	D1=(5)	(=ACCESSERAM1)+2	the jump table's GOVLNG targets
	C=DAT1	A
	?A=C	A
	GOYES	pgport
	D1=D1+	7		ACCESSERAM2
	C=DAT1	A
	?A=C	A
	GOYES	pgport
	D=D+1	A		port 2: flash
pgport	C=D	A
	R0=C
	GOVLNG	=Push#TLoop	( --> #port TRUE )
  ENDCODE
  NOTcase SETPORTNOTAV		( ROM library or not found )
  #>$ >TAG FLASHPTR XEQXPURGE
;
