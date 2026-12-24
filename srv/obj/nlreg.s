* nlreg - shared tail of nlinst and nllib: ( #off #lid #port --> ), the library
* (number #lid, number at offset #off) already stored in port #port: add it to ROMPTAB,
* attach to HOME by TOSRRP if the config is the usual one. INCLUDEd inside their ::.
* SX (hpobj -m sx): 8-nibble slots (lib, address: no access field), no UPDATESRRu (HACK's
* XSTO SX branch); the ML part runs from uart_buffer on both: this code is in TEMPOB, which
* MOVERSU moves (HACK's SX code runs in its port).
ASSEMBLE
	IFZER	fSX
=G_UPDATESRRu	EQU	#0B340
	ENDIF
=CKSETLIB	EQU	#21C88	inner :: of XEQSETLIB (only compared)
RPL
  X@
  ?SKIP SETNOLIBERR
  ROT
  GARBAGE
  CODE
	GOSBVL	=POP#
	R3=A			R3[A] = offset
	GOSBVL	=PopASavptr
	R4=A			R4[A] = ->lib
	GOSBVL	=POP#
	R2=A			R2[A] = lid
	GOSUB	stosafely
* This runs from uart_buffer for MOVERSU safety
	A=R4
	D1=A
	IFNZ	fSX
	CD1EX			address (no covered ports)
	ELSE
	A=DAT1	A
	LC(5)	=DOACPTR
	?A#C	A
	GOYES	xstolib
	D1=D1+	5
	C=DAT1	A		address
	D1=D1+	5
	A=DAT1	A		access
	GONC	xsto1		`= GOTO` carry clear by D1=D1+ 5
xstolib	CD1EX			address
	A=0	A		access
xsto1	R1=A			R1[A] = ->access
	ENDIF
	A=R3
	A=A+C	A
	R0=A			R0[A] = address to store in ROMPTAB
	D0=(5)	=ROMPTAB
	C=DAT0	A
	B=C	A
	C=C+1	X		libs++
	GONC	xsto2
xstomem	GOVLNG	=GPMEMERR	Too many libraries
xsto2	A=R2
	D0=D0+	3
	GONC	xsto4		`= GOTO` carry clear by D0=D0+ 3
xsto3	C=DAT0	A
	?A<=C	X
	GOYES	xsto5
	IFNZ	fSX
	D0=D0+	8		SX slot: lib(3) address(5)
	ELSE
	D0=D0+	16
	ENDIF
xsto4	B=B-1	X
	GONC	xsto3
xsto5	AD0EX
	R3=A			->romptab slot
	LC(5)	(#10)-(fSX)*8	slot size
	GOSBVL	=MOVERSU
	GOC	xstomem
	LC(5)	(#10)-(fSX)*8
	GOSBVL	=ADJDISPUP
	GOSBVL	=disprange
	IFZER	fSX
	D0=(5)	=RSKTOP
	A=DAT0	A
	B=A	A
	A=R3
	C=-C-1	A		Clear carry: rev R bug fix (HACK)
	LC(5)	#10
	GOSBVL	=G_UPDATESRRu
	ENDIF
	A=R3
	D0=A
	C=R2
	DAT0=C	A
	D0=D0+	3
	C=R0
	DAT0=C	A
	IFZER	fSX
	D0=D0+	5
	C=R1
	DAT0=C	A
	ENDIF
	D0=(4)	=ROMPTAB	D0 is in ROMPTAB's slots: same top nibble
	C=DAT0	A
	C=C+1	X
	DAT0=C	X
	GOVLNG	=GETPTRLOOP
* The copied segment ends
stosafely
	A=PC
	C=RSTK
	D0=C
	D1=(5)	=uart_buffer
	C=A-C	A
	GOSBVL	=MOVEDOWN
	GOVLNG	=uart_buffer
  ENDCODE
  FOUR #=casedrop
  :: "Autostart lib\nConfig Ignored" FlashMsg ;
  INCLUDE nlcfg.s
