* NIBLINK: the NibLink server library. Port 2: relocatable,
* the core never GCs; GC and EVAL happen only in the RPL loop below.

xROMID 6BB


**********************************************************************
* Name:		NLSRV
* Interface:	( --> )
* Description:
* Runs the server until Q from the PC or ON held; X ends it and EVALs level 1:
* the PC's update program (purge, install, ROMPTR 6BB 0) runs with nothing
* pointing into this library any more (port 0 runs in place). The core returns
* for the commands that need RPL: 2 = EVAL level 1 (user EVAL, so a
* missing argument is an error, not a crash), 3 = GC for p. Its mode
* argument tells it what to reply: 1 = p again, 2 = E done, n+3 = E
* failed with error n.
* The screen is frozen while it runs: drawn once at the start, then only
* when an E object calls NlDraw (the PC appends ROMPTR 6BB 2 to user
* actions that change the stack); helpers leave it alone.
**********************************************************************
ASSEMBLE
	CON(1)	8
RPL
xNAME NLSRV
:: ClrDA1IsStat ROMPTR 6BB 2 SIX 1LAMBIND ZERO	( NlDraw; the rate lives in a local )
   BEGIN
     1GETSWAP
     CODE
	INCLUDE	nlcore.a
     ENDCODE
     SWAP 1PUTLAM
     DUP ONE#>
   WHILE
     THREE #=casedrop :: GARBAGE ONE ;		( reason 3 = p needs a GC: collect, call again with mode 1 )
     DROP
     ERRSET
     :: EVAL TWO ;			( reason 2 = E, mode 2 = done; not xEVAL: no CK, LAST ARG kept; the PC sends programs )
     ERRTRAP
     :: ERROR@ #3+ ;			( failed: mode n+3, n = the error number )
   REPEAT
   ABND ClrDAsOK
   #1=case EVAL			( reason 1 = X: the PC's update program, which restarts NLSRV )
;

* Config: attach to HOME at warmstart
NULLNAME NlCfg
:: # 6BB TOSRRP ;

* The server screen: title and the stack (ROMPTR 6BB 2 for the PC)
NULLNAME NlDraw
:: CLEARLCD "NibLink (ON = Cancel)" DISPROW1 SetDA2aBad
#IF f49
   ?DispStack		( HP49G: no DispStack entry; draws it, no key waits )
#ELSE
   DispStack
#ENDIF
;
