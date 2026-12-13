* nlinst - install a library in a port, in use at once, no warm start (niblink, PC side)
* ( lib %port --> )  Sent with P, run with E. HP49G (hpobj -m 49; GX and SX: nlinst.s).
* The 49's port STO (FLASHPTR 2 11 = XEQXSTO) adds the library's ROMPTAB slot itself (port 0,
* ERAM and flash), so only the HOME attachment is left: nlcfg.s, as on the GX.
ASSEMBLE
	INCLUDE	gentries.49.a
RPL
::
  OVER				( lib %port lib )
  CODE
	GOSBVL	=PopASavptr
	D0=A
	D0=D0+	10
	GOSBVL	=TRAVERSE+
	A=0	A
	A=DAT0	X		A[A]=LID
	GOVLNG	=PUSH#ALOOP
  ENDCODE
  UNROT FLASHPTR XEQXSTO	( #lid )
  INCLUDE nlcfg.s
;
