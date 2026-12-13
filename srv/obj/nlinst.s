* nlinst - install a library in a port, in use at once, no warm start (niblink, PC side)
* ( lib %port --> )  Sent with P, run with E. GX and SX (hpobj -m sx).
* The library branch of HACK's XSTO (prog_hp48/hack94/xsto.s, Mika Heiskanen): STO into
* the port, add it to the library table ROMPTAB (the ML part runs from uart_buffer:
* MOVERSU moves TEMPOB, where this code is), attach to HOME by TOSRRP if the
* config is the usual :: # lib TOSRRP ; (the config itself is never run).
ASSEMBLE
	IFNZ	fSX
	INCLUDE	gentries.sx.a
	ELSE
	INCLUDE	gentries.a
	ENDIF
RPL
::
  2DUP LBSTO			( lib %port: xSTO's library + real branch )
  SWAP
  CODE				( %port lib --> %port #off #lid )
	GOSBVL	=PopASavptr
	D0=A
	B=A	A		->lib
	D0=D0+	10
	GOSBVL	=TRAVERSE+
	A=0	A
	A=DAT0	X		A[A]=LID
	CD0EX
	C=C-B	A
	R0=C	A		R0[A]=offset to LID
	GOVLNG	=Push2#aLoop	Push R0[A] A[A]
  ENDCODE
  ROT COERCE			( #off #lid #port )
  INCLUDE nlreg.s
;
