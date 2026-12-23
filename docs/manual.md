<!--
NibLink manual: the source of the PDF (pandoc) and of the in-app help (app/gui/mkhelp.py writes help.c at build time).
Markers (HTML comments on their own, written here without the comment brackets):
  "help: NAME"   this section (to the next marker) becomes help section HS_NAME; F1 in that
                 pane opens it
  "manual"       manual only (install, build, numbers, how it works): not in the help
  "end"          ends a marked part
Help syntax kept: "## " subsection headings, "• " list items, [[Label|#SECTION]] links,
{mac:text} / {CFG} platform parts; one paragraph per line.
-->

# NibLink

<!-- manual -->
## About NibLink
NibLink is a program for the PC that moves objects, libraries and backups between the PC and an HP48GX, HP48SX or HP49G over a serial cable or Emu48's virtual cable, and debugs machine code and RPL on the HP from the PC. The HP side is NIBLINK, a small library that the PC installs itself; transfers are fast, compressed where the model allows it, and the library takes little memory. Backups are incremental, so a second backup sends only what changed. The remote debugger has breakpoints and Run (stepping at the PC's pace) and hooks and Go (full speed on the HP). NibLink is for people who work with an HP48 or HP49G and a computer, from archiving to writing and debugging their own code. It is free software under the MIT license, (c) 2026 Fabian Hassler.

## What you need
• An HP48GX, HP48SX or HP49G. Every HP48 ROM revision works; on the HP49G ROM 1.19 or later (tested with 2.10).
• A serial cable (a USB serial adapter is fine) or Emu48 with a virtual cable.
• A PC with macOS, Linux or Windows.

## Numbers
| | Value |
|---|---|
| NIBLINK library, HP48GX | 2175 bytes |
| NIBLINK library, HP48GX light (no compression) | 1278 bytes |
| NIBLINK library, HP48SX | 1218 bytes |
| NIBLINK library, HP49G | 2216 bytes |
| Where NIBLINK can run | any port, including a covered port (HP48GX ports 2 to 33) |
| Debugger engine nlDBG | 2660 nibbles (1330 bytes; HP49G 2674), in port 0 only during a debugging session |

The library sizes do not include the 8-byte header of a transferred library file.

### Speed
The HP48's own transfers (its Kermit server) run at 9600 baud at most. NibLink runs the line at 15360 baud, the top rate of the HP's serial port, and compresses what compresses. An 8 KB string, the whole command, on an HP48GX in Emu48 at authentic speed (the virtual cable paced like a real one):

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

Random bytes do not compress; from the HP they are a little slower than XModem, because the HP spends the time on trying to compress them.

### Backups
A backup reads only what is new or changed: it compares the HP's own CRC of every object with the last backup. An HP48GX with about 100 KB in HOME, at 15360 baud: the first backup took 108 s; after one new variable, the next one took 1.6 s.
<!-- end -->

## 1. Getting started
<!-- help: START -->
### Install NibLink on the PC
<!-- manual -->
Download the NibLink package for your system from the release page and unpack it anywhere. On macOS, drag NibLink.app to Applications. There is no installer. Start NibLink.

NibLink keeps its settings in a folder of its own, {CFG}. Delete that folder to reset NibLink.

Nothing is installed on the HP yet. NibLink does that itself at the first connect (below).
<!-- end -->
### Connect the HP
NibLink talks to an HP48GX, HP48SX or HP49G that runs the NIBLINK library in server mode ([[Models|#MODELS]]).
Connect the HP to the PC with a serial cable (a USB adapter works). Its device is a /dev/cu.* entry on macOS, /dev/ttyUSB* or /dev/ttyACM* on Linux, and a COM port on Windows. With Emu48 on macOS or Linux, choose Virtual cable (Emu48) as the device, click Copy, set that path as Emu48's wire and turn on its Authentic Calculator Speed. Windows has no virtual cable: install a virtual null-modem pair (for example com0com), give Emu48 one of its COM ports and choose the other one in NibLink.
The field at the top of the HP pane shows the connection. Click it to set up the link:
• Device: a single USB adapter is chosen by itself; Custom takes a path you type. You can't change it while connected.
• Speed: 9600 or 15360. 15360 is faster. A sleeping HP listens at 9600; after waking it, NibLink sets your speed again.
• Sleep and Quit server (see below).
Then click Connect.
### The first connect
• On the HP, start its server: right-shift, then the right arrow. This is the Kermit server on an HP48, the XModem server on an HP49G (its Kermit server, `SERVER`, works too). An HP49G in ALG mode only puts `XSERV(` on the command line: press ENTER as well.
• On the PC, click Connect.
![An HP48GX at its Kermit server](img/calc-kermit.png) ![An HP49G in ALG mode: XSERV( waits for ENTER](img/calc49-alg-xserv.png)
If you click Connect while no server is running, NibLink shows these keys and keeps trying for 3 minutes.
![The prompt asking for right-shift and the right arrow](img/kprompt.png)
NibLink then switches the HP from the server to NIBLINK by itself. If NIBLINK is on the HP, it starts. If it is missing, NibLink shows a dialog with the HP's ports and how many bytes are free in each. Ports that are too small can't be chosen. NibLink suggests the port you used last, else the highest port with room. Choose one and click Install.
On an HP48GX, the dialog also has Light. It installs NIBLINK without compression, which is smaller ([[Models|#MODELS]]). Cancel ends the server on the HP.
![The install dialog with the port list and the Light checkbox](img/install.png)
Later connects keep NIBLINK up to date: if the HP has another version than NibLink, NibLink replaces it by itself, keeping the kind (full or light) the HP has.
Instead of the server, you can run `NLSRV` (from the NIBLINK library) on the HP yourself. It shows "NibLink (ON = Cancel)". Click Connect as usual.
### State, sleep, quit
The dot next to the field shows the state of the connection:
• Green: the HP is awake.
• Orange: the HP is asleep. Click the field to wake it up. Any command wakes it too, which takes up to 8 s.
• Red: the connection was lost. Click Reconnect.
• Gray: no serial device found.
The HP sleeps by itself after 5 minutes without a command, to save its batteries.
In the link field, Sleep puts the HP to sleep at once. Quit server ends `NLSRV` on the HP and returns it to its stack. Holding ON on the HP ends it too.
Disconnect closes the serial device; the HP stays in server mode.
HP > Set the HP's clock sets the HP's clock to the PC's date and time, written in the HP's date format (flag -42).
<!-- end -->

## 2. Moving things
<!-- help: PC -->
### The PC pane
The left pane shows the files on the PC. It works without an HP; only sending needs a connection.
![The main window: the PC pane on the left, the HP pane on the right](img/main.png)
#### Folders
To change the folder, use any of these:
• Double click a folder, or click Back (the folder before) or Up (the parent).
• Click a folder in the path row.
• Use the switch at the left of the path row: Home, Desktop, Documents, Downloads, Backup folder, Computer, the last 5 folders, Choose folder ...
• Click right of the path to type one, then press Enter. [[File > Go to folder ...|GOTO]] does the same.
#### Columns and filter
The columns are Name, HP type, HP size and Modified. HP type and HP size are filled for HP binary files (HPHP48-... and HPHP49-...): the type of the object and its size on the HP. Any other file shows its size in bytes.
Click a column's title to sort by it; click again to sort the other way. Size and Modified start with the biggest or newest. Folders always stay on top. NibLink remembers the order.
The Filter ({k:FILTER}) shows only the names that contain the text, in this folder. Upper and lower case don't matter. The x button clears it.
Names that start with a dot are hidden; [[Settings > Files|#SETTINGS]] shows them.
#### Sending files
To send files to the HP, select them first, then use any of these:
• Double click a file: it goes into the open HP directory as a variable, or into the open port.
• Upload >> or [[File > Upload|UPLOAD]]: onto the HP stack, or into the port when a port is open.
• Drag the files onto the HP pane's list: into the open directory (or port). Onto the stack window, or onto the rest of the HP pane: the same as Upload >>.
• Drop files from the file manager onto the window: onto the stack.
• Right click: Upload to the stack ({k:UPSTACK}), Upload into this directory (or Upload into port N), or Upload to ... for any directory or port (see [[Move and copy|#HPDIR]]).
What arrives depends on the file:
• An HP binary file goes as it is.
• A text file that starts with `%%HP:` is compiled on the HP (see [[Text files|#TEXT]]).
• Any other file goes in as a string. NibLink asks first (As string or Cancel); [[Settings > Files|#SETTINGS]] can answer that for you. Several files at once onto the stack: the ones without an HP header are skipped.
A file uploaded into a directory is named after the file without its extension, as a letter followed by letters and digits (up to 30). Any other name is refused. An existing variable of that name is replaced.
The right-click menu also has Open (a folder), Preview, Restore to the HP ... (a `.zip` or `.bak`, see [[Backup and restore|#BACKUP]]) and Move to Trash, which asks a second time.
#### Preview
Press Space on a PC file to see its [[preview|#PREVIEW]]. An HP binary file needs no HP for that. Any other file shows as a string.
<!-- help: HPDIR -->
### The HP pane
The right pane shows the HP's directories and ports. Above the list: the connection (see [[Getting started|#START]]), Refresh and << Download.
#### Directories
The path row shows where you are: HOME, then each directory: HOME › A › B. Click a part of it to go there. A long path is shortened to its last parts; the whole path is the tooltip of the dots.
The switch at the left of the path row opens HOME or a port ([[Ports and libraries|#HPDIR]]).
The list has the name, the type and the size. A directory ends in /. Double click a directory to open it, and double click .. to go up. Double click on any other variable downloads it to the PC; it never evaluates it.
After a Cancel, "not current: Refresh" shows in the path row; Refresh reads the HP again.
#### Variables
The right-click menu of a variable has: Open (a directory), Preview, Debug, Download to the PC, Download as text, Recall to the stack, Move to ..., Copy to ..., Rename ..., New directory ..., Purge, Reorder ..., Undo reorder, Up (UPDIR) and HOME. Entries that can't run now are gray. Purge asks with a second click ("Purge: sure?").
Recall to the stack puts a copy of the variable on the stack; the variable stays.
[[Edit > Rename ...|RENAME]] changes the name where the variable is. It makes no copy, so it works when memory is full. A name must be 1 to 127 characters, not a number, with no spaces, delimiters or operators.
[[HP > New directory ...|NEWDIR]] makes a directory. A name that already exists (hidden ones too) is refused with the HP's own error.
#### Move and copy
Move to ... and Copy to ... open a window with the targets: HOME and its directories (the triangle opens a directory), and the RAM ports with their free space. Select one and click Move or Copy, or double click it. Targets that can't take the objects are gray; the tooltip says why (for example "the variables are in this directory", "a directory can't go into itself", "no room in that port").
If the target has a name already, NibLink asks: Overwrite, Overwrite all, Skip, Skip all. Overwriting a directory purges it with everything in it.
The objects don't travel over the cable. The HP recalls them, stores them in the target and purges the source (for a move).
Upload to ... in the PC pane uses the same window.
#### Reorder
Reorder changes the order of the variables. It shows them newest first, as VARS does:
• [[Select|#SELECT]] variables, then use Top, Up, Down or Bottom to move them. Keys: Up/Down select, Alt+Up/Down move.
• Sort A-Z sorts them by name.
• Click Apply to send the new order to the HP.
The HP moves the variables in place, which is fast. Hidden entries stay where they are.
You can also drag variables up or down in the list. A line shows where they go, and the HP reorders at once. [[Edit > Undo reorder|UNDO]] puts the order back.
#### Copying to the PC
To copy variables to the PC, select them and drag them to the PC pane, or click << Download ({k:DOWNLOAD}). Nothing selected: stack level 1. You get one HP binary file per variable, named after it + `.hp` ([[Settings > Files|#SETTINGS]] drops the .hp). A "/" or a leading dot in the name becomes _. If a file exists already, NibLink asks: Overwrite, Overwrite all, Skip, Skip all.
Other drags: variables onto the stack window recall them; a stack level onto the directory list stores it as a variable (NibLink asks for the name).
[[View > Hidden entries|HIDDEN]] also shows the entries VARS hides, in gray. HOME's hidden directory is the folder -/ (it opens as /-). It is a target for Move, Copy and Upload too.
### Ports and libraries
A port holds libraries and backup objects. Open one with the switch at the left of the path row: it lists HOME and each port with its free space ("ROM card" for a port that can't be written). The path then reads port2, and the list has .. to go back to HOME.
![Port 2 opened in the HP pane, with its libraries](img/port.png)
The list is flat. A library shows as number: title, with the type Library, or Library, attached when it is attached to HOME so that its commands work. A backup object shows its name and Backup: and the type of the object inside.
A port object's right-click menu has Preview, Debug a command ... (a library), Download to the PC, Recall to the stack, Move to ..., Copy to ..., Up (/) and Properties .... Double click downloads it. The file is `TITLE.lib` (`NUMBER.lib` if there is no title) or `NAME.bak`. You can also drag it to the PC pane, or onto the stack window to recall it. The menu has no Purge for port objects; use the HP's own PURGE.
To put files into a port, open the port and use any way of sending files ([[The PC pane|#PC]]), or use Upload to ... and choose the port.
• A library is put into use at once. No warm start is needed. Its number must not be in a port already; the status line then says so.
• Any other HP object is stored as a backup object named after the file. A name that is in the port already is refused.
• A text file that starts with `%%HP:` is refused: it goes into a directory.
• The port must be a RAM port with enough free space.
To move a library to another port: Move to ... and choose the port. The HP copies it, removes the old one and puts the new one into use. NibLink does not move NIBLINK itself, the library that runs the link. A backup object can also be copied (Copy to ...). A library can't: a second copy would count only after a warm start. The target port must have no object with the same number or name.
On an HP48GX, ports 2 and up are covered by memory banks. NibLink switches the banks itself when it lists, reads or writes them, so they behave like the others. A merged port 1 has no entry of its own.
On an HP49G, NibLink stores into and purges from ports with the ROM's own commands (RAM and flash).
<!-- help: TEXT -->
### Text files
A text file has an HP object as readable text. Use it to edit objects on the PC.
#### Download
To save objects as text, select them, then right click > Download as text (variable or stack level), or use HP > Download as text or the Stack menu. The file is `NAME.txt` (`levelN.txt` for a stack level), in the PC pane's folder.
The first line is the header `%%HP: T(3)A(D)F(.);` The A is the HP's angle mode (D, R or G) and the F its fraction mark (. or ,). Then comes the object as the HP's editor shows it, in plain ASCII, with CR LF at each line end.
Numbers, strings, arrays, lists, names, programs, algebraics, binary integers, graphics, tagged objects, units and directories have a text form. Libraries, backups and code have none; the menu entry is gray.
#### Upload
A file that starts with `%%HP:` is compiled on the HP when you upload it. The header's angle mode and fraction mark apply while it compiles; the HP's own settings stay. If the HP can't compile it, you get its error (Invalid Syntax, for example).
Any other file goes in as a string, or you are asked ([[Settings > Files|#SETTINGS]]). A file that starts with `%%HP:` can't go into a port.
#### Translation codes
The T in the header says what the HP's text transfer translated, as in Kermit's ASCII mode:
• T(0): nothing.
• T(1): CR LF at a line end becomes LF.
• T(2): also the characters 128 to 159 as a backslash and two letters, and \\ for a backslash.
• T(3): also the characters 160 to 255. NibLink always writes T(3).
Upload understands all four. A header without T counts as T(3).
#### HP characters
The HP has characters a PC keyboard lacks. The HP's character set is ASCII for 0 to 127, symbols for 128 to 159 and Latin-1 for 160 to 255. In text files they are written with a backslash and two characters, for example `\<<` « `\>>` » `\->` → `\pi` π `\GS` Σ `\Gs` σ `\v/` √ `\<=` ≤ `\>=` ≥ `\=/` ≠ `\oo` ∞ `\Gm` µ. Capitals matter: `\GS` is Σ, `\Gs` is σ. A few more are `\^o` ° `\.x` × `\:-` ÷ `\Gb` ß `\O/` Ø; other characters from 160 on are a backslash and their three-digit number, such as `\233`.
NibLink does not convert UTF-8 when it uploads: the bytes of the file go to the HP as they are. Write the HP's characters with these codes.
The stack window uses the same codes, and more ways to type them ([[The stack|#STACK]]).
<!-- help: PREVIEW -->
### Preview
![The preview window showing a graphics object](img/preview.png)
#### Opening
The preview lets you look at an object without recalling it.
Press Space on a selected variable, stack level, port object or PC file to open the preview (the right-click menu has it too). Space or Esc closes it. Up/Down move the selection, and the preview follows. It is a window of its own.
#### Views
The window shows the name, the type, the size and a line for what is cut. The object is shown decoded; a graphics object is drawn. The button Hex shows the nibbles of any object (View goes back).
• Numbers, binary integers, characters, names: the value as the HP shows it.
• Strings: the text, with HP characters as Unicode.
• Lists, programs, algebraics, units: one line for each object inside, with its position, type and value.
• Arrays: the type, the size and the elements.
• Tagged objects: the tag, then the object. Backup objects: the name, then the object.
• Directories: each entry with its type and size.
• Graphics objects: the picture, as large as fits, and its size.
• Libraries: title, number and size. Code: its size. Anything else: its type and size; use Hex.
Large objects arrive in part first; Load all reads the rest.
The HP only sends the object. It is decoded on the PC.
<!-- help: STACK -->
### The stack
![The stack window with its buttons and command line](img/stackwin.png)
#### Stack menu
The Stack menu works on the HP's stack. [[Stack > Stack window|STKWIN]] shows it, with level 1 at the bottom, as on the HP. The menu has:
• Copy: puts a level as text on the clipboard (the selected one, else level 1).
• Paste: sends the clipboard text to the HP and evaluates it like the command line. If it can't be parsed (Invalid Syntax), it stays as a string.
• Drop: drops the selected levels (none selected: level 1).
• Swap 1/2: swaps levels 1 and 2.
• Eval 1: evaluates level 1.
• Time 1 (TIM): evaluates level 1 and shows in the status line how long it took, measured on the HP itself, so the link doesn't count. Its results stay on the stack. It is gray with Emu48: its timers follow the PC's clock, not the HP's.
• Clear: clears the whole stack.
• Store ...: stores the selected levels into variables, asking for a name for each (none selected: level 1). A name is a letter, then letters and digits (up to 30).
• Debug 1 (EVAL): starts the [[debugger|#DEBUG]] on level 1.
• Download to the PC, [[Download as text|#TEXT]]: saves the selected levels as files.
Eval 1, Clear, Drop and Swap 1/2 act at once. Right click a level for the same actions on that level, and Preview.
To save levels as files, you can also drag them to the PC pane (or click << Download), or double click one. NibLink asks for the file name.
#### Stack window
The stack window is a small remote control for the HP's stack. It shows the top 16 levels, each as the HP's display does, with its size; the title says the depth. Click a level to select it; [[Select|#SELECT]] has the rest. Open it at start with [[Settings > Appearance|#SETTINGS]].
Typing anywhere goes to its command line. Press Enter to send the line; the HP parses it and runs it as its own command line does. If the HP finds Invalid Syntax, the line comes back for you to correct.
With the command line empty, these keys work on the stack:
• Enter = DUP (with a selected level: PICK).
• Backspace = DROP.
• Right = SWAP.
• Up/Down select a level.
• {k:COPY} copies the level.
#### Special characters
The HP has characters a PC keyboard lacks (« » → ≤ π Σ ...). There are several ways to type them on the command line:
• The characters button (α) shows them; click one to insert it. Its tooltip shows the character's code.
• Type the HP's own code: a backslash and two characters, the same codes the HP uses in [[text files|#TEXT]]. For example `\pi` π, `\GS` Σ, `\v/` √, `\<=` ≤, `\>=` ≥, `\=/` ≠, `\Ga` α, `\oo` ∞, `\->` →, `\<<` «, `\Gm` µ. The character appears when you type the second character of the code.
• Short spellings become the character as you type: `<<` «, `>>` », `->` →, `<=` ≤, `>=` ≥, `<>` ≠. They do this inside strings too.
• Characters from the system work as well, from your system's character map or pasted. Look-alikes are taken as the HP's (the math signs ∑ ∏ ∆ as Σ Π Δ).
#### Buttons
The window's buttons act at once: DUP (with a selected level: PICK it), DROP (the selected levels), SWAP, OVER, ROT, EVAL, TIM (Time 1) and CLEAR. Copy and Paste are in the Edit or Stack menu ({k:COPY}, {k:PASTE}).
Below them are your own buttons. Click + to make one: give it a label and a command line to run, as if typed. You can have 16. Right click one for Edit ..., Move left, Move right and Delete.
Esc clears the command line, then the selection, then closes the window.
<!-- end -->

## 3. Backup and restore
<!-- help: BACKUP -->
### Incremental backups
A backup keeps the memory of the HP on the PC: HOME with its flags, user keys and alarms, and the ports you choose. Every calculator has a history of backups. A new backup reads only what changed since the latest one, so it is fast. If nothing changed, no new backup is made.
Backup > Back up ... asks which calculator it is and what to include (HOME with flags, user keys and alarms; the ports). The HP has no ID of its own, so you give it a name at its first backup, for example HP48GX or Emu48. The Known ... list holds the names used before. The backups are kept under that name in the backup folder ([[Settings > Backup|#SETTINGS]]). The dialog also shows the size and how long a full read takes at 15360 and 9600 baud. Read everything again reads all of it, as a check; the result is the same backup.
NibLink recognizes a calculator by its contents. The dialog fills in the name the HP looks like, and says how much of it is in that calculator's latest backup. Each connection (the real HP's cable, Emu48) also remembers the name it was backed up under last.
[[Backup > Back up again as "NAME"|BACKUP]] repeats the last backup without asking: the same name, the same choice of HOME and ports. NAME is the name given at the last backup over this connection (this serial port, or Emu48's cable), not something read from the HP. If the HP clearly looks like another calculator backed up before, it is backed up as that one. If it doesn't look like the named one, NibLink stops and asks: back it up under the name anyway, under the other name, or cancel. A new name for an HP that looks like a known one asks the same way.
In Settings > Backup you set:
• Backup folder: any folder, made at the first backup.
• Ask for a backup at every connect.
• Keep the newest backups per calculator: after each backup, older ones of that calculator are deleted. 0 keeps every backup.
The Backups window deletes old backups by hand (below). Objects that no other backup uses are removed with them. An object written in the last 6 hours stays until a later delete: a backup running in another NibLink may still need it.
### A copy in one file
Backup > Save HOME / ports to a .zip or .bak ... writes one file into the PC folder, with no history. Everything is read, not only changes. Give the file a name without a path; Save writes it. Backup > Save portN to a .zip ... saves one port (open the port in the HP pane first).
A `.zip` holds:
• `HOME.hp`: all of HOME as one backup object, with its hidden directory (user keys and alarms are in it).
• `flags.hp`: the system and user flags (modes and settings).
• `portN/`: the libraries and backup objects of each ticked port, one file each.
• `manifest.txt`: a list of the contents.
If you tick HOME only, the file is a `.bak`: HOME as a backup object, the same that `ARCHIVE` writes, so other tools and the HP's own `RESTORE` can read it. It has no flags.
The same `.zip` comes out of the Backups window with Export .zip. Restore takes it unchanged.
### Browsing and restoring
Backup > Backups: browse, restore a date ... opens the Backups window. On the left are the backups, grouped by calculator, newest first. A backup that has no HOME is marked (ports), one with HOME only (HOME). Click one to see its contents on the right: HOME's variables and directories, Flags (modes), User keys, Alarms, and the libraries and backup objects of the ports. Click an entry to see its versions in the backups, newest first, and when it was first backed up.
![The Backups window with a calculator's history](img/backups.png)
In the Backups window you can:
• Tick entries, with All and None. Ticking a directory ticks what is in it.
• Click Restore the N ticked to put them back on the HP. keep what is on the HP is ticked at first: whatever is on the HP already is skipped. Clear it, and the backup's version replaces it. No questions are asked here.
• {MOD} click a second backup to compare the two. Each entry is marked changed, new or gone. Only differences hides what is the same.
• Export .zip writes the selected backup as one `.zip` in the PC folder. Save to the PC saves the selected entry as a file there.
• Delete backup ... deletes the selected backup. Delete NAME ... deletes every backup of that calculator. Both ask first.
• Reload reads the backup folder again.
To restore from a `.zip` or `.bak` file, select it in the PC pane, then Backup > Restore the selected .zip/.bak ... (or right click it > Restore to the HP ...). The Restore window shows what the file holds. Choose what to restore:
• HOME: leave it as it is, put it back variable by variable (the default, no warm start), or replace it by the ROM's `RESTORE`. The ROM's `RESTORE` replaces all of HOME, so variables made since the backup are lost. It does a warm start and ends the NIBLINK server; start `NLSRV` and connect again.
• Variables: All and None, or tick single ones. A directory is merged with the one on the HP, which keeps its other variables.
• Flags (modes and settings).
• Port objects: tick the libraries and backup objects. Each goes into the port it came from. One that is in a port already is shown as such.
![The Restore window](img/restore.png)
What happens to what is on the HP now:
• What is already there and unchanged (a variable, a library or a backup object) is left alone.
• For anything with the same name or library number but different contents, NibLink asks once, before it sends anything: Overwrite, Overwrite all, Skip or Skip all. Overwrite of a directory, or of a library, purges the one on the HP first.
• Other variables on the HP stay.
• Alarms are merged. The HP's alarms stay, and the backup's missing ones are added. One-time alarms that are already past due are left out. The status line tells how many were added.
• User keys are replaced by the backup's.
If something fails, the status line says where it stopped and how much was restored before.

## 4. Debugging
<!-- help: DEBUG -->
### Starting a session
The debugger runs an object on the HP one step at a time, in machine code (ML) or System RPL. Start it in one of these ways:
• Right click stack level 1 > Debug (EVAL), or Stack > Debug 1 (EVAL). This works for any object and starts it as EVAL would: a code object at its body, a name ('PRG') at the object stored under it (as Debug a variable; the name is taken from the stack), others at their prolog.
• Right click a variable > Debug. It runs in place, and the variable is not changed. A variable that holds a ROMPTR starts at its command.
• Right click a library in a port > Debug a command ..., pick a command, then double click or click Debug. It starts as its object. A command of a covered port runs a copy.
• With no session, type a ROM word in the Debugger window's Debug a ROM word field and press Enter or Debug. It can be an entry (xSIN), a User command (SIN), =NAME or #addr. A secondary starts in RPL mode. Machine code with no object around it is refused: use Break and Run there.
HP > Debugger only opens the window. It has no session until you start one.
While a session runs, the HP does only what the Debugger window tells it. No other HP command works until Go, Release or Abort. ON on the HP aborts too. The line under the buttons shows the step count, the session's nlDBG address and the number of names (your own ones counted); in RPL mode it says when the program has finished or raised an error (in red). The bottom line is the main window's status line, so errors show where you work.
The HP side is small. NibLink puts the engine, :0:nlDBG, in port 0 for the session. It runs and catches the steps. The PC does the rest: it disassembles, emulates and keeps the breakpoints. A left-over :0:nlDBG, from a session that never ended, is purged at the next debugger start.
A session ends in one of these ways:
• Go with no hook (see Hooks and Go): the program runs on at full speed and the window closes.
• Release: the hooks become no-ops again, and the program runs on at full speed.
• Abort: stops the program and goes back to the server, like the HP's KILL. The stack stays as the program left it (in ML mode: as at the start). A variable is not changed. Closing the window with x aborts too; a running Run stops first.
• An error the program raises at full speed (Go, Next, Out, Run) ends it as on the HP: the status line shows the error, and nlDBG is removed from port 0.
• In RPL mode, the end of the program: the session ends by itself.
The buttons have keys: I, N, O, R, G (also F7, F8, F9, F6, F5), and S, E in RPL mode. They work while the Debugger window is active and you are not typing in one of its fields.
### Walkthrough: machine code
This walkthrough steps through the machine code of DROP. It uses a small program, so you need no assembler. Your own code objects work the same way: Debug (EVAL) on a code object starts in ML mode, at its first instruction.
• In the stack window type `<< 1 2 DROP >>` and press Enter. The program is on level 1.
• Right click level 1 > Debug (EVAL). The window opens in RPL mode, on the first object of the program.
• Click Next twice. The numbers 1 and 2 are on the HP's stack. The next object is DROP.
• Click Into. DROP is a command of the ROM, a small secondary, and Into enters it. The Code list now shows its two objects: CK1 and the primitive DROP. Click Next once: CK1 has run.
• The next object is the primitive DROP, which is machine code. Click ML. The Code list changes to instructions, starting at the first one of DROP. ROM names show as labels.
• Click Cycles. The Registers pane gets a Cycles row: the last step's cycles and the total since you switched on.
• Click Into (F7). One instruction runs: `D1=D1+5`. D1 now points one level higher on the data stack, so DROP has dropped level 1. Values that changed since the previous step are red, digit by digit: D1 in the registers, its 8 nibbles, and the D1 view. Click Into again for `D=D+1 A` (D counts free memory in units of 5 nibbles).
• To edit a value, click it, type new digits, and press Enter. For example, click the upper part of C, type 12345, and press Enter. C is written on the HP. Esc cancels. DROP does not use C, so the program is not hurt.
• To stop at a line, click it: the line turns red, and it is a breakpoint. Click the last line, `PC=(A)`, and click Run (F6): it steps the instructions `A=DAT0 A` and `D0=D0+5` and stops at that line. A is now the address of the next object. Run is grayed out while no breakpoint is set.
• Click Go to finish: the program runs on at full speed, and the window closes. The stack holds 1.
In the Views list, each view shows memory. ML mode starts with D0, D1 and PC. Click + to add a view, type a target in its field (an address, an entry name or `@TEMPTOP`) and press Enter. x closes a view.
![The debugger in ML mode, stopped at a breakpoint in DROP: its instructions, the registers, the Views list and the cycles](img/dbg-ml.png)
### Walkthrough: RPL
This walkthrough steps through a program in RPL mode. First store a small program as SQU (SQ is a built-in command): type `<< DUP * >> 'SQU' STO` and press Enter. Then type `<< 3 SQU 4 SQU + >>` and press Enter.
• Right click level 1 > Debug (EVAL). The window opens in RPL mode. The Code list shows the program's objects from the next one; its first line says what that object is and what Into does with it. The program starts with `x<<`, the start of every user program. The Stack list shows the data stack in SysRPL form: `% 3` is the real number 3.
• Click Next twice: `x<<` and 3 run, and the stack shows `% 3`.
• Click Into. The next object is the name SQU, and Into enters its program: the Code list shows `x<< xDUP x* x>> ;`. The RSTK tab on the right shows the main program as the place to go on with; double click a line there to see it in a new view.
• Click Next three times: `x<<`, `DUP` and `*` run, and the stack shows `% 9`. Click Next twice more (`x>>` and `;`): you are back in the main program, at 4.
• Click Next on 4, Into on SQU, then Out. Out runs the rest of SQU: the stack shows `% 9` and `% 16`.
• Click Next on `+`: `% 25`. Click Next until the program's end: the program is finished, and the session ends with the stack as the program left it.
An object of the ROM works the same way. Into on a command such as DROP enters its secondary (the ROM name shows: `xDROP`). Into on a primitive, an embedded number or any other object runs it as Next does. Out runs the rest of a secondary at full speed, also in the ROM. Turn on IN? to make Into never enter a secondary: it runs as a whole.
The Code list is the stream from I (the RPL instruction pointer), with a tag (RPL or ML) on the current line. The right pane has three tabs:
• RSTK: the RPL return stack, the streams to go on with.
• LAMS: the local variables, by frame, with 1GETLAM first. Frames from before the session are hidden. To stack pushes the first frame `( #prot name1 ob1 .. #2n )` on the HP's stack.
• LOOPS: the running DO loops with index and stop. To stack pushes the first loop `( #prot #index #stop )`.
A program that binds local variables with → shows them under LAMS.
The ML button goes to instruction steps at the machine code of the next object (a code object or primitive; at a ROMPTR, straight at its command: a code object's first instruction, a program's DOCOL), else at the next object's LOOP. In ML mode, the RPL button runs on until the inner loop takes the next object, then RPL mode steps again (Cancel stops it).
In RPL mode the other buttons are:
• Into (I, F7) enters a secondary, a name, a ROMPTR, a FLASHPTR (HP49G: its flash bank stays switched in until it returns) or an EVAL; otherwise it works as Next.
• Next (N, F8) runs the next object at full speed.
• Out (O, F9) runs the rest of the stream.
• Skip (S) jumps over the next object without running it; Shift+S (or right click Skip) skips the rest.
• Exec (E) pops level 1 and runs it as the next object.
• IN? is a switch: on, Into never enters a secondary.
When the program has finished, the session ends by itself, with the stack as the program left it. On an error, Go raises it and Abort drops it; Release is gray then. If the RPL state is lost, only Abort works.
![The debugger in RPL mode: the stream of SQU, the stack and the RPL return stack](img/dbg-rpl.png)
### Machine code mode: the panes
In ML mode the Code list shows the instructions from PC, the current line highlighted and the three before it gray. Names of ROM and RAM entries show as labels, and jump and call targets show by name. The Registers pane shows A-D, R0-R4 (two cells: the upper 11 nibbles and the A field), D0, D1 and PC with the 8 nibbles at each, P, ST, CY, Mode and the flags MP SR SB XM. The RSTK pane shows the eight return stack levels, with NAME+offset.
• Into (I, F7): one instruction.
• Next (N, F8): a call runs as a whole, at full speed.
• Out (O, F9): runs until the routine returns (RSTK level 1). It is grayed out when that level is empty.
• Next and Out don't see breakpoints in ML mode.
• Click a register (A-D, R0-R4: the upper 11 nibbles or the A field; D0, D1, PC, P, ST), a byte in a Hex view or an RSTK level to change it. Typing overwrites, Enter writes it, Esc cancels. In a view, the second digit writes the byte and goes on to the next. You can't write into the debugger itself.
• CY, Mode, SB and XM toggle with a click. MP and SR are only shown, because code can't set them.
• Right click an RSTK level: Push 00000 here or Pop this level.
• Changed values are red: in the registers, the RSTK, the flags and the views. Memory is compared by address with every view of the step before, so when D0 or D1 moved, the nibbles that differ from what was at that address are still marked.
Cycles counts the CPU cycles of the machine code that runs, from a table measured on the 48GX (even and odd addresses, taken branches, the field). When it is on:
• The Registers pane has a Cycles row: the last step's (or Next's, Out's, Run's) cycles and the total since counting started. Right click Cycles: Total cycles to 0.
• Next, Out and Run step every instruction, so that each one is counted. They are slower then (about 70 instructions a second at 15360 baud; Cancel stops). With Cycles off they run at full speed.
• Go, RPL steps (objects run at full speed) and A=IN / C=IN are not counted: the total then shows >=.
### Breakpoints and Run
Breakpoints are red. They are listed beside Clear, and the hooks too (see Hooks and Go).
• Click a code line to set one (click again: off). In RPL mode, click a line of the stream in Code.
• Or type an address, an entry name, a command name (DUP, a library command) or `ROMPTR lib cmd` (`XLIB lib cmd`, decimal) in the field beside Break, then click Break or press Enter. Names complete below the field; click one to set it.
• Run to runs to what is typed once, with no breakpoint left. Right click a code line > Run to here does the same for that line.
• Right click a code line for the menu: Run to here, Set a breakpoint or Remove the breakpoint, Go to here and Set a hook (see Hooks and Go). On a breakpoint the menu also has Stop at hit n and Reset the hits.
• Hit counts: Run counts each breakpoint's hits. The list shows them, for example (3 hits). With Stop at hit 5 the list shows (0 of 5), and then (6 hits, stops from hit 5). Run passes the hits before the n-th and stops at it and at every hit after. A new debug session counts anew; Stop at hit stays.
• Clear removes all breakpoints.
• Run (F6, R) runs until a breakpoint: machine code a stretch at a time, RPL an object at a time (a ROM secondary as a whole when every breakpoint is in RAM or a port). Cancel or Esc stops it. In ML mode Run is grayed out without a breakpoint.
• Run steps and stops at every breakpoint. The program is never changed and the return stack stays exact. Code that is too slow to step needs hooks and Go.
• A garbage collection moves the breakpoints with their objects: the list follows.
• A breakpoint can be in RAM, in a port or in the ROM, at any PC address.
• In a command of a covered port (port 2 and up) the HP runs a copy, made anew for each call. A breakpoint there holds as `ROMPTR lib cmd +offset` (offset in hex) for every copy. Type it that way too.
In RPL mode, Run steps Into, object by object (with IN? on: Next), until one of these happens:
• A breakpoint: a stream line you clicked in Code, or an object typed in Break (an entry name: before any object that is it).
• Cancel, the end of the program or an error.
With breakpoints set, Next and Out step Into the same way (slower) until back, so a breakpoint inside stops them.
### Hooks and Go
A hook is a stop for Go, which runs at full speed. Breakpoints stop only Run. Go (F5, G) runs on at full speed until a hook or the program's end, where the session ends. After an error, and when NibLink can't follow the program's way back (a session started on a ROM word), Go ends the session at once and the program runs on. Cancel can't stop a Go; ON on the HP does, and the session ends.
• Compiled in: put `GOSBVL =nlHOOK` in your machine code. In RPL use a code object: `CODE GOSBVL =nlHOOK LOOP ENDCODE`, where `LOOP` is `A=DAT0 A`, `D0=D0+5`, `PC=(A)`. `=nlHOOK` is `#806A0` on the HP48GX and HP49G and `#70520` on the HP48SX: the RAM vector Jazz's debugger uses too. During a session it leads to NibLink; at the end it gets back what it held before (Jazz's own entry, if Jazz set one).
• Nothing is searched: a compiled hook works anywhere, in the debugged object, in the programs it calls, in libraries and in covered ports' copies. It shows up in the hook list once Go stops at it.
• Go stops right after a hook, in ML mode. Into and Run pass them.
• Set from NibLink: right click a code line > Set a hook (Remove the hook). In RPL mode: a stream line that holds a pointer (not an embedded object, which a case word may skip). In ML mode: an instruction of a code object in the debugged object, with no jump into its 7 nibbles. For a program it calls, compile a hook in. The PC writes the hook into the code for each Go and puts it back after. Go stops at it, with the line not run yet.
• Go to here (the code line's menu): Go with a hook there for this Go only.
• Hooks are listed beside the breakpoints, with their hits, and shown in orange in Code.
• An ML hook set from NibLink costs 1 return stack level at the stop, and so does a compiled one in the debugged object once Go has stopped at it (NibLink then writes over it too). Any other compiled hook costs 2. When the stack was full there, the status line warns that its deepest levels may be lost.
• The end of the session (Go to the end, Release, Abort, an error) puts every hook back, and the vector gets its old contents.
### Views and names
The Views list (below Code) holds the memory you watch. Each view costs one read per step; with no view, only the registers' D0 and D1 lines are read.
• ML and RPL mode each keep their own D0, D1, PC and @pointer views, as you had them last in that mode. The first time, ML shows D0, D1 and PC, and RPL shows the stack. Address views (an address or an entry name) belong to both modes and stay when the mode changes.
• + adds a view (at PC at first), x closes one. There are at most 8 views.
• Target (the field of a view; Enter applies it): D0, D1, PC, an address, an entry name (as in Break), or `@NAME` / `@address`. With `@`, the 5 nibbles stored at that RAM pointer are the address, read at every step: `@TEMPTOP`, `@DSKTOP`, `@RSKTOP`, `@TEMPOB`. The arrow beside the field lists them. Red text means it is not a target.
• Hex shows rows of 4 bytes with their characters. RPL shows the objects from the address; for D1 these are the data stack's levels. - and + change the number of lines (1 to 32).
• The stack view (Stack, the D1 view in RPL mode) shows each level's object decoded in SysRPL form: % 1, C% 1 2, $ "ab", ID X, SYMBOL ID X xSIN ;, a bint as # 1h (1d). ROM code (a secondary, a code object, a primitive) shows by its entry name. Click a level to see it in memory. The Stack view cannot be closed in RPL mode. RPL views show inline data the same way.
• Double click an RPL stream line in a view, a stack level or an RSTK level to open a new view there (RPL; an ML RSTK level: Hex). With 8 views, the last one shows it.
Names: ROM and RAM entries of the connected model (GX rev R, SX rev J, HP49G ROM 2.10) show by name. This covers jump and call targets, constants, a label line where one starts, and NAME+offset on the RSTK. On the HP49G, #40000-#7FFFF shows the names of the flash bank switched in there, and FLASHPTRs show as FLASHPTR NAME.
You can add your own names. Put a file `entries.txt` in {CFG}, or choose a file in Settings > Debugger ([[Settings|#SETTINGS]]). A line looks like `AAAAA NAME` or `=NAME EQU #AAAAA`, as in an entries file for the assembler. `AAAAA k NAME S` (or G, 9, or several, as GS) counts on those models only. On the HP49G, `b:AAAAA` is AAAAA with flash bank b switched in, and `^b:ccc` is `FLASHPTR b ccc`. Your names come before the built-in ones. Settings > Debugger also sets the number of lines of a new view (4, 8, 16 or 32).
<!-- end -->

## 5. Capture screen
<!-- help: CAPTURE -->
The Capture window shows a picture of the HP's screen or of its graphics picture (PICT). You can copy it as an image or save it as a GROB file. Open it with HP > Capture screen ...
![The Capture window with a screen captured from the HP](img/capture.png)
### Printing the screen
HP > Capture screen ... opens the window. Wait for print listens on the device. It needs no Connect, and a running server on the HP is quit first. Wait for print is grayed while the link field has no device.
Then press ON+1 on the HP. The HP prints its screen over the wire if flag -34 is set (or Wire is chosen in the PRINT form). Printing works at 9600 baud, whatever speed you set for the link.
The picture builds up band by band: the status line shows "band n of 8", and the label above the picture says "(incomplete)" until all 8 are there. The next print replaces the picture.
Stop, or closing the window, ends listening. To connect again, start `NLSRV` on the HP and click Connect ([[Getting started|#START]]).
### Reading the graphics picture
Read PICT reads the HP's graphics picture (PICT), whole. It needs a connection. The label above the picture says "PICT" and its size.
### Buttons
• Wait for print: listens for the HP's prints (see above). While it listens, the button reads Stop.
• Read PICT: reads the graphics picture, whole (needs a connection).
• Copy: copies the picture to the clipboard as an image, 1:1, black on white.
• Save as grob: saves the picture as an HP binary file (a GROB) in the PC pane's folder. The name is `screen-DATE-TIME.hp` for a print and `pict-DATE-TIME.hp` for PICT. The status line shows where it went.
Copy and Save as grob are grayed until there is a picture. You can send the saved file back to an HP like any other object ([[PC pane|#PC]]).
<!-- end -->

## 6. Models
<!-- help: MODELS -->
NibLink works with the HP48GX, the HP48SX and the HP49G, on every HP48 ROM revision. The HP tells NibLink its model when NibLink connects. NibLink then uses that model's NIBLINK library, code and addresses. You don't choose the model anywhere.
### Installing
Each model has its own NIBLINK library. A fresh HP gets the one for its model, in the port you choose ([[Getting started|#START]]). After a connect, NibLink compares the library on the HP with its own. If they differ, it replaces the one on the HP, in the same port, without asking. A NIBLINK that runs from a copy and is not in a port is left alone.
### Speed
• HP48GX and HP49G: transfers are compressed both ways, which makes most objects faster to send.
• HP48SX: transfers are not compressed, so large objects take longer.
### GX light
An HP48GX with little free memory can use the light NIBLINK. It is the GX library without compression, about 900 bytes smaller: 1278 bytes instead of 2175. Transfers then work as on the HP48SX.
• To install it, tick Light in the install dialog ([[Getting started|#START]]; the box under the list of ports shows both sizes). The dialog appears when NIBLINK is not on the HP yet.
• To change an HP that already has NIBLINK, use HP > NIBLINK: switch to light, or HP > NIBLINK: switch to full. It replaces the library in the HP's port by the other kind. This menu item exists on an HP48GX only.
• A connect keeps the kind the HP has: it never swaps light for full or the other way round.
### Ports
• HP48GX: port 0 (main memory), port 1 (card slot 1) and ports 2 to 33 (card slot 2, one port per 128 KB). Ports 2 and up are covered ports: NibLink uncovers such a port only while it reads it. NIBLINK also runs from one.
• HP48SX: port 0 (main memory) and ports 1 and 2 (one card each).
• HP49G: NibLink lists the ports the HP reports. The install dialog shows each port with its free bytes.
### Debugger
The machine code and RPL debugger work on every model. Entry names come from the connected model's ROM: GX revision R, SX revision J, HP49G ROM 2.10. The debugger's names and stepping on the HP49G are for ROM 2.10 only. Cycles counts with the timings measured on the HP48GX.
### Backups
A backup notes the model it came from. Its HOME is stored the same way on all models.
### HP49G
On the HP49G, NIBLINK uses only the ROM's stable entries, which hold from ROM 1.19 on. It is tested with ROM 2.10 in Emu48, not yet on a real HP49G.
NibLink starts NIBLINK from the HP49G's XModem server or its Kermit server, and installs it from there when it is missing (NibLink asks for the port first). Over Kermit the HP49G first refuses an HP48 file (Invalid Syntax), which takes a few seconds.
The HP49G's own object types (integers, symbolic matrices, flash pointers, aplets, minifonts) transfer and show by name.
<!-- end -->

## 7. Reference
<!-- help: MENUS -->
### Menus
Every action is in a menu (File, Edit, View, HP, Stack, Backup, Help). The buttons and the right-click menus repeat them with the same words. An action that can't run now is gray, never hidden. The menus show each action's keys on the right ([[Keyboard shortcuts|#KEYS]]).
#### File
• Upload: sends the selected PC files to the HP's stack, or into the open port if the HP pane shows one. A file without an HP header is asked about (see Files in [[Settings|#SETTINGS]]).
• Upload to the stack: sends them to the stack, even if a port is open.
• Upload to ...: asks where to put the selected PC files (a directory or a port).
• Move to Trash: moves the selected PC files to the system's Trash (the Recycle Bin on Windows), from where they can be restored. The first click asks "sure?", the second does it.
• Back: the PC folder before.
• Parent folder: one level up in the PC pane.
• Go to folder ...: type a PC folder's path.
• Choose folder ...: pick a PC folder in the system's dialog.
• Refresh: reads the PC folder again and, when connected, the HP's stack and directory.
• Settings ...: opens [[Settings|#SETTINGS]].
• Quit: ends NibLink (what happens to NIBLINK on the HP is set in Settings > Connection).
#### Edit
Edit works on the pane clicked last ([[Selecting|#SELECT]]).
• Undo reorder: puts the HP's directory back in the order before the last Reorder.
• Copy: copies the selected stack level (none selected: level 1) as text.
• Paste: puts the clipboard's text on the HP's stack.
• Select all, Deselect all, Invert selection: change the selection in the pane.
• Rename ...: renames the selected HP variable.
• Properties ...: count, size and transfer time of the selection.
#### View
• Refresh: as in File.
• Preview: shows the selected object, decoded on the PC ([[Preview|#PREVIEW]]).
• Filter ...: filters the PC folder by name.
• Hidden entries: shows or hides the HP's hidden variables and directories. A check box.
• Stack window: shows or hides the stack window. A check box.
• Appearance: Auto, Appearance: Light, Appearance: Dark: the theme (also in Settings).
#### HP
• Connect, Disconnect, Reconnect, Cancel connecting: whichever fits the state of the link.
• Sleep: puts the HP to sleep at once. When it is asleep the item reads Wake up.
• Quit server: ends NIBLINK's server mode (`NLSRV`) on the HP.
• Download: saves the selected HP objects as files on the PC (nothing selected: stack level 1).
• Download as text: saves the selected text-like objects as `NAME.txt`.
• Recall to the stack: puts the selected variables (or the open port's object) on the stack.
• Move to ...: moves the selection to another directory or port. Copy to ... copies it.
• Purge: deletes the selected variables from the HP. The first click asks "sure?", the second does it.
• Rename ...: renames the selected variable.
• New directory ...: creates a directory in the current one.
• Reorder ...: opens the window that reorders the directory's variables. Edit > Undo reorder takes it back.
• Up (UPDIR): one level up on the HP; from a port, back to the directory.
• HOME: goes to HOME.
• Set the HP's clock: sets the HP's clock to the PC's date and time.
• NIBLINK: switch to light (or: to full): on an HP48GX, replaces the NIBLINK in the port by the other kind ([[Models|#MODELS]]).
• Capture screen ...: opens the screen-capture window ([[Capture screen|#CAPTURE]]).
• Debugger: opens the debugger window ([[Debugging|#DEBUG]]).
#### Stack
• Stack window: as in View.
• Copy, Paste: as in Edit.
• Drop: drops the selected levels (none selected: level 1).
• Swap 1/2: swaps levels 1 and 2.
• Clear: clears the stack.
• Store ...: stores the selected level in a variable (it asks for the name).
• Eval 1: evaluates level 1.
• Time 1 (TIM): times the evaluation of level 1. Not in Emu48.
• Debug 1 (EVAL): starts a debugging session on level 1.
• Download to the PC: saves the selected levels as files. Download as text: as text.
#### Backup
• Back up ...: asks the calculator's name and what to back up (HOME, ports) and backs the HP up into the backup folder.
• Back up again as "NAME": repeats the last backup over this connection without asking, under the same name. Before the first backup it reads "Back up again (after a first backup)".
• Backups: browse, restore a date ...: the backups in the backup folder, a state or one entry back.
• Save HOME / ports to a .zip or .bak ...: saves HOME and ports as one file of your choice.
• Save portN to a .zip ...: the same for the open port only.
• Restore the selected .zip/.bak ...: puts the selected backup file back on the HP.
See [[Backup and restore|#BACKUP]].
#### Help
• NibLink Help: opens this help at the part of the window you are in.
• Keyboard shortcuts: the table of keys.
• About NibLink: version, the NIBLINK library's version and CRC, and whether the connected HP has the same library.
<!-- help: KEYS -->
### Keyboard shortcuts
Help > Keyboard shortcuts shows this table with your system's keys: {MOD} is Cmd on macOS, Ctrl on Windows and Linux. While a text field has the focus, only the keys marked "works in a text field" act.
#### Files and panes
• {MOD}+U: Upload the selected PC files (to the stack, or into the open port).
• Shift+{MOD}+U: Upload to the stack.
• {MOD}+Up: up one level (the pane clicked last).
• {MOD}+Left: Back, the PC folder before.
• Shift+{MOD}+G: Go to a PC folder.
• {MOD}+R: Refresh.
• {MOD}+D: Download the selection (nothing selected: stack level 1).
• Shift+{MOD}+N: New directory on the HP.
• Shift+{MOD}+H: HOME on the HP.
• {MOD}+F: Filter the PC folder. Works in a text field.
• Show or hide the HP's hidden entries: Shift+Cmd+. on macOS (Cmd+H is the system's Hide), Ctrl+H elsewhere. Works in a text field.
• {MOD}+T: show or hide the stack window. Works in a text field.
#### Selection and edit
• {MOD}+A: Select all (the pane clicked last).
• Esc: Deselect all; also closes a window and stops the running command.
• {MOD}+Z: Undo the last reorder of the HP's directory.
• {MOD}+C: Copy the selected stack level (none: level 1) as text.
• {MOD}+V: Paste the clipboard's text onto the stack.
• F2: Rename the selected variable.
• {MOD}+I: Properties of the selection.
• Space: Preview the selected object (Up and Down: the next one).
#### Program
• {MOD}+K: Connect or Disconnect.
• {MOD}+B: Back up again (same name and choice).
• Shift+{MOD}+B: Back up ... (asks the name and what to include).
• {MOD}+, (comma): Settings. Works in a text field.
• {MOD}+Q: Quit NibLink. Works in a text field.
• F1: NibLink Help. Works in a text field.
#### Lists
• Up and Down: the selection in a list; in the preview, the next object.
• Double click: opens a folder or directory; uploads or downloads a file or variable.
• Right click: the row's menu.
• Shift+click, {MOD}+click: selects a range; adds or removes one.
#### Stack window
• Typing: the command line. Enter runs it on the HP (`<<` `>>` `->` become the HP's « » →).
• Enter (empty line): DUP; with a level selected: PICK it.
• Backspace (empty line): DROP the selected levels, else level 1.
• Right (empty line): SWAP.
• Up and Down (empty line): select a level.
• Esc: clears the line, then the selection, then closes the window.
#### Debugger window
• F5 or G: Go, full speed to the end or the next hook.
• F6 or R: Run to the next breakpoint.
• Right click a code line: Run to here; the breakpoint on or off.
• F7 or I: Into.
• F8 or N: Next.
• F9 or O: Out.
• S, Shift+S: RPL: skip the next object, or the rest (SEMI).
• E: RPL: level 1 as the next object.
<!-- help: SELECT -->
### Selecting
#### Mouse
• Click: selects one entry.
• {MOD} click: adds or removes one.
• Shift click: selects a range.
• Click on the empty part of a list: nothing selected.
Right click opens the menu for the selection.{mac: On a Mac, Ctrl click is a right click too.}
#### Edit menu
[[Edit > Select all|SELALL]], Deselect all and Invert selection work on the pane clicked last.
[[Edit > Properties ...|PROPS]] shows the selection's count, size and about how long it takes over the wire at 15360 and 9600 baud.
#### Text fields
Double click in a text field selects all of it.
<!-- help: SETTINGS -->
### Settings
File > Settings ... opens the window, with five tabs. OK keeps the changes, Cancel (or closing the window) drops them. OK is gray while the backup folder is empty. The settings are saved in the settings folder, {CFG}.
#### Appearance
• Theme: Auto (follows the system's light or dark mode), Light or Dark. The View menu has the same choice and applies it at once.
• Open the stack window at start.
#### Connection
• When NibLink quits: Leave it running (NIBLINK stays in server mode, so the next Connect is at once) or Quit it (NIBLINK on the HP ends; the HP is back at its stack).
#### Backup
See [[Backup and restore|#BACKUP]].
• Backup folder: any folder; made at the first backup. Choose ... picks it in the system's dialog.
• Ask for a backup at every connect.
• Keep the newest backups per calculator: a number; 0 keeps every backup.
#### Files
See [[Text files|#TEXT]].
• Show hidden PC files (names starting with a dot).
• A file without HP header: Ask (the upload asks what it should become) or As a string.
• Downloads are saved as: `NAME.hp` or `NAME`. Download as text always saves `NAME.txt`.
#### Debugger
See [[Debugging|#DEBUG]].
• Lines of a new memory view: 4, 8, 16 or 32. The Views list's + adds a view with that many lines; each view can be changed afterwards.
• Own entries file: names for addresses, one per line. Choose ... picks the file; empty means none. A note under it says how many names are loaded and how many of them are yours.
<!-- help: CANCEL -->
### Cancel
#### Stopping
Cancel (in the status bar while a command runs) or Esc stops the running command and empties the queue of commands not yet started. While connecting, Cancel stops connecting.
A program running on the HP goes on; ON on the HP stops it. NibLink waits for its end before the next command (Cancel works there too). The status line then says "canceled; the HP still runs the program (ON on the HP stops it)".
#### Afterwards
A Cancel skips the refreshes that would follow the command. The stack and directory shown may then be old: the pane says "not current: Refresh". Click [[Refresh|REFRESH]].
If a stopped program on the HP ends later by itself, NibLink reads the stack, directory and variables again.
<!-- help: ERRORS -->
### Errors and messages
The status line at the bottom shows the last message. Errors are red; a longer one is cut, and the whole text is its tooltip. The messages a user meets most:
#### Errors of the HP
Errors of the HP itself are shown with its own message and number, like "Too Few Arguments (#201)". The command did not finish. Fix the cause on the HP (arguments, memory, names) and run it again.
• "HP error #N": the same, for a number with no message text.
• "NIBLINK is not installed": the server answered, but NIBLINK is not in a port. Connect again and choose a port for the install.
• "the install failed on the HP": the library did not reach the port. Free memory on the HP and install again.
• "port N has no room for M nibbles", "port N already holds this name": choose another port, or free some memory in it.
• "the port listing is out of date: open the port again".
#### Link problems
• "no answer", "timeout ...", "neither NIBLINK nor the Kermit or XModem server answered within N s": nothing came back. Check the cable and the speed; on the HP start the server (right-shift, right arrow) or `NLSRV`; with Emu48, the wire must be set to the virtual cable and Emu48 should run with Authentic Calculator Speed.
• "the serial line failed": the device was unplugged or the adapter stopped. The connection is closed and the dot turns red. Plug it in and click Reconnect.
• "no beacon from the HP for N s (NIBLINK quit, HP off, cable?): disconnected": NibLink listens for the HP's beacon, and none came. Switch the HP on, check the cable, then Reconnect.
• "the line failed while the HP slept: disconnected": as above.
• "device in use: ... (another NibLink?)": another program, or a second NibLink, holds the serial port. Close it.
• "CRC of the reply wrong", "reply: bad length", "r stream bad ..." : a damaged transfer. Try again; if it repeats, check the cable or use 9600.
• "Kermit: ...", "XModem server: ...": the HP's own server did not take a command. Start it again on the HP.
• "baud N not supported": choose 9600 or 15360.
#### Busy and waiting
• "the HP still runs the last program: ON on the HP stops it": a program started by NibLink has not ended. Wait, or press ON on the HP.
• "waking the HP (next beacon, <= 8 s) ... Esc = cancel": the HP was asleep; it answers at its next beacon.
• "the debugger holds the HP: Go or Abort first": end the debugging session before other commands.
• "go: the program raised ..., the session is over", "the HP still runs the debuggee: session lost": see [[Debugging|#DEBUG]].
#### Files and names
• "NAME exists: choose another name" or "... rename or move it first": the target exists. Rename it or choose another name.
• "NAME: cannot read", "cannot write", "out of memory": the PC file could not be read or written, or the PC ran out of memory.
• "name: a letter, then letters/digits (max 30)", "NAME: not a variable name ...": the HP's rules for names.
• "NAME: a text file goes into a directory, not a port".
• "download as text: no level N", "copy: not a string": the object is not what the command needs.
• "restore: NAME changed on the PC: open Restore again": the file changed after the Restore window was opened.
#### Messages that are not errors
• "not connected": nothing runs until you Connect.
• "request queue full": commands pile up faster than the HP answers; wait.
• "canceled": see [[Cancel|#CANCEL]].
• "restored ... then HOME by RESTORE (warm start ...): start NLSRV and connect again": the restore ended with the HP's warm start, which ends `NLSRV`. Start it and connect again.
<!-- end -->

## Appendix A. How it works
<!-- help: HOW -->
### The link
The PC talks to the HP in frames at 9600 baud, 8N1, or at 15360 baud after a rate change. A frame is a command byte, its parameters and a CRC-16 (the HP's hardware CRC, the Kermit polynomial, low byte first). Data travels as nibbles, two per byte, low nibble first; an address or a count is 5 nibbles in 3 bytes.
The HP answers `K` and the data, `E` and an error number, `C` (a bad CRC or a timeout: the PC sends again) or `U` (a command it doesn't know).
The commands on the HP are few:
• `W`: wake up and identify: the model, and the CRC of the NIBLINK library, so that the PC can replace another version.
• `R`: read memory. `r`: read memory, compressed.
• `p`: put an object on the stack. `P`: put an object straight into a port, behind the port's end of storage, which then moves, as the ROM's store command does.
• `E`: evaluate level 1, with errors trapped.
• `Q`: quit. `Z`: sleep. `X`: quit and evaluate level 1; NIBLINK updates itself this way, after the server has left the library.
Everything else, such as measuring memory, installing or purging a library, or reading the ports, is a small code object that the PC sends with `p` and runs with `E`; the PC has these built in.
### Compression
On the HP48GX and the HP49G, objects sent to the HP (`p`) and memory read from the HP (`r`) are compressed with the F3 token format: literal runs and back references to earlier nibbles. The PC finds a near-optimal parse.
The HP decodes while the bytes arrive, into a small ring buffer, so a large object needs no extra memory. A timeout, a token past the end or a wrong CRC puts the slot back and answers `C`, and the PC sends again.
The HP encodes while it sends, with a table of 4096 entries (2048 when free memory is short) and a small output buffer; it reads the source a second time for the CRC.
The HP48GX light library and the HP48SX library do not compress; their objects travel raw as one literal run, which is why those libraries are smaller.
### The server loop
`NLSRV` on the HP is in one of two states. AWAKE: the display shows the stack, the serial port is on, and the CPU sleeps until a byte or the half-second timer wakes it. After 5 minutes without a command the HP goes to DEEP: display and serial port off, the CPU wakes every 0.5 s.
In both states the HP sends a beacon (`?`) every 8 s. In DEEP it turns the port on for a moment and listens; if the PC answers with `W`, the HP becomes AWAKE. This is why a command to a sleeping HP takes up to 8 s. The PC treats 25 s without any beacon or reply as a lost HP. The beacons are also what the green and orange dots show. Holding ON ends the server.
### Why nothing breaks across a garbage collection
The machine code part of NIBLINK never allocates memory. A garbage collection, an error or a memory move can only happen in the RPL loop, between two machine code calls; the machine code re-reads every address it needs on each call and keeps nothing across calls. When `p` finds no room for the object, the machine code returns to the RPL loop, the garbage collection runs there, and `p` is tried again. The data that must survive, such as the baud rate, lives in the RPL loop, not at a fixed address. The code that NibLink sends and runs is relocatable and keeps no pointers into the object space.
### Running from a covered port
The NIBLINK library has no fixed address: it can sit in any port, including a covered port of the HP48GX (ports 2 to 33), where the ROM maps only one card at a time. For reading and writing such a port, NibLink uncovers it only for as long as it needs it and covers the previous one again afterwards.
### The debugger
The debugger is split in two. On the HP, the engine nlDBG is a code object that the PC stores as `:0:nlDBG` in port 0, where a garbage collection or a directory change does not move it. It keeps the HP frozen (interrupts off) and answers a few commands: read memory, write memory, run a block of code and stop at a catch, go (continue at full speed) and abort. On the PC, the debugger does everything else: it reads the code from the HP, disassembles it, and emulates the program counter and the return stack. When the session ends, the engine is purged.
For machine code, one step is a copy of one instruction (or of a stretch of plain instructions) that runs on the HP and returns to the engine; jumps, calls and returns the PC emulates.
For RPL, the PC decides how each object runs. Most objects run on the HP inside a probe: the object, then five nested streams of markers, small code objects that jump back to the engine. Whatever the object does to the return stack (drop a level, skip an object, end the stream), control comes back on one of the markers, and which one tells the PC what happened; the PC then does the same to the real program. Words that work on the return stack or the stream itself (`'R`, `RDROP`, `>R`, `COLA_EVAL`, `EVAL`, the case words, `CK&DISPATCH` ...) the PC emulates directly, and objects that belong together (such as `'` and the object it quotes) run as one unit. The debugged stream stays a return stack level, so a garbage collection moves it like everything else.
Breakpoints and Run use this stepping. Hooks and Go put code into the debugged program that stops it later, so it runs at full speed in between.
<!-- end -->

<!-- manual -->
## Appendix B. Building from source
The sources have two parts, the PC program and the HP side. Build the HP side first: the PC program embeds its libraries and code objects.

### The PC program
In the `app` directory:

```
make          # the command line program, build/niblink
make gui      # the window program, build/niblink-gui
make app      # a macOS application bundle, build/NibLink.app
```

You need a C99 compiler and make. The window program also needs SDL3, version 3.4 or later, and pkg-config (Nuklear, the interface library, is part of the sources); where pkg-config does not know SDL3, `SDL3_DIR` names its folder (the one with `include` and `lib`). On Linux, a distribution that ships an older SDL3 needs SDL 3.4 built from source. On Windows, build with MinGW-w64, natively or from another system as a cross compiler: `make CC=x86_64-w64-mingw32-gcc SDL3_DIR=...` gives `niblink.exe` and `niblink-gui.exe`; `SDL3.dll` goes next to them. `make app` works on macOS only; it uses a slim static SDL3 if one is installed where the Makefile looks, and otherwise the installed SDL3. Python 3 makes the icon and the in-program help (from this manual). The Makefile reads the HP side's files from `../srv`: the libraries `niblink*.lib` and the code objects `obj/*.hex`.

### The HP side
The HP side is built with the HP Development Tools 3.0.8 (rplcomp, sasm and makerom, on PATH), their list of supported entries `SupRomEntr.a`, python3 and a POSIX shell. The build scripts hplib (library), hpcode (code body) and hpobj (code object) are in `srv/build`. In `srv`, `make SUPROMENTR=/path/to/SupRomEntr.a` builds everything (`O=folder` writes it there instead). The models to build are listed in the file `.hpmodels`: the HP48GX, the HP48SX and the HP49G are built in, and the file adds `gxl`, the HP48GX light library.

The outputs are in `srv`: `niblink.lib`, `niblink.sx.lib`, `niblink.49.lib` and `niblink.gxl.lib`, the libraries that the PC installs (they are also on the release page), and `srv/obj/*.hex`, the helper objects that the program sends to the HP while it works. The helper objects are built into the program and are not for you to install.

## Appendix C. Troubleshooting
### Emu48
In the link field, choose Virtual cable (Emu48), click Copy and enter that path as Emu48's wire. Turn on Emu48's Authentic Calculator Speed: without it the emulated HP is much faster than a real one, and the link's timing no longer matches. Start the server in Emu48 as on a real HP, then click Connect. On Windows the link goes through a virtual null-modem pair (for example com0com): Emu48's wire is one COM port of the pair, NibLink's device the other.

### Serial cables and USB adapters
With one USB adapter NibLink chooses the device itself. With several, choose the right one in the link field; Custom takes a path you type. Try 9600 baud if 15360 gives timeouts or CRC errors: some adapters and cables do not keep up, and the HP drops back to 9600 when it sleeps anyway. Make sure no other program (a terminal, another Emu48) has the device open. On Linux your user needs access to the device: add it to the group that owns it (usually `dialout`, on some systems `uucp`) and log in again.

### The HP does not answer
A sleeping HP answers within 8 s (orange dot): it only hears the PC when it wakes for a beacon. Click the dot to wake it, or wait. If NIBLINK does not answer at all, NibLink asks you to start the server on the HP (right-shift, then right arrow; an HP49G in ALG mode also needs ENTER) and keeps trying for 3 minutes. The server may also have ended: holding ON, or Quit server, ends it; start NLSRV from the library on the HP. A red dot means the connection was lost; click Reconnect.

### Bug reports
Send these: the model of the HP and its ROM version (the HP48's VERSION, the HP49G's version string); NibLink's version; whether it was a real cable (which adapter, which speed) or Emu48; the exact steps; the full text of the error, including the HP's number such as `#201`; and whether it happens again after a Disconnect and a new Connect.

<!-- end -->

## Appendix D. Credits
<!-- help: CREDITS -->
HACK by Mika Heiskanen. NibLink's library install and purge code objects (`nlinst`, `nlpurge`) build on HACK's store and purge code: the library branch of XSTO and of PG, which store a library in a port and purge one.

The RPL stepping follows the design of SDB, the System RPL debugger of Jazz by Mika Heiskanen.

Emu48 was used to test NibLink.

The HP Development Tools (rplcomp, sasm, makerom) build the HP side.

SDL3 (zlib license) provides NibLink's window, graphics and input.

Nuklear by Micha Mettke (MIT license or public domain) draws NibLink's user interface; its SDL3 renderer comes with it.
<!-- end -->
