* nldbgs - start a remote debug session (niblink, PC side). ( ob --> ? )
* Sent with p, run with E. Stores the engine (nldbg.a, its rate marker
* patched by the PC) as :0:nlDBG (a backup object in port 0), EVALs it from
* there (RCL gives the object in place: port 0 is never moved by a GC, nor
* by a directory that grows, as HOME's hidden directory was), purges it when
* the debuggee comes back to RPL (G or A). Level 1 stays for the debuggee
* (the PC pops it). XEQX*: the tagged-name branch of STO/RCL/PURGE without
* their CK (LAST ARG and the user's error context untouched).
* An error the debuggee raises at full speed (Go, or a Next/Over/Out/Cont of
* a live session) is trapped here: nlDBG purged, the error passed on (NLSRV
* reports it; the PC ends the session). No stale engine stays in port 0.
* One purge for both ways out: FALSE after a normal return, TRUE after an
* error (ERRTRAP skips TRUE when none came).
* The ROM's port 0 lookup in XEQXPURGE tests ST bit 3 without clearing it
* (HP49G: x^ on ZINTs leaves it set; GX: an Abort right after an error step:
* Port Not Available, NLSRV's rate lost): the lookup then returns a wrong
* address, nothing is purged and 5 nibbles below port 0 are removed. CLRST.
::
  ' CODE
	INCLUDE	nldbg.a
    ENDCODE
#IF f49
  TAG 0 ID nlDBG DUPUNROT FLASHPTR XEQXSTO XEQXRCL
#ELSE
  TAG 0 ID nlDBG DUPUNROT XEQXSTO XEQXRCL
#ENDIF
  ERRSET
  :: EVAL FALSE ;
  ERRTRAP
  TRUE
  CODE
	CLRST			`read after: ST3` (the HP49 XEQXPURGE below; user code may have set it)
	A=DAT0	A
	D0=D0+	5
	PC=(A)
  ENDCODE
#IF f49
  TAG 0 ID nlDBG FLASHPTR XEQXPURGE
#ELSE
  TAG 0 ID nlDBG XEQXPURGE
#ENDIF
  IT ERRJMP
;
