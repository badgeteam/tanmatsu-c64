// Unattended runs: see autorun.hpp. Everything here runs on the display
// side, in the main loop; the emulation is only ever reached through the
// ways the menu and the keyboard task already use (the load sequence, the
// typed-text buffer, a joystick byte it reads, the SID model switch).

#include "autorun.hpp"

#ifndef C64_RELEASE

#include <sys/stat.h>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include "C64Emu.hpp"
#include "ExternalCmds.hpp"
#include "SDCard.hpp"
#include "VIC.hpp"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "images/CbmImage.hpp"
#include "menuoverlay/MenuDataStore.hpp"
#include "sid/sid.hpp"
extern "C" {
#include "bsp/audio.h"
#include "bsp/device.h"
}

static const char* TAG = "autorun";

#define AUTORUN_DIR "/sd/apps/nl.ranzbak.c64"

namespace {

enum class Command { TYPE, JOY2, SID, SHOT, VOLUME, FREEZE };

// Quiet unless the file asks otherwise: a run with nobody at the badge may be
// at night, and silence would hide whether the sound plays at all.
const int AUTORUN_VOLUME = 15;

struct Step {
    int64_t     atUs    = 0;
    Command     command = Command::TYPE;
    int         value   = 0;
    std::string text;  // typed text, kept here for as long as it is typed
};

struct Run {
    bool              active = false;
    std::string       what;
    unsigned          seconds = 0;
    std::vector<Step> steps;
    size_t            next = 0;
    int64_t           startUs = 0;

    // Once a second: display refreshes, emulated frames, SID samples
    int64_t               sampleUs = 0;
    uint32_t              refreshes = 0, emuFrames = 0, samples = 0;
    uint32_t              drawnAtStart = 0, skippedAtStart = 0;
    std::vector<uint16_t> fps, emuFps;
    std::vector<uint32_t> sidHz;
};

Run run;

uint32_t emulatedFrames(const VIC& vic)
{
    return vic.framesDrawn.load(std::memory_order_relaxed) + vic.framesSkipped.load(std::memory_order_relaxed);
}

std::string trimmed(const char* s)
{
    std::string t(s);
    size_t      end = t.find_last_not_of(" \t\r\n");
    t.erase(end == std::string::npos ? 0 : end + 1);
    size_t begin = t.find_first_not_of(" \t");
    return begin == std::string::npos ? std::string() : t.substr(begin);
}

// \r and \n both stand for RETURN, \\ for a backslash.
std::string unescape(const std::string& in)
{
    std::string out;
    for (size_t i = 0; i < in.size(); i++) {
        if (in[i] == '\\' && i + 1 < in.size()) {
            char c = in[++i];
            if (c == 'r' || c == 'n') {
                out += '\r';
            } else if (c == '\\') {
                out += '\\';
            } else {
                out += '\\';
                out += c;
            }
        } else {
            out += in[i];
        }
    }
    return out;
}

// "<seconds> <command> [args]"; false for anything else.
bool parseStep(const std::string& line, Step* step)
{
    const char* s   = line.c_str();
    char*       end = nullptr;
    double      at  = strtod(s, &end);
    if (end == s || !(at >= 0 && at <= 86400) || (*end != ' ' && *end != '\t')) {
        return false;
    }
    while (*end == ' ' || *end == '\t') end++;
    const char* cmd     = end;
    size_t      cmdLen  = strcspn(cmd, " \t");
    std::string command(cmd, cmdLen);
    const char* arg = cmd + cmdLen;
    if (*arg != '\0') arg++;  // one separator; type keeps any further spaces
    step->atUs = static_cast<int64_t>(at * 1e6);

    if (command == "type") {
        step->command = Command::TYPE;
        step->text    = unescape(arg);
        return !step->text.empty();
    }
    if (command == "joy2") {
        char* e     = nullptr;
        long  mask  = strtol(arg, &e, 10);
        step->command = Command::JOY2;
        step->value   = static_cast<int>(mask);
        return e != arg && mask >= 0 && mask <= 31;
    }
    if (command == "sid") {
        int model     = atoi(arg);
        step->command = Command::SID;
        step->value   = model;
        return model == SIDMODEL_6581 || model == SIDMODEL_8580;
    }
    if (command == "volume") {
        char* e       = nullptr;
        long  level   = strtol(arg, &e, 10);
        step->command = Command::VOLUME;
        step->value   = static_cast<int>(level);
        return e != arg && level >= 0 && level <= 100;
    }
    if (command == "freeze") {
        step->command = Command::FREEZE;
        return true;
    }
    if (command == "shot") {
        std::string name = trimmed(arg);
        step->command    = Command::SHOT;
        step->text       = name;
        if (name.empty() || name.size() > 48) return false;
        for (char c : name) {
            if (!isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_' && c != '.') return false;
        }
        return true;
    }
    return false;
}

// The finished frame on show, as a binary PPM. It is the display side's own
// buffer, which the emulation does not touch, so nothing has to stop.
void writeShot(C64Emu& emu, const std::string& name)
{
    const uint16_t* frame  = emu.getVic().shownPicture();
    const size_t    pixels = VIC::FRAME_W * VIC::FRAME_H;
    uint8_t*        rgb    = static_cast<uint8_t*>(heap_caps_malloc(pixels * 3, MALLOC_CAP_SPIRAM));
    if (rgb == nullptr) {
        ESP_LOGE(TAG, "shot %s: out of memory", name.c_str());
        return;
    }
    for (size_t i = 0; i < pixels; i++) {
        uint16_t p  = frame[i];
        uint8_t  r5 = p >> 11, g6 = (p >> 5) & 0x3f, b5 = p & 0x1f;
        rgb[i * 3]     = (r5 << 3) | (r5 >> 2);
        rgb[i * 3 + 1] = (g6 << 2) | (g6 >> 4);
        rgb[i * 3 + 2] = (b5 << 3) | (b5 >> 2);
    }
    std::string path = std::string(AUTORUN_DIR "/") + name + ".ppm";
    FILE*       f    = fopen(path.c_str(), "wb");
    bool        ok   = false;
    if (f != nullptr) {
        fprintf(f, "P6\n%u %u\n255\n", (unsigned)VIC::FRAME_W, (unsigned)VIC::FRAME_H);
        ok = fwrite(rgb, 1, pixels * 3, f) == pixels * 3;
        ok = (fclose(f) == 0) && ok;
    }
    heap_caps_free(rgb);
    if (ok) {
        ESP_LOGI(TAG, "AUTORUN shot %s", path.c_str());
    } else {
        ESP_LOGE(TAG, "AUTORUN shot %s: cannot write", path.c_str());
    }
}

void execute(C64Emu& emu, const Step& step)
{
    switch (step.command) {
        case Command::TYPE:
            if (emu.cpu.typeAhead != nullptr) {
                ESP_LOGW(TAG, "still typing the last text, dropped for the new one");
            }
            emu.cpu.typeText(step.text.c_str());
            break;
        case Command::JOY2:
            // The byte is active low, the mask is not
            emu.cpu.scriptJoy2 = static_cast<uint8_t>(~step.value);
            break;
        case Command::SID:
            MenuDataStore::getInstance()->set("sid_model", step.value);
            emu.setSidModel(step.value);
            break;
        case Command::SHOT:
            writeShot(emu, step.text);
            break;
        case Command::VOLUME:
            bsp_audio_set_volume(step.value);
            break;
        case Command::FREEZE:
            if (!emu.externalCmds.pressFreeze()) {
                ESP_LOGW(TAG, "no cartridge with a freeze button in the port");
            }
            break;
    }
}

// The same sequences the menu uses: reset, wait for READY, then load the
// program, or mount the disk and type the LOAD that Fn+F1 types, or play the
// tape.
void load(C64Emu& emu, const std::string& what)
{
    if (what == "-") {
        return;
    }
    std::string path = what[0] == '/' ? what : SDCard::fullPath(what.c_str());
    struct stat st;
    if (stat(path.c_str(), &st) != 0) {
        ESP_LOGE(TAG, "AUTORUN: %s not found, running without it", path.c_str());
        return;
    }
    ExternalCmds* ext = &emu.externalCmds;
    switch (imageFormatFromName(path)) {
        case ImageFormat::PRG:
        case ImageFormat::T64:
            ext->sdcard.init();
            ext->reset();
            ext->waitForReady(8000);
            ext->loadFileFromPath(path.c_str());
            break;
        case ImageFormat::CRT:
            // The cartridge resets the C64 and starts by itself.
            if (!ext->attachCartridgeFromPath(path.c_str())) {
                ESP_LOGE(TAG, "AUTORUN: could not attach %s", path.c_str());
            }
            break;
        case ImageFormat::D64:
            ext->reset();
            ext->waitForReady(8000);
            if (!ext->mountDiskFromPath(path.c_str())) {
                ESP_LOGE(TAG, "AUTORUN: could not mount %s", path.c_str());
                return;
            }
            // A drive switched on by the mount starts up first: give its DOS
            // the time a hand on the keyboard would.
            vTaskDelay(pdMS_TO_TICKS(2000));
            emu.cpu.typeText("LOAD\"*\",8,1\rRUN\r");
            break;
        case ImageFormat::TAP:
            ext->reset();
            ext->waitForReady(8000);
            if (!ext->insertTapeFromPath(path.c_str())) {
                ESP_LOGE(TAG, "AUTORUN: could not put %s in the datasette", path.c_str());
            }
            break;
        default:
            ESP_LOGE(TAG, "AUTORUN: cannot load %s", path.c_str());
            break;
    }
}

template <typename T>
void minAvgMax(const std::vector<T>& v, unsigned* lo, unsigned* avg, unsigned* hi)
{
    *lo = *avg = *hi = 0;
    if (v.empty()) return;
    uint64_t sum = 0;
    *lo          = v[0];
    for (T x : v) {
        sum += x;
        *lo = std::min<unsigned>(*lo, x);
        *hi = std::max<unsigned>(*hi, x);
    }
    *avg = static_cast<unsigned>((sum + v.size() / 2) / v.size());
}

void finish(C64Emu& emu)
{
    const VIC& vic     = emu.getVic();
    uint32_t   drawn   = vic.framesDrawn.load(std::memory_order_relaxed) - run.drawnAtStart;
    uint32_t   skipped = vic.framesSkipped.load(std::memory_order_relaxed) - run.skippedAtStart;
    unsigned   fpsLo, fpsAvg, fpsHi, emuLo, emuAvg, emuHi, sidLo, sidAvg, sidHi;
    minAvgMax(run.fps, &fpsLo, &fpsAvg, &fpsHi);
    minAvgMax(run.emuFps, &emuLo, &emuAvg, &emuHi);
    minAvgMax(run.sidHz, &sidLo, &sidAvg, &sidHi);

    char summary[256];
    snprintf(summary, sizeof(summary),
             "AUTORUN summary: %us, fps %u/%u/%u (min/avg/max), emulated fps %u/%u/%u, SID made Hz %u/%u "
             "(min/avg), frames drawn %lu skipped %lu",
             run.seconds, fpsLo, fpsAvg, fpsHi, emuLo, emuAvg, emuHi, sidLo, sidAvg, (unsigned long)drawn,
             (unsigned long)skipped);
    ESP_LOGI(TAG, "%s", summary);

    FILE* f = fopen(AUTORUN_DIR "/autorun-log.txt", "w");
    if (f != nullptr) {
        const esp_app_desc_t* app = esp_app_get_description();
        fprintf(f, "%s\n", summary);
        fprintf(f, "load: %s\nbuild: %s\n", run.what.c_str(), app != nullptr ? app->version : "?");
        fprintf(f, "second fps emulated-fps sid-hz\n");
        for (size_t i = 0; i < run.fps.size(); i++) {
            fprintf(f, "%u %u %u %lu\n", (unsigned)(i + 1), run.fps[i], run.emuFps[i], (unsigned long)run.sidHz[i]);
        }
        if (fclose(f) != 0) {
            ESP_LOGE(TAG, "cannot write " AUTORUN_DIR "/autorun-log.txt");
        }
    } else {
        ESP_LOGE(TAG, "cannot open " AUTORUN_DIR "/autorun-log.txt");
    }

    ESP_LOGI(TAG, "AUTORUN done");
    fflush(stdout);
    // Let the console send the line before the restart cuts it off
    vTaskDelay(pdMS_TO_TICKS(200));
    bsp_device_restart_to_launcher();
}

}  // namespace

bool autorunBegin(C64Emu& emu)
{
    FILE* f = fopen(AUTORUN_DIR "/autorun.txt", "r");
    if (f == nullptr) {
        return false;
    }
    char        line[256];
    std::string what;
    unsigned    seconds = 60;
    if (fgets(line, sizeof(line), f) != nullptr) {
        what = trimmed(line);
    }
    if (fgets(line, sizeof(line), f) != nullptr) {
        char*         end = nullptr;
        unsigned long s   = strtoul(line, &end, 10);
        if (end != line) {
            seconds = static_cast<unsigned>(s);
        } else {
            ESP_LOGW(TAG, "AUTORUN: no seconds on line 2 (\"%s\"), running %u", trimmed(line).c_str(), seconds);
        }
    }
    std::vector<Step> steps;
    for (int n = 3; fgets(line, sizeof(line), f) != nullptr; n++) {
        std::string text = trimmed(line);
        if (text.empty() || text[0] == '#') continue;
        Step step;
        if (parseStep(text, &step)) {
            steps.push_back(step);
        } else {
            ESP_LOGW(TAG, "AUTORUN: line %d skipped: %s", n, text.c_str());
        }
    }
    fclose(f);
    // Before anything is done with it, so a crash cannot start it again. If
    // it cannot be renamed, leave it alone rather than risk a loop.
    remove(AUTORUN_DIR "/autorun-done.txt");
    if (rename(AUTORUN_DIR "/autorun.txt", AUTORUN_DIR "/autorun-done.txt") != 0) {
        ESP_LOGE(TAG, "AUTORUN: cannot rename autorun.txt, not running it");
        return false;
    }

    if (what.empty()) {
        what = "-";
    }
    std::stable_sort(steps.begin(), steps.end(), [](const Step& a, const Step& b) { return a.atUs < b.atUs; });
    ESP_LOGI(TAG, "AUTORUN start: %s, %u s", what.c_str(), seconds);

    // The speaker on, but quiet; a volume line can change it
    bsp_audio_set_amplifier(true);
    bsp_audio_set_volume(AUTORUN_VOLUME);

    // The per-second fps line, whatever the frame rate
    emu.perf = true;
    load(emu, what);
    emu.menuController.hide();

    run.active         = true;
    run.what           = what;
    run.seconds        = seconds;
    run.steps          = std::move(steps);
    run.startUs        = esp_timer_get_time();
    run.sampleUs       = run.startUs;
    const VIC& vic     = emu.getVic();
    run.refreshes      = vic.refreshes;
    run.emuFrames      = emulatedFrames(vic);
    run.samples        = emu.sidSamplesMade();
    run.drawnAtStart   = vic.framesDrawn.load(std::memory_order_relaxed);
    run.skippedAtStart = vic.framesSkipped.load(std::memory_order_relaxed);
    // Room for an hour; a longer run grows the series as it goes
    const size_t room = std::min(seconds, 3600u);
    run.fps.reserve(room);
    run.emuFps.reserve(room);
    run.sidHz.reserve(room);
    return true;
}

void autorunPoll(C64Emu& emu)
{
    if (!run.active) {
        return;
    }
    int64_t now     = esp_timer_get_time();
    int64_t elapsed = now - run.startUs;

    while (run.next < run.steps.size() && run.steps[run.next].atUs <= elapsed) {
        execute(emu, run.steps[run.next++]);
    }

    int64_t dt = now - run.sampleUs;
    if (dt >= 1000000) {
        const VIC& vic       = emu.getVic();
        uint32_t   refreshes = vic.refreshes;
        uint32_t   frames    = emulatedFrames(vic);
        uint32_t   samples   = emu.sidSamplesMade();
        auto       rate      = [dt](uint32_t n) { return static_cast<uint32_t>((n * 1000000ull + dt / 2) / dt); };
        run.fps.push_back(static_cast<uint16_t>(rate(refreshes - run.refreshes)));
        run.emuFps.push_back(static_cast<uint16_t>(rate(frames - run.emuFrames)));
        run.sidHz.push_back(rate(samples - run.samples));
        run.refreshes = refreshes;
        run.emuFrames = frames;
        run.samples   = samples;
        run.sampleUs  = now;
    }

    if (elapsed >= static_cast<int64_t>(run.seconds) * 1000000) {
        run.active = false;
        finish(emu);
    }
}

#endif
