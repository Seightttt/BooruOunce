// music.cpp - streaming-friendly, looping playback of the original Booru3DS OGG.
//
// Switch 2 uses audren rather than the 3DS ndsp service. libvorbisfile does
// the OGG decoding and a small integer resampler converts the original
// 32768 Hz track to the 48 kHz renderer rate. The decoded PCM stays in an
// aligned allocation for the lifetime of the voice; audren loops that buffer
// directly, which also makes mute/unmute independent of decoder state.

#include "music.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <malloc.h>

#include <switch.h>
#define OV_EXCLUDE_STATIC_CALLBACKS
#include <vorbis/vorbisfile.h>

namespace {

constexpr int OUTPUT_RATE = 48000;
constexpr float BGM_VOLUME = 0.7f;
constexpr size_t DECODE_CHUNK_FRAMES = 4096;

AudioDriver s_driver;
AudioDriverWaveBuf s_wave = {};
bool s_audren_ready = false;
bool s_driver_ready = false;
bool s_voice_ready = false;
bool s_romfs_ready = false;
bool s_on = true;

int s_mempool = -1;
int s_channels = 1;
int16_t* s_pcm = nullptr;
size_t s_pcm_frames = 0;
size_t s_pcm_bytes = 0;
size_t s_pcm_alloc = 0;

/* Decode the small, bundled track before starting the voice. The temporary
   source buffer is released after resampling; only the aligned output PCM is
   retained. ov_pcm_total gives us a bounded allocation for this known asset. */
bool load_pcm(void)
{
    OggVorbis_File vf;
    if (ov_fopen("romfs:/bgm.ogg", &vf) != 0)
        return false;

    int16_t* source = nullptr;
    int16_t* output = nullptr;
    size_t source_frames = 0;
    size_t source_bytes = 0;
    size_t output_frames = 0;
    size_t output_bytes = 0;
    size_t output_alloc = 0;
    int output_channels = 1;
    bool ok = false;

    do {
        vorbis_info* info = ov_info(&vf, -1);
        if (!info || info->channels < 1 || info->channels > 2 ||
            info->rate <= 0)
            break;

        const int channels = info->channels;
        output_channels = channels;
        const long source_rate = info->rate;
        const ogg_int64_t total = ov_pcm_total(&vf, -1);
        if (total <= 0 || (uint64_t)total > SIZE_MAX / (channels * sizeof(int16_t)))
            break;

        source_frames = (size_t)total;
        source_bytes = source_frames * channels * sizeof(int16_t);

        /* Round to the nearest output frame. Check before multiplying so a
           corrupt or unexpected stream cannot wrap the allocation math. */
        const uint64_t total_u = (uint64_t)total;
        const uint64_t rate_u = (uint64_t)source_rate;
        if (total_u > UINT64_MAX / OUTPUT_RATE)
            break;
        const uint64_t scaled = total_u * OUTPUT_RATE;
        if (scaled > UINT64_MAX - rate_u / 2)
            break;
        const uint64_t rounded = (scaled + rate_u / 2) / rate_u;
        if (rounded == 0 || rounded > INT32_MAX ||
            rounded > SIZE_MAX / (channels * sizeof(int16_t)))
            break;
        output_frames = (size_t)rounded;
        output_bytes = output_frames * channels * sizeof(int16_t);
        if (output_bytes > SIZE_MAX - 0xFFF)
            break;
        output_alloc = (output_bytes + 0xFFF) & ~(size_t)0xFFF;

        source = (int16_t*)malloc(source_bytes);
        output = (int16_t*)memalign(0x1000, output_alloc);
        if (!source || !output)
            break;
        /* The renderer receives the aligned mempool allocation. Zero its
           padding as well as the PCM so no uninitialized bytes are exposed. */
        memset(output + output_frames * channels, 0,
               output_alloc - output_bytes);

        size_t decoded = 0;
        const size_t frame_bytes = channels * sizeof(int16_t);
        while (decoded < source_frames) {
            const size_t remaining = source_frames - decoded;
            const int frames = remaining > DECODE_CHUNK_FRAMES
                                   ? (int)DECODE_CHUNK_FRAMES
                                   : (int)remaining;
            const int bytes = (int)(frames * frame_bytes);
            int bitstream = 0;
            const long got = ov_read(&vf, (char*)(source + decoded * channels),
                                     bytes, 0, 2, 1, &bitstream);
            if (got <= 0 || (size_t)got % frame_bytes != 0)
                break;
            decoded += (size_t)got / frame_bytes;
        }
        if (decoded != source_frames)
            break;

        /* Linear interpolation in fixed point. `position` is the source
           frame number in units of 1/OUTPUT_RATE; the fractional part selects
           the interpolation weight between the current and next source frame. */
        for (size_t i = 0; i < output_frames; ++i) {
            const uint64_t position = (uint64_t)i * (uint64_t)source_rate;
            size_t index = (size_t)(position / OUTPUT_RATE);
            const uint32_t fraction = (uint32_t)(position % OUTPUT_RATE);
            size_t next = index + 1;
            if (index >= decoded)
                index = decoded - 1;
            if (next >= decoded)
                next = index;

            const int16_t* a = source + index * channels;
            const int16_t* b = source + next * channels;
            int16_t* dst = output + i * channels;
            for (int c = 0; c < channels; ++c) {
                const int64_t difference = (int64_t)b[c] - (int64_t)a[c];
                const int64_t interpolated =
                    (int64_t)a[c] + difference * fraction / OUTPUT_RATE;
                dst[c] = (int16_t)interpolated;
            }
        }

        ok = true;
    } while (false);

    ov_clear(&vf);
    free(source);
    if (!ok) {
        free(output);
        return false;
    }

    s_pcm = output;
    s_pcm_frames = output_frames;
    s_pcm_bytes = output_bytes;
    s_pcm_alloc = output_alloc;
    s_channels = output_channels;
    return true;
}

void release_audio(void)
{
    if (s_driver_ready) {
        if (s_voice_ready)
            audrvVoiceStop(&s_driver, 0);
        audrvUpdate(&s_driver);
        if (s_mempool >= 0) {
            audrvMemPoolDetach(&s_driver, s_mempool);
            audrvMemPoolRemove(&s_driver, s_mempool);
        }
        audrvClose(&s_driver);
    }
    if (s_audren_ready)
        audrenExit();
    if (s_romfs_ready)
        romfsExit();

    free(s_pcm);
    s_pcm = nullptr;
    s_pcm_frames = 0;
    s_pcm_bytes = 0;
    s_pcm_alloc = 0;
    s_mempool = -1;
    s_driver_ready = false;
    s_audren_ready = false;
    s_voice_ready = false;
    s_romfs_ready = false;
    s_on = false;
}

} // namespace

bool music_init(void)
{
    if (s_voice_ready)
        return true;

    if (!s_romfs_ready) {
        if (R_FAILED(romfsInit()))
            return false;
        s_romfs_ready = true;
    }

    if (!load_pcm()) {
        release_audio();
        return false;
    }
    armDCacheFlush(s_pcm, s_pcm_alloc);

    static const AudioRendererConfig config = {
        .output_rate = AudioRendererOutputRate_48kHz,
        .num_voices = 1,
        .num_effects = 0,
        .num_sinks = 1,
        .num_mix_objs = 1,
        .num_mix_buffers = 2,
    };

    bool ok = false;
    do {
        Result rc = audrenInitialize(&config);
        if (R_FAILED(rc))
            break;
        s_audren_ready = true;

        rc = audrvCreate(&s_driver, &config, 2);
        if (R_FAILED(rc))
            break;
        s_driver_ready = true;

        s_mempool = audrvMemPoolAdd(&s_driver, s_pcm, s_pcm_alloc);
        if (s_mempool < 0 || !audrvMemPoolAttach(&s_driver, s_mempool))
            break;

        static const u8 sink_channels[] = { 0, 1 };
        if (audrvDeviceSinkAdd(&s_driver, AUDREN_DEFAULT_DEVICE_NAME, 2,
                               sink_channels) < 0)
            break;

        rc = audrvUpdate(&s_driver);
        if (R_FAILED(rc))
            break;
        rc = audrenStartAudioRenderer();
        if (R_FAILED(rc))
            break;

        if (!audrvVoiceInit(&s_driver, 0, s_channels, PcmFormat_Int16,
                            OUTPUT_RATE))
            break;
        s_voice_ready = true;
        audrvVoiceSetDestinationMix(&s_driver, 0, AUDREN_FINAL_MIX_ID);
        if (s_channels == 1) {
            audrvVoiceSetMixFactor(&s_driver, 0, 1.0f, 0, 0);
            audrvVoiceSetMixFactor(&s_driver, 0, 1.0f, 0, 1);
        } else {
            audrvVoiceSetMixFactor(&s_driver, 0, 1.0f, 0, 0);
            audrvVoiceSetMixFactor(&s_driver, 0, 0.0f, 0, 1);
            audrvVoiceSetMixFactor(&s_driver, 0, 0.0f, 1, 0);
            audrvVoiceSetMixFactor(&s_driver, 0, 1.0f, 1, 1);
        }
        audrvVoiceSetVolume(&s_driver, 0, BGM_VOLUME);

        s_wave = {};
        s_wave.data_raw = s_pcm;
        s_wave.size = s_pcm_bytes;
        s_wave.start_sample_offset = 0;
        s_wave.end_sample_offset = (s32)s_pcm_frames;
        s_wave.is_looping = true;
        if (!audrvVoiceAddWaveBuf(&s_driver, 0, &s_wave))
            break;
        audrvVoiceStart(&s_driver, 0);
        rc = audrvUpdate(&s_driver);
        if (R_FAILED(rc))
            break;

        ok = true;
    } while (false);

    if (!ok) {
        release_audio();
        return false;
    }

    s_on = true;
    return true;
}

void music_exit(void)
{
    release_audio();
}

void music_pump(void)
{
    if (s_driver_ready)
        audrvUpdate(&s_driver);
}

void music_set_on(bool on)
{
    if (!s_voice_ready)
        return;
    s_on = on;
    audrvVoiceSetVolume(&s_driver, 0, s_on ? BGM_VOLUME : 0.0f);
    audrvUpdate(&s_driver);
}

void music_toggle(void)
{
    music_set_on(!s_on);
}

bool music_on(void)
{
    return s_on;
}

bool music_available(void)
{
    return s_voice_ready;
}
