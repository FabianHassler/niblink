* nlpeek - stack preview (niblink, PC side): ( obs T --> obs T { $1 .. $n } )
* Run in the PC's stack batch after nlvars (T = its table, skipped: level i is the user's level
* i). One string per level 1..min(depth, 16), as the HP's stack
* display decompiles it (stkdecomp$w, so its modes: STD/FIX, HEX/DEC, ...; DECOMP$ gives
* C$ n for a string with " in it), cut to 64 characters. The PC shows the first line of each.
ASSEMBLE
	IFNZ	f49
	INCLUDE	gentries.49.a
	ENDIF
RPL
::
  DEPTH #1- SIXTEEN #MIN	( obs T n )
  NULL{} SWAP			( obs T {} n )
#IF f49
  DUP#0=case DROP		( empty stack: { } )
#ELSE
  DUP#0=csDROP			( empty stack: { } )
#ENDIF
#IF f49
  #1+ ONE DO
#ELSE
  #1+_ONE_DO
#ENDIF
    INDEX@ #2+PICK		( obs T {} ob_i: level i under T and the list )
    stkdecomp$w
    ONE SIXTYFOUR SUB$		( SUB$ clips the end to the length )
    >TCOMP
  LOOP
;
