#include "i2s.hpp"
#include <cstdint>
#include "driver/i2s_common.h"
#include "driver/i2s_std.h"
#include "driver/i2s_types.h"
#include "esp_err.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "hal/i2s_types.h"
#include "sid.hpp"
#include "sid/sid.hpp"

extern "C" {
#include "bsp/audio.h"
}

static const char* TAG = "I2S";

// What the codec really takes, counted by the DMA as it sends. On the badge the
// codec's rate differs from the one asked for, and from boot to boot: a SNES
// emulator asked for 32000 Hz and measured 31970 to 34080 (tanmatsu-snes,
// measure_codec_rate()). If it differs here, every note comes out off pitch.
static volatile uint32_t codec_bytes_sent  = 0;
static volatile uint32_t codec_queue_overflows = 0;

static bool IRAM_ATTR on_codec_sent(i2s_chan_handle_t handle, i2s_event_data_t* event, void* user_ctx)
{
    codec_bytes_sent = codec_bytes_sent + event->size;
    return false;
}

static bool IRAM_ATTR on_codec_queue_overflow(i2s_chan_handle_t handle, i2s_event_data_t* event, void* user_ctx)
{
    codec_queue_overflows = codec_queue_overflows + 1;
    return false;
}

// Log the codec's rate against the rate the SID produces at, once per window
static constexpr int64_t RATE_WINDOW_US = 10 * 1000 * 1000;
static int64_t           rate_window_start  = 0;
static uint32_t          rate_window_bytes  = 0;
static uint32_t          rate_window_ovf    = 0;
static uint32_t          produced_samples   = 0;
// Every sample the SID has made, never reset: for autorun's per-second series
static volatile uint32_t total_samples      = 0;

uint32_t I2S::samplesMade()
{
    return total_samples;
}

static void log_codec_rate(size_t samples)
{
    produced_samples += samples;
    total_samples = total_samples + samples;
    int64_t now = esp_timer_get_time();
    if (rate_window_start == 0) {
        rate_window_start = now;
        rate_window_bytes = codec_bytes_sent;
        rate_window_ovf   = codec_queue_overflows;
        produced_samples  = 0;
        return;
    }
    int64_t elapsed = now - rate_window_start;
    if (elapsed < RATE_WINDOW_US) {
        return;
    }
    uint32_t bytes = codec_bytes_sent;
    uint32_t ovf   = codec_queue_overflows;
    // 4 bytes per stereo frame of two 16 bit samples
    float codec_hz    = (bytes - rate_window_bytes) / 4.0f * 1e6f / elapsed;
    float produced_hz = produced_samples * 1e6f / elapsed;
    ESP_LOGI(TAG, "codec took %.0f Hz, SID made %.0f Hz, asked %.0f Hz, %lu send queue overflows", codec_hz,
             produced_hz, DEFAULT_SAMPLERATE, (unsigned long)(ovf - rate_window_ovf));
    rate_window_start = now;
    rate_window_bytes = bytes;
    rate_window_ovf   = ovf;
    produced_samples  = 0;
}

esp_err_t I2S::init()
{
    esp_err_t res = bsp_audio_set_volume(0);
    if (res != ESP_OK) return res;
    res = bsp_audio_get_i2s_handle(&i2s_handle);
    if (res != ESP_OK) return res;
    res = i2s_channel_disable(i2s_handle);
    if (res != ESP_OK) return res;
    res = bsp_audio_set_rate(DEFAULT_SAMPLERATE);
    if (res != ESP_OK) return res;
    {
        // Only allowed while the channel is disabled
        i2s_event_callbacks_t callbacks = {};
        callbacks.on_sent               = on_codec_sent;
        callbacks.on_send_q_ovf         = on_codec_queue_overflow;
        res                             = i2s_channel_register_event_callback(i2s_handle, &callbacks, nullptr);
        if (res != ESP_OK) {
            // Only the rate log needs it, so carry on without
            ESP_LOGW(TAG, "No I2S send callbacks, so no codec rate log: %s", esp_err_to_name(res));
        }
    }
    res = i2s_channel_enable(i2s_handle);
    if (res != ESP_OK) return res;
    res = bsp_audio_set_volume(60);
    if (res != ESP_OK) return res;
    res = bsp_audio_set_amplifier(false);
    if (res != ESP_OK) return res;

    return ESP_OK;
}

// Union for left and right audio channel to uint32_t
union MonoToStereo {
    uint32_t val;
    struct {
        int16_t l;
        int16_t r;
    };
};

esp_err_t I2S::write(const int16_t* data, size_t size)
{
    size_t          bytes_written;
    static uint32_t stereo_sample;
    assert(sizeof(i2s_stereo_out) >= size * 2 * 2);  // 2 channels * 2 bytes per sample
    static int16_t swapped;

    for (size_t i = 0; i < size; i++) {
        // Convert the union to use int16_t to match the data type
        // swapped = ((uint16_t(data[i]) << 8) & 0xFF00) | ((uint16_t(data[i]) >> 8) & 0x00FF);
        swapped = data[i];

        stereo_sample = MonoToStereo{.l = swapped, .r = swapped}.val;

        reinterpret_cast<uint32_t*>(i2s_stereo_out)[i] = stereo_sample;
    }

    // size * 2 * 2 because of 2 channels (left and right) and 2 bytes per sample (int16_t)
    i2s_channel_write(i2s_handle, (uint8_t const*)i2s_stereo_out, size * 2 * 2, &bytes_written, 12);
    log_codec_rate(size);
    if (bytes_written < size * 2 * 2) {
        ESP_LOGE(TAG, "Failed to write to I2S buffer %d != %d", bytes_written, size * 2 * 2);
        return ESP_FAIL;
    }
    return ESP_OK;
}