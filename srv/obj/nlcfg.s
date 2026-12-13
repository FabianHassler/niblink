* nlcfg - shared tail of nlreg (GX, SX) and nlinst.49: ( #lid --> ) attach library #lid
* to HOME (TOSRRP); a message if it has no config or not the usual :: # lid TOSRRP ;
* (the config itself is never run). INCLUDEd as the tail of their :: (the cases
* below end the whole program).
  DUP GETCONFIG			( #lid config TRUE | #lid FALSE )
  NOTcasedrop
  :: "No Config" FlashMsg ;
#IFNOT fSX
  ?ACCPTR>			( GX: a config in a covered port )
#ENDIF
  SWAP TOSRRP
  CODE
	GOSBVL	=PopASavptr
	D0=A			->config
	GOSUB	configok?
	GOVLNG	=GPPushT/FLp

configok?
	A=DAT0	A		Expect program
	D0=D0+	5
	LC(5)	=DOCOL
	?A#C	A
	RTNYES
configlp1
	A=DAT0	A		Skip leading "x<< x<< .."
	D0=D0+	5
	LC(5)	=x<<
	?A=C	A
	GOYES	configlp1
	LC(5)	=DOBINT		Expect #romid or %romid
	?A=C	A
	GOYES	cfg1
	LC(5)	=DOREAL
	?A#C	A
	RTNYES
	D0=D0+	11
cfg1	D0=D0+	5
	A=DAT0	A		Expect TOSRRP
	D0=D0+	5
	LC(5)	=TOSRRP
	?A=C	A
	GOYES	configlp2
	LC(5)	=xATTACH	or xATTACH
	?A=C	A
	GOYES	configlp2
	IFZER	f49			49: XEQSETLIB is a FLASHPTR
	LC(5)	=XEQSETLIB	or XEQSETLIB
	?A=C	A
	GOYES	configlp2
	LC(5)	=CKSETLIB	or CKSETLIB
	ENDIF
	?A#C	A
	RTNYES
configlp2
	A=DAT0	A		Skip trailing ".. x>> x>>"
	D0=D0+	5
	LC(5)	=x>>
	?A=C	A
	GOYES	configlp2
	LC(5)	=SEMI		Expect SEMI
	?A#C	A
	RTNYES
	RTNCC			CC: $CONFIG is of expected type
  ENDCODE
  NOT?SEMI
  "Weird Config" FlashMsg
