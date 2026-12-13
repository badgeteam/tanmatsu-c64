# Notes for Claude working in this repo

## Check whether the branch's pull request has already merged before pushing

Work here happens on one long lived branch. Twice in one session commits were
pushed onto that branch *after* its pull request had already merged, so the
work sat unmerged and invisible: not in `main`, not in any open pull request.
Once the merged pull request's description was even edited afterwards, so it
described code the pull request did not contain.

Before pushing, check:

```bash
git fetch origin main
git log --oneline origin/main..HEAD     # what is actually unmerged
```

If the previous pull request has merged, rebase the remaining commits onto the
new `main` and open a *new* pull request. A merged pull request cannot pick up
new commits, and editing its description does not change that.

## Building

The firmware needs ESP-IDF and components from the Espressif component
registry. Where that registry is unreachable, the components can be cloned
from GitHub into `components/` with `IDF_COMPONENT_MANAGER=0`, which is enough
to verify everything compiles. That setup needs local-only edits (pinning
`badge-bsp`, adding `pax-gfx` to `main`'s requires, stubbing a panel driver);
none of them belong in a commit, so check `git status` before staging.

`make build` on a normal machine is still the real check.

## Tests

Three host suites, no ESP-IDF and no hardware needed. Run them before pushing:

```bash
make -C main/src/images/test run          # .t64, .d64 and .tap parsing
make -C main/src/drive/test run           # CBM DOS, GCR, the 1541 hardware
make -C main/src/test run                 # the 6502, the VIC, the C64 between them, the datasette
make -C components/hidhost/test_native test   # what a gamepad becomes as a joystick
```

They also run in CI on every pull request.

## Driving the emulator from the host

The harnesses built for this live in `~/Projects/c64-konsool-harness`, with a
README naming each one. They are kept out of `/tmp`, which a reboot wipes, and
out of the repo, since they are scratch. `lab_probe/` is the one to reach for
first: the host build with every member public, a per-frame log of both PCs and
the head, and a dump of drive RAM. The earlier harnesses, `kernal_probe.cpp`
among them, were lost before 2026-12; do not look for them.

**Test against real disks, not generated ones.** A sync bug hid for hours
because the .d64 generated here contains no byte aligned `$ff` at all, so every
host test passed while every real disk failed. `harness/disks/` holds real
ones.


Anything that goes wrong between the C64 and the drive can be reproduced on a
normal machine, which is far faster than reflashing to try an idea. Both sides
are plain C++ with no ESP-IDF in them, so a small harness can compile
`CPU6502`, `Drive1541`, `DiskController`, `Gcr`, `Via6522` and `D64Disk`
natively, put the C64 kernal (a VICE install has it as
`/usr/share/vice/C64/kernal-901227-03.bin`) on one side and a real
1541 DOS ROM on the other, and interleave the two the way `CPUC64` does:

```cpp
uint8_t before = c64.numofcycles;
c64.step();
unsigned spent = c64.numofcycles - before;
driveDebt += spent;      // the drive earns a cycle for every cycle the C64 spends
drive.countTimers(spent) // stepInstruction() does NOT advance the VIA timers
```

Two things that are easy to get wrong in such a harness and cost an evening
each: `stepInstruction()` runs the drive CPU but leaves its VIA timers alone,
so `countTimers()` has to be called separately or every timed handshake fails;
and the kernal times the bus with CIA 1 timer B (`$DC06`/`$DC07`/`$DC0F`,
underflow read back from `$DC0D`), so a stub C64 without it hangs in the EOI
turnaround rather than in anything real.

Ask the drive what it thinks rather than inferring from symptoms. Channel 15
is always open and reports the DOS's own view (`73,CBM DOS V2.6 1541,00,00`),
and the job queue in drive RAM is even more direct: `$00`-`$05` are the job
codes per buffer, `$06`-`$11` the track and sector each wants, and the code is
replaced by the result -- `$01` ok, `$02` header not found, `$03` no sync,
`$04` data block not found, `$05` data checksum, `$0b` id mismatch.

## Config that looks set but is not

Two ways a value in `sdkconfigs/` silently fails to reach the build, both of
which have cost real debugging time:

**A stale `sdkconfig_tanmatsu` in the working directory wins.** ESP-IDF only
applies `SDKCONFIG_DEFAULTS` for symbols the existing generated config does not
already mention, so a leftover from another branch pins whatever it happens to
hold. It is untracked here and survives a branch switch. `make clean` deletes
it with `build/tanmatsu/`; do that before trusting any config value, and check
`build/tanmatsu/config/sdkconfig.h` for what was actually compiled rather than
the template. (Before the Makefile gave each device its own, this file was
plain `sdkconfig` and the build went to `build/`.)

**An invisible Kconfig symbol cannot be set at all.** A `config` with no
prompt always takes its `default`, whatever the defaults file says, and the
build does not warn. `CONFIG_USB_HOST_EXT_PORT_RESET_ATTEMPTS` is one of
these in IDF v5.5.1: it is `depends on IDF_EXPERIMENTAL_FEATURES`, marked
"Invisible config option", `default 1`. Setting it to 5 does nothing.
Check the symbol in `$IDF_PATH/components/*/Kconfig*` before believing a
config change had any effect.

## A USB drive needs a FATFS volume slot of its own

`CONFIG_FATFS_VOLUME_COUNT` must leave a slot free or a USB drive is turned
away before its filesystem is examined at all. The internal flash (`/int`) and
the SD card take one each, so the count has to be at least 3. The symptom is
that every disk fails identically, whatever it is or how it is formatted:

```
usb_msc: MSC device connected (addr=1)
usb_msc: msc_host_vfs_register failed: ESP_ERR_NOT_FOUND
```

`ESP_ERR_NOT_FOUND` there has one source: `msc_host_vfs_register()` begins
with `ff_diskio_get_drive()`, which reports it when every drive slot is taken.
Reading that error is what identifies the fault; guessing at USB host settings
does not, and there are several plausible-looking ones that are irrelevant.

## Flashing

Over badgelink (USB `16d0:0f9a`), not serial: `make badgelink` once, then
`make install` and `make run`. `make flash` refuses for `DEVICE=tanmatsu`,
because it writes over the launcher. The badge is shared with other projects,
and AppFS is often nearly full: an upload that does not fit fails *after* the
old copy of the app is deleted, so check `appfs usage` first. Two identical
`303a:1001` JTAG devices enumerate and **which one is `ttyACM0` is not
stable**, so tell them apart by what they print: the radio coprocessor says
`Project name: tanmatsu-radio`, the P4 says `transport: Slave chip Id[12]`.
Both consoles are readable while the app runs, so reading a log needs no mode
switch -- but only until the app takes the USB port into host mode for a
gamepad or a drive, at which point the P4 console goes with it and its
`ttyACM` device disappears. Anything that has to be observed while a USB
device is attached needs logging built into the firmware, or has to be shown
on screen; the serial console will not be there. Decode a crash against the matching ELF; running one chip's addresses
through the other's `application.elf` resolves to plausible, entirely wrong
names.

## Formatting

`.clang-format` does not match how much of the existing code is written, so
running it over a whole pre-existing file produces a large diff of unrelated
changes. Format new files freely; for edits to existing ones, keep to the
local style of the surrounding code instead.

## 6502 timing

Codebase64 is the reference for this, at **https://codebase.c64.org/** -- see
`base:6510_instruction_timing`. Note that `codebase64.org` is a DIFFERENT
domain and now redirects to an unrelated site; it is not the wiki any more.

The rules that matter, because ordinary code never notices them and a fast
loader is made of nothing else:

- Absolute indexed and indirect indexed **reads** take one extra cycle when the
  index carries into the high byte. `LDA $nnnn,X` is 4 or 5; `LDA ($nn),Y` is 5
  or 6.
- **Writes** always take the higher count, fixed, because the chip always reads
  the address first: `STA $nnnn,X` is always 5, `STA ($nn),Y` always 6.
- **Read-modify-write** is likewise fixed: `INC $nnnn,X` and `ASL $nnnn,X` are
  always 7. Giving either of these a conditional cycle is a bug.
- Branches are 2 not taken, 3 taken, 4 taken across a page boundary.

Klaus Dormann's suite checks results, not timing, so it passes with every one
of these wrong. Only a fast loader notices, and it shows up as corrupt data
rather than as a crash.

## Emulator references

The drive emulation follows [Frodo](https://github.com/cebix/frodo4), and the
disk format details come from [VICE](https://vice-emu.sourceforge.io/). Both
are GPL v2 or later, compatible with this project's GPL v3. Where behaviour is
taken from either, the copyright notice travels with it. Prefer checking one of
them over reasoning from first principles: the polarity of the serial lines
differs between the two ends of the bus, and the status byte values are not
guessable.

The 1541 DOS ROM is copyrighted and deliberately not in this repo. It is read
from `/c64prg/1541.rom` on the SD card at runtime. A VICE install has a usable
copy in `/usr/share/vice/DRIVES/`: `dos1541-325302-01+901229-05.bin` is the
original two part ROM concatenated, which is the flat 16K the drive maps at
`$C000`.

Where a VICE checkout is to hand, `src/drive/rotation.c` is the reference for
how the head is meant to behave. It models rotation at the bit level with an
accumulator and treats sync as ten consecutive one bits, where this project is
byte granular; and it keeps `BRA_MOTOR_ON` and `BRA_BYTE_READY` apart, the
first turning the disk and the second only gating the signal to the CPU.

## The host build, and why it has to be lock stepped

`host/` builds the whole emulator for a normal machine. It is the only way to
check a change without a badge, and the gate it provides is "these demos render
byte identically before and after":

The C64 ROMs are not in the repo; the host reads them from `--rom-dir`, by
default a VICE install's `/usr/share/vice/C64`.

```bash
make -C host -j8
./host/c64host --frames 400 --prg demo.prg --autostart --screenshot out.ppm
./host/c64host --frames 900 --truedrive --drive-rom 1541.rom \
    --disk side1.d64 --type $'LOAD"*",8,1\rRUN\r' --screenshot out.ppm
```

That gate is worth nothing unless the runner is deterministic, and it very
nearly was not. The badge runs the emulation on one core and the display on the
other; the host keeps that shape, and the first version paced the two with a
sleep. The display thread then read the VIC's bitmap while the emulation was
still writing it, so **two runs of the same binary produced different
screenshots and different RAM**. That is not a flaky test, it is a broken
instrument: it reported a regression in kloten that did not exist, and a
correct bus fix was reverted because of a difference that turned out to be
noise.

It is fixed by waiting on the other thread's state rather than on a clock:
`hostWaitUntilParked()` blocks until the emulation is parked in
`xSemaphoreTake` at the end of its frame, and only then is the framebuffer
read. Exactly one emulated frame per drawn frame, no sleeps anywhere. **Do not
reintroduce a sleep here.** Before trusting any before/after comparison, run
the same binary twice and check it agrees with itself.

Disk runs are covered too: kloten loaded over the emulated 1541 comes back
identical in both the screenshot and all 64K.

## What the host build cannot check

It links no pax, so nothing in `main/src/menuoverlay/` or the boot screen is
verifiable here, and there are no tests for that layer either. Every menu
change is unverified until someone looks at the badge. Two PETSCII sizing
mistakes in one evening were caught that way and no other.

## The serial bus, and the polarities already checked

Frodo is the reference (`CLAUDE.md` says so above, and it holds). These four
were each checked against it and are right, so there is no need to go round
them again:

- **C64 output**: a line is released only by driving its bit with a zero. A one
  pulls it low, and so does leaving the bit an input, because the pin floats
  high and the inverting driver turns that into a pulled down line. Frodo:
  `inv_out = ~pra & ddra` (`src/CIA.cpp`, `write_pa`). A loader can therefore
  bit bang the bus from `$dd02` alone, and The Lab does.
- **Drive output**: DATA from VIA1 PB1, CLK from PB3, and the drive never
  drives ATN (`src/CPU1541.cpp`, `set_iec_lines`).
- **ATN acknowledge**: DATA is pulled low when the ATN line state equals the
  ATNA bit (`CalcIECLines`). Ours reads `dataOut || (atna != atnLow())`, which
  is the same thing.
- **Drive input**: ATN arrives on VIA1 PB7, set when ATN is asserted.

## Undocumented opcodes are results, not just cycles

`cycle_test.cpp` times LAX, SLO, SRE, RRA, RLA and DCP without checking what
they compute, and Klaus Dormann's suite does not walk them at all. A fast
loader is made of them: Sparkle's GCR decoder, in the drive's zero page, is
almost nothing but LAX, SAX, ALR and SBX. A wrong result there does not crash,
it decodes to the wrong byte and the loader spins for ever.

`cpu_test.cpp` checks results and flags for a dozen of them. Eleven passing
was once taken to rule the opcodes out, and that was wrong: the twelfth, `LAX
zp,Y`, indexed by X (`cmd6502laxZeropageY()` called `modeZeropageX()`), and it
was the whole of The Lab's hang. A test passing for one addressing mode says
nothing about the others. Check every mode of an opcode before clearing it.

## The Lab: the hang was `LAX zp,Y`, after three wrong theories

The Lab (`side1.d64`, Sparkle loader) hung with the drive hunting on track 1
for ever. It was `LAX $B1,Y` at `$05E1` in the drivecode: with Y=`$52` it must
read `$03`, the header table, and it read `$B1+X` instead, so the header fold
at `$05F2` never came out zero. Fixed in `CPU6502.cpp`, with a test in
`cpu_test.cpp`. The Lab now loads part after part on the host build, and kloten
stays byte identical.

Three earlier explanations were each wrong, and each looked well supported:

- **A bus deadlock at `$064c`.** The handshake works; a hot-PC histogram and a
  sampled probe hid it.
- **The disk surface.** The GCR encoder and the track layout match VICE's byte
  for byte (5145 headers and 65536 quads compared), and the uploaded drivecode
  arrives intact.
- **The head on the wrong track.** Sparkle's first bundle *is* on track 1: the
  drive's own `$54` (wanted) and `$56` (current) both said 1. The bump out to
  the stop was normal. The stepper was already ported to VICE's model by then.

What found it: dumping drive RAM and disassembling the loop the drive sat in,
then working the check through by hand. It needed `$40` before the EOR, the
byte after the `$52` header mark always starts `01`, so it had to pass, so one
of the instructions before it computed the wrong thing. Reasoning from what the
code requires is faster than another round of probes of what the hardware does.
The probe build and a disassembler with the undocumented opcodes are in
`~/Projects/c64-konsool-harness/lab_probe/`.

## Colors by Lethargy, side 1: the jam is the demo's own race

`illegal code, cpu halted, pc = 807b` (or `2002`, `c78a`: it moves with
timing) is not a CPU, VIC or loader bug. The chain was traced on the host and
checked in VICE, so do not hunt it again:

- Part 2's frame interrupt is entered at `$8B6D` by an `RTI` from the last
  raster interrupt, with I clear, so raster interrupts nest inside it. It
  saves A, X and Y to `$8BE8`-`$8BEA` *before* its re-entry guard at `$8B7C`
  (`LDA $8BE7 : BNE`).
- On a frame where the music (`JSR $0906`, up to 2027 cycles) and the effect
  (`JSR $8000`, about 16700) both run long, the work overruns the frame. The
  next entry overwrites the saved registers, and the outer one then restores
  its own registers into the main program.
- The main program is in a sensitive place only while it precomputes part 3
  (`JSR $C400`). There it lost A and X in the middle of a fill loop. The
  linked lists it builds then have cycles, and the speedcode generator ran on
  over `$8000`, the effect that was still running.

Whether an overrun meets that window depends on the frame in which part 2's
load finishes, so on drive timing. VICE at 300 rpm plays it (music tick 2706
at part 2's start, no overrun after `$C400`). VICE at 299 rpm (`Drive8RPM`
29900) failed the same way in one run of two. The host gets to part 2 at tick
2712, or at tick 2723 with the 1 MHz drive clock, and both jam. Making it
play would mean fitting the drive's rotation phase to VICE's, which is luck,
not accuracy.

## VICE as an oracle, through the MCP build

The plain `x64sc` on this machine renders nothing headless: `-exitscreenshot`
comes back as an all but black frame with `-console`, with `SDL_VIDEODRIVER=dummy`,
under Xvfb, with `-default`, and with a monitor breakpoint driving `screenshot`.
Do not spend time on it again.

What does work is `~/Projects/vice-mcp`, a VICE build with an MCP server compiled
in. Use v4.0.0 or later, built in `vice/build-main/src/x64sc` (the older
`build-test-with-mcp` binary has the crash described below). It needs a
display, so Xvfb is still required:

```bash
Xvfb :99 -screen 0 1024x768x24 &
DISPLAY=:99 x64sc -mcpserver -warp &      # serves http://127.0.0.1:6520/mcp
```

Then POST JSON-RPC 2.0 at `/mcp`: `tools/list` enumerates 70 tools, and
`tools/call` runs them. The useful ones here are `vice_autostart`,
`vice_checkpoint_add` (exec, load or store, so watchpoints too),
`vice_registers_get`, `vice_cia_get_state`, `vice_memory_read`,
`vice_disassemble` and `vice_display_screenshot`.

Traps, each of which cost a run:

- **`sleep` is unavailable in this environment and `read -t 1 < /dev/zero`
  returns instantly**, so a wait loop built from it does not wait at all.
  `python3 -c "import time; time.sleep(3)"` does.
- **`pkill -f x64sc` matches the shell running it** and kills the caller. Use
  `pkill -x`, or put the commands in a script file.
- A checkpoint pauses the machine, and it stays paused. Poll `vice_ping` for
  `execution` and call `vice_execution_run` again, or nothing moves and every
  reading is of a halted machine.
- **The port moved from 6510 to 6520** in v4.0.0. A script still pointed at
  6510 gets "connection refused" while VICE runs fine.
- **Builds before vice-mcp `9753bc58ab` crash under polling**, with a SIGSEGV
  in `mcp_tools_dispatch` called from `mcp_trap_handler`. That was a
  use-after-free in the trap dispatch, analysed in
  `~/Projects/vice-mcp/docs/plans/2026-12-10-trap-dispatch-use-after-free.md`.
  The fixed build took 49,000 back-to-back `vice_memory_read` calls in three
  minutes while a demo loaded over the true drive, so polling is fine now.
- Pause and run-until stop only at the end of a frame. For the raster line at
  which some code runs, patch a stub into RAM that stores `$d012`, and read
  that.

Only the C64 is exposed: `vice_memory_banks` reports cpu, ram, rom, io and cart,
with no drive bank, so the 1541's RAM and PC cannot be read this way. Comparisons
have to be made on the C64 side.
