/* nl_port.h: the serial line and the clock, the only OS-specific part of libniblink. One file per
 * OS implements it: nl_port_posix.c (macOS, Linux). A port lives in nl_t (fd, vname); errors
 * go to hp->msg and return NL_EIO.
 *
 * Windows (to do, as the original Emu48 does it: E48SP68 SERIAL.C, EMU48.C SetCommList):
 *   open   CreateFile("\\\\.\\COMn", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
 *          FILE_FLAG_OVERLAPPED, NULL); DCB: fBinary, 8N1, BaudRate, no flow control
 *          (SetCommState); SetCommTimeouts; PurgeComm. fd then indexes a HANDLE table.
 *   read   overlapped ReadFile + WaitForSingleObject(ms) (or SetCommMask(EV_RXCHAR) +
 *          WaitCommEvent); write: overlapped WriteFile, drain = FlushFileBuffers.
 *   list   the values of HKLM\Hardware\DeviceMap\SerialComm (each one tried with CreateFile).
 *   cable  Windows makes no virtual COM port without a driver: the virtual serial cable is a
 *          com0com null-modem pair (COMx <-> COMy) the user installs; NL_VPORT picks its end.
 *   clock  QueryPerformanceCounter, Sleep. */
#ifndef NL_PORT_H
#define NL_PORT_H
#include <stddef.h>
#include <stdint.h>
#include "niblink.h"

int nlp_open(nl_t *hp, const char *dev);    /* raw 8N1 at 9600; NL_VPORT: the virtual serial cable */
void nlp_close(nl_t *hp);
void nlp_speed(nl_t *hp, int baud);         /* the PC side's rate (a virtual port: its pacing rate) */
int nlp_write(nl_t *hp, const uint8_t *b, size_t n);   /* all of it, then drained: NL_OK, NL_EIO, NL_ECANCEL */
void nlp_drain(nl_t *hp);                   /* until everything written has left */
int nlp_read(nl_t *hp, uint8_t *b, size_t n, int ms);  /* bytes read (up to n), 0 timeout, -1 error */
void nlp_flush_in(nl_t *hp);                /* drop what was received and not read */
void nlp_flush_out(nl_t *hp);               /* the virtual cable: drop what the other end has not read */
double nlp_now(void);                       /* seconds, monotonic */
void nlp_nap(double s);
#endif
