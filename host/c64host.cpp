// Runs the whole emulator on a normal machine, with no panel, so a demo can be
// started and its screen written to a file. The badge runs CPUC64::run() on one
// core and the display on the other; this keeps that shape, with the display
// loop here throttling the emulation exactly as the badge does.
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <unistd.h>
#include <string>
#include <thread>
#include <atomic>
#include "CPUC64.hpp"
#include "VIC.hpp"
#include "HeadlessDisplay.hpp"
#include "HostC64Emu.hpp"
#include "sid/sid.hpp"
#include "drive/D64Disk.hpp"
#include "images/TapImage.hpp"
#include "Cartridge.hpp"
#include "images/CrtImage.hpp"

uint32_t hostRandomState = 0x12345678u;

// The C64's own ROMs are copyrighted and no longer in the repo; the badge reads
// them from its FAT partition (main/main.cpp). Here they come from a directory,
// by default a VICE install's.
unsigned char* kernal_rom  = nullptr;
unsigned char* basic_rom   = nullptr;
unsigned char* charset_rom = nullptr;

static unsigned char* loadRom(const std::string& path, size_t size)
{
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) return nullptr;
    unsigned char* buf = static_cast<unsigned char*>(malloc(size));
    size_t         got = fread(buf, 1, size, f);
    fclose(f);
    if (got != size) {
        free(buf);
        return nullptr;
    }
    return buf;
}

// The sixteen C64 colours as RGB565, matching the board driver's table.
static uint8_t  ram[65536];
// Screen RAM at $0400 as text, screen codes mapped to what they show.
static void printScreen()
{
    printf("--- screen memory at $0400 ---\n");
    for (int row = 0; row < 25; row++) {
        char line[41];
        for (int col = 0; col < 40; col++) {
            uint8_t sc = ram[0x0400 + row * 40 + col];
            char    ch;
            if (sc == 0x20) ch = ' ';
            else if (sc <= 0x1a) ch = (char)('@' + sc);       // @ and A-Z
            else if (sc >= 0x30 && sc <= 0x39) ch = (char)sc; // digits
            else if (sc == 0x2e) ch = '.';
            else if (sc == 0x2c) ch = ',';
            else if (sc == 0x2f) ch = '/';
            else if (sc == 0x1b) ch = '[';
            else if (sc == 0x1d) ch = ']';
            else if (sc == 0x3a) ch = ':';
            else ch = (sc == 0) ? ' ' : '.';
            line[col] = ch;
        }
        line[40] = 0;
        printf("|%s|\n", line);
    }
}

// VICE's debug cartridge (-debugcart, src/c64/cart/debugcart.c): a write to
// $d7ff ends the run, and the value written is the exit code. The VICE test
// programs report that way, 0 for pass and $ff for fail. It is an I/O device,
// so it only sees the write while the I/O area is mapped in.
static bool debugCart = false;
static uint8_t skipFrames = 0;
static int     sidModel   = 8580;
static FILE*   wavFile    = nullptr;
static uint32_t wavSamples = 0;

// The SID's output as a mono 16 bit WAV at its own rate. The header is
// written with the length unknown and filled in by finishWav().
static void writeWavHeader(uint32_t samples)
{
    uint32_t rate = (uint32_t)DEFAULT_SAMPLERATE, bytes = samples * 2;
    uint8_t  h[44];
    auto     le32 = [&](int at, uint32_t v) { for (int i = 0; i < 4; i++) h[at + i] = (uint8_t)(v >> (8 * i)); };
    auto     le16 = [&](int at, uint16_t v) { h[at] = (uint8_t)v; h[at + 1] = (uint8_t)(v >> 8); };
    memcpy(h, "RIFF", 4); le32(4, 36 + bytes); memcpy(h + 8, "WAVEfmt ", 8);
    le32(16, 16); le16(20, 1); le16(22, 1); le32(24, rate); le32(28, rate * 2); le16(32, 2); le16(34, 16);
    memcpy(h + 36, "data", 4); le32(40, bytes);
    fseek(wavFile, 0, SEEK_SET);
    fwrite(h, 1, sizeof(h), wavFile);
}

static void finishWav()
{
    if (wavFile != nullptr) {
        writeWavHeader(wavSamples);
        fclose(wavFile);
        wavFile = nullptr;
    }
}

// --dumpmem: all 64K of RAM, written at the end of the run, however it ends.
static const char* memDump = nullptr;
static void dumpMemory()
{
    if (memDump != nullptr) {
        FILE* mf = fopen(memDump, "wb");
        if (mf) { fwrite(ram, 1, sizeof(ram), mf); fclose(mf); fprintf(stderr, "wrote %s\n", memDump); }
    }
}

class HostCPU : public CPUC64 {
   public:
    void setMem(uint16_t addr, uint8_t val) override
    {
        if (debugCart && (addr == 0xd7ff) && ioVisible()) {
            // The test programs say what went wrong on the screen.
            printScreen();
            dumpMemory();
            printf("DBGCART: exit(%d)\n", val);
            finishWav();
            fflush(nullptr);
            _exit(val);
        }
        CPUC64::setMem(addr, val);
    }
};

static HostCPU  cpu;
static VIC      vic;
static SID      sid;
static C64Emu   emu;

static std::atomic<bool> running{true};
static D64Disk           disk;
static TapImage          tape;
static uint8_t           driveRom[Drive1541::ROM_SIZE];
// --crt: in the expansion port from power on, as VICE's -cartcrt.
static Cartridge         cartridge;

// Disks to be swapped in later, for the multi load demos that stop and wait for
// the next one. Each is its own D64Disk with its own fd, held for the whole run
// so the drive never reads through a descriptor that has just been closed.
// D64Disk closes its fd in the destructor and has no copy constructor worth
// having, so this is a plain array rather than a vector.
static const int MAX_SWAPS = 8;
static D64Disk    swapDisks[MAX_SWAPS];
static const char* swapPath[MAX_SWAPS];
static long        swapFrame[MAX_SWAPS];
static int         numSwapDisks  = 0;
static int         numSwapFrames = 0;

// Types into the kernal's keyboard buffer rather than the matrix: the buffer
// is what the matrix feeds anyway, and it needs no scancode table.
static std::string pendingKeys;
static void feedKeyboard()
{
    if (pendingKeys.empty()) return;
    // $c6 is how many characters are waiting, $0277 is the buffer itself.
    if (ram[0x00c6] != 0) return;  // let the machine catch up
    size_t n = pendingKeys.size() < 8 ? pendingKeys.size() : 8;
    for (size_t i = 0; i < n; i++) {
        char c = pendingKeys[i];
        // RETURN on a C64 is $0d; a newline typed on the command line is $0a.
        ram[0x0277 + i] = (uint8_t)((c == '\n') ? 0x0d : c);
    }
    ram[0x00c6] = (uint8_t)n;
    pendingKeys.erase(0, n);
}

// --at: something a person would do in the middle of the run.
struct HostEvent {
    long        frame;
    std::string what;
    std::string arg;
};
static std::vector<HostEvent> events;
static long                   keyUpFrame = -1;
static const long             KEY_FRAMES = 6;  // how long a key stays down

static bool plugInCartridge(const char* path)
{
    CrtImage image;
    if (!image.open(path)) {
        fprintf(stderr, "%s is not a C64 cartridge image\n", path);
        return false;
    }
    cpu.attachCartridge(nullptr);
    if (!cartridge.load(image)) {
        fprintf(stderr, "%s: hardware type %u (%s) is not supported, or its chips do not fit it\n", path,
                (unsigned)image.hardwareType(), Cartridge::typeName(image.hardwareType()));
        return false;
    }
    cpu.attachCartridge(&cartridge);
    fprintf(stderr, "%s attached: \"%s\", type %u (%s), %zu chip(s), EXROM %s GAME %s\n", path,
            cartridge.name().c_str(), (unsigned)cartridge.type(), Cartridge::typeName(cartridge.type()),
            image.chips().size(), cartridge.exrom() ? "low" : "high", cartridge.game() ? "low" : "high");
    return true;
}

// What ExternalCmds does for the menu after a cartridge went in or out.
static void resetC64()
{
    vic.initVarsAndRegs();
    cpu.initMemAndRegs();
    cpu.cia1.init(true);
    cpu.cia2.init(false);
}

static void writePPM(const char* path, HeadlessDisplay* d);

static bool runEvent(const HostEvent& e, long frame)
{
    if (e.what == "freeze") {
        fprintf(stderr, "frame %ld: freeze button%s\n", frame, cpu.pressFreeze() ? "" : ": there is none");
    } else if (e.what == "key") {
        int row = 0, col = 0;
        if (sscanf(e.arg.c_str(), "%d,%d", &row, &col) != 2 || row < 0 || row > 7 || col < 0 || col > 7) return false;
        emu.konsoolkb.press(row, col);
        keyUpFrame = frame + KEY_FRAMES;
    } else if (e.what == "restore") {
        cpu.restorenmi = true;
    } else if (e.what == "type") {
        pendingKeys += e.arg;
    } else if (e.what == "reset") {
        resetC64();
    } else if (e.what == "crt") {
        if (!plugInCartridge(e.arg.c_str())) return false;
        resetC64();
    } else if (e.what == "eject") {
        cpu.attachCartridge(nullptr);
        cartridge.unload();
        resetC64();
    } else if (e.what == "shot") {
        writePPM(e.arg.c_str(), static_cast<HeadlessDisplay*>(vic.getDriver()));
    } else {
        return false;
    }
    return true;
}

// Puts a .prg where its first two bytes say it goes, the way the menu does.
static bool injectPrg(const char* path)
{
    FILE* f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); return false; }
    uint8_t hdr[2];
    if (fread(hdr, 1, 2, f) != 2) { fclose(f); return false; }
    uint16_t addr = hdr[0] | (hdr[1] << 8);
    size_t   pos  = addr, n;
    while (pos < 65536 && (n = fread(ram + pos, 1, 65536 - pos, f)) > 0) pos += n;
    fclose(f);
    fprintf(stderr, "injected %s at $%04x..$%04x\n", path, addr, (unsigned)pos - 1);
    // Point BASIC at the end so RUN works for a BASIC program.
    ram[0x2d] = (uint8_t)(pos & 0xff);
    ram[0x2e] = (uint8_t)(pos >> 8);
    // The kernal's LOAD leaves the end address in $ae/$af as well, and
    // programs read it (VICE's autostart/basic tests).
    ram[0xae] = ram[0x2d];
    ram[0xaf] = ram[0x2e];
    return true;
}

// Almost every demo is machine code behind a one line BASIC stub that does
// SYS <address>. Injecting the bytes does not relink BASIC's line pointers the
// way a real LOAD does, so RUN falls straight through; reading the address out
// of the stub and jumping there is what SYS would have done anyway.
static uint16_t findSysAddress()
{
    for (uint16_t a = 0x0801; a < 0x0830; a++) {
        if (ram[a] != 0x9e) continue;  // the SYS token
        uint16_t n = 0;
        uint16_t p = a + 1;
        while (ram[p] == 0x20) p++;  // SYS 2061 and SYS2061 are both written
        if (ram[p] < '0' || ram[p] > '9') continue;
        while (ram[p] >= '0' && ram[p] <= '9') n = (uint16_t)(n * 10 + (ram[p++] - '0'));
        return n;
    }
    return 0;
}

static void cpuThread()
{
    cpu.run();  // never returns; the process exits when the frames are done
}

// A .ppm is trivial to write and every image tool reads it.
static void writePPM(const char* path, HeadlessDisplay* d)
{
    FILE* f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "cannot write %s\n", path); return; }
    const int W = HeadlessDisplay::W, H = HeadlessDisplay::H;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            uint16_t c = d->screen[y * W + x];
            // RGB565 back out to eight bits a channel.
            uint8_t px[3] = {static_cast<uint8_t>(((c >> 11) & 0x1f) << 3),
                             static_cast<uint8_t>(((c >> 5) & 0x3f) << 2),
                             static_cast<uint8_t>((c & 0x1f) << 3)};
            fwrite(px, 1, 3, f);
        }
    }
    fclose(f);
    fprintf(stderr, "wrote %s (%dx%d)\n", path, W, H);
}

int main(int argc, char** argv)
{
    long        frames    = 200;
    const char* shot      = "screen.ppm";
    long        shotEvery = 0;
    const char* diskPath  = nullptr;
    const char* prgPath   = nullptr;
    const char* romPath   = nullptr;
    const char* tapPath   = nullptr;
    const char* crtPath   = nullptr;
    bool        trueDrive = false;
    uint16_t    sysAddr   = 0;
    bool        autostart = false;
    std::string romDir    = "/usr/share/vice/C64";

    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--frames" && i + 1 < argc) frames = atol(argv[++i]);
        else if (a == "--screenshot" && i + 1 < argc) shot = argv[++i];
        else if (a == "--shot-every" && i + 1 < argc) shotEvery = atol(argv[++i]);
        else if (a == "--seed" && i + 1 < argc) hostRandomState = (uint32_t)atol(argv[++i]);
        else if (a == "--disk" && i + 1 < argc) diskPath = argv[++i];
        else if (a == "--disk2" && i + 1 < argc) {
            if (numSwapDisks == MAX_SWAPS) {
                fprintf(stderr, "at most %d --disk2 images\n", MAX_SWAPS);
                return 2;
            }
            swapPath[numSwapDisks++] = argv[++i];
        }
        else if (a == "--swap-at" && i + 1 < argc) {
            if (numSwapFrames == MAX_SWAPS) {
                fprintf(stderr, "at most %d --swap-at frames\n", MAX_SWAPS);
                return 2;
            }
            swapFrame[numSwapFrames++] = atol(argv[++i]);
        }
        else if (a == "--prg" && i + 1 < argc) prgPath = argv[++i];
        else if (a == "--tap" && i + 1 < argc) tapPath = argv[++i];
        else if (a == "--crt" && i + 1 < argc) crtPath = argv[++i];
        else if (a == "--at" && i + 2 < argc) {
            HostEvent   e;
            std::string what = argv[i + 2];
            size_t      sep  = what.find(':');
            e.frame          = atol(argv[i + 1]);
            e.what           = what.substr(0, sep);
            e.arg            = (sep == std::string::npos) ? "" : what.substr(sep + 1);
            events.push_back(e);
            i += 2;
        }
        else if (a == "--drive-rom" && i + 1 < argc) romPath = argv[++i];
        else if (a == "--truedrive") trueDrive = true;
        else if (a == "--type" && i + 1 < argc) pendingKeys = argv[++i];
        else if (a == "--sys" && i + 1 < argc) sysAddr = (uint16_t)strtol(argv[++i], nullptr, 0);
        else if (a == "--autostart") autostart = true;
        else if (a == "--dumpmem" && i + 1 < argc) memDump = argv[++i];
        else if (a == "--rom-dir" && i + 1 < argc) romDir = argv[++i];
        else if (a == "--debugcart") debugCart = true;
        else if (a == "--skip" && i + 1 < argc) skipFrames = (uint8_t)atoi(argv[++i]);
        else if (a == "--wav" && i + 1 < argc) {
            wavFile = fopen(argv[++i], "wb");
            if (wavFile == nullptr) { fprintf(stderr, "cannot write %s\n", argv[i]); return 2; }
            writeWavHeader(0);
        }
        else if (a == "--sid-model" && i + 1 < argc) sidModel = atoi(argv[++i]);
        else {
            fprintf(stderr,
                    "usage: %s [--frames N] [--screenshot out.ppm] [--shot-every N] [--seed N]\n"
                    "          [--disk d.d64] [--truedrive] [--drive-rom 1541.rom]\n"
                    "          [--disk2 next.d64 --swap-at N] ...\n"
                    "          [--prg p.prg] [--type \"LOAD*,8,1\\rRUN\\r\"]\n"
                    "          [--tap t.tap]   (in the datasette with PLAY down; --type LOAD\\r)\n"
                    "          [--crt cart.crt]   (a cartridge in the port from power on)\n"
                    "          [--at N what] ...   (at frame N; what is freeze, restore, reset, eject,\n"
                    "                        crt:cart.crt, type:TEXT, shot:out.ppm, or key:ROW,COL\n"
                    "                        for a key of the matrix, held for 6 frames)\n"
                    "          [--sys addr] [--autostart] [--dumpmem out.bin]\n"
                    "          [--debugcart]   (a write to $d7ff exits with that value, as in VICE)\n"
                    "          [--skip N]   (leave N frames in every N+1 undrawn, as the badge does\n"
                    "                        when it falls behind; 3 is its most)\n"
                    "          [--wav out.wav]   (the SID's output, mono 16 bit at its sample rate)\n"
                    "          [--sid-model 6581|8580]   (default 8580, as the badge starts)\n"
                    "          [--rom-dir dir]   (kernal-901227-03.bin, basic-901226-01.bin,\n"
                    "                             chargen-901225-01.bin; default /usr/share/vice/C64)\n"
                    "\n"
                    "  --disk2/--swap-at may be repeated up to %d times; the n'th\n"
                    "  --disk2 goes in at the n'th --swap-at. A swap needs about 70\n"
                    "  frames to finish, so leave that much before --frames.\n",
                    argv[0], MAX_SWAPS);
            return 2;
        }
    }

    kernal_rom  = loadRom(romDir + "/kernal-901227-03.bin", 8192);
    basic_rom   = loadRom(romDir + "/basic-901226-01.bin", 8192);
    charset_rom = loadRom(romDir + "/chargen-901225-01.bin", 4096);
    if (kernal_rom == nullptr || basic_rom == nullptr || charset_rom == nullptr) {
        fprintf(stderr, "cannot read the kernal, basic and chargen ROMs from %s (see --rom-dir)\n",
                romDir.c_str());
        return 2;
    }

    memset(ram, 0, sizeof(ram));
    vic.init(ram, charset_rom, &sid);
    cpu.init(ram, charset_rom, &vic, &emu);
    cpu.hostSkip = skipFrames;

    // The VIC ticks the SID once a rasterline, so it has to be set up even
    // when nothing listens. With --wav the samples go to a file.
    sid.init(cpu.getSidRegs(), [](int16_t* buf, size_t n) {
        if (wavFile != nullptr) {
            fwrite(buf, sizeof(int16_t), n, wavFile);
            wavSamples += n;
        }
    }, sidModel);
    cpu.sidReadback.setModel(sidModel == SIDMODEL_6581);

    // A cartridge is plugged in before power on, so the C64 starts from it.
    if (crtPath != nullptr) {
        if (!plugInCartridge(crtPath)) {
            return 2;
        }
        cpu.initMemAndRegs();
    }

    // Put a disk in the drive before anything starts running.
    if (diskPath != nullptr) {
        if (!disk.open(diskPath)) { fprintf(stderr, "cannot read %s\n", diskPath); return 2; }
        if (trueDrive) {
            if (romPath == nullptr) { fprintf(stderr, "--truedrive needs --drive-rom\n"); return 2; }
            FILE* rf = fopen(romPath, "rb");
            if (!rf || fread(driveRom, 1, sizeof(driveRom), rf) != sizeof(driveRom)) {
                fprintf(stderr, "%s is not a %u byte 1541 rom\n", romPath,
                        (unsigned)sizeof(driveRom));
                return 2;
            }
            fclose(rf);
            if (!cpu.enableTrueDrive(driveRom, &disk)) {
                fprintf(stderr, "could not start the drive\n");
                return 2;
            }
            fprintf(stderr, "1541 emulation on, %s in the drive\n", diskPath);
        } else {
            fprintf(stderr, "%s attached (kernal traps)\n", diskPath);
        }
    }

    // A tape goes in with PLAY down, so the kernal's LOAD finds it at once.
    // The emulation takes the request at its first rasterline.
    if (tapPath != nullptr) {
        if (!tape.open(tapPath)) { fprintf(stderr, "%s is not a C64 .tap\n", tapPath); return 2; }
        cpu.tapeRequest(CPUC64::TAPE_INSERT_PLAY, &tape);
        fprintf(stderr, "%s in the datasette (version %u, %zu bytes), PLAY down\n", tapPath,
                tape.version(), tape.size());
    }

    // The later disks, opened now rather than at the swap, so a bad path fails
    // before the run starts instead of half way through a demo.
    if (numSwapDisks != numSwapFrames) {
        fprintf(stderr, "%d --disk2 image(s) but %d --swap-at frame(s); each disk needs one frame\n",
                numSwapDisks, numSwapFrames);
        return 2;
    }
    if (numSwapDisks > 0) {
        // Without --truedrive nothing is attached to swap for: no CbmDos is
        // constructed here, so --disk alone is just a filename that gets printed.
        if (!trueDrive || diskPath == nullptr) {
            fprintf(stderr, "--disk2 needs --disk and --truedrive\n");
            return 2;
        }
        for (int s = 0; s < numSwapDisks; s++) {
            if (!swapDisks[s].open(swapPath[s])) {
                fprintf(stderr, "cannot read %s\n", swapPath[s]);
                return 2;
            }
            // A swap takes 1.2M drive cycles, about 61 PAL frames, for the
            // write protect line to finish going away and coming back. Ending
            // the run inside that window means the DOS never sees the new disk.
            if (swapFrame[s] + 70 > frames) {
                fprintf(stderr,
                        "warning: --swap-at %ld leaves under 70 frames of the %ld asked for; "
                        "the drive may not finish noticing the change\n",
                        swapFrame[s], frames);
            }
            fprintf(stderr, "%s ready to go in at frame %ld\n", swapPath[s], swapFrame[s]);
        }
    }

    HeadlessDisplay* display = static_cast<HeadlessDisplay*>(vic.getDriver());

    std::thread th(cpuThread);

    // The display side: draw a frame, then let the emulation run the next one.
    for (long i = 0; i < frames; i++) {
        // Everything in this loop reaches into the running machine: injectPrg
        // writes RAM, setPC moves the program counter, the swap changes the
        // disk under the head, and refresh reads the framebuffer. So park the
        // emulation first and hold it there for all of it. Doing the injection
        // before this wait raced the emulation mid-frame, and the program
        // occasionally never started at all -- which showed up as a run that
        // was reproducible most of the time, the worst kind.
        hostWaitUntilParked(cpu.getFrameRateMutex());

        // Give the machine a moment to reach the READY prompt before typing,
        // and let an injected program be started the same way a person would.
        // The kernal is through its memory test and taking the CIA's
        // interrupts by frame 150. Starting a program before then, as frame
        // 105 once did, starts it with the I flag set and a timer interrupt
        // still pending from the boot; a demo that only masks the CIA
        // without reading $dc0d then takes that interrupt for ever once it
        // clears I. A real machine is at READY long before anyone types RUN.
        if (i == 150 && prgPath != nullptr) {
            injectPrg(prgPath);
            if (autostart && sysAddr == 0) sysAddr = findSysAddress();
        }
        if (i == 155 && sysAddr != 0) {
            fprintf(stderr, "starting at $%04x\n", sysAddr);
            cpu.setPC(sysAddr);
        }
        if (i == keyUpFrame) emu.konsoolkb.clear();
        // With a program injected, wait for it before typing: a RUN typed
        // before frame 150 runs an empty program.
        if (i > ((prgPath != nullptr) ? 155 : 100)) feedKeyboard();
        for (int s = 0; s < numSwapDisks; s++) {
            if (i != swapFrame[s]) continue;
            fprintf(stderr, "frame %ld: swapping in %s\n", i, swapPath[s]);
            // The emulation thread steps the drive, so it has to stop before
            // the GCR track under the head is rewritten. The badge does the
            // same around anything that touches the drive from the menu task.
            // Deliberately swapDisk(), not enableTrueDrive() or setDisk():
            // swapDisk leaves the drive CPU alone, so a loader that has
            // uploaded its own code survives, and it works the write protect
            // line the way a disk coming out and another going in does, which
            // is the only way the DOS can tell.
            cpu.drive.swapDisk(&swapDisks[s]);
        }
        vic.refresh(true);
        for (const HostEvent& e : events) {
            if ((e.frame == i) && !runEvent(e, i)) {
                fprintf(stderr, "--at %ld %s:%s failed\n", i, e.what.c_str(), e.arg.c_str());
                _exit(2);
            }
        }
        // A film of the run: shot.NNNNNN.ppm every so many frames, for an
        // effect that goes wrong part way through a demo.
        if ((shotEvery > 0) && (i > 0) && ((i % shotEvery) == 0)) {
            char name[512];
            snprintf(name, sizeof(name), "%s.%06ld.ppm", shot, i);
            writePPM(name, display);
        }
        xSemaphoreGive(cpu.getFrameRateMutex());
    }

    // The loop above ends by letting the emulation go, so it is drawing
    // another frame right now. Everything below reads the machine -- the VIC
    // registers, the screen, the framebuffer, all of RAM -- so wait for it to
    // park once more first. Without this the capture races that last frame,
    // and the run is reproducible only about five times in six, which is far
    // worse than never: it makes a before-and-after comparison look solid
    // until the one time it quietly is not.
    hostWaitUntilParked(cpu.getFrameRateMutex());

    // Where the VIC is fetching from. A demo that draws the wrong glyphs is
    // usually pointed at the wrong place rather than holding wrong data.
    {
        uint8_t d011 = vic.vicreg[0x11], d016 = vic.vicreg[0x16], d018 = vic.vicreg[0x18];
        bool    bmm = d011 & 0x20, ecm = d011 & 0x40, mcm = d016 & 0x10;
        fprintf(stderr,
                "VIC: $d011=%02x $d016=%02x $d018=%02x  %s%s%s\n"
                "     vicmem=$%04x screenmem=$%04x bitmap=$%04x charset=%s(+$%04x)\n",
                d011, d016, d018, bmm ? "bitmap " : "text ", ecm ? "ecm " : "", mcm ? "multicolour" : "",
                vic.vicmem, vic.screenmemstart, vic.bitmapstart,
                (vic.charset >= charset_rom && vic.charset < charset_rom + 4096) ? "CHARROM"
                : (vic.charset >= ram && vic.charset < ram + sizeof(ram))       ? "ram"
                                                                                  : "cart ROMH",
                (unsigned)(vic.charset >= charset_rom && vic.charset < charset_rom + 4096 ? vic.charset - charset_rom
                           : (vic.charset >= ram && vic.charset < ram + sizeof(ram))   ? vic.charset - ram
                                                                                       : 0));
    }

    // The text screen says more than the pixels do: if the machine booted, the
    // banner is sitting in screen RAM at $0400 as screen codes.
    printScreen();

    dumpMemory();

    writePPM(shot, display);
    fprintf(stderr, "%ld frames asked for, display drew %ld\n", frames, display->frames);
    finishWav();
    fflush(nullptr);   // _exit skips this, and the screen dump is buffered
    th.detach();
    _exit(0);
}
