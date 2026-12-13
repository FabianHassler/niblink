* nlren - rename a variable of the current directory (niblink, PC side). ( new_id old_id --> )
* Sent with p, run with E; the PC wraps it as :: ' new ' old nlren ;
* HACK's REN (prog_hp48/hack94/ren.s, HP) in place: the variable keeps its object, its place in the
* directory and its memory; same length overwrites the name, else ECUSER shrinks/grows the slot.
* Changes from REN: no CK2&Dispatch (the PC sends two ids), a new name that exists = Name Conflict
* (REN made a second entry of that name), errors leave the stack clean.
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
  OVER @ IT :: 3DROP IDCONFERR ;	( new old )
  @ NOTcase :: DROP SETNONEXTERR ;	( new ob )
  MEM XHI #< IT GARBAGE			( ensure memory for ID change )
  CODE
		GOSBVL	=PopASavptr
		R4=A			R4[A] = ->ob
		C=DAT1	A
		D0=C
		D0=D0+	5
		C=0	A
		C=DAT0	B
		D=C	A		D[A]=chars in new name
		D0=A			->ob
		GOSBVL	=TRAVERSE-	->old_name
		C=0	A
		C=DAT0	B		C[A]=chars in old name
		?C#D	A
		GOYES	+		Slow method if not equal length
		AD0EX
		B=A	A		->old_name
		GOSBVL	=SAVINIT	Disable ON-C
		GOTO	changename

+		ST=0	5		Init ECUSER flag to shrink
		?C>D	A
		GOYES	+
		ST=1	5		Set ECUSER expand
		CDEX	A
+		?D#0	A		Handle empty name correctly
		GOYES	+
		C=C+1	A
+		C=C-D	A
		C=C+C	A		C[A]=nibbles to shrink/expand
		A=R4	A
		AD0EX
		GOSBVL	=ECUSER
changename	A=B	A		->old_name
		R0=A
		GOSBVL	=GETPTR
		GOSBVL	=PopASavptr	->new_id
		C=R0
		D1=C			->old_name
		D0=A			->new_id
		D0=D0+	5
		C=0	A
		C=DAT0	B
		D=C	B
		C=C+1	A
		C=C+C	A
		GOSBVL	=MOVEDOWN	Copy new name
		?D=0	B		and trailing size if non-null
		GOYES	+
		C=D	B
		DAT1=C	B
+
		?ST=0	2		Restore SAVINIT to old value
		GOYES	+
		D0=(5)	(=SAVINIT)+2	Hook to INITEN variable
		A=DAT0	A
		D0=A
		LCHEX	F
		DAT0=C	P
+		GOVLNG	=GETPTRLOOP
  ENDCODE
;
