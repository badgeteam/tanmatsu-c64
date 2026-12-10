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
