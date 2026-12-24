* nlkerm - leave the HP's Kermit server and start NLSRV in its place (niblink, PC side)
* ( --> )  Sent as a file over Kermit, run by the host command  'NLK' RCL NEWOB EVAL  (a copy in
* TEMPOB: the variable can go at once). GX rev R and SX rev J: the same nibbles on both
* (xSERVER at #21FD1 on both, no RAM cell), so the PC needs no model to start it.
* The server is  xSERVER = :: CK0 KERMSERV ;  so while it runs, the return stack holds xSERVER's
* next IP #21FE0; all above it is the server's (its loop, ERRSETs, the host command's IFERR).
* The return stack is cut back to that entry, then the server's own exit is done (KERMSERV's tail:
* ABND for the host command's locals and for the server's, FLUSHKEYS ClrServMode AllowPrlcdCl
* ClrDAsOK) and NLSRV runs: on its end xSERVER's ; returns to whoever pressed the key.
* NIBLINK not in use (library #6BB not in the library table: not installed): nothing happens (the
* server replies with the stack: the PC then offers the install). Only for the server's host
* command: the scan has no bottom bound (65 levels), run by hand it may read past the return stack.
* HP49G (an HPHP49 file over Kermit, or the XModem server's E command  "hex" #100001h LIBEVAL EVAL,
* H->): both servers run from flash, their caller is reached through FLASHPSEC (#02749): its return
* #02753, the caller's IP, the caller's CurROMBank2 (every FLASHPTR pushes such a frame). The scan
* runs up from the return stack's bottom (TEMPTOP). Kermit (xSERVER = :: CK0 FLASHPTR 1 28C ;):
* the IP #3EDA0, the frame's #02753 above it; its exit FLUSH ClrServMode AllowPrlcdCl ... ABND
* DropSysObs. XModem (XSERV, its loop not at a stable address): the first #02753 from the bottom
* (XSERV started inside a FLASHPTR call: the cut goes to that call); its exit ABND AllowPrlcdCl. The cut
* leaves #02753 on top; view 2 goes back to the caller's bank at once (NIBLINK calls into it).
ASSEMBLE
	IFNZ	fSX
	INCLUDE	entries.sx.a
	ENDIF
	IFNZ	f49
	INCLUDE	entries.49.a
	ENDIF
	IFZER	(fSX)+(f49)
	INCLUDE	entries.a
	ENDIF
RPL
::
  ' ROMPTR 6BB 0 ROMPTR@ NOT?SEMI DROP
#IF f49
  CODE
	GOSBVL	=SAVPTR
	D1=(5)	=TEMPTOP
	A=DAT1	A		the return stack's bottom: its levels above
	LC(5)	#3EDA0		the Kermit server's caller
	D=C	A
nkLoop	A=A+CON	A,5
	?A>=B	A
	GOYES	nkNone
	D1=A
	C=DAT1	A
	?C=D	A
	GOYES	nkKerm
	LC(5)	#02753		the first FLASHPTR frame from the bottom: XSERV's
	A=DAT1	A
	?A=C	A
	GOYES	nkXmod
	AD1EX			(A: the level again)
	GONC	nkLoop
nkNone	GOSBVL	=GETPTR
	A=0	A		0: neither
	GOVLNG	=PUSH#ALOOP
nkKerm	D1=A			below it: the caller's bank
	D1=D1-	5
	A=A+CON	A,10		#02753 above it is the top
	GOSUB	nkBank
	GOSBVL	=GETPTR
	B=A	A
	LA(5)	1		1: Kermit
	GOVLNG	=PUSH#ALOOP
nkXmod	AD1EX			(A: the frame's level, the top)
	D1=A
	D1=D1-	10		below it the caller's IP, then its bank
	A=A+CON	A,5
	GOSUB	nkBank
	GOSBVL	=GETPTR
	B=A	A
	LA(5)	2		2: XModem
	GOVLNG	=PUSH#ALOOP
**********************************************************************
* Name:   nkBank
* Entry:  D1 = ->bank (the frame's bank cell)
*         P = 0
* Uses:   C[A] D0
*
* Description:
* view 2 goes back to the caller's bank (FLASHPSEC's frame)
**********************************************************************
nkBank	LC(5)	#FF000
	CONFIG
	C=DAT1	A
	D0=(5)	=CurROMBank2
	DAT0=C	A
	CONFIG
	D0=C
	DAT0=C	B
	UNCNFG
	RTN
  ENDCODE
  DUP #0= case DROP
  #1= IT :: FLUSH ClrServMode DropSysObs ;
  ABND AllowPrlcdCl
#ELSE
  CODE
	GOSBVL	=SAVPTR
	A=B	A		the free level above the top
	D1=A
	LC(5)	#21FE0		xSERVER's return
	D=C	A
	LC(2)	64		levels to look at
	B=C	B
nkLoop	D1=D1-	5
	C=DAT1	A
	?C=D	A
	GOYES	nkFound
	B=B-1	B
	GONC	nkLoop
	GOVLNG	=GPPushFLoop
nkFound	D1=D1+	5		that entry is now the top
	AD1EX
	GOSBVL	=GETPTR
	B=A	A		(no RSKTOP: one object for GX and SX)
	GOVLNG	=PushTLoop
  ENDCODE
  NOT?SEMI
  ABND ABND FLUSHKEYS ClrServMode AllowPrlcdCl ClrDAsOK
#ENDIF
  ROMPTR 6BB 0
;
