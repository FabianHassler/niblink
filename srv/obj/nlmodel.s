* nlmodel - which HP48 (niblink, PC side). ( --> %1 GX / %0 SX )
* Sent as a file over the HP's Kermit server before NIBLINK runs: the PC then sends that model's
* objects and library. HACK's GX? (prog_hp48/hack94/gxtest.s): the top nibble of IRAM@ is 8 on
* the GX, 7 on the SX. The same nibbles on both models; a real, so the server's stack text shows it.
ASSEMBLE
	IFNZ	fSX
	INCLUDE	gentries.sx.a
	ELSE
	INCLUDE	gentries.a
	ENDIF
RPL
::
  CODE
	CD0EX
	D0=(5)	=IRAM@
	C=DAT0	S
	CD0EX
	C=C+C	S		carry: 8 (GX)
	GOVLNG	=PushT/FLoop
  ENDCODE
  ITE %1 %0
;
