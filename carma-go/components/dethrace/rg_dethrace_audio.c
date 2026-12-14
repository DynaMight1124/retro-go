// Dethrace S3 uses unsigned 8-bit PCM. Keep the mixer independent of video FPS.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "harness/audio.h"
#include "rg_system.h"
#include "rg_audio.h"

enum { VOICES = 24, FRAMES = 256, UNIT = 65536 };
typedef struct {
    int left, right, rate;
    const uint8_t *pcm;
    unsigned length, index, fraction, step, channels;
    bool loop;
} voice_t;

static voice_t *playing[VOICES];
static rg_mutex_t *lock;
static bool enabled, submitting;
static rg_task_t *task;
static unsigned rate;
static rg_audio_frame_t output[FRAMES];
static int32_t mix[FRAMES][2];

#include "rg_music.inc"

static int16_t clip(int32_t x)
{
    x /= 2;
    return x < -32768 ? -32768 : x > 32767 ? 32767 : x;
}

// Stop and sample release take the same lock. No PCM pointer is used
// after the mix has been handed off to the output buffer.
static bool mix_block(void)
{
    memset(mix, 0, sizeof(mix));
    bool active = music_mix();
    for (int i = 0; i < VOICES; ++i) {
        voice_t *v = playing[i];
        if (!v)
            continue;
        active = true;
        unsigned pos = v->index, frac = v->fraction;
        for (int j = 0; j < FRAMES; ++j) {
            const uint8_t *p = v->pcm + pos * v->channels;
            mix[j][0] += ((int)p[0] - 128) * v->left;
            mix[j][1] += ((int)p[v->channels - 1] - 128) * v->right;
            frac += v->step;
            pos += frac >> 16;
            frac &= UNIT - 1;
            if (pos >= v->length) {
                if (!v->loop) {
                    playing[i] = NULL;
                    break;
                }
                pos %= v->length;
            }
        }
        v->index = pos;
        v->fraction = frac;
    }
    return active;
}

static void audio_task(void *arg)
{
    int64_t deadline = 0;
    int output_rate = 0;
    for (;;) {
        rg_mutex_take(lock, -1);
        // Keep feeding silence between effects. Otherwise a circular audio
        // buffer can replay the last non-silent block indefinitely.
        bool running = enabled && !rg_audio_get_mute();
        bool audible = running && mix_block();
        submitting = running;
        rg_mutex_give(lock);
        if (!running) {
            deadline = 0;
            rg_task_delay(10);
            continue;
        }
        if (audible) {
            for (int j = 0; j < FRAMES; ++j) {
                output[j].left = clip(mix[j][0]);
                output[j].right = clip(mix[j][1]);
            }
        } else {
            memset(output, 0, sizeof(output));
        }
        // Device drivers usually pace submission. Bound nonblocking sinks too.
        int64_t now = rg_system_timer();
        int sink_rate = rg_audio_get_sample_rate();
        if (sink_rate <= 0)
            sink_rate = rate;
        if (!deadline || sink_rate != output_rate || now - deadline > 30000)
            deadline = now;
        output_rate = sink_rate;
        deadline += FRAMES * 1000000LL / output_rate;
        rg_audio_submit(output, FRAMES);
        rg_mutex_take(lock, -1);
        submitting = false;
        rg_mutex_give(lock);
        int64_t remaining = deadline - rg_system_timer();
        if (remaining >= 1000)
            rg_task_delay(remaining / 1000);
    }
}

tAudioBackend_error_code AudioBackend_Init(void)
{
    if (!lock)
        lock = rg_mutex_create();
    if (!lock)
        return eAB_error;
    if (!task)
        task = rg_task_create("carma_audio", audio_task, NULL, 4096, 1, RG_TASK_PRIORITY_2, -1);
    if (!task)
        return eAB_error;
    rg_mutex_take(lock, -1);
    rate = rg_system_get_app()->sampleRate;
    enabled = rate > 0;
    rg_mutex_give(lock);
    RG_LOGI("Effects mixer %u Hz, %d voices", rate, VOICES);
    return enabled ? eAB_success : eAB_error;
}

void AudioBackend_UnInit(void)
{
    AudioBackend_UnInitCDA();
    if (!lock)
        return;
    rg_mutex_take(lock, -1);
    enabled = false;
    memset(playing, 0, sizeof(playing));
    while (submitting) {
        rg_mutex_give(lock);
        rg_task_delay(10);
        rg_mutex_take(lock, -1);
    }
    rg_mutex_give(lock);
}

void *AudioBackend_AllocateSampleTypeStruct(void)
{
    voice_t *v = calloc(1, sizeof(*v));
    if (v)
        v->left = v->right = 255;
    return v;
}

static int slot(void *sample)
{
    for (int i = 0; i < VOICES; i++)
        if (playing[i] == sample)
            return i;
    return -1;
}

static unsigned pitch_step(unsigned hz)
{
    return (unsigned)(((uint64_t)hz << 16) / rate);
}

tAudioBackend_error_code AudioBackend_PlaySample(void *sample, int channels, void *data, int size, int hz, int loop)
{
    voice_t *v = sample;
    if (!v || !data || (channels != 1 && channels != 2) || size < channels || hz <= 0 || hz > 100000)
        return eAB_error;
    rg_mutex_take(lock, -1);
    int i = slot(v);
    if (i < 0)
        i = slot(NULL);
    if (!enabled || i < 0) {
        rg_mutex_give(lock);
        return eAB_error;
    }
    v->pcm = data;
    v->channels = channels;
    v->length = size / channels;
    v->index = v->fraction = 0;
    v->loop = loop != 0;
    v->step = pitch_step(v->rate > 0 ? v->rate : hz);
    playing[i] = v;
    rg_mutex_give(lock);
    return eAB_success;
}

int AudioBackend_SoundIsPlaying(void *sample)
{
    if (!sample)
        return 0;
    rg_mutex_take(lock, -1);
    bool active = slot(sample) >= 0;
    rg_mutex_give(lock);
    return active;
}

tAudioBackend_error_code AudioBackend_StopSample(void *sample)
{
    if (sample && lock) {
        rg_mutex_take(lock, -1);
        int i = slot(sample);
        if (i >= 0)
            playing[i] = NULL;
        rg_mutex_give(lock);
    }
    return eAB_success;
}

void carma_release_pcm(const void *pcm)
{
    if (!lock)
        return;
    rg_mutex_take(lock, -1);
    for (int i = 0; i < VOICES; ++i)
        if (playing[i] && playing[i]->pcm == pcm)
            playing[i] = NULL;
    rg_mutex_give(lock);
}

tAudioBackend_error_code AudioBackend_SetFrequency(void *sample, int original_rate, int hz)
{
    voice_t *v = sample;
    if (!v || hz <= 0 || hz > 100000)
        return eAB_error;
    rg_mutex_take(lock, -1);
    v->rate = hz;
    if (rate)
        v->step = pitch_step(hz);
    rg_mutex_give(lock);
    return eAB_success;
}

tAudioBackend_error_code AudioBackend_SetVolumeSeparate(void *sample, int left, int right)
{
    voice_t *v = sample;
    if (!v)
        return eAB_error;
    rg_mutex_take(lock, -1);
    v->left = left < 0 ? 0 : left > 255 ? 255 : left;
    v->right = right < 0 ? 0 : right > 255 ? 255 : right;
    rg_mutex_give(lock);
    return eAB_success;
}

tAudioBackend_error_code AudioBackend_SetVolume(void *sample, int volume)
{
    return AudioBackend_SetVolumeSeparate(sample, volume, volume);
}

tAudioBackend_error_code AudioBackend_SetPan(void *sample, int pan)
{
    return eAB_error; // S3 uses independent left and right volumes above.
}

// Used by smackw32
tAudioBackend_stream* AudioBackend_StreamOpen(int bitdepth, int channels, unsigned int sample_rate) {
    return NULL;
}

tAudioBackend_error_code AudioBackend_StreamWrite(tAudioBackend_stream* stream_handle, const unsigned char* data, unsigned long size) {
    return eAB_error;
}

tAudioBackend_error_code AudioBackend_StreamClose(tAudioBackend_stream* stream_handle) {
    return eAB_error;
}
