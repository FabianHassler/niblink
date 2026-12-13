# NibLink

NibLink connects an HP48GX, HP48SX or HP49G to a PC (macOS, Linux, Windows) over a serial cable,
or to Emu48. It moves objects, libraries and whole backups between the PC and the HP, and it
debugs machine code and RPL on the HP from the PC.

![NibLink's main window: the PC folder on the left, the HP on the right](docs/img/main.png)

## What it does

- **Transfers** in both directions, compressed where the model allows it: variables, directories,
  port objects, libraries, the stack, text files (`%%HP:` headers).
- **Small HP side**: NIBLINK, a library the PC installs and updates by itself. It runs from any
  port, including the HP48GX's covered ports.
- **Incremental backups**: a second backup sends only what changed. Restores go item by item,
  from the backup folder or from a single `.zip`.
- **Remote debugger** for machine code and RPL: stepping (Into, Next, Out), breakpoints and Run,
  hooks and Go at full speed on the HP, views of memory and the stacks, ROM entry names.
- **All three models**: HP48GX, HP48SX and HP49G, from one source. Every HP48 ROM revision
  works; on the HP49G NIBLINK uses only the ROM's stable entries, which hold from ROM 1.19 on
  (tested with 2.10).
- **Also**: the stack in a window of its own, previews of objects (also graphics), reordering
  and renaming on the HP, screen capture, setting the HP's clock.

![The RPL debugger](docs/img/dbg-rpl.png)

## Numbers

| | |
|---|---|
| NIBLINK library, HP48GX | 2175 bytes |
| NIBLINK library, HP48GX light (no compression) | 1278 bytes |
| NIBLINK library, HP48SX | 1218 bytes |
| NIBLINK library, HP49G | 2216 bytes |
| Debugger engine nlDBG | 2660 nibbles, in port 0 only during a debugging session |
| Line speed | 9600 or 15360 baud |

### Speed
The HP48's own transfers (its Kermit server) run at 9600 baud at most.
NibLink runs the line at 15360 baud, the top rate of the HP's serial port, and compresses what
compresses. An 8 KB string, the whole command, on an HP48GX in Emu48 at authentic speed (the
virtual cable paced like a real one):

| | 9600 baud | 15360 baud |
|---|---|---|
| English text, PC to HP | 5.4 s | 3.3 s |
| English text, HP to PC | 7.0 s | 4.7 s |
| random bytes, PC to HP | 9.2 s | 5.8 s |
| random bytes, HP to PC | 11.4 s | 8.5 s |
| (8 KB on the bare line) | 8.3 s | 5.2 s |

On an HP49G against its own XModem server, at 15360 baud for both (8 KB, the same conditions):

| | NibLink | XModem |
|---|---|---|
| text, PC to HP | 1.6 s | 6.8 s |
| text, HP to PC | 2.5 s | 7.5 s |
| random bytes, PC to HP | 5.8 s | 7.8 s |
| random bytes, HP to PC | 8.3 s | 7.4 s |

Random bytes do not compress; from the HP they are a little slower than XModem, because the HP
spends the time on trying to compress them.

### Backups
A backup reads only what is new or changed: it compares the HP's own CRC of every object with the
last backup. An HP48GX with about 100 KB in HOME, at 15360 baud: the first backup took 108 s;
after one new variable, the next one took 1.6 s.

## Install

Download the package for your system from the
[release page](https://github.com/FabianHassler/niblink/releases/latest). There is no installer.

- **macOS** (11 or later, Apple silicon and Intel): unpack `NibLink-macos.zip` and move
  NibLink.app to Applications. The app is not notarized: open it the first time with right-click >
  Open, then Open in the dialog.
- **Windows** (64-bit): unpack `niblink-windows-x86_64.zip` anywhere and start `niblink-gui.exe`
  (`SDL3.dll` and `entries.txt` stay next to it). The program is not signed: if SmartScreen warns,
  choose More info > Run anyway.
- **Linux** (x86-64): unpack `niblink-linux-x86_64.tar.gz` and start `niblink/niblink-gui`. Your user
  needs access to the serial device: add it to the `dialout` group (on some systems `uucp`) and
  log in again.

`niblink` (`niblink.exe`) next to it is the command-line program. The HP side, the NIBLINK library,
needs no separate install: NibLink puts it on the HP. The release page has the libraries too
(`niblink.lib` HP48GX, `niblink.gxl.lib` HP48GX light, `niblink.sx.lib` HP48SX, `niblink.49.lib`
HP49G), for installing them by hand.

## Getting started

1. Connect the HP with a serial cable (a USB serial adapter works) and start NibLink.
2. On the HP, start its server: right-shift, then the right arrow (the Kermit server of an HP48,
   the XModem server of an HP49G). Click Connect. The first time, NibLink installs NIBLINK in a
   port you choose; it switches the HP from the server to NIBLINK by itself and keeps NIBLINK up
   to date.

With Emu48 on macOS or Linux, NibLink makes a virtual cable for it. On Windows, Emu48 is reached
through a virtual null-modem pair such as com0com.

The [manual](docs/manual.md) covers everything else; NibLink shows the same text as its help (F1).

## Platforms

- **macOS**: tested with the real HP48GX and with Emu48.
- **Linux**: builds and runs; the serial line tested on a pseudo-terminal, not yet with an HP.
- **Windows**: builds and starts (GitHub Actions); not yet tested with an HP or Emu48 on Windows.

## Building

The PC program (`app/`): a C99 compiler, make, SDL3 3.4 or later, pkg-config and Python 3.

```
cd app
make          # the command line program, build/niblink
make gui      # the window program, build/niblink-gui
make app      # macOS: build/NibLink.app
```

On Windows, MinGW-w64 builds it natively or as a cross compiler
(`make CC=x86_64-w64-mingw32-gcc SDL3_DIR=...`). The HP side's files are in the repository, so the
PC program needs no HP tools.

The HP side (`srv/`): the HP Development Tools 3.0.8 (sasm, rplcomp, makerom) on PATH, their
`SupRomEntr.a`, Python 3 and a POSIX shell.

```
cd srv
make SUPROMENTR=/path/to/SupRomEntr.a
```

It builds the four libraries and the code objects the PC sends; they come out byte for byte as the
ones in the repository. Appendix B of the manual has the details.

## Credits

HACK by Mika Heiskanen: NibLink's library install and purge code builds on HACK's store and purge
code. The RPL stepping follows the design of SDB, the System RPL debugger of Jazz by Mika
Heiskanen. Emu48 was used to test NibLink. SDL3 (zlib license) provides the window, graphics and
input; Nuklear by Micha Mettke (MIT or public domain) draws the user interface.

## License

MIT, (c) 2026 Fabian Hassler. See [LICENSE](LICENSE).
