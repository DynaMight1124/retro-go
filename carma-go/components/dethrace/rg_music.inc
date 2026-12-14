// Included by rg_dethrace_audio.c. The mixer and reader share the audio lock
// for cursor updates only. No file operation or decoding holds that lock.
#include <stdio.h>
#include "harness/os.h"
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

enum { MUSIC_FRAMES = 16384, MUSIC_MASK = MUSIC_FRAMES - 1, BLOCK_BYTES = 2048 };
typedef struct {
    rg_audio_frame_t ring[MUSIC_FRAMES];
    uint8_t block[BLOCK_BYTES];
} music_buffer_t;

typedef struct {
    FILE *file;
    uint32_t remaining;
    unsigned block; // zero for PCM
} music_wave_t;

static struct {
    music_buffer_t *buffer;
    bool reader_started;
    unsigned available, generation, acknowledged, read, count;
    int track, volume;
    bool eof;
} music;

static unsigned wav16(const uint8_t *p)
{
    return p[0] | ((unsigned)p[1] << 8);
}

static uint32_t wav32(const uint8_t *p)
{
    return wav16(p) | ((uint32_t)wav16(p + 2) << 16);
}

static bool music_open(music_wave_t *wave, int track)
{
    char path[32];
    snprintf(path, sizeof(path), "MUSIC/Track%02d.wav", track);
    FILE *file = OS_fopen(path, "rb");
    if (!file)
        return false;
    uint8_t h[20];
    unsigned block = 0;
    bool format = false;
    if (fread(h, 1, 12, file) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4))
        goto fail;
    uint32_t left = wav32(h + 4);
    if (left < 4)
        goto fail;
    left -= 4;
    while (left >= 8 && fread(h, 1, 8, file) == 8) {
        uint32_t size = wav32(h + 4);
        left -= 8;
        if (size > left || size > INT32_MAX - 1)
            goto fail;
        if (!memcmp(h, "data", 4)) {
            if (!format || !size || size % (block ? block : 4))
                goto fail;
            *wave = (music_wave_t){file, size, block};
            return true;
        }
        unsigned skip = size + (size & 1);
        if (skip > left)
            goto fail;
        left -= skip;
        if (!memcmp(h, "fmt ", 4)) {
            unsigned n = size < sizeof(h) ? size : sizeof(h);
            if (format || n < 16 || fread(h, 1, n, file) != n ||
                wav16(h + 2) != 2 || wav32(h + 4) != 22050)
                goto fail;
            unsigned align = wav16(h + 12), bits = wav16(h + 14);
            if (wav16(h) == 17 && bits == 4 && n == 20 && align > 8 &&
                align <= BLOCK_BYTES && !(align % 8) && wav16(h + 18) == align - 7)
                block = align;
            else if (wav16(h) != 1 || bits != 16 || align != 4)
                goto fail;
            format = true;
            skip -= n;
        }
        if (skip && fseek(file, skip, SEEK_CUR))
            goto fail;
    }
fail:
    fclose(file);
    return false;
}

// IMA WAV stores a predictor and step index per channel, then alternating
// four-byte channel groups. Use the standard IMA step and adjustment tables.
static int16_t music_sample(int *predictor, int *index, unsigned code)
{
    static const int16_t steps[] = {
        7,8,9,10,11,12,13,14,16,17,19,21,23,25,28,31,34,37,41,45,50,55,60,66,
        73,80,88,97,107,118,130,143,157,173,190,209,230,253,279,307,337,371,408,
        449,494,544,598,658,724,796,876,963,1060,1166,1282,1411,1552,1707,1878,
        2066,2272,2499,2749,3024,3327,3660,4026,4428,4871,5358,5894,6484,7132,
        7845,8630,9493,10442,11487,12635,13899,15289,16818,18500,20350,22385,
        24623,27086,29794,32767
    };
    static const int8_t adjust[] = {-1,-1,-1,-1,2,4,6,8};
    int delta = ((2 * (code & 7) + 1) * steps[*index]) >> 3;
    int value = *predictor + ((code & 8) ? -delta : delta);
    int next = *index + adjust[code & 7];
    *index = next < 0 ? 0 : next > 88 ? 88 : next;
    *predictor = value < -32768 ? -32768 : value > 32767 ? 32767 : value;
    return *predictor;
}

static unsigned music_decode(music_wave_t *wave, music_buffer_t *buffer, unsigned write)
{
    unsigned bytes = wave->block ? wave->block : BLOCK_BYTES;
    if (bytes > wave->remaining)
        bytes = wave->remaining;
    uint8_t *b = buffer->block;
    if (!bytes || fread(b, 1, bytes, wave->file) != bytes)
        return 0;
    wave->remaining -= bytes;
    if (!wave->block) {
        for (unsigned i = 0; i < bytes; i += 4) {
            rg_audio_frame_t *p = &buffer->ring[write++ & MUSIC_MASK];
            p->left = (int16_t)wav16(b + i);
            p->right = (int16_t)wav16(b + i + 2);
        }
        return bytes / 4;
    }
    int l = (int16_t)wav16(b), r = (int16_t)wav16(b + 4), li = b[2], ri = b[6];
    if (li > 88 || ri > 88)
        return 0;
    rg_audio_frame_t *first = &buffer->ring[write++ & MUSIC_MASK];
    first->left = l;
    first->right = r;
    for (unsigned i = 8; i < bytes; i += 8) {
        for (unsigned j = 0; j < 8; j++) {
            unsigned shift = (j & 1) * 4;
            rg_audio_frame_t *p = &buffer->ring[write++ & MUSIC_MASK];
            p->left = music_sample(&l, &li, b[i + j / 2] >> shift);
            p->right = music_sample(&r, &ri, b[i + 4 + j / 2] >> shift);
        }
    }
    return bytes - 7;
}

static void music_reader(void *arg)
{
    unsigned generation = 0;
    music_wave_t wave = {0};
    for (;;) {
        rg_mutex_take(lock, -1);
        unsigned request = music.generation;
        int track = music.track;
        bool fill = track && !music.eof && MUSIC_FRAMES - music.count >= BLOCK_BYTES;
        unsigned write = music.read + music.count;
        rg_mutex_give(lock);
        if (generation != request) {
            if (wave.file)
                fclose(wave.file);
            wave = (music_wave_t){0};
            generation = request;
            if (track && music_open(&wave, track))
                RG_LOGI("Music Track%02d.wav (%s)", track, wave.block ? "IMA" : "PCM");
            rg_mutex_take(lock, -1);
            music.acknowledged = generation;
            rg_mutex_give(lock);
        }
        if (!fill) {
            rg_task_delay(20);
            continue;
        }
        // Only this task writes unpublished frames. The mixer can consume
        // the previous frames while an SD read is in progress.
        unsigned frames = wave.file ? music_decode(&wave, music.buffer, write) : 0;
        bool end = !frames || !wave.remaining;
        if (end && wave.file) {
            fclose(wave.file);
            wave.file = NULL;
        }
        rg_mutex_take(lock, -1);
        if (generation == music.generation) {
            music.count += frames;
            music.eof = end;
            if (!frames)
                music.available &= ~(1u << track);
        }
        rg_mutex_give(lock);
    }
}

static bool music_mix(void)
{
    unsigned n = music.count < FRAMES ? music.count : FRAMES;
    for (unsigned i = 0; i < n; i++) {
        const rg_audio_frame_t *p = &music.buffer->ring[music.read++ & MUSIC_MASK];
        mix[i][0] += p->left * music.volume / 256;
        mix[i][1] += p->right * music.volume / 256;
    }
    music.count -= n;
    return n != 0;
}

tAudioBackend_error_code AudioBackend_InitCDA(void)
{
    if (!lock || rate != 22050)
        return eAB_error;
    unsigned mask = 0;
    for (int i = 2; i <= 8; ++i) {
        music_wave_t wave;
        if (music_open(&wave, i)) {
            mask |= 1u << i;
            fclose(wave.file);
        }
    }
    if (!mask)
        return eAB_error;
    if (!music.reader_started) {
        music.buffer = rg_alloc(sizeof(*music.buffer), MEM_SLOW | MEM_NOPANIC);
        if (!music.buffer)
            return eAB_error;
        // The renderer needs the last Retro-Go task slot on race entry.
        // Like Quake-Go, use a normal IDF task with an internal stack for SD I/O.
#ifdef ESP_PLATFORM
        music.reader_started = xTaskCreate(music_reader, "carma_music", 4096, NULL,
                                           RG_TASK_PRIORITY_2, NULL) == pdPASS;
#else
        music.reader_started = rg_task_create("carma_music", music_reader, NULL, 4096,
                                               1, RG_TASK_PRIORITY_2, -1) != NULL;
#endif
        if (!music.reader_started) {
            free(music.buffer);
            music.buffer = NULL;
            return eAB_error;
        }
    }
    rg_mutex_take(lock, -1);
    music.available = mask;
    music.volume = 255;
    rg_mutex_give(lock);
    return eAB_success;
}

static void music_request(int track)
{
    music.generation++;
    music.track = track;
    music.read = music.count = 0;
    music.eof = false;
}

void AudioBackend_UnInitCDA(void)
{
    if (!music.reader_started)
        return;
    rg_mutex_take(lock, -1);
    music.available = 0;
    music_request(0);
    // Let the reader close its file before Retro-Go unmounts storage.
    while (music.acknowledged != music.generation) {
        rg_mutex_give(lock);
        rg_task_delay(10);
        rg_mutex_take(lock, -1);
    }
    rg_mutex_give(lock);
}

tAudioBackend_error_code AudioBackend_PlayCDA(int track)
{
    rg_mutex_take(lock, -1);
    if (!music.available) {
        rg_mutex_give(lock);
        return eAB_error;
    }
    // A partial installation should still play the tracks it has.
    if (track < 2 || track > 8)
        track = 2;
    while (!(music.available & (1u << track)))
        track = track == 8 ? 2 : track + 1;
    music_request(track);
    rg_mutex_give(lock);
    return eAB_success;
}

tAudioBackend_error_code AudioBackend_StopCDA(void)
{
    rg_mutex_take(lock, -1);
    music_request(0);
    rg_mutex_give(lock);
    return eAB_success;
}

int AudioBackend_CDAIsPlaying(void)
{
    rg_mutex_take(lock, -1);
    int playing = music.track && (!music.eof || music.count);
    rg_mutex_give(lock);
    return playing;
}

tAudioBackend_error_code AudioBackend_SetCDAVolume(int volume)
{
    rg_mutex_take(lock, -1);
    music.volume = volume <= 10 ? 0 : volume > 255 ? 255 : volume;
    rg_mutex_give(lock);
    return eAB_success;
}
