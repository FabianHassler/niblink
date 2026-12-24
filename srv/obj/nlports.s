**********************************************************************
*		nlports - port listing (niblink, PC side)
**********************************************************************
* ( --> $table )
* Sent with p, run with E. GX and SX (hpobj -m sx: ports 1-2, EOS from
* the cell PORT0EOS+5k, no covered ports). Like nlvars: leaves a string (the
* table) on level 1, its content size and address in nlOUT / nlOUT+5;
* the PC reads it with r and drops it. Not enough room: Insufficient
* Memory (the PC runs a GC and retries).
* RPL: PORTSTATUS / PORTEOS# (as PVARS) for ports 1..33; a port is
* listed when it is available and not merged into main RAM. Port 0 =
* PORT0TOP .. PORT0EOS. A port holds library and backup objects only,
* back to back up to its end of storage (EOS); covered ports are
* uncovered by their access entry (P=0 select, P=1 back) during the walk.
* Table:
*   per port: port (2)  ram (1, 0 = ROM card)  free (5)  used (5)
*             start (5, PORTSTATUS: the address R reads it at)
*             objects, then kind 0 (1)
*     object: kind (1, 1 = library, 2 = backup, 3 = unknown: walk stops)
*             size (5)
*             library: number (3)  title n (2) + 2n
*             backup:  name n (2) + 2n  prolog of its object (5)
*   (in the port both are n name n; a library title may be 00 alone)
*   port FF (2): end of the ports
*   attached to HOME: count (3), library number (3) each
* Port 0 free = ROOM (main RAM) before the table is allocated.
* R0 table, R1 port group on the stack, R2 groups left, R3 EOS,
* R4 access (0 = not covered), B object, D end of the table block.
**********************************************************************
ASSEMBLE
	IFNZ	fSX
	INCLUDE	entries.sx.a
	ELSE
	INCLUDE	entries.a
	ENDIF
RPL
::
  ZERO
#IF fSX
  THREE				( SX: ports 1-2 )
#ELSE
  THIRTYFOUR
#ENDIF
  ONE DO
    INDEX@ PORTSTATUS		( n avail ram merged #size start )
    5ROLL 4ROLL NOTAND		( n ram #size start listed? )
    ITE
    :: ROT ITE ONE ZERO		( n #size start #ram )
#IF fSX
       INDEX@ FIVE #* INDEX@	( SX: 5k, ML reads the cell PORT0EOS+5k )
#ELSE
       INDEX@ PORTEOS# INDEX@	( n #size start #ram eos #port )
#ENDIF
       6ROLL #1+ ;
    3DROP
  LOOP
  CODE
	GOSBVL	=POP#		A = port groups on the stack
	GOSBVL	=SAVPTR
	D0=(5)	=nlCNT
	DAT0=A	A
	GOSBVL	=ROOM
	R3=C			port 0 free
	LA(5)	1024		block = ROOM - 1024, at least 1024: every
	C=C-A	A		  unchecked stretch fits, D1 < D at pWl's
	GOC	pFull		  unsigned test
	?C>=A	A
	GOYES	pRoom
pFull	GOTO	pWf0
pRoom	GOSBVL	=GETTEMP	D0 = block, C = nibbles
	AD0EX
	R0=A
	D1=A
	C=C+A	A
	D=C	A		end of the block
	LC(5)	=DOCSTR
	DAT1=C	A
	D1=D1+	5
	C=D	A		length: the whole block, so an error
	C=C-A	A		  before Clean$R0 leaves a valid string
	C=C-CON	A,5		  in TEMPOB (a GC walks it)
	DAT1=C	A
	D1=D1+	5
	LC(3)	#100		port 0 (2), RAM (1)
	DAT1=C	X
	D1=D1+	3
	C=R3
	DAT1=C	A
	D1=D1+	5
	D0=(5)	=PORT0EOS
	A=DAT0	A
	R3=A
	D0=(5)	=PORT0TOP
	C=DAT0	A
	B=C	A		start
	A=A-C	A		used
	DAT1=A	A
	D1=D1+	5
	IFZER	fSX		SX: no covered ports, no access (R4)
	A=0	A
	R4=A
	ENDIF
	GOSUB	pWalk
	D0=(5)	=nlCNT
	A=DAT0	A
	R2=A
	D0=(5)	=DSKTOP
	A=DAT0	A
	R1=A
pNext	C=R2
	C=C-1	A
	IFNZ	fSX
	GONC	pNx1		SX: pEnd out of GOC's reach
	GOTO	pEnd
pNx1
	ELSE
	GOC	pEnd
	ENDIF
	R2=C
	C=R1			level 1: #port
	GOSUB	pLevel
	DAT1=A	B
	D1=D1+	2
	C=C+CON	A,10		level 3: #ram
	GOSUB	pLevel
	DAT1=A	1
	D1=D1+	1
	C=C-CON	A,5		level 2: EOS
	GOSUB	pLevel
	IFNZ	fSX
	RSTK=C			SX: A = 5k, the EOS in the cell
	LC(5)	=PORT0EOS	  PORT0EOS+5k
	A=A+C	A
	D0=A
	A=DAT0	A
	C=RSTK
	ENDIF
	R3=A
	C=C+CON	A,10		level 4: start, access
	GOSUB	pLevel
	B=A	A
	IFZER	fSX
	D0=D0+	5
	A=DAT0	A
	R4=A
	ENDIF
	C=C+CON	A,5		level 5: #size
	R1=C
	GOSUB	pLevel
	C=A	A
	A=R3
	A=A-B	A		used
	C=C-A	A		free
	DAT1=C	A
	D1=D1+	5
	DAT1=A	A
	D1=D1+	5
	C=R1
	C=C+CON	A,5		next group
	R1=C
	GOSUB	pWalk
	GOTO	pNext
* attached to HOME: the 13-nibble entries after the count (GX_SETSRRP);
* no room test: the last pWl test left >= 1024, only the end path (<= 2)
* ran since, so >= 1020 are left: 2 + 3 + 3 per library fits up to 339
* attached libraries (more never happen: vouched, not checked)
pEnd	DAT1=C	B		C[B] = #FF: the count's borrow
	D1=D1+	2
	D0=(5)	=USEROB
	C=DAT0	A
	D0=C
	D0=D0+	5
	A=0	A
	GOSUB	pX3
	D0=D0+	3
	B=A	A
pAt	B=B-1	A
	GOC	pAtE
	GOSUB	pX3
	D0=D0+	13
	GONC	pAt		`= GOTO` carry clear by D0=D0+ 13
pAtE	AD1EX
	GOSBVL	=Clean$R0	string length, shrink
	A=R0
	D0=A
	D0=D0+	5
	C=DAT0	A
	C=C-CON	A,5
	D1=(5)	=nlOUT
	DAT1=C	A
	D1=D1+	5
	A=R0
	A=A+CON	A,10
	DAT1=A	A
	GOSUB	pDrop		push the table: GPPushA checks the room
	A=R0			  (none listed: nothing dropped) and GCs
	GOVLNG	=GPPushALp	  with it in OSAVE (PUSHA would lose it)
**********************************************************************
* Name:   pDrop
* Entry:  @nlCNT[A] = n (port groups left on the stack)
* Exit:   D1 = ->above (the stack above the groups)
*         D[A] = free (memory, grown)
*         (RPL pointers saved)
* Uses:   A[A]-D[A] R2 D0 D1 CRY
* RSTK:   1 (GETPTR)
*
* Description:
* drop the 5 stack levels of each port group (also before the
*		walk's error), D = free memory given back
**********************************************************************
pDrop	D1=(5)	=nlCNT
	C=DAT1	A
	R2=C
	GOSBVL	=GETPTR
	C=R2
	A=C	A
	A=A+A	A
	A=A+A	A
	A=A+C	A
	C=A	A
	D=D+C	A
	A=A+A	A
	A=A+A	A
	A=A+C	A
	CD1EX
	C=C+A	A
	CD1EX
	GOVLNG	=SAVPTR
**********************************************************************
* Name:   pLevel
* Entry:  C[A] = ->level (a stack level)
* Exit:   A[A] = x (the 5 nibbles at +5 of that object)
*         D0 = ->x
* Uses:   A[A] D0 CRY
**********************************************************************
pLevel	D0=C
	A=DAT0	A
	D0=A
	D0=D0+	5
	A=DAT0	A
	RTN
* pX3: copy 3 nibbles (a library number) from D0 to D1. Uses A[X] D1.
pX3	A=DAT0	X
	DAT1=A	X
	D1=D1+	3
	RTN
**********************************************************************
* Name:   pWalk
* Entry:  B[A] = start, R3[A] = EOS, R4[A] = access, D1 = table
*         D[A] = end (of the table block)
*         P = 0
* Exit:   D1 = ->end (behind the entries)
*         D[A] R2[A] kept
*         (or Insufficient Memory, the groups dropped)
* Uses:   A B[A] C D0 D1 ST0 CRY
* RSTK:   2 (access entry, pAcc)
*
* Description:
* the start B into the table, then the objects from B to the EOS R3,
*		the port uncovered by R4 (0 = not covered); table end = kind 0
**********************************************************************
pWalk	C=B	A
	DAT1=C	A
	D1=D1+	5
	IFZER	fSX
	C=R4
	?C=0	A
	GOYES	pW0
	P=	0
	GOSUB	pAcc
	ENDIF
pW0	A=B	A
	D0=A
pWl	AD1EX			`room` left, before the EOS test: also once
	D1=A			  per port (empty ones too), so no unchecked
	C=D	A		  stretch exceeds ~540 nibbles (D1 < D: block
	C=C-A	A		  >= 1024, each step < 1024, no wrap)
	LA(5)	1024
	?C>=A	A
	GOYES	pWeos
pWfull
	IFZER	fSX
	C=R4
	?C=0	A
	GOYES	pWf0
	P=	1
	GOSUB	pAcc
	ENDIF
pWf0	GOSUB	pDrop		port groups off the stack
	GOVLNG	=GPMEMERR
pWeos	A=R3
	CD0EX
	D0=C
	?C>=A	A
	GOYES	pWend
	A=DAT0	A
	LC(5)	=DOLIB
	?A=C	A
	GOYES	pWlib
	LC(5)	=DOBAK
	?A=C	A
	GOYES	pWbak
	LC(1)	3		unknown: the walk stops
	DAT1=C	1
	D1=D1+	1
pWend	C=0	A		kind 0
	DAT1=C	1
	D1=D1+	1
	IFNZ	fSX
	RTN
	ELSE
	C=R4
	?C=0	A
	RTNYES
	P=	1
pAcc	C=R4			jump to the access entry, P = action
	RSTK=C
	RTN			`jump: =ACCESSPort` (its port's vector)
	ENDIF
pWlib	ST=1	0
	LC(1)	1
	GOC	pWobj		`= GOTO` carry set by ?A=C
pWbak	ST=0	0		kind 2 = C[0], the low nibble of DOBAK (#02B62)
pWobj	DAT1=C	1
	D1=D1+	1
	AD0EX
	B=A	A
	D0=A
	D0=D0+	5
	A=DAT0	A
	A=A+CON	A,5		size
	DAT1=A	A
	D1=D1+	5
	D0=D0+	5
	?ST=0	0
	GOYES	pWname
	C=0	A		library: skip the title to the number
	C=DAT0	B
	?C=0	B
	GOYES	pWl0
	C=C+C	A
	C=C+CON	A,2
	AD0EX
	A=A+C	A
	AD0EX
pWl0	D0=D0+	2
	GOSUB	pX3
	A=B	A
	A=A+CON	A,10
	D0=A
pWname	C=0	A		n, then n bytes
	C=DAT0	B
pWcp	A=DAT0	B
	DAT1=A	B
	D0=D0+	2
	D1=D1+	2
	C=C-1	A
	GONC	pWcp
	?ST=1	0
	GOYES	pWnext
	D0=D0+	2		backup: n name n, then its object
	A=DAT0	A
	DAT1=A	A
	D1=D1+	5
pWnext	A=B	A
	D0=A
	D0=D0+	5
	C=DAT0	A
	A=A+C	A
	A=A+CON	A,5
	D0=A
	GOTO	pWl
  ENDCODE
;
