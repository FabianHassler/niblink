* nlord - reorder the current directory (niblink, PC side). ( {ids} --> )
* Sent with p, run with E; the PC wraps it as :: { ids } nlord ; GX and SX (hpobj -m sx).
* HACK's ORD (prog_hp48/hack94/ord.s, Mika Heiskanen), ORDER semantics: the names first, in
* this order, the other variables behind them in their old order. The first name becomes the
* newest variable (MOVERRP, or PURGE + CREATE); the ML loop moves each next one right behind the
* previous one with an in-place block swap (PTRADJUST2 + BLKSWAP). Changes from ORD: SX by build,
* no self-order check (the object runs in TEMPOB), buffer = free memory (RSKTOP+16, AVMEM*5-32
* nibbles) instead of IRAMBUFF for any block that fits, not only below #100 nibbles.
* Each slot in USEROB is [Name][Object][Link]; moving variable 1 up behind ->next:
*	Start:	[Name1][Ob1][Link1][Name2]..[NameN][ObN][LinkN]
*	End:	[Name2][Ob2]..[NameN][ObN][LinkN][Name1][Ob1][Link1]
*	= swap blocks ->Name1 ->Name2 ->LinkN+5
ASSEMBLE
	IFNZ	fSX
	INCLUDE	entries.sx.a
	ENDIF
	IFNZ	f49
	INCLUDE	entries.49.a
	ENDIF
	IFZER	(fSX)+(f49)
	INCLUDE	entries.a
	ENDIF
RPL
::
  DUP CARCOMP				( {ids} id1 )
  DUP@ ?SKIP :: 2DROP SETNONEXTERR ;	( {ids} id1 ob1; error: stack clean )
  DUPTYPERRP? SWAP REFERENCED?		( {ids} id1 rrp? ob1 ref? )
  ROTAND ITE
    MOVERRP
#IF f49
    :: OVER PURGE SWAP CREATE ;		( ORDER1: no stable entry on the 49 )
#ELSE
    ORDER1				( :: OVER PURGE SWAP CREATE ; )
#ENDIF
  CODE
**********************************************************************
* R0 R1 BLKSWAP/PTRADJUST2  R2 buffer size  R3 ->id body  R4 ->next
**********************************************************************
	GOSBVL	=PopASavptr
	A=A+CON	A,10
	R3=A			->id1 body (done above: skipped first)
	GOSUB	ordCtx
	B=A	A		B[A]=->context
	GOSBVL	=FNDLOPTR
	A=DAT0	A
	CD0EX
	C=C+A	A
	R4=C			->next = ->lastram name
	D0=(5)	=AVMEM
	A=DAT0	A
	C=A	A
	A=A+A	A
	A=A+A	A
	A=A+C	A
	LC(5)	32
	A=A-C	A
	GONC	ordBuf
	A=0	A		no room: no buffer
ordBuf	R2=A
	LC(1)	#F
	GOSUB	ordInit		ON-C off
	GONC	ordLoop		`= GOTO` carry clear by ordInit
ordExit	GOSUB	ordOn		ON-C on
	GOVLNG	=GETPTRLOOP
ordErr	GOSUB	ordOn
	LC(5)	#106		Invalid Syntax
	GOVLNG	=GPErrjmpC	GETPTR, then the error (a GOVLNG stub on the 49)
* A[A] = ->context
ordCtx	D0=(5)	=CONTEXT
	A=DAT0	A
	RTN
* INITEN = C[P] (ordOn: 0 = ON-C on); RTNCC
ordOn	C=0	P
ordInit	D0=(5)	=INITEN
	DAT0=C	1
	RTNCC
ordLoop	GOSBVL	=chk_attn
	GOC	ordExit
	A=R3
	D0=A
	D0=D0-	5
	GOSBVL	=SKIPOB
	A=DAT0	A
	LC(5)	=SEMI
	?A=C	A
	GOYES	ordExit		end of the list
	LC(5)	=DOIDNT
	?A#C	A
	GOYES	ordErr
	D0=D0+	5
	AD0EX
	R3=A
	R0=A			id>var: R0 = ->id body
	GOSUB	ordCtx
	R1=A			R1 = ->context
	GOSBVL	=id>var		D[A] = ->Name1 D0 = ->Ob1
	GOC	ordErr
	GOSBVL	=SKIPOB
	D0=D0+	5
	C=D	A
	CD0EX			D0 = ->Name1 C[A] = ->Name2
	D1=C
	A=R4
	?C>=A	A
	GOYES	ordSpc
	C=A-C	A		nibbles2 = next-Name2
	AD0EX
	D0=A
	A=A+C	A
	R4=A.F	A		->next' = ->Name1 + nibbles2
	GOSUB	BLKSWAP+
	GOTO	ordLoop
* ->Name2 = ->next: already in place, ->next = ->Name1; ->Name2 > ->next: a name twice, keep
ordSpc	?C#A	A
	GOYES	ordNext
	AD0EX
	R4=A
ordNext	GOTO	ordLoop
**********************************************************************
* PTRADJUST2 for block1 = D0..D1, block2 = D1..D1+C, then BLKSWAP
**********************************************************************
BLKSWAP+
	?C=0	A
	RTNYES
	AD1EX
	B=A	A		B[A] = ->block2
	R0=A
	RSTK=C
	C=C+A	A
	R1=C			R1[A] = ->block2tail
	AD0EX			A[A] = ->block1
	C=R0
	C=C-A	A
	C=-C	A
	D0=C			D0 = -nibbles1
	C=RSTK			C[A] = nibbles2
	GOSBVL	=PTRADJUST2
	D0=A
	A=B	A
	D1=A
	C=D	A
**********************************************************************
* Swap contiguous blocks in place: D0 = ->block1, D1 = ->block2 (higher), C[A] = nibbles2.
* The smaller block goes through the buffer when it fits, else equal-size swaps (ORD).
**********************************************************************
BLKSWAP	B=C	A		B[A] = nibbles2
bsLoop	?B=0	A
	RTNYES
	AD0EX
	D0=A
	CD1EX
	D1=C
	C=C-A	A		C[A] = nibbles1
	?C=0	A
	RTNYES
	?C>=B	A
	GOYES	bsUp
	A=R2
	?C<A	A
	GOYES	bsBuf1		nibbles1 fits the buffer
	B=B-C	A
	GOSUB	BLKswap
	GONC	bsLoop		`= GOTO` carry clear by BLKswap
bsUp	A=R2
	?B<A	A
	GOYES	bsBuf2		nibbles2 fits the buffer
	C=B	A
	GOSUB	BLKswap
	CD1EX			D1 back
	C=C-B	A		`no wrap` (D1 + B = block2's end, in RAM)
	CD1EX
	GONC	bsLoop		`= GOTO` carry clear by C=C-B
* block1 to the buffer, block2 down, block1 behind it
bsBuf1	R0=C			R0[A] = nibbles1
	CD0EX
	R1=C			R1[A] = ->block1
	D0=C
	GOSUB	bsAdr1
	GOSUB	bsMvR		D0 = ->block2
	A=R1
	D1=A
	GOSUB	bsMvB		D1 = ->block2tail'
	GOSUB	bsAdr0
bsMvR	C=R0			move nibbles1
	GOVLNG	=MOVEDOWN
* block2 to the buffer, block1 up, block2 in front of it
bsBuf2	R0=C			R0[A] = nibbles1
	CD1EX
	R1=C			R1[A] = ->block2
	D0=C
	GOSUB	bsAdr1
	GOSUB	bsMvB		D0 = ->block2tail
	C=R1
	CD0EX			D0 = ->block2
	D1=C			D1 = ->block1tail'
	C=R0
	GOSBVL	=MOVEUP		D0 = ->block1
	CD0EX
	D1=C			D1 = ->block1
	GOSUB	bsAdr0		D0 = ->buffer
bsMvB	C=B	A		move nibbles2
	GOVLNG	=MOVEDOWN
**********************************************************************
* Name:   bsAdr0
* Exit:   D0 = C[A] = ->buffer (bsAdr1: D1)
* Uses:   C[A] D0 CRY
**********************************************************************
bsAdr0	D0=(5)	=RSKTOP
	C=DAT0	A
	C=C+CON	A,16
	D0=C
	RTN
* the same for D1
bsAdr1	D1=(5)	=RSKTOP
	C=DAT1	A
	C=C+CON	A,16
	D1=C
	RTN
**********************************************************************
* Name:   BLKswap
* Entry:  D0 = ->blk1, D1 = ->blk2, C[A] = n (nibbles)
* Exit:   D0 = D0 + n, D1 = D1 + n (behind the blocks)
*         CC, P = 0
* Uses:   A C D[A] D0 D1 P CRY
**********************************************************************
BLKswap	C=C-1	A
	GOC	bwDone
	P=C	0
	CSR	A		words
	D=C	A
	D=D-1	A
	GOC	bwLast
bwLoop	A=DAT0	W
	C=DAT1	W
	DAT0=C	W
	DAT1=A	W
	D0=D0+	16
	D1=D1+	16
	D=D-1	B
	GONC	bwLoop
	D=D-1	XS
	GONC	bwLoop
	D=D+1	X
	D=D-1	A
	GONC	bwLoop
bwLast	A=DAT0	WP
	C=DAT1	WP
	DAT0=C	WP
	DAT1=A	WP
	CD0EX
	C+P+1
	D0=C
	CD1EX
	C+P+1
	D1=C
bwDone	P=	0
	RTNCC
  ENDCODE
;
