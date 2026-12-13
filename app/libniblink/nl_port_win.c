/* nl_port_win.c: nl_port.h for Windows (the Win32 serial API). A port is a HANDLE in a small table;
 * nl_t's fd is its index. Raw 8N1, no flow control, DTR and RTS off; reads wait with COMMTIMEOUTS
 * (return at the first byte or after ms), writes go in short chunks so Cancel is seen.
 * No virtual cable: Windows has no pseudo-terminals. To reach Emu48, a virtual null-modem pair
 * (e.g. com0com: COMx <-> COMy) is installed once; Emu48 takes one end, NibLink opens the other. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "nl_port.h"

#define NH 8
static HANDLE hs[NH];
static DWORD tmo[NH];                   /* the read timeout set on each (ms + 1; 0 = none yet) */

static HANDLE H(const nl_t *hp)
{
    return hp->fd >= 0 && hp->fd < NH ? hs[hp->fd] : INVALID_HANDLE_VALUE;
}

static int sysfail(nl_t *hp, const char *what)
{
    char e[200];
    DWORD c = GetLastError();
    if (!FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, c, 0, e, sizeof e, NULL))
        snprintf(e, sizeof e, "error %lu", (unsigned long)c);
    e[strcspn(e, "\r\n")] = 0;
    snprintf(hp->msg, NL_MSGLEN, "%s: %s", what, e);
    return NL_EIO;
}

const char *nl_vport_name(void)
{
    return "";
}

int nl_vport_make(char *msg)
{
    if (msg)
        snprintf(msg, NL_MSGLEN, "no virtual cable on Windows: connect Emu48 through a virtual "
                 "null-modem pair (e.g. com0com) and pick its other COM port");
    return NL_EIO;
}

void nl_vport_pace(int on)
{
    (void)on;
}

int nlp_open(nl_t *hp, const char *dev)
{
    char path[NL_DEVLEN + 8];
    int k;
    hp->fd = -1;
    hp->vname[0] = 0;
    if (!strcmp(dev, NL_VPORT))
        return nl_vport_make(hp->msg);
    for (k = 0; k < NH && hs[k]; k++)
        ;
    if (k == NH) {
        snprintf(hp->msg, NL_MSGLEN, "too many open ports");
        return NL_EIO;
    }
    /* \\.\ in front: needed from COM10 on, accepted for all */
    snprintf(path, sizeof path, "%s%s", strncmp(dev, "\\\\.\\", 4) ? "\\\\.\\" : "", dev);
    HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0 /* exclusive */, NULL, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_ACCESS_DENIED) {
            snprintf(hp->msg, NL_MSGLEN, "device in use: %s (another NibLink?)", dev);
            return NL_EIO;
        }
        return sysfail(hp, dev);
    }
    DCB d;
    memset(&d, 0, sizeof d);
    d.DCBlength = sizeof d;
    if (!GetCommState(h, &d)) {
        sysfail(hp, dev);
        CloseHandle(h);
        return NL_EIO;
    }
    d.BaudRate = 9600;
    d.fBinary = TRUE;
    d.fParity = FALSE;
    d.fOutxCtsFlow = d.fOutxDsrFlow = FALSE;
    d.fDtrControl = DTR_CONTROL_DISABLE;
    d.fDsrSensitivity = FALSE;
    d.fOutX = d.fInX = FALSE;
    d.fErrorChar = d.fNull = FALSE;
    d.fRtsControl = RTS_CONTROL_DISABLE;
    d.fAbortOnError = FALSE;
    d.ByteSize = 8;
    d.Parity = NOPARITY;
    d.StopBits = ONESTOPBIT;
    if (!SetCommState(h, &d)) {
        sysfail(hp, "SetCommState");
        CloseHandle(h);
        return NL_EIO;
    }
    SetupComm(h, 65536, 65536);
    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR | PURGE_RXABORT | PURGE_TXABORT);
    hs[k] = h;
    tmo[k] = 0;
    hp->fd = k;
    return NL_OK;
}

void nlp_close(nl_t *hp)
{
    HANDLE h = H(hp);
    if (h != INVALID_HANDLE_VALUE && h) {
        CloseHandle(h);
        hs[hp->fd] = NULL;
    }
    hp->fd = -1;
    hp->vname[0] = 0;
}

void nlp_speed(nl_t *hp, int baud)
{
    HANDLE h = H(hp);
    DCB d;
    memset(&d, 0, sizeof d);
    d.DCBlength = sizeof d;
    if (baud > 0 && h != INVALID_HANDLE_VALUE && h && GetCommState(h, &d)) {
        d.BaudRate = (DWORD)baud;       /* 15360: the usual USB adapters take any rate */
        SetCommState(h, &d);
    }
}

/* the timeouts of one handle: reads return at the first byte or after ms; writes give up after
   250 ms so a long write can be canceled */
static void timeouts(int k, int ms)
{
    if (tmo[k] == (DWORD)ms + 1)
        return;
    COMMTIMEOUTS t = { MAXDWORD, MAXDWORD, (DWORD)(ms > 0 ? ms : 1), 0, 250 };
    if (SetCommTimeouts(hs[k], &t))
        tmo[k] = (DWORD)ms + 1;
}

int nlp_write(nl_t *hp, const uint8_t *b, size_t n)
{
    HANDLE h = H(hp);
    if (h == INVALID_HANDLE_VALUE || !h)
        return NL_EIO;
    timeouts(hp->fd, tmo[hp->fd] ? (int)tmo[hp->fd] - 1 : 1);
    while (n) {
        DWORD m = n > 64 ? 64 : (DWORD)n, k = 0;   /* 64 bytes: 42 ms at 15360 */
        if (hp->cancel)
            return NL_ECANCEL;
        if (!WriteFile(h, b, m, &k, NULL))
            return sysfail(hp, "write");
        b += k;
        n -= k;
    }
    nlp_drain(hp);
    return NL_OK;
}

void nlp_drain(nl_t *hp)
{
    HANDLE h = H(hp);
    if (h != INVALID_HANDLE_VALUE && h)
        FlushFileBuffers(h);            /* returns when everything written has left */
}

int nlp_read(nl_t *hp, uint8_t *b, size_t n, int ms)
{
    HANDLE h = H(hp);
    DWORD k = 0;
    if (h == INVALID_HANDLE_VALUE || !h)
        return -1;
    timeouts(hp->fd, ms);
    if (!ReadFile(h, b, (DWORD)(n > 65536 ? 65536 : n), &k, NULL)) {
        DWORD e;
        COMSTAT s;
        if (ClearCommError(h, &e, &s))  /* a line error (framing, overrun): cleared, try again */
            return 0;
        return -1;
    }
    return (int)k;
}

void nlp_flush_in(nl_t *hp)
{
    HANDLE h = H(hp);
    if (h != INVALID_HANDLE_VALUE && h)
        PurgeComm(h, PURGE_RXCLEAR);
}

void nlp_flush_out(nl_t *hp)
{
    (void)hp;                           /* only the virtual cable has one (none on Windows) */
}

double nlp_now(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}

/* a high-resolution waitable timer (Windows 10 1803 on): Sleep would round up to ~15 ms */
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
void nlp_nap(double s)
{
    static HANDLE t;
    static int tried;
    if (s <= 0)
        return;
    if (!tried) {
        tried = 1;
        t = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    }
    LARGE_INTEGER due;
    due.QuadPart = -(LONGLONG)(s * 1e7);  /* relative, in 100 ns */
    if (t && SetWaitableTimer(t, &due, 0, NULL, NULL, FALSE))
        WaitForSingleObject(t, INFINITE);
    else
        Sleep((DWORD)(s * 1000 + 0.5));
}

/* the COM ports Windows knows now (HKLM\HARDWARE\DEVICEMAP\SERIALCOMM: one value per port, its data
   the name, e.g. COM3) */
int nl_port_list(char (*out)[NL_DEVLEN], int max)
{
    HKEY k;
    int n = 0;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DEVICEMAP\\SERIALCOMM", 0, KEY_READ, &k) != ERROR_SUCCESS)
        return 0;
    for (DWORD i = 0; n < max; i++) {
        char name[256];
        BYTE data[NL_DEVLEN];
        DWORD nl = sizeof name, dl = sizeof data - 1, type;
        LONG r = RegEnumValueA(k, i, name, &nl, NULL, &type, data, &dl);
        if (r == ERROR_NO_MORE_ITEMS)
            break;
        if (r != ERROR_SUCCESS || type != REG_SZ)
            continue;
        data[dl] = 0;
        snprintf(out[n++], NL_DEVLEN, "%s", (char *)data);
    }
    RegCloseKey(k);
    return n;
}
