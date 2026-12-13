* nllib - put a library already stored in a port (by P) into use, no warm start (niblink,
* PC side). ( %port --> )  Sent with p, run with E. GX and SX. The PC patches the markers:
* #ABCDE = offset of the library number in the library, #9ABCD = the library number.
* Same tail as nlinst (nlreg.s): ROMPTAB slot, TOSRRP if the config is the usual one.
ASSEMBLE
	IFNZ	fSX
	INCLUDE	gentries.sx.a
	ELSE
	INCLUDE	gentries.a
	ENDIF
RPL
::
  # ABCDE # 9ABCD ROT COERCE	( #off #lid #port )
  INCLUDE nlreg.s
;
