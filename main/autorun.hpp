#pragma once

// Unattended runs, for testing on the badge with nobody at it. Debug builds
// only: a release build (make build RELEASE=1) has none of this.
//
// /sd/apps/nl.ranzbak.c64/autorun.txt holds, one per line:
//
//   1. what to load: a .prg, .t64 or .d64, relative to /sd/c64prg or a whole
//      path from /sd; "-" for nothing
//   2. how many seconds to run, counted from the load
//   3. and on: "<seconds> <command> [args]", from the load as well:
//        type <text>        PETSCII into the keyboard buffer; \r or \n is RETURN
//        joy2 <mask>        hold port 2: 1 up, 2 down, 4 left, 8 right, 16 fire;
//                           0 lets go
//        sid 6581|8580      switch the SID, as the menu does
//        shot <name>        the picture on show, to <name>.ppm in the same folder
//        freeze             press the button of a freezer cartridge
//        volume <0-100>     speaker volume; a run starts with the speaker on
//                           at 15, quiet, as nobody may be at the badge
//
// The file is renamed to autorun-done.txt before anything happens, so a crash
// cannot start the same run again. At the end the app writes autorun-log.txt
// next to it, prints "AUTORUN done" and goes back to the launcher.

#ifndef C64_RELEASE

class C64Emu;

// Reads the trigger file and loads what it names. Call once, on the display
// side, with the emulation running. False, and nothing changed, without one.
bool autorunBegin(C64Emu& emu);

// Runs the commands that are due, and leaves when the time is up. Call on
// every pass of the display loop; it does nothing when no run is on.
void autorunPoll(C64Emu& emu);

#endif
