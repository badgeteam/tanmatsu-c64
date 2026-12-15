# Notes

Working notes for this project. CLAUDE.md holds how to work in the repo; this
file holds what was learned that other Tanmatsu projects can use.

## Lessons for the skill

One bullet per lesson: the fact, where it comes from, whether it was seen on
the badge, and which skill file it belongs in. A weekly script collects these
into the Tanmatsu skills.

- The BSP's tearing-effect semaphore came 30 times a second on the badge, not
  60. The emulator, paced on it with a 50/60 accumulator, ran the C64 at half
  speed, which was heard mostly as the SID crawling. A periodic `esp_timer`
  (19950 us, one 50.12 Hz PAL frame) now releases each emulated frame, and the
  display loop only draws the newest one on its own signal. Source:
  `main/main.cpp:197-206,378-404` (f8f78a4). Badge: yes. Belongs: tanmatsu
  `conventions.md` (display); port-game `display.md`.
- The codec's real rate can be counted without touching the audio path:
  register `on_sent` and `on_send_q_ovf` in `i2s_event_callbacks_t` while the
  channel is disabled (between `i2s_channel_disable()` and
  `i2s_channel_enable()`), sum `event->size` in the ISR, and log bytes / 4 per
  second. On one boot, asked 22050 Hz, it took 22031 to 22056 Hz, with 0 or 1
  send queue overflows per 10 s. Whether the rate changes from boot to boot,
  as tanmatsu-snes saw at 32000 Hz, is not settled by one boot. Source:
  `main/src/sid/i2s.cpp` (8283cd1). Badge: yes, one boot. Belongs: port-game
  `audio.md`, "Who keeps time".
- In a CPU core, test every addressing mode of an undocumented opcode, not
  one per opcode. `LAX zp,Y` indexed by X (`cmd6502laxZeropageY()` called
  `modeZeropageX()`), while eleven other undocumented opcodes passed their
  tests. The Lab's Sparkle drivecode reads its sector header table with `LAX
  $B1,Y`, so every header failed its check and the drive hunted on track 1 for
  ever. Three wrong theories came first: a bus deadlock, the disk surface, and
  the head on the wrong track. Source: `main/src/CPU6502.cpp`,
  `main/src/test/cpu_test.cpp` (144623d). Badge: no, host build. Belongs:
  port-game `symptoms.md` (emulators).
- When an emulated program spins, dump the emulated machine's RAM, disassemble
  the loop it sits in (undocumented opcodes included), and work its exit
  condition through by hand. That found the `LAX zp,Y` bug in one pass, after
  probes of the hardware state had produced three wrong explanations. A probe
  build with every member public (`-Dprivate=public -Dprotected=public`) gets
  at the state without changing the source. Source:
  `~/Projects/c64-konsool-harness/lab_probe/`. Badge: no. Belongs: port-game
  `diagnostics.md`.
- A USB keyboard pulled out with a key down never sends the report that
  releases it, so the key stays down. On `HID_HOST_INTERFACE_EVENT_DISCONNECTED`
  for a boot keyboard, feed the report handler an all-zero boot report: that
  releases every key and modifier and clears the remembered state. Source:
  `components/hidhost/src/hid_keyboard.c` (6dba837). Badge: no. Belongs:
  port-game `input.md`.
- `ESP_ERROR_CHECK` in the HID device and interface callbacks aborts the whole
  app over one device that refuses `SET_IDLE` or `SET_PROTOCOL`, or one report
  read that fails mid-unplug. Use `ESP_ERROR_CHECK_WITHOUT_ABORT`: skip a
  device that cannot be opened, and start one that refuses the boot protocol
  requests anyway. Create the event queue before `hid_host_install()`, or a
  CONNECTED event that arrives first is dropped and that device is never
  opened. Source: `components/hidhost/src/hid_keyboard.c` (52dd1be). Badge:
  no. Belongs: port-game `input.md`.
- A Makefile can refuse the serial targets on a Tanmatsu: a `no-serial-flash`
  prerequisite that exits when `DEVICE=tanmatsu`, and a `monitor` that exits
  unless `PORT` was given on the command line (`$(origin PORT)` is `file` for
  the default). Source: `Makefile` (6a1c065). Badge: not needed. Belongs:
  tanmatsu `conventions.md` (Makefile).
- In a C64 core, the VIC's unconnected register bits must read back as 1:
  bits 6-7 of `$d016`, bit 0 of `$d018`, bits 4-6 of `$d019`, the high nibble
  of `$d01a` and `$d020`-`$d02e`, and all of `$d02f`-`$d03f`. Edge of
  Disgrace does `ASL $D016` and later `ADC` without `CLC`, so a 0 there
  changed the carry and the phase of its plasma. That moved its slowest
  frames onto the music's heaviest frame. The IRQ then overran, and the
  loader hung while the music played on. It looked like a timing bug and was
  hunted as one. Source: `main/src/CPUC64.cpp` `unusedVicBits()` (9a1bd7d,
  PR #18). Badge: no, host build. Belongs: port-game `symptoms.md`
  (emulators).
- When a raster effect overruns in only some frames, split the routine's
  time per frame into parts and find the part that jumps. Then find what
  drives that part's data. Comparing end lines with a reference emulator per
  phase variable was misleading, because it keyed on the wrong variable.
  Source: 9a1bd7d (PR #18). Badge: no. Belongs: port-game `diagnostics.md`.
- A write that DMA holds up past the end of a raster line lands in the next
  line. Book it there at its real cycle, and start that line from the value
  before it. Edge of Disgrace writes `$d011` in cycle 11 after seven sprites
  have the bus, so the old YSCROLL makes a bad-line condition for cycles
  1-10. That puts the VIC in display state without resetting RC. Applied from
  cycle 1 instead, the VIC stayed idle, and the chessboard zoomer showed as a
  solid rectangle. Source: `main/src/VIC.cpp` `carryLateEvents()` (a3b7737,
  PR #18). Badge: no, host build. Belongs: port-game `symptoms.md`
  (emulators).
- An emulator with a fast path and a cycle-exact path can use the slow one
  as an oracle: force every line through it, render the same frame, and diff
  the two pictures line by line. That showed the fast path re-reading screen
  RAM where the VIC draws from the matrix it buffered on the bad line: 116
  lines differed in Edge of Disgrace, and 0 after the fix. Source:
  `main/src/VIC.cpp` (950e9ed, PR #18). Badge: no. Belongs: port-game
  `diagnostics.md`.
- VICE with an MCP server (`~/Projects/vice-mcp`) works as a scripted
  reference, but builds before v4.0.0 crash when polled (a use-after-free in
  the trap dispatch, fixed in vice-mcp `9753bc58ab`). v4 serves on port 6520,
  not 6510. Pause and run-until stop only at the end of a frame. To find the
  raster line where some code runs, patch a RAM stub that stores `$d012`.
  Source: `CLAUDE.md` VICE section (c330925, PR #18). Badge: not needed.
  Belongs: port-game `diagnostics.md` (reference emulators).
- An unattended badge run needs its own log, because the console is not
  reliable. This app reads `/sd/apps/nl.ranzbak.c64/autorun.txt` (program,
  seconds, timed `type`/`joy2`/`sid`/`shot`/`volume` steps), logs per second
  the drawn fps, the emulated fps and the SID sample rate it made, and writes
  the log and screenshots to SD before it returns to the launcher. Source:
  `main/autorun.cpp` (6bae9b3, PR #21). Badge: yes, six runs on 2026-12-12.
  Belongs: tanmatsu `unattended.md`.
- For an emulator, the sample rate the sound chip actually produced is the
  best speed meter on the badge. The Lab made 18176 Hz of 22050 before the
  speed work and 22015 after. Gritty sound was emulation speed, not the SID.
  Badge: yes. Belongs: port-game `diagnostics.md`.
- A screenshot written to SD during a run drops the drawn fps for about one
  second. A speed run takes one shot, at the end, or the dip reads as a
  slowdown. Badge: yes. Belongs: tanmatsu `unattended.md`.
- `console_read` with `send=BADGELINK` sometimes does not switch the first
  time. Wait 5 s after "OK switching" and try again before deciding the badge
  is stuck. Badge: yes. Belongs: tanmatsu `unattended.md`.
- Unattended runs keep the amplifier on at a low volume (15 of 100), not
  muted: people sleep nearby, but a run with no sound at all cannot catch an
  audio fault. Badge: yes. Belongs: tanmatsu `unattended.md`.
- A peripheral whose signal times are known ahead, like datasette pulses on
  CIA 1's FLAG, can ride the CIA's own quiet skip instead of a check in the
  CPU loop: cap `quietUntil` at the next edge, and take the edge inside
  `runTo()` before that cycle's tick. The edge lands in ICR on its exact
  cycle whenever the CIA is next brought up to date, and with no tape nothing
  is armed, so the gates stayed byte identical and The Lab's host time did
  not move. Source: `main/src/CIA.cpp`, `main/src/Datasette.cpp`
  (tap-datasette). Badge: no, host build. Belongs: port-game `performance.md`
  (emulators).
- The vice-mcp build of x64sc, under Xvfb, writes a real `-exitscreenshot`
  (the plain x64sc does not). With `-debugcart -limitcycles N` its exit code
  is the test's verdict: the value written to `$d7ff`, or 1 when the cycles
  ran out. That makes VICE a one-command oracle for a test ROM, with no MCP
  calls. Small test cartridges per bank switching type were built from xa
  source and cartconv, and each wrote 0 or $ff to `$d7ff` in both emulators.
  Source: the .crt work (branch crt-cartridges). Badge: not needed. Belongs:
  port-game `diagnostics.md` (reference emulators).
- An emulator's page table can take cartridges without a cost on its hot
  path: a page is a pointer into RAM, a ROM, or a cartridge bank, and a bank
  switch only rewrites the pointers of the pages it changes. Unconnected
  pages and I/O stay null and go the slow way. Source:
  `main/src/CPUC64.cpp` `remapMemory()`. Badge: no. Belongs: port-game
  `performance.md`.
- A 1541 runs on a 1 MHz clock and a PAL C64 on 985248 Hz, so the drive
  gets 1.5% more cycles than the C64: 19950 a frame, not 19656. Given one
  per C64 cycle, a fast loader's blocks came 1% further apart than in VICE,
  and a long load finished frames late. VICE models the ratio; Frodo does
  not. Source: `main/src/CPUC64.cpp` `emulateDriveCycles()`,
  `main/src/test/c64_test.cpp` `testDriveClock()` (branch colors-jam).
  Badge: no, host build. Belongs: port-game `symptoms.md` (emulators).
- Before hunting an emulator bug behind a jam that depends on load timing,
  vary the reference emulator's drive speed. Colors by Lethargy (side 1)
  jams because of a race in the demo: its frame interrupt saves A, X and Y
  to fixed addresses before its re-entry check, and runs with I clear. When
  the music and the effect overrun a frame, the second entry overwrites the
  main program's saved registers. Whether that hits the main program in a
  sensitive place depends on the frame in which a load ends. VICE at 300
  rpm plays it. VICE at 299 rpm failed the same way in one run of two.
  Source: `CLAUDE.md`, "Colors by Lethargy". Badge: yes, the same jam.
  Belongs: port-game `diagnostics.md` (reference emulators).

## 2026-12-15: drive and port accuracy (overnight work)

The human was away; the rule for the night was to commit locally and leave
pushes, releases and deletes for them. Three local branches, from
origin/main 456261a:

- `port-ram` (01d157d): a write to $00 or $01 stores the VIC's bus byte in
  the RAM under the 6510 port. Fixes VICE testprogs `ram0001/test1` and
  `fuxxortest/ef2-inst4a`. The gates change only in RAM $0000; the
  screenshots are identical. New gate hashes are in
  `~/Projects/c64-konsool-harness/gates/expected.txt`.
- `iec-tie` (0cc2e0f): the drive sees a C64 write to $dd00 only from the
  cycle after it. Fixes `drive/selftest`. kloten and The Lab end on the
  same scenes a little later; their hashes are noted in expected.txt.
- `via-timers` (on top of `iec-tie`): the drive's VIA timers counted to the
  cycle, the drive's memory map and port pins as the 1541 wires them, PB7
  as timer 1's output. The drive testprogs go from 2 to 16 of 24 passing.
  Callgrind over 1500 frames of kloten loading: 3.826G host instructions on
  `iec-tie`, 3.912G here, +2.2%.

The testprogs runner now runs the `drive/` tests with the true drive and a
blank .d64 (`testprogs/run.py`). A new baseline for main is
`testprogs/baseline-456261a.tsv`.

Drive tests still failing, on purpose:
- `viavarious/via10-2` to `via14-2`: only the write protect bit differs. A
  .d64 is mounted read-only (`D64Disk::writable()` returns false), so the
  drive senses a protected disk. Disk writing is a separate feature.
- `via20`, `via21`: timer 2 as an 8-bit counter under the shift register.
  No 1541 software is known to use it.
- `interrupts/timera`: 3 cycles short per interrupt; its readme says the
  result depends on the drive mechanism.

Badge: `via-timers` (87e6fc5, with `iec-tie` under it) ran The Lab side 1
unattended for 150 s at 01:31: emulated fps 49/50/51 (min/avg/max), SID
21799/22051 Hz (min/avg), no crash. The 12-12 run (lab-r3) had a mean of
48.9 and one second at 39. That build is now in AppFS and in
/sd/apps/nl.ranzbak.c64, as version 17, in place of the 0.0.17 release.

In the morning the human checked the same build on the badge: Edge of
Disgrace loads, Paperboy (.prg) plays, Mojo loads from the SD card. Mojo
from the USB stick gave `?FILE NOT FOUND`; on the host all three builds load
it, so that is the USB path, as on 12-12 when EoD needed the stick
re-inserted. Not investigated yet. The human agreed to the pull requests:
`iec-tie` and `via-timers` in one, `port-ram` in another, which was not run
on the badge (it changes only RAM $00/$01; the gate screenshots are
identical).

## Where we are (2026-12-12, end of day)

- Released v0.0.12 (PR #21: SID sound, no tearing or flicker, auto-RUN, Fn+F1,
  USB list, autorun test mode, 30-40% faster core) and v0.0.13 (PR #22: the
  1541 stepper follows the pin levels, so We Are the Anomaly plays).
- App repository PR #290 (Nicolai-Electronics/app-repository, branch
  update-c64-0.0.11 on the fork) carries 0.0.13, revision 13, and waits for
  the maintainers.
- Badge-checked today: Giana Sisters, The Lab, Edge of Disgrace, Rodents in
  the Attic, The Hobbit, Mojo, We Are the Anomaly, the SID test pack.
- Gates: `~/Projects/c64-konsool-harness/gates/expected.txt` has kloten
  `aad693a5439e` and lab `bc09c43f` since PR #22; the old values are in
  `expected.txt.bak-pre-f1`.
- The launcher copies `/sd/apps/nl.ranzbak.c64/application.bin` over AppFS
  when the two differ. After every appfs_install, upload the same binary
  there, with an AppFS version at least the SD metadata revision (13 now).

Next:
1. Mojo runs slower than real time (about twice The Lab's host cost per
   frame), so its music is gritty. More speed work.
2. The Lab still shows one second at 39 fps while the loader starts, on the
   badge only. Not investigated.
3. `~/Projects/c64-konsool-harness/lab_probe` no longer builds (libstdc++ 16
   and `-Dprivate=public`). Rebuild a probe as env-var hooks in a harness copy
   of `host/c64host.cpp`.
