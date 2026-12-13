* nltim - time an object (niblink, PC side). ( ob --> ? #c1 #l1 hxs1 #c2 #l2 hxs2 )
* Sent with p, run with E as the body :: nltim SIX {}N nlsize ; (the PC fetches the list and
* does all the arithmetic). SX (hpobj -m sx): TIM's SX branch (C=C+1 run, counters x 3).
* HACK's TIM (prog_hp48/hack94/tim.s, Mika Heiskanen), its measurement unchanged: start in step
* with TIMER2 (two SHUTDN wakes), the end to about one instruction (the TIMER2 interrupt saves C
* in SAVE_C[A] while an LC(2) 1..50 run counts), the system clock repaired after (PutNEXTIRQ).
* Run 1 times ob, run 2 times NOP (the overhead). Per run: hxs = ticks (13 nibbles), #c = 2 x the
* LC(2) count, #l = 2 x the wait loops before the tick changed. The PC: t = ticks -
* 0.01 (c + 7 l) per run, time = t1 - t2 + 0.31 ticks (8192 per s). Changes from TIM: the results
* stay raw (no HXS>%, units, tag), EVAL instead of COLA_EVAL (the body goes on after it).
* The hour added to NEXTIRQ is TIMER2's countdown (TIMER2 = 1 hour: no timer interrupt while it
* runs), so the clock stays right, after an error in ob too.
ASSEMBLE
	IFNZ	fSX
	INCLUDE	gentries.sx.a
	ELSE
	INCLUDE	gentries.a
	ENDIF
RPL
::
  '
  ::
     SysTime ONE{}N >R		( the time variable on the return stack )
     CODE
TIMEPART1	GOSBVL	=SAVPTR
		GOSBVL	=DisableIntr
-		GOSBVL	=BITMAP		wait until no key is down
		GOSBVL	=Debounce
		?A#0	W
		GOYES	-
		GOSBVL	=adjkey
		GOSBVL	=GetTimChk	timing set up, a short delay to settle
		B=A	W
		C=0	W
		LCHEX	1C20000		1 hour
		B=B+C	W		B[W] = time + 1 hour
		D=C	W		D[W] = 1 hour
		A=0	W
		C=0	W
		D1=(2)	=TIMER2		wait for a tick boundary (no boundary
		A=DAT1	B		  effects later on)
-		C=DAT1	B
		?C=A	P
		GOYES	-
		LC(2)	128
		A=DAT1	8
		DAT1=C	8
		D1=(2)	=TIMERCTRL.1
		LC(2)	#50		TIMER1CTRL 0, TIMER2CTRL [SRQ WKE INT TRUN] = 0101
		DAT1=C	B
		LCHEX	00000286
		B=B+C	W		B[W] = time + 1 hour + 646 ticks
* SHUTDN with the display on: TIMER2 -2; off: -514 (512+2): 516 ticks for the clock
		P=	7		sign-extend TIMER2
		C=A	P
		C=C+C	P
		GONC	+
		A=-A	W
		A=-A	WP
+		P=	0
		B=B-A	W
		A=B	W
		GOSBVL	=PutNEXTIRQ
		GOSUB	D0->Time	the start time
		C=B	W
		C=C-D	W
		DAT0=C	13
		SHUTDN			settle
		D1=(5)	=TIMER2		the second settle is short
		C=0	W
		LC(1)	2
		DAT1=C	8
		D1=(2)	=TIMERCTRL.1
		LC(2)	#50
		DAT1=C	B
		D0=(5)	=BITOFFSET	a very fast display off/on: more stable,
		C=DAT0	1		  less annoying than 128 ticks with the
		CBIT=0	3		  display off (TIM: the best place found)
		DAT0=C	1
		CBIT=1	3
		DAT0=C	1
		SHUTDN			settle
		D1=(2)	=TIMER2		timers back
		C=D	W
		DAT1=C	8
		D1=(2)	=TIMERCTRL.1
		LC(2)	#70		TIMER2CTRL [SRQ WKE INT TRUN] = 0111
		DAT1=C	B
		GOSBVL	=AllowIntr
		GOSBVL	=GETPTR		run level 1
		A=DAT1	A
		D1=D1+	5
		D=D+1	A
		PC=(A)
* D0->Time: D0 = the time HXS's body (the stream on top of the return stack)
D0->Time	D0=(5)	=aRSKTOP
		A=DAT0	A
		D0=A
		A=DAT0	A
		D0=A
		D0=D0-	5
		A=DAT0	A
		D0=A
		D0=D0+	10
		RTN
     ENDCODE
     CODE
TIMEPART2	GOSBVL	=SAVPTR
		A=0	W
		C=0	W
		B=0	A
		D1=(5)	=TIMER2
		D0=(5)	=ACCESSTIME	(NEXTIRQ) wait until the tick changes
		A=DAT0	13		  (no irregular C increments)
		C=DAT1	8
		D=C	W
-		B=B+1	A
		C=DAT1	A
		P=	0
	IFNZ	fSX
		?D=C	P		SX: TIM's sxfinish, unchanged
		GOYES	-
		D0=(5)	=SAVE_C[A]	the interrupt saves C when TIMER2
		C=0	W		  goes negative
		DAT1=C	8
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B
		C=C+1	X
		C=C+1	B		50
		C=DAT0	A		the counters x 3 (SX)
		RSTK=C
		C=B	A
		C=C+C	A
		C=C+B	A
		R1=C	A
		C=RSTK
		B=C	A
		C=C+C	A
		C=C+B	A
		R0=C	A
	ELSE
		?D=C	X
		GOYES	-
		D0=(5)	=SAVE_C[A]	the interrupt saves C when TIMER2
		C=0	W		  goes negative
		DAT1=C	8
		LC(2)	1
		LC(2)	2
		LC(2)	3
		LC(2)	4
		LC(2)	5
		LC(2)	6
		LC(2)	7
		LC(2)	8
		LC(2)	9
		LC(2)	10
		LC(2)	11
		LC(2)	12
		LC(2)	13
		LC(2)	14
		LC(2)	15
		LC(2)	16
		LC(2)	17
		LC(2)	18
		LC(2)	19
		LC(2)	20
		LC(2)	21
		LC(2)	22
		LC(2)	23
		LC(2)	24
		LC(2)	25
		LC(2)	26
		LC(2)	27
		LC(2)	28
		LC(2)	29
		LC(2)	30
		LC(2)	31
		LC(2)	32
		LC(2)	33
		LC(2)	34
		LC(2)	35
		LC(2)	36
		LC(2)	37
		LC(2)	38
		LC(2)	39
		LC(2)	40
		LC(2)	41
		LC(2)	42
		LC(2)	43
		LC(2)	44
		LC(2)	45
		LC(2)	46
		LC(2)	47
		LC(2)	48
		LC(2)	49
		LC(2)	50
		C=DAT0	A		the counters x 2 (GX)
		C=C+C	A
		R0=C.F	A
		C=B	A
		C=C+C	A
		R1=C.F	A
	ENDIF
		GOSBVL	=DisableIntr
		C=D	W
		GOSBVL	=GetTimeEnd	the end time
		GOSUB	D0->Time	the running time
		A=DAT0	13
		C=C-A	W
		DAT0=C	13
		C=D	W		the clock repaired
		R3=C	W
		GOSBVL	=GetTimChk
		C=R3	W
		C=C-1	W
		A=A-C	W
		GOSBVL	=PutNEXTIRQ
		GOSBVL	=AllowIntr
		GOVLNG	=Push2#Loop
     ENDCODE
     RDUP 'RRDROP TOTEMPOB	( ? #c1 #l1 hxs1: a copy, run 2 reuses the HXS )
     ' NOP
     CODE
		GOTO	TIMEPART1
     ENDCODE
     CODE
		GOTO	TIMEPART2
     ENDCODE
     'RRDROP			( ? #c1 #l1 hxs1 #c2 #l2 hxs2 )
  ;
  GARBAGE			( no GC during the runs )
  CHR_X TOTEMPOB		( the timer to an even address )
  CODE
	A=DAT1	A
	?ABIT=1	0
	GOYES	+
+	GOVLNG	=PushT/FLoop
  ENDCODE
  IT TOTEMPOB DROP TOTEMPOB
  EVAL
;
