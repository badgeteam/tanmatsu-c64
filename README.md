# Konsool 64

## Introduction

A Commodore 64 emulator for the [Tanmatsu and Konsool](https://badge.team/docs/badges/konsool/)
badges (ESP32-P4). It shows the C64 on the 800×480 panel at 50 frames a second,
plays the SID through the badge's speaker, and takes the badge keyboard, a USB
keyboard, a USB gamepad or a USB mouse as input. A .d64 can be loaded through
an emulated 1541 drive, so fast loaders and multi-part demos work.

It started as [T-HMI-C64](https://github.com/retroelec/T-HMI-C64) by retroelec.
Since then, much of it has been rewritten to follow other emulators where they
are more accurate: the 1541, the CIAs and the VIC-II's timing follow
[Frodo](https://github.com/cebix/frodo4), and the disk formats, the CBM DOS
texts and the mouse follow [VICE](https://vice-emu.sourceforge.io/).
[Where the code comes from](#where-the-code-comes-from) lists each part.

## Usage

### Accessing the menu 

Press the 'purple diamond' button on the device at any time to open or close the menu.
The power button opens the menu too. Pressed while the menu is open, or twice
within 1.5 seconds, it goes back to the launcher.

### Navigation

The following keys are used:

| Key            | Description                 |
| -------------- | --------------------------- |
| Purple diamond | Show or hide menu           |
| Power button   | Show menu; in the menu, or twice, back to the launcher |
| Up/Down        | Move up and down the menus. Hold to go on, faster after a second. |
| Left/Right     | One screen up or down       |
| A-Z, 0-9       | In the menu: to the next name that starts with it |
| Enter          | Activate a menu item        |
| ESC            | Go back one menu up         |
| Fn+F1          | Type `LOAD"*",8,1` and `RUN` |
| Fn+F2          | Press a freezer cartridge's button. See [Freezing](#freezing). |


A gamepad's directions and fire button do the same as the arrow keys and Enter.

Since the menu structure is still being developed, I'm going to not document more details at this time.

## Games / Software

### Supported file formats

| Format   | Support                                                          |
| -------- | ---------------------------------------------------------------- |
| **.PRG** | Full. Loaded straight into memory.                               |
| **.T64** | Full. Pick a program from the tape container.                    |
| **.D64** | Mountable as drive 8, with loading and saving, or a real 1541.   |
| **.TAP** | Played on an emulated datasette. ROM loader and turbo loaders.   |
| **.CRT** | Most game cartridges. See [Cartridges](#cartridges).             |

### Loading files

- Put your files in a directory named `c64prg` on the SD card. The directory is
  created for you the first time the emulator starts with a card inserted. The
  card mounts at `/sd`, so that path reads as `/sd/c64prg` in the log.

- Open the menu, select 'Load file', and pick a file. Choosing a .t64 or .d64
  opens a second menu listing the programs inside it; press ESC to go back. The
  listing is sorted, and Up on the first file goes to the last. It stays on the
  file you were on, also when you come back from a disk or close the menu.

- A USB disk works the same way, through 'Load file from USB disk', which reads
  the root of the disk rather than a `c64prg` directory.

- When the C64 screen shows again, type the command 'run' and press enter.

- A .tap is played rather than copied in: the C64 is reset, the tape goes in
  the datasette with PLAY down, and LOAD is typed for you. Once the load is
  done and BASIC is back at READY, RUN is typed too; a tape with its own
  turbo loader takes over before that and starts itself. Loading takes as long
  as the tape does, which for the ROM loader is minutes.
### Cartridges

Picking a .crt puts the cartridge in the expansion port and resets the C64,
which then starts from it, as switching on with a cartridge plugged in does.
'Reset C64' leaves the cartridge in. 'Remove cartridge and reset' in the main
menu takes it out and starts the C64 again without it.

These cartridge types work:

| Type | Number | Examples |
| --- | --- | --- |
| Normal 8K, 16K and Ultimax | 0 | Most early game cartridges, MAX Machine games |
| KCS Power Cartridge | 2 | Freezer, BASIC toolkit, monitor and fast loader |
| Simons' BASIC | 4 | Simons' BASIC |
| Ocean | 5 | Batman, Robocop 2, Shadow of the Beast, Terminator 2 |
| Fun Play, Power Play | 7 | Fun Play, Power Play compilations |
| C64 Game System, System 3 | 15 | C64GS 4 in 1 |
| Dinamic | 17 | Narco Police, Satan |
| Magic Desk, Domark, HES Australia | 19 | Magic Desk, and many single file game conversions |
| EasyFlash | 32 | EasyFlash games and conversions, read only |

The number is the hardware type in the .crt header. Other types are refused
with a message in the log, and the C64 keeps the cartridge it had. These do
not work:

- **Other freezers** (Action Replay, Final Cartridge, Retro Replay and the
  like). The freeze button is there, but each of them switches its ROM and RAM
  in its own way.
- **Writing to an EasyFlash.** The flash is read only here, so a game that
  saves to its cartridge cannot.
- **REU, GeoRAM** and other RAM expansions.
- **Ultimax bitmaps from ROM.** In Ultimax mode the VIC takes the character
  set, the screen and sprites from the cartridge's upper 4K as it should, but
  a bitmap there still comes from RAM.

#### Freezing

With a KCS Power Cartridge in the port, the menu starts with 'Freeze (button on
the cartridge)'. That presses the button on the back of the cartridge, and so
does Fn+F2. The running program stops and the cartridge shows its RESET menu:

| Key on the badge | In the RESET menu |
| --- | --- |
| F4 (F7 on the C64) | Move the hand down |
| F1 | Move the hand up |
| Enter | Choose |

CONTINUE goes on with the program where it was. Do not freeze while a program
is loading: the cartridge's manual warns that the load may have to start again.

BACKUP DISK and BACKUP TAPE do not work here: a .d64 is mounted write protected
and the datasette does not record. BACKUP DISK ends in a reset, so the frozen
program is lost. BACKUP TAPE waits for a recorder; F1 goes back. A backup that
was made elsewhere does load, with `BLOAD"BACKUP#",8` and 1541 emulation on.
HARDCOPY needs a printer, which is not emulated.

### Two ways to use a .d64

Selecting a disk image gives you a choice.

**Mount as drive 8** hands the whole disk to the C64, which then loads from it
itself:

```
LOAD"$",8        list the directory
LOAD"NAME",8     load a program
LOAD"*",8,1      load the first program
```

This is the one to use for anything that loads more than one part, because the
C64 stays in charge of the loading. The disk stays mounted until you mount a
different one, the same way a real drive stays plugged in across a reset.

**Picking a program from the list** copies that one program straight into
memory, the same way a .prg is loaded. It is quicker for something that loads
in one go, and it is the only option for a .t64. Nothing can be saved back
this way; mount the disk if you want to save.

Files that were never closed properly on the original disk are listed with a
trailing `*`, exactly as a real directory listing marks them, and will usually
fail to load.

### How the drive emulation works, and what it will not do

There is no serial bus hardware in this emulator. Instead the Kernal's own
serial routines are replaced: `LISTEN`, `TALK`, `SECOND`, `TKSA`, `CIOUT`,
`ACPTR`, `UNTLK` and `UNLSN` each get a JAM opcode patched over their first
byte, and the emulator services the call from the mounted image. Their
addresses are read out of the Kernal jump table rather than hardcoded. The
traps are only in place while a disk is mounted; unmount and the ROM is exactly
as it was.

Because every one of the Kernal's higher level routines is built on those eight
primitives, implementing them once covers `LOAD`, `SAVE`, `OPEN`, `CHRIN`,
directory listings and sequential files alike.

Saving works too, so `SAVE"NAME",8` writes a real file to the image, blocks
are taken from and given back to the BAM, and the directory entry is only
marked closed once the last sector is written. An interrupted save therefore
shows up as a splat file, exactly as it would on real hardware. The command
channel handles scratch and rename:

```
OPEN 15,8,15,"S0:NAME":CLOSE 15       delete a file
OPEN 15,8,15,"R0:NEW=OLD":CLOSE 15    rename a file
SAVE"@0:NAME",8                       save over an existing file
```

What this does **not** cover:

- **Fast loaders.** A fast loader bit-bangs the serial lines directly and
  uploads its own code into the drive, so it never calls the Kernal routines
  that are trapped. For those, turn on 1541 emulation below.
- **Formatting and copying** (`N` and `C` on the command channel), which
  answer `31,SYNTAX ERROR`.
- **Appending** to an existing file (`,A`), which answers `30,SYNTAX ERROR`.
- **REL files**, which need side sectors.
- **Growing the directory** past its 144 entries; a full directory answers
  `72,DISK FULL`.

If the card or the file will not open for writing, the image is mounted read
only and everything above answers `26,WRITE PROTECT ON` instead.

## 1541 emulation

Turning on '1541 emulation' in the main menu replaces all of the above with an
actual drive: a second 6502, its 2K of RAM, the DOS ROM, both 6522s and the
disk surface as GCR. Fast loaders work because there is now a drive for them
to upload their code into.

### The ROMs

The C64's KERNAL, BASIC and character ROMs and the 1541 DOS ROM are not in
this repository and not compiled into the firmware. The app repository installs
them with the app, into `/int/apps/nl.ranzbak.c64/` as `kernal.bin`,
`basic.bin`, `charset.bin` and `1541.bin`, and the emulator reads them from
there, or from `/sd/apps/nl.ranzbak.c64/`. An app installed from the app repository
therefore needs nothing more.

A ROM on the SD card takes precedence for the drive. To try another DOS
version, put it next to the disk images:

```
/c64prg/1541.rom      exactly 16384 bytes
```

A VICE install has DOS ROMs in `/usr/share/vice/DRIVES/`, and there is a
target that finds one, checks the size and puts it where it belongs:

```bash
make drive-rom                                   # drops ./1541.rom to copy by hand
make drive-rom DEST=/run/media/you/SD/c64prg     # straight onto a mounted card
```

Set `VICE_DRIVES` if VICE is installed somewhere unusual. To do it by hand,
either of these is the flat 16K the drive maps at `$C000`; copy one across and
rename it:

| File | What it is |
| --- | --- |
| `dos1541-325302-01+901229-05.bin` | The original 1541, its two 8K parts joined. This is the one to start with. |
| `dos1541ii-251968-03.bin` | The 1541-II, one 16K part, DOS 2.6 with the later fixes. Worth trying if a fast loader misbehaves. |

Anything that is not exactly 16384 bytes is rejected, with the size it found in
the log.

Without a DOS ROM the menu option turns itself back off and the Kernal traps
stay in charge, which is a good way to run most software.

### What it does

The C64's `$DD00` now drives the serial bus for real, rather than the lines
being stubbed out. Both machines pull ATN, CLK and DATA the way open collector
hardware does, so a line is low when either end pulls it and only floats high
when both let go. The drive answers on the bus through VIA 1, including the
gate that holds DATA low until it has acknowledged an ATN.

The two CPUs are interleaved an instruction at a time, following Frodo:
whichever has fallen behind on cycles runs next. When the C64 reads or writes
`$DD00`, the drive is first brought up to the exact cycle of that access, so a
fast loader that reads the bus on a fixed beat sees the bits the drive put
there on that cycle.

Sectors are GCR encoded on the fly into a track image, and the head advances
one byte each time the drive reads port A of VIA 2, which is Frodo's model
too.

Writing goes the same way round. With port A driving, a byte written to it
lands on the track under the head. When the head steps away, the motor stops
or the disk is taken out, the track is decoded back into sectors and written
to the image. Only sectors whose header still reads correctly are written
back, so a garbled track cannot scribble over a real one. Frodo does not do
this at all: it patches the drive ROM so writes bypass GCR entirely. Whether
the real DOS ROM's write routine drives this the way it expects has not been
confirmed on hardware yet, so treat saving through the 1541 as the least
proven part of the emulator and keep a spare copy of any image you care
about.

### What it still will not do

- **Copy protection.** Schemes that measure sync lengths, look for weak bits
  or depend on exact rotation need bit level emulation with real timing, which
  VICE does and this does not. It would also need G64 images: a .d64 has
  already thrown away the information that protection relies on, so no
  emulator can recover it from one.
- **Anything but a 1541.** No 1571, no 1581, one drive only, always device 8.

### Loading a .prg from BASIC

With no disk mounted, `LOAD"NAME",8` at the C64 prompt still loads `NAME.PRG`
straight from the `c64prg` directory on the card. Mounting a disk takes that
over: while one is mounted, drive 8 is the disk.

### Joystick emulation

The original commodore 64 had two joystick ports namely '1' and '2'.
Because some games use port one and others two, switching the joystick between ports is needed.

In order to enable the Joystick, the 'keyboard joystick' option in the main menu needs to be set to 'yes'.

Selecting the joystick port is done using the 'F5' or 'blue tri-lobe' key.

Indicators of joystick status and port will be added to the software in the future.

#### Joystick key bindings

| key               | Joystick function                |
| ----------------- | -------------------------------- |
| Arrow up          | UP                               |
| Arrow down        | DOWN                             |
| Arrow left        | LEFT                             |
| Arrow right       | RIGHT                            |
| Left SHIFT        | FIRE button                      |
| F5 / Blue diamond | Switch joystick between port 1/2 |

### USB mouse

A USB mouse can stand in for a Commodore 1351 mouse or for a KoalaPad. Set
'USB mouse' in the main menu to '1351 mouse' for GEOS and other mouse
programs, or to 'KoalaPad' for KoalaPaint, and set 'Mouse port' to the port
the program expects (usually 1). It is off by default.

| Device   | Left button        | Right button        |
| -------- | ------------------ | ------------------- |
| 1351     | Fire               | Up                  |
| KoalaPad | Left (pad button)  | Right (pad button)  |

USB hubs are enabled, so a mouse and a USB disk should work together through
one; that has not been tried yet.

## How accurate it is

- **6510.** All documented opcodes, and the undocumented ones that loaders
  and demos use, with their cycle counts. The CPU stops on the cycles that the VIC takes
  the bus (bad lines, sprite fetches), on its first read in that window, as
  the chip does. Interrupts are taken between instructions, once the line has
  been up for two cycles.
- **VIC-II.** A line is drawn from the registers as they are at its end, which
  is fast. A line in which the CPU writes the VIC is instead stepped through
  its 63 cycles, after Frodo's cycle-exact VIC: bad lines, DMA delay, the
  border flip-flops, and the sprite sequencer with its DMA and Y-expansion
  logic. Raster splits, FLD, VSP, opened borders and stretched sprites work.
  Sprites are drawn a line at a time, so a sprite register changed in the
  middle of a sprite takes effect on the next line.
- **CIAs.** Cycle exact, after Frodo's single-cycle 6526: timers, their delay
  lines, the interrupt delay and the timer B bug.
- **SID.** cSID by Hermit, at 22050 Hz. It sounds right while the emulation
  keeps real time; when it falls behind, the sound breaks up.
- **1541.** A real drive CPU running the DOS ROM, see above.

When the badge cannot draw a frame in time, it skips drawing it (up to three
in a row) but still emulates it, so the C64 keeps real time.

## Prerequisites

### Install the build dependencies

#### Debian / Ubuntu: 

```bash
sudo apt-get install git wget flex bison gperf python3 python3-pip python3-venv cmake ninja-build ccache libffi-dev libssl-dev dfu-util libusb-1.0-0
```

#### Arch

```bash
sudo pacman -S --needed gcc git make flex bison gperf python cmake ninja ccache dfu-util libusb
``` 

### Setup the the build environment

```bash
make prepare
```

## Build the project

```bash
make build
```

The build goes to `build/<device>/`, with its configuration in
`sdkconfig_<device>`. ESP-IDF is found through the `.IDF_PATH` and
`.IDF_TOOLS_PATH` files, then `./esp-idf`, then an install made with the
Espressif installation manager (`make eim-sdk`). `make print-sdk` shows which
one is used.

## Running the tests

The image readers and the drive emulation depend on nothing but POSIX file
calls, so they can be built and run on a normal machine without ESP-IDF:

```bash
make test                           # all of the suites below
make -C main/src/images/test run    # .t64, .d64, .tap and .crt parsing
make -C main/src/drive/test run     # CBM DOS, GCR and the 1541 hardware
make -C main/src/test run           # the 6502, the VIC, and the C64 between them
make -C components/hidhost/test_native test   # what a gamepad becomes as a joystick
```

The first builds synthetic images, including ones carrying the malformed
headers that turn up in the wild, and checks the right bytes end up at the
right addresses. The second drives the emulated drive through the same bus
commands the Kernal issues, and checks that what comes back is what a real 1541
would return, down to the directory column layout and the status message
format. It also boots the 1541's own CPU against a small hand assembled test
ROM, so the reset vector, memory map, VIAs, bus lines and head are all
exercised without needing the DOS ROM.

The third runs the CPU against [Klaus Dormann's functional test
suite](https://github.com/Klaus2m5/6502_65C02_functional_tests), which walks
every documented opcode, addressing mode and flag rule including decimal
arithmetic, and traps the moment one is wrong. Both the C64 and the emulated
1541 run on that same core, so a fault there would surface as software
misbehaving in ways that are painful to track down on hardware. The suite
image is vendored in `main/src/test`; it is Copyright (C) 2012-2015 Klaus
Dormann under the GPL version 3, the same licence as this project.

## The host build

`host/` builds the whole emulator for a normal Linux machine, without ESP-IDF
or a badge. It runs a program or a disk for a number of frames and writes a
screenshot and, if asked, all 64K of RAM. A run repeats exactly, so it is the
way to check that a change leaves demos the same.

```bash
make -C host -j8
./host/c64host --frames 400 --prg demo.prg --autostart --screenshot out.ppm
./host/c64host --frames 900 --truedrive --drive-rom 1541.rom \
    --disk side1.d64 --type $'LOAD"*",8,1\rRUN\r' --screenshot out.ppm
```

It reads the C64 ROMs from `--rom-dir`, by default a VICE install's
`/usr/share/vice/C64`. `--crt cart.crt` starts with a cartridge in the port,
and `--debugcart` ends the run with the value a program writes to `$d7ff`, as
VICE's `-debugcart` does, so a cartridge test can report pass or fail:

```bash
./host/c64host --frames 400 --debugcart --crt 8kgame.crt --screenshot out.ppm
```

`--at FRAME ACTION` does something at a given frame: `freeze`, `restore`,
`reset`, `eject`, `crt:FILE`, `type:TEXT`, `key:ROW,COL` (a key of the C64's
matrix, held for six frames) or `shot:FILE`. It can be given more than once:

```bash
./host/c64host --frames 600 --crt kcs.crt --at 300 freeze --screenshot menu.ppm
```

## Upload to the Tanmatsu

Put the badge in BadgeLink mode from the launcher, then:

```bash
make badgelink    # once: fetches the badgelink tool
make install      # builds, then uploads into AppFS as nl.ranzbak.c64
make run          # starts it
```

Do not flash a Tanmatsu over its serial port: that writes over the launcher.
`make flash` refuses to for `DEVICE=tanmatsu`.

The app takes about 1.1 MB of the badge's 8 MB AppFS. If there is not
enough room, the upload fails, and the C64 app already on the badge is
gone by then. Check with `badgelink/tools/badgelink.sh appfs usage` first.

## Configure clangd

The esp-idf cross compiler has built in include paths, not using this cross compiler will result in clangd complaining about missing include files.
The CMake project project by default already makes a compile_commands.json file, but clangd will not accept any cross compiler without it being white listed.

In order to white list a compiler for clangd to extract the include paths:

```
--query-driver=/**/riscv32-esp-elf/bin/riscv32-esp-elf-gcc
```

In VsCodium this can be done using the following statement in the settings.json

```json
"clangd.arguments": [
  "--query-driver=/**/riscv32-esp-elf/bin/riscv32-esp-elf-gcc"
]
```

## Where the code comes from

Many thanks to [retroelec](https://github.com/retroelec), who wrote
[T-HMI-C64](https://github.com/retroelec/T-HMI-C64), the emulator this one is
based on. Ranzbak ported it to the Konsool and Tanmatsu for Badge.Team in 2025.

| Part | Origin |
| --- | --- |
| 6510 core, memory map, keyboard, joystick | T-HMI-C64, extended here (undocumented opcodes, cycle timing, bus stalls) |
| VIC-II | T-HMI-C64's line renderer; the cycle path, sprite sequencer and borders follow Frodo's `VIC_SC.cpp` |
| CIAs | Frodo's single-cycle 6526, `CIA_SC.cpp` |
| SID | [cSID](http://hermit.sidrip.com) by Hermit (Mihaly Horvath), WTFPL, as changed in T-HMI-C64 |
| 1541: CPU interleaving, serial bus, GCR, head, Kernal traps | Frodo: `CPU1541.cpp`, `C64.cpp`, `1541job.cpp`, `IEC.h` |
| 1541: track sizes, stepper, disk swap timing | VICE, `src/drive/rotation.c` and friends |
| Directory layout, status messages, CBM DOS error texts | VICE, `vdrive-dir.c`, `vdrive-command.c` |
| 1351 mouse and KoalaPad | VICE, `src/joyport/mouse.c`, `mouse_1351.c` |
| Datasette: motor, pulse timing, .tap long gaps | VICE, `src/datasette/datasette.c`, `src/c64/c64pla.c` |
| Cartridges: the PLA's memory map, bank switching per type | VICE, `src/c64/c64meminit.c`, `src/c64/cart/*.c` |
| Keyboard map | The PETSCIIBOARD keymap for VICE by Perifractic's Retro Recipes |
| Malformed .t64 handling | [t64fix](https://github.com/Compyx/t64fix) |
| USB gamepad report parser | [konsool-HID](https://github.com/annejan/konsool-HID), MIT |
| Event handler, SD card mount, icons | The Tanmatsu launcher, MIT |
| CPU test | [Klaus Dormann's functional test](https://github.com/Klaus2m5/6502_65C02_functional_tests), GPL v3 |

Frodo is by Christian Bauer. Frodo and VICE are both GPL version 2 or later,
which is compatible with this project's GPL version 3. Where code or behaviour
was taken from either, the file says so.

## License & Copyright

Copyright (C) 2024 retroelec <retroelec42@gmail.com>

Modified 2025 Ranzbak, Badge.Team

Copyright (C) 2025-2026 Konsool 64 contributors

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3 of the License, or (at your
option) any later version.
