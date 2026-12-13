* nltxt - compile the text of an ASCII transfer file (niblink, PC side). ( $ #angle #radix --> ob ... )
* Sent with p, run with E; the PC wraps it as :: # angle # radix nltxt ; with the text (translated
* on the PC, header off) on level 1 before. #angle 0 DEG, 1 RAD, 2 GRAD; #radix 0 '.', 1 ',' (the
* header's A() and F(), as Kermit's receive sets them). STR-> compiles; the HP's flags are back
* after, an error too (then raised again).
ASSEMBLE
	IFNZ	fSX
	INCLUDE	gentries.sx.a
	ENDIF
	IFNZ	f49
	INCLUDE	gentries.49.a
	ENDIF
	IFZER	(fSX)+(f49)
	INCLUDE	gentries.a
	ENDIF
RPL
::
  xRCLF 1LAMBIND			( $ #a #r )
  FIFTYONE SWAP #0=ITE ClrSysFlag SetSysFlag	( flag 51: fraction mark , )
#IF f49
  DUP#0=ITE :: DROP xDEG ; :: #1= ITE xRAD xGRAD ;	( $ )
#ELSE
  :: DUP#0=csedrp xDEG #1= ITE xRAD xGRAD ;	( $ )
#ENDIF
  ERRSET xSTR>
  ERRTRAP :: 1GETABND DOSTOALLF ERRJMP ;
  1GETABND DOSTOALLF		( xSTOF without its CK: LAST ARG kept )
;
